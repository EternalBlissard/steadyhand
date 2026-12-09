#include "telemetry.h"

#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace steadyhand::sim {

bool Slot::publish(const Snapshot& s) {
    if (pthread_mutex_trylock(&lock) != 0) {
        ++skipped;
        return false;
    }
    newest = s;
    newest.skipped = skipped;
    filled = true;
    pthread_mutex_unlock(&lock);
    return true;
}

bool Slot::take(Snapshot& out) {
    pthread_mutex_lock(&lock);
    const bool have = filled;
    if (have) out = newest;
    pthread_mutex_unlock(&lock);
    return have;
}

std::size_t formatLine(const Snapshot& s, char* buf, std::size_t size) {
    const char* run = s.run == msg::Run::Running ? "Running" : s.run == msg::Run::Failed ? "Failed" : "Waiting";
    char object[16];
    if (s.hasObject) snprintf(object, sizeof object, "%" PRIu32, s.contact);
    else snprintf(object, sizeof object, "null");
    const int n = snprintf(
        buf, size,
        "{\"v\":1,\"seq\":%" PRIu32 ",\"tNs\":%" PRIu64 ",\"runId\":%" PRIu32 ",\"run\":\"%s\",\"gen\":%" PRIu32
        ",\"echo\":%" PRIu32 ",\"joints\":[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32
        "],\"targets\":[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "],\"force\":%" PRIu32
        ",\"limit\":%" PRIu32 ",\"driven\":%s,\"object\":%s,\"skipped\":%" PRIu64 ",\"refused\":%" PRIu64 "}\n",
        s.sampleSeq, s.timestampNs, s.runId, run, s.generation, s.runEcho, s.joints[0], s.joints[1], s.joints[2],
        s.joints[3], s.joints[4], s.targets[0], s.targets[1], s.targets[2], s.targets[3], s.targets[4], s.force,
        s.limit, s.driven ? "true" : "false", object, s.skipped, s.refused);
    if (n <= 0 || static_cast<std::size_t>(n) >= size) return 0;
    return static_cast<std::size_t>(n);
}

namespace {

// Decimal digits at *p up to `max`; moves *p past them. No sign, no blanks, at most 5 digits.
bool number(const char*& p, long max, long& out) {
    long v = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') {
        if (++digits > 5) return false;
        v = v * 10 + (*p - '0');
        ++p;
    }
    if (digits == 0 || v > max) return false;
    out = v;
    return true;
}

}  // namespace

bool parseTarget(const char* text, Target& out) {
    if (text == nullptr) return false;
    Target t;
    const char* p = text;
    for (int i = 0; i < 4; ++i) {
        long v = 0;
        if (!number(p, 255, v)) return false;
        t.ip[i] = static_cast<std::uint8_t>(v);
        if (*p++ != (i < 3 ? '.' : ':')) return false;
    }
    long port = 0;
    if (!number(p, 65535, port) || port == 0 || *p != '\0') return false;
    t.port = static_cast<std::uint16_t>(port);
    out = t;
    return true;
}

namespace {

struct Sender {
    Slot* slot;
    Target target;
};

std::uint64_t monotonicMs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000ull + static_cast<std::uint64_t>(ts.tv_nsec) / 1000000ull;
}

// First five, then every hundredth: the same rule as for refused replies.
void say(long& count, const char* what, int error) {
    ++count;
    if (count <= 5 || count % 100 == 0)
        printf("hand-sim: telemetry: %s: %s, %ld so far\n", what, strerror(error), count);
}

// A connected socket that can only send, or -1 with errno set.
int connectTo(const Target& t) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) return -1;
    const timeval limit{kSendTimeoutMs / 1000, static_cast<suseconds_t>((kSendTimeoutMs % 1000) * 1000)};
    const int space = kSendBufferBytes;
    const int now = 1;  // each line leaves at once: no waiting for the listener's acknowledgement
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(t.port);
    std::memcpy(&to.sin_addr, t.ip, 4);
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit) == -1 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &space, sizeof space) == -1 ||
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &now, sizeof now) == -1 ||
        connect(fd, reinterpret_cast<const sockaddr*>(&to), sizeof to) == -1 || shutdown(fd, SHUT_RD) == -1) {
        const int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

void* senderMain(void* arg) {
    const Sender* const self = static_cast<const Sender*>(arg);
    int fd = -1;
    bool sentAny = false;
    std::uint32_t lastSeq = 0;
    std::uint64_t connectAtMs = 0;
    long troubles = 0, connections = 0;
    char line[kLineMax];
    for (;;) {
        const timespec pause{kTelemetryPeriodMs / 1000, (kTelemetryPeriodMs % 1000) * 1000000L};
        nanosleep(&pause, nullptr);
        if (fd == -1) {
            const std::uint64_t now = monotonicMs();
            if (now < connectAtMs) continue;
            connectAtMs = now + static_cast<std::uint64_t>(kReconnectMs);
            fd = connectTo(self->target);
            if (fd == -1) {
                say(troubles, "connect", errno);
                continue;
            }
            ++connections;
            if (connections <= 5 || connections % 100 == 0)
                printf("hand-sim: telemetry: connected, %ld time(s) so far\n", connections);
        }
        Snapshot s;
        if (!self->slot->take(s) || (sentAny && s.sampleSeq == lastSeq)) continue;
        const std::size_t n = formatLine(s, line, sizeof line);
        if (n == 0) continue;
        const ssize_t wrote = send(fd, line, n, 0);
        if (wrote != static_cast<ssize_t>(n)) {
            // An error, the time limit, or part of a line: this connection is over. The
            // listener sees the gap in "seq" on the next one.
            say(troubles, "send", wrote == -1 ? errno : EMSGSIZE);
            close(fd);
            fd = -1;
            connectAtMs = monotonicMs() + static_cast<std::uint64_t>(kReconnectMs);
            continue;
        }
        sentAny = true;
        lastSeq = s.sampleSeq;
    }
    return nullptr;
}

}  // namespace

bool startTelemetry(Slot& slot, const Target& target) {
    static Sender sender;  // lives as long as the process
    sender = {&slot, target};

    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return false;
    int policy = 0;
    sched_param param{};
    bool ok = pthread_getschedparam(pthread_self(), &policy, &param) == 0;
    if (ok) {
        if (param.sched_priority > sched_get_priority_min(policy)) --param.sched_priority;
        ok = pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED) == 0 &&
             pthread_attr_setschedpolicy(&attr, policy) == 0 && pthread_attr_setschedparam(&attr, &param) == 0 &&
             pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) == 0;
    }
    pthread_t id;
    ok = ok && pthread_create(&id, &attr, senderMain, &sender) == 0;
    pthread_attr_destroy(&attr);
    return ok;
}

}  // namespace steadyhand::sim
