#include "replay.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace steadyhand::emg {

namespace {

template <typename T>
T field(const unsigned char* bytes, std::size_t offset) {
    T v;
    std::memcpy(&v, bytes + offset, sizeof v);  // the file is little-endian, as are the targets
    return v;
}

std::string readAll(const std::string& path, std::vector<unsigned char>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return path + ": " + std::strerror(errno);
    unsigned char chunk[65536];
    for (std::size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;) out.insert(out.end(), chunk, chunk + n);
    const bool bad = std::ferror(f) != 0;
    std::fclose(f);
    return bad ? path + ": read error" : "";
}

}  // namespace

std::string parseHeader(const unsigned char* bytes, std::size_t available, std::uint64_t fileBytes, FileHeader& out) {
    if (available < kFileHeaderBytes || fileBytes < kFileHeaderBytes)
        return std::to_string(fileBytes) + " bytes, shorter than the 32-byte header";
    if (std::memcmp(bytes, "SEMG", 4) != 0) return "bad magic";
    const std::uint16_t version = field<std::uint16_t>(bytes, 4);
    if (version != 1) return "unsupported version " + std::to_string(version);
    FileHeader h;
    h.nChannels = field<std::uint16_t>(bytes, 6);
    h.rate = field<std::uint32_t>(bytes, 8);
    h.scaleMv = field<double>(bytes, 16);
    h.nSamples = field<std::uint64_t>(bytes, 24);
    if (h.nChannels == 0 || h.rate == 0 || !(h.scaleMv > 0)) return "invalid header values";
    const std::uint64_t frameBytes = static_cast<std::uint64_t>(h.nChannels) * 2;
    const std::uint64_t payload = fileBytes - kFileHeaderBytes;
    if (payload % frameBytes != 0 || payload / frameBytes != h.nSamples)
        return std::to_string(fileBytes) + " bytes, header implies " + std::to_string(h.nSamples) + " frames of " +
               std::to_string(frameBytes) + " bytes after the header";
    out = h;
    return "";
}

std::string loadFile(const std::string& path, FileHeader& header, std::vector<std::int16_t>& samples) {
    std::vector<unsigned char> raw;
    std::string err = readAll(path, raw);
    if (!err.empty()) return err;
    err = parseHeader(raw.data(), raw.size(), raw.size(), header);
    if (!err.empty()) return path + ": " + err;
    samples.resize((raw.size() - kFileHeaderBytes) / 2);
    if (!samples.empty()) std::memcpy(samples.data(), raw.data() + kFileHeaderBytes, samples.size() * 2);
    return "";
}

std::string parseJoins(const std::string& text, std::vector<std::uint64_t>& joins) {
    joins.clear();
    std::size_t at = 0;
    for (int lineNo = 1; at < text.size(); ++lineNo) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line.find_first_not_of("0123456789") != std::string::npos || line.size() > 18)
            return "joins line " + std::to_string(lineNo) + ": not a sample offset: " + line;
        joins.push_back(std::strtoull(line.c_str(), nullptr, 10));
    }
    return "";
}

std::string loadJoins(const std::string& path, std::vector<std::uint64_t>& joins) {
    std::vector<unsigned char> raw;
    const std::string err = readAll(path, raw);
    if (!err.empty()) return err;
    const std::string bad = parseJoins(std::string(raw.begin(), raw.end()), joins);
    return bad.empty() ? "" : path + ": " + bad;
}

std::string init(Replay& r, const FileHeader& file, std::vector<std::uint64_t> joins, std::size_t ringHops) {
    if (boundary(1, file.rate) == 0) return "sample rate " + std::to_string(file.rate) + " Hz: a hop would be empty";
    if (ringHops == 0) return "the ring must hold at least one hop";
    if (file.nSamples == 0) return "the file holds no samples";
    const std::uint32_t align = alignSamples(file.rate);
    if (file.nSamples % align != 0)
        return "file length " + std::to_string(file.nSamples) + " is not a multiple of " + std::to_string(align) +
               " samples: a wrap would fall inside a hop";
    for (std::uint64_t j : joins) {
        if (j >= file.nSamples) return "join " + std::to_string(j) + " is outside the file";
        if (j % align != 0)
            return "join " + std::to_string(j) + " is not a multiple of " + std::to_string(align) +
                   " samples: a hop would cross it";
    }
    std::sort(joins.begin(), joins.end());
    joins.erase(std::unique(joins.begin(), joins.end()), joins.end());
    r = Replay{};
    r.file = file;
    r.joins = std::move(joins);
    r.ring.assign(ringHops, HopMeta{});
    return "";
}

void advance(Replay& r, std::uint64_t dueSamples, std::uint64_t nowNs) {
    if (dueSamples <= r.head) return;
    r.head = dueSamples;
    for (;;) {
        const std::uint64_t k = r.hopsDone + 1;
        const std::uint64_t end = boundary(k, r.file.rate);
        if (end > r.head) return;
        HopMeta m;
        m.hop = k;
        m.firstSample = boundary(k - 1, r.file.rate);
        m.sourceIndex = r.sourcePos;
        m.completedNs = nowNs;
        m.nSamples = static_cast<std::uint32_t>(end - m.firstSample);
        m.flags = r.startNext ? kSegmentStart : 0;
        r.ring[k % r.ring.size()] = m;
        r.hopsDone = k;
        if (r.fault.mode == kFaultFlatline && k == r.fault.firstHop) {
            r.fault.flatSource = m.sourceIndex;   // only now certain: a rewind may have moved it
            r.fault.flatKnown = true;
        }

        // Where the next hop starts. File length and joins are multiples of alignSamples, and
        // so is the distance from any hop boundary to a later one that many samples on: the
        // position reaches a join or the end exactly, never passes it.
        r.sourcePos += m.nSamples;
        r.startNext = false;
        if (r.sourcePos == r.file.nSamples) {
            r.sourcePos = 0;
            ++r.loops;
            r.startNext = true;
        } else if (std::binary_search(r.joins.begin(), r.joins.end(), r.sourcePos)) {
            r.startNext = true;
        }
        // A rewind waits for a boundary on the alignSamples phase, so that hop lengths after it
        // are again those of a trial cut from its first sample.
        if (r.rewindPending && end % alignSamples(r.file.rate) == 0) {
            r.rewindPending = false;
            r.sourcePos = 0;
            r.startNext = true;
        }
    }
}

Cursor openCursor(const Replay& r) {
    Cursor c;
    c.openHead = r.head;
    // Exactly on a boundary: the hop that starts there. Inside a hop: skip the rest of it.
    c.next = r.head == boundary(r.hopsDone, r.file.rate) ? r.hopsDone + 1 : r.hopsDone + 2;
    return c;
}

const HopMeta* nextHop(Replay& r, Cursor& c) {
    const std::uint64_t held = std::min<std::uint64_t>(r.hopsDone, r.ring.size());
    const std::uint64_t oldest = r.hopsDone - held + 1;
    if (c.next < oldest) {
        const std::uint64_t skipped = oldest - c.next;
        c.overruns += static_cast<std::uint32_t>(skipped);
        r.overrunsTotal += skipped;
        c.next = oldest;
        c.contiguous = 0;   // nothing handed out before the skip belongs to a window after it
    }
    if (c.next > r.hopsDone) return nullptr;
    const HopMeta* m = &r.ring[c.next++ % r.ring.size()];
    if ((m->flags & kSegmentStart) != 0) c.contiguous = 1;
    else if (c.contiguous < kHopsPerWindow) ++c.contiguous;
    return m;
}

void rewind(Replay& r) {
    // No hop under way and the boundary is on the alignSamples phase: it takes effect now.
    if (r.head == boundary(r.hopsDone, r.file.rate) && r.head % alignSamples(r.file.rate) == 0) {
        r.sourcePos = 0;
        r.startNext = true;
    } else {
        r.rewindPending = true;
    }
}

FaultResult setFault(Replay& r, std::uint32_t mode, std::uint32_t hops, FaultReply& reply) {
    if ((mode != kFaultNoise && mode != kFaultFlatline) || hops == 0 || hops > kFaultMaxHops) return FaultResult::Invalid;
    if (r.fault.mode != 0 && r.hopsDone < r.fault.lastHop + r.ring.size()) return FaultResult::Busy;
    r.fault = Fault{};
    r.fault.mode = mode;
    r.fault.firstHop = r.hopsDone + 1;
    r.fault.lastHop = r.hopsDone + hops;
    reply.firstHop = r.fault.firstHop;
    reply.lastHop = r.fault.lastHop;
    return FaultResult::Set;
}

std::uint32_t faultOf(const Replay& r, std::uint64_t hop) {
    return r.fault.mode != 0 && hop >= r.fault.firstHop && hop <= r.fault.lastHop ? r.fault.mode : 0;
}

bool applyFault(const Replay& r, const HopMeta& m, const std::int16_t* fileSamples, std::int16_t* out) {
    const std::uint32_t mode = faultOf(r, m.hop);
    if (mode == 0) return false;
    const std::size_t nCh = r.file.nChannels;
    if (mode == kFaultFlatline) {
        // A hop is complete before it is handed out, and the fault's first hop before any
        // later one: flatKnown holds here. If it ever did not, this hop's own first frame.
        const std::uint64_t frame = r.fault.flatKnown ? r.fault.flatSource : m.sourceIndex;
        for (std::uint32_t i = 0; i < m.nSamples; ++i)
            for (std::size_t ch = 0; ch < nCh; ++ch) out[i * nCh + ch] = fileSamples[frame * nCh + ch];
        return true;
    }
    for (std::uint32_t i = 0; i < m.nSamples; ++i)
        for (std::size_t ch = 0; ch < nCh; ++ch)
            out[i * nCh + ch] = noisy(fileSamples[(m.sourceIndex + i) * nCh + ch], m.firstSample + i, static_cast<std::uint32_t>(ch));
    return true;
}

HopHeader makeHeader(const Replay& r, const HopMeta& m, std::uint32_t overruns, std::uint64_t receiptId) {
    HopHeader h{};
    h.magic = kHopMagic;
    h.flags = m.flags;
    h.hop = m.hop;
    h.firstSample = m.firstSample;
    h.sourceIndex = m.sourceIndex;
    h.completedNs = m.completedNs;
    h.nSamples = m.nSamples;
    h.nChannels = r.file.nChannels;
    h.overruns = overruns;
    h.receiptId = receiptId;
    return h;
}

Info makeInfo(const Replay& r, const Cursor& c) {
    Info i{};
    i.headSample = r.head;
    i.openHead = c.openHead;
    i.overrunsTotal = r.overrunsTotal;
    i.loops = r.loops;
    i.rate = r.file.rate;
    i.nChannels = r.file.nChannels;
    i.scaleMv = r.file.scaleMv;
    return i;
}

}  // namespace steadyhand::emg
