// emg-resmgr: serves an `.emg` file at /dev/emg at the source rate, one complete hop per
// read() (common/emg_stream.h). The file loops. A reader starts at the live head; a reader
// that falls more than the ring behind loses the oldest hops and is told how many.
//
//   emg-resmgr -f <file.emg> [-j <joins-file>] [-n <ring hops>]
//
// A file or joins file that fails a check: message on stderr, exit 1, nothing attached.
//
// One thread. A timer pulse about every 10 ms moves the head to
// elapsed_ns * rate / 1e9 samples since the start, so pacing errors do not add up.
// The decisions (hops, cursors, joins, rewind, sensor faults) are in replay.cpp and run in the
// host tests.
//
// Sensor fault (DCMD_EMG_FAULT, common/emg_stream.h): for a number of hops every reader gets
// noisy or flat samples in place of the file's. The hop is altered when it is handed to a
// reader, into one buffer made at the start; a hop without a fault still goes out straight
// from the file. The fault ends by itself; one line on stderr when it is set, one when its
// last hop is complete. Until T5h any process that can open /dev/emg can send the devctl.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/resmgr.h>
#include <unistd.h>

#include "../common/emg_stream.h"
#include "replay.h"

using namespace steadyhand;

namespace {

const long kTimerNs = 10 * 1000 * 1000;

struct EmgOcb {
    iofunc_ocb_t hdr;  // first: the library sees this part
    emg::Cursor cursor;
};

// A read that found no complete hop: answered from the timer pulse.
struct Waiter {
    rcvid_t rcvid;
    EmgOcb* ocb;
};

emg::Replay gReplay;
std::vector<std::int16_t> gSamples;
std::vector<Waiter> gWaiters;
std::uint64_t gStartNs = 0;
emg::HopHeader gHeader;  // reply buffer; one thread, one reply at a time
std::vector<std::int16_t> gFaulted;  // the samples of a faulted hop, same rule; sized in main()
bool gFaultEndSaid = true;           // the newest fault's end line was printed

std::uint64_t nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(ts.tv_nsec);
}

// Bring the head up to the clock.
void produce() {
    const std::uint64_t now = nowNs();
    const std::uint64_t elapsed = now - gStartNs;
    const std::uint64_t rate = gReplay.file.rate;
    const std::uint64_t due = elapsed / 1000000000ull * rate + elapsed % 1000000000ull * rate / 1000000000ull;
    emg::advance(gReplay, due, now);
    if (!gFaultEndSaid && gReplay.hopsDone >= gReplay.fault.lastHop) {
        gFaultEndSaid = true;
        fprintf(stderr, "emg-resmgr: sensor fault %s ended: hop %llu is complete, the file's samples again\n",
                emg::faultName(gReplay.fault.mode), static_cast<unsigned long long>(gReplay.fault.lastHop));
    }
}

// Point two reply parts at the header and the hop's samples: in the file, or, for a hop that
// carries a sensor fault, in gFaulted. Returns the bytes.
std::size_t record(iov_t* iov, const emg::HopMeta& m, const emg::Cursor& c) {
    gHeader = emg::makeHeader(gReplay, m, c);
    const std::size_t bytes = static_cast<std::size_t>(m.nSamples) * gReplay.file.nChannels * sizeof(std::int16_t);
    std::int16_t* samples = gSamples.data() + m.sourceIndex * gReplay.file.nChannels;   // only read by the reply
    if (emg::applyFault(gReplay, m, gSamples.data(), gFaulted.data())) samples = gFaulted.data();
    SETIOV(&iov[0], &gHeader, sizeof gHeader);
    SETIOV(&iov[1], samples, bytes);
    return sizeof gHeader + bytes;
}

iofunc_ocb_t* ocbCalloc(resmgr_context_t*, iofunc_attr_t*) {
    EmgOcb* ocb = static_cast<EmgOcb*>(calloc(1, sizeof(EmgOcb)));
    if (ocb == nullptr) return nullptr;
    produce();  // the head at this open, not at the last timer pulse
    ocb->cursor = emg::openCursor(gReplay);
    return &ocb->hdr;
}

void ocbFree(iofunc_ocb_t* ocb) { free(ocb); }

int ioRead(resmgr_context_t* ctp, io_read_t* msg, void* vocb) {
    EmgOcb* ocb = static_cast<EmgOcb*>(vocb);
    int nonblock = 0;
    const int status = iofunc_read_verify(ctp, msg, &ocb->hdr, &nonblock);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    if (static_cast<std::size_t>(msg->i.nbytes) < emg::maxRecordBytes(gReplay.file.rate, gReplay.file.nChannels))
        return EINVAL;
    produce();
    if (const emg::HopMeta* m = emg::nextHop(gReplay, ocb->cursor)) {
        _IO_SET_READ_NBYTES(ctp, record(ctp->iov, *m, ocb->cursor));
        return _RESMGR_NPARTS(2);
    }
    if (nonblock) return EAGAIN;
    gWaiters.push_back({ctp->rcvid, ocb});
    return _RESMGR_NOREPLY;
}

int onTimer(message_context_t*, int, unsigned, void*) {
    produce();
    for (std::size_t i = 0; i < gWaiters.size();) {
        const Waiter w = gWaiters[i];
        const emg::HopMeta* m = emg::nextHop(gReplay, w.ocb->cursor);
        if (m == nullptr) {
            ++i;
            continue;
        }
        iov_t iov[2];
        const std::size_t bytes = record(iov, *m, w.ocb->cursor);
        MsgReplyv(w.rcvid, static_cast<long>(bytes), iov, 2);  // a reader that died meanwhile: the reply fails, nothing to do
        gWaiters.erase(gWaiters.begin() + static_cast<std::ptrdiff_t>(i));
    }
    return 0;
}

int ioDevctl(resmgr_context_t* ctp, io_devctl_t* msg, void* vocb) {
    EmgOcb* ocb = static_cast<EmgOcb*>(vocb);
    const int status = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (status != _RESMGR_DEFAULT) return status;
    switch (msg->i.dcmd) {
        case DCMD_EMG_REWIND:
            produce();
            emg::rewind(gReplay);
            std::memset(&msg->o, 0, sizeof msg->o);
            return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o);
        case DCMD_EMG_INFO: {
            if (static_cast<std::size_t>(msg->i.nbytes) < sizeof(emg::Info)) return EINVAL;
            produce();
            const emg::Info info = emg::makeInfo(gReplay, ocb->cursor);
            std::memset(&msg->o, 0, sizeof msg->o);
            msg->o.nbytes = sizeof info;
            std::memcpy(_DEVCTL_DATA(msg->o), &info, sizeof info);
            return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + sizeof info);
        }
        case DCMD_EMG_FAULT: {
            if (static_cast<std::size_t>(msg->i.nbytes) < sizeof(emg::FaultIo)) return EINVAL;
            emg::FaultRequest want;
            std::memcpy(&want, _DEVCTL_DATA(msg->i), sizeof want);
            produce();
            emg::FaultReply got{};
            const emg::FaultResult result = emg::setFault(gReplay, want.mode, want.hops, got);
            if (result == emg::FaultResult::Invalid) return EINVAL;
            if (result == emg::FaultResult::Busy) return EBUSY;
            gFaultEndSaid = false;
            fprintf(stderr, "emg-resmgr: sensor fault %s: hops %llu to %llu (asked by pid %d)\n", emg::faultName(want.mode),
                    static_cast<unsigned long long>(got.firstHop), static_cast<unsigned long long>(got.lastHop),
                    static_cast<int>(ctp->info.pid));
            std::memset(&msg->o, 0, sizeof msg->o);
            msg->o.nbytes = sizeof got;
            std::memcpy(_DEVCTL_DATA(msg->o), &got, sizeof got);
            return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + sizeof got);
        }
        default:
            return ENOTTY;
    }
}

// A blocked reader was signalled, timed out or killed: answer it and forget its rcvid.
int ioUnblock(resmgr_context_t* ctp, io_pulse_t* msg, void* vocb) {
    EmgOcb* ocb = static_cast<EmgOcb*>(vocb);
    const int status = iofunc_unblock_default(ctp, msg, &ocb->hdr);
    if (status != _RESMGR_DEFAULT) return status;
    for (std::size_t i = 0; i < gWaiters.size(); ++i) {
        if (gWaiters[i].rcvid != ctp->rcvid) continue;
        gWaiters.erase(gWaiters.begin() + static_cast<std::ptrdiff_t>(i));
        MsgError(ctp->rcvid, EINTR);
        fprintf(stderr, "emg-resmgr: a blocked read was unblocked; %zu read(s) still waiting\n", gWaiters.size());
        break;
    }
    return _RESMGR_NOREPLY;
}

// The open is going away. Its cursor must not be used again: drop any read still stored for it.
int ioCloseOcb(resmgr_context_t* ctp, void* reserved, void* vocb) {
    EmgOcb* ocb = static_cast<EmgOcb*>(vocb);
    for (std::size_t i = 0; i < gWaiters.size();) {
        if (gWaiters[i].ocb == ocb) {
            MsgError(gWaiters[i].rcvid, EBADF);
            gWaiters.erase(gWaiters.begin() + static_cast<std::ptrdiff_t>(i));
            fprintf(stderr, "emg-resmgr: an open closed with a read still stored; dropped\n");
        } else {
            ++i;
        }
    }
    return iofunc_close_ocb_default(ctp, reserved, &ocb->hdr);
}

[[noreturn]] void die(const std::string& why) {
    fprintf(stderr, "emg-resmgr: %s\n", why.c_str());
    exit(1);
}

}  // namespace

int main(int argc, char** argv) {
    std::string file, joinsFile;
    std::size_t ringHops = emg::kDefaultRingHops;
    for (int opt; (opt = getopt(argc, argv, "f:j:n:")) != -1;) {
        if (opt == 'f') file = optarg;
        else if (opt == 'j') joinsFile = optarg;
        else if (opt == 'n') ringHops = static_cast<std::size_t>(std::strtoul(optarg, nullptr, 10));
        else return 2;
    }
    if (file.empty()) {
        fprintf(stderr, "usage: emg-resmgr -f <file.emg> [-j <joins-file>] [-n <ring hops>]\n");
        return 2;
    }

    // Every check on the inputs comes before anything is attached.
    emg::FileHeader header;
    std::string err = emg::loadFile(file, header, gSamples);
    if (!err.empty()) die(err);
    std::vector<std::uint64_t> joins;
    if (!joinsFile.empty() && !(err = emg::loadJoins(joinsFile, joins)).empty()) die(err);
    const std::size_t nJoins = joins.size();
    if (!(err = emg::init(gReplay, header, std::move(joins), ringHops)).empty()) die(file + ": " + err);
    gFaulted.assign(static_cast<std::size_t>(emg::maxHopSamples(header.rate)) * header.nChannels, 0);

    dispatch_t* dpp = dispatch_create();
    if (dpp == nullptr) die(std::string("dispatch_create: ") + strerror(errno));

    static resmgr_connect_funcs_t connectFuncs;
    static resmgr_io_funcs_t ioFuncs;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connectFuncs, _RESMGR_IO_NFUNCS, &ioFuncs);
    ioFuncs.read = ioRead;
    ioFuncs.devctl = ioDevctl;
    ioFuncs.unblock = ioUnblock;
    ioFuncs.close_ocb = ioCloseOcb;

    static iofunc_funcs_t ocbFuncs;  // zeroed: the attribute lock calls keep their defaults
    ocbFuncs.nfuncs = _IOFUNC_NFUNCS;
    ocbFuncs.ocb_calloc = ocbCalloc;
    ocbFuncs.ocb_free = ocbFree;
    static iofunc_mount_t mount;
    mount.funcs = &ocbFuncs;
    static iofunc_attr_t attr;
    iofunc_attr_init(&attr, S_IFCHR | 0666, nullptr, nullptr);
    attr.mount = &mount;

    resmgr_attr_t resmgrAttr;
    std::memset(&resmgrAttr, 0, sizeof resmgrAttr);
    resmgrAttr.nparts_max = 2;
    resmgrAttr.msg_max_size = 2048;

    // The timer pulse arrives on the same channel as the reads.
    const int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, onTimer, nullptr);
    if (code == -1) die(std::string("pulse_attach: ") + strerror(errno));
    const int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    if (coid == -1) die(std::string("message_connect: ") + strerror(errno));
    sigevent event;
    SIGEV_PULSE_INIT(&event, coid, SIGEV_PULSE_PRIO_INHERIT, code, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &event, &timer) == -1) die(std::string("timer_create: ") + strerror(errno));

    gStartNs = nowNs();  // sample 0 is produced now; the path appears next
    if (resmgr_attach(dpp, &resmgrAttr, emg::kDevicePath, _FTYPE_ANY, 0, &connectFuncs, &ioFuncs, &attr) == -1)
        die(std::string("resmgr_attach ") + emg::kDevicePath + ": " + strerror(errno));
    itimerspec every{};
    every.it_value.tv_nsec = kTimerNs;
    every.it_interval.tv_nsec = kTimerNs;
    if (timer_settime(timer, 0, &every, nullptr) == -1) die(std::string("timer_settime: ") + strerror(errno));

    fprintf(stderr, "emg-resmgr: %s: %s, %llu samples, %u Hz, %u channels, %zu join(s), ring of %zu hops\n",
            emg::kDevicePath, file.c_str(), static_cast<unsigned long long>(header.nSamples), header.rate,
            header.nChannels, nJoins, ringHops);

    dispatch_context_t* ctp = dispatch_context_alloc(dpp);
    if (ctp == nullptr) die(std::string("dispatch_context_alloc: ") + strerror(errno));
    for (;;) {
        ctp = dispatch_block(ctp);
        if (ctp == nullptr) die(std::string("dispatch_block: ") + strerror(errno));
        dispatch_handler(ctp);
    }
}
