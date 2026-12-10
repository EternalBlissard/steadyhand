#include "status_lines.h"

#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "../common/params.h"

namespace steadyhand::launch {

namespace {

const char* const kRunNames[] = {"WaitingForForce", "Running", "Failed"};
const char* const kFailNames[] = {"None", "ForceStale", "ForceOrder", "ForceTimestamp", "ForceRange", "ForceMalformed"};
const char* const kModeNames[] = {"ACTIVE", "HOLD_SAFE", "RELAX_SAFE", "RECOVERING"};

const char* runName(msg::Run run) {
    const unsigned i = static_cast<unsigned>(run);
    return i < 3 ? kRunNames[i] : "?";
}

// Appends to buf at `at`. False once the text no longer fits (with its closing 0).
bool add(char* buf, std::size_t size, std::size_t& at, const char* fmt, ...) __attribute__((format(printf, 4, 5)));
bool add(char* buf, std::size_t size, std::size_t& at, const char* fmt, ...) {
    if (at >= size) return false;
    va_list args;
    va_start(args, fmt);
    const int n = vsnprintf(buf + at, size - at, fmt, args);
    va_end(args);
    if (n < 0 || static_cast<std::size_t>(n) >= size - at) return false;
    at += static_cast<std::size_t>(n);
    return true;
}

}  // namespace

std::size_t formatStatus(const msg::StatusReply& r, std::uint64_t ms, std::uint64_t held, std::uint32_t classifier,
                         char* buf, std::size_t size) {
    const unsigned fail = static_cast<unsigned>(r.failReason);
    std::size_t at = 0;
    const bool ok = add(buf, size, at,
                        "@status {\"v\":1,\"ms\":%" PRIu64 ",\"tickMs\":%" PRIu32 ",\"source\":\"RecordedEmg\","
                        "\"runId\":%" PRIu32 ",\"run\":\"%s\",\"failReason\":\"%s\",\"mode\":\"%s\","
                        "\"target\":%" PRIu32 ",\"refused\":%" PRIu32 ",\"held\":%" PRIu64 ",\"classifier\":%" PRIu32 "}\n",
                        ms, params::tickMs, r.runId, runName(r.run), fail < 6 ? kFailNames[fail] : "?",
                        r.mode < 4 ? kModeNames[r.mode] : "?", r.target, r.unauthorized, held, classifier);
    return ok ? at : 0;
}

std::size_t formatEvents(const msg::EventsReply& r, std::uint64_t ms, char* buf, std::size_t size) {
    if (r.count > msg::kEventBatchMax) return 0;
    std::size_t at = 0;
    bool ok = add(buf, size, at, "@events {\"v\":1,\"ms\":%" PRIu64 ",\"runId\":%" PRIu32 ",\"run\":\"%s\",\"more\":%s,",
                  ms, r.runId, runName(r.run), (r.flags & msg::kEventsMore) != 0 ? "true" : "false");
    if ((r.flags & msg::kEventsLost) != 0) {
        ok = ok && add(buf, size, at, "\"lost\":[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "],", r.lostFirst.runId,
                       r.lostFirst.seq, r.lostLast.runId, r.lostLast.seq);
    } else {
        ok = ok && add(buf, size, at, "\"lost\":null,");
    }
    ok = ok && add(buf, size, at, "\"next\":[%" PRIu32 ",%" PRIu32 "],\"e\":[", r.next.runId, r.next.seq);
    for (std::uint32_t i = 0; ok && i < r.count; ++i) {
        const msg::EventEntry& e = r.events[i];
        ok = add(buf, size, at, "%s[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%u,%u,%" PRIu32 ",%" PRIu32 "]", i == 0 ? "" : ",",
                 e.at.runId, e.at.seq, e.tick, static_cast<unsigned>(e.kind), static_cast<unsigned>(e.code), e.a, e.b);
    }
    ok = ok && add(buf, size, at, "]}\n");
    return ok ? at : 0;
}

bool Handover::putStatus(const char* line, std::size_t n) {
    if (pthread_mutex_trylock(&lock) != 0) return false;
    std::memcpy(status, line, n);
    statusLen = n;
    pthread_mutex_unlock(&lock);
    return true;
}

bool Handover::eventsReady() {
    if (pthread_mutex_trylock(&lock) != 0) {
        ++held;
        return false;
    }
    if (eventsLen == 0 && waitingLen != 0) {
        std::memcpy(events, waiting, waitingLen);
        eventsLen = waitingLen;
        waitingLen = 0;
    }
    const bool ready = eventsLen == 0;
    pthread_mutex_unlock(&lock);
    if (!ready) ++held;
    return ready;
}

void Handover::putEvents(const char* line, std::size_t n) {
    if (pthread_mutex_trylock(&lock) == 0) {
        const bool free = eventsLen == 0;
        if (free) {
            std::memcpy(events, line, n);
            eventsLen = n;
        }
        pthread_mutex_unlock(&lock);
        if (free) return;
    }
    std::memcpy(waiting, line, n);
    waitingLen = n;
}

void Handover::take(char* eventsOut, std::size_t& eventsN, char* statusOut, std::size_t& statusN) {
    pthread_mutex_lock(&lock);
    eventsN = eventsLen;
    statusN = statusLen;
    if (eventsN != 0) std::memcpy(eventsOut, events, eventsN);
    if (statusN != 0) std::memcpy(statusOut, status, statusN);
    eventsLen = 0;
    statusLen = 0;
    pthread_mutex_unlock(&lock);
}

}  // namespace steadyhand::launch
