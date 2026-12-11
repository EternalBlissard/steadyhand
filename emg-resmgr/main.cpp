// emg-resmgr: serves an `.emg` file at /dev/emg at the source rate, one complete hop per
// read() (common/emg_stream.h). The file loops. A reader starts at the live head; a reader
// that falls more than the ring behind loses the oldest hops and is told how many.
//
//   emg-resmgr -f <file.emg> [-j <joins-file>] [-n <ring hops>] [-R [-r <file>.sent]]
//
// A file or joins file that fails a check: message on stderr, exit 1, nothing attached.
//
// The dispatch thread: a timer pulse about every 10 ms moves the head to
// elapsed_ns * rate / 1e9 samples since the start, so pacing errors do not add up; the same
// thread answers every read and devctl. It never sends a message to another process.
// The decisions (hops, cursors, joins, rewind, sensor faults, which hop completes a window for
// an open) are in replay.cpp and run in the host tests.
//
// Source receipts (-R; common/messages.h, msg::Receipt). Without -R the supervisor's name is
// never opened and every hop goes out at once with receiptId 0. With -R:
//   * a hop that completes a window for the open that reads it (emg::completesWindow: it and
//     the three hops handed to that open before it are consecutive, no overrun skip between
//     them, none of the last three starts a segment) is registered with the supervisor before
//     it is handed out: lastHop is the hop's number, newestNs its completedNs (when the hop's
//     last sample was produced, not when it is registered or sent), readerPid the pid the
//     kernel gives for the read. The id from the answer goes out in that hop's header. Each
//     hop is handed to an open once, so there is one registration per such hop and open and
//     none on a repeated request. Every other hop goes out at once with receiptId 0;
//   * the supervisor stores a registration only from the process the launcher named as the
//     source, only during a run and only for the authorized producer's pid. Any answer but
//     msg::Registered::Ok, a failed send, no supervisor name, or no free place in the list
//     below: the hop goes out with receiptId 0 and nothing is tried again for it;
//   * the registration is sent by one worker thread, started by main() (so with main()'s
//     priority and CPU, the row sched::kEmgResmgr). The dispatch thread puts the read into a
//     list of kPendingMax places and goes on; the worker sends, then tells the dispatch
//     thread by a pulse, which answers the read. While a read of an open waits there, later
//     reads of the same open wait behind it. A read that is unblocked or whose open closes
//     while it waits at the worker is answered at once (EINTR, EBADF); the hop it was due is
//     not handed out again, and what the worker gets for it is dropped;
//   * no time limit is set on a registration: none is decided. A supervisor that does not
//     answer holds the worker and, through it, every reader whose hop completes a window; the
//     timer, the hops, readers below four contiguous hops and the devctls go on;
//   * -r: the worker's record for tests/check_senders.py (role `source`), each line flushed:
//       G <n> <lastHop>              before the n-th registration is sent
//       H <n> <result> <receiptId>   after: the msg::Registered number, `refused` (EPERM) or
//                                    `failed` (another send error)
// A receipt shows that the window was available when the stamp says. It does not show that
// the reader used that window for the command that cites it.
//
// Sensor fault (DCMD_EMG_FAULT, common/emg_stream.h): for a number of hops every reader gets
// noisy or flat samples in place of the file's. The hop is altered when it is handed to a
// reader, into one buffer made at the start; a hop without a fault still goes out straight
// from the file. The fault ends by itself; one line on stderr when it is set, one when its
// last hop is complete.
//
// Who may send the two devctls that change what readers get (common/emg_stream.h; the lists
// are in qnx/image/secpol/steadyhand.secpol): the rewind only a process of type `default`
// (untyped), the fault a process of type `default` or the launcher's type. The sender's type
// id is the one the kernel puts into each message (ctp->info.type_id), compared at each
// devctl with ids found by name once at the start; another sender gets EPERM, nothing is
// changed, one line on stderr. With no policy file every process has type id 0 and both are
// served as before. Reads and DCMD_EMG_INFO are not checked.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <fcntl.h>
#include <pthread.h>
#include <secpol/secpol.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/resmgr.h>
#include <unistd.h>

#include "../common/emg_stream.h"
#include "../common/messages.h"
#include "replay.h"

using namespace steadyhand;

namespace {

const long kTimerNs = 10 * 1000 * 1000;

// Reads that wait at the worker for a registration, all opens together: a resource bound.
// One open has at most one read there. A full list: the hop goes out with receiptId 0.
const std::size_t kPendingMax = 8;

struct EmgOcb {
    iofunc_ocb_t hdr;  // first: the library sees this part
    emg::Cursor cursor;
    bool atWorker;     // a read of this open waits at the worker; dispatch thread only
};

// A read that found no complete hop, or whose open has a read at the worker: answered from
// the timer pulse or after the worker's pulse.
struct Waiter {
    rcvid_t rcvid;
    EmgOcb* ocb;
    pid_t pid;  // of the reader, from the kernel
};

enum class Slot : std::uint8_t { Free, Queued, Sending, Done };

// One read whose hop completes a window. Every field is read and written under gLock; `ocb`
// is used by the dispatch thread only. The worker holds gLock while it picks a place and
// while it stores the result, never while it sends.
struct Pending {
    Slot state = Slot::Free;
    bool cancelled = false;  // Sending only: the read was answered meanwhile; the result is dropped
    rcvid_t rcvid = 0;
    EmgOcb* ocb = nullptr;
    emg::HopMeta m;
    std::uint32_t overruns = 0;   // the open's count when the hop was taken
    pid_t pid = 0;
    std::uint64_t order = 0;      // the worker takes the lowest first
    std::uint64_t receiptId = 0;
};

emg::Replay gReplay;
std::vector<std::int16_t> gSamples;
std::vector<Waiter> gWaiters;
std::uint64_t gStartNs = 0;
emg::HopHeader gHeader;  // reply buffer; one thread, one reply at a time
std::vector<std::int16_t> gFaulted;  // the samples of a faulted hop, same rule; sized in main()
bool gFaultEndSaid = true;           // the newest fault's end line was printed

bool gRegister = false;              // -R
Pending gPending[kPendingMax];
pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t gWork = PTHREAD_COND_INITIALIZER;
std::uint64_t gOrder = 0;            // dispatch thread only
int gDoneCoid = -1, gDoneCode = 0;   // the worker's pulse to the dispatch thread; set before the worker starts
// Worker only:
FILE* gRecord = nullptr;             // -r
int gSupervisor = -1;
long gRegistrations = 0;
unsigned gResultSaid = 0;            // one stderr line per kind of answer

bool toWorker(rcvid_t rcvid, EmgOcb* ocb, const emg::HopMeta& m, pid_t pid);
void answerRegistered();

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
std::size_t record(iov_t* iov, const emg::HopMeta& m, std::uint32_t overruns, std::uint64_t receiptId) {
    gHeader = emg::makeHeader(gReplay, m, overruns, receiptId);
    const std::size_t bytes = static_cast<std::size_t>(m.nSamples) * gReplay.file.nChannels * sizeof(std::int16_t);
    std::int16_t* samples = gSamples.data() + m.sourceIndex * gReplay.file.nChannels;   // only read by the reply
    if (emg::applyFault(gReplay, m, gSamples.data(), gFaulted.data())) samples = gFaulted.data();
    SETIOV(&iov[0], &gHeader, sizeof gHeader);
    SETIOV(&iov[1], samples, bytes);
    return sizeof gHeader + bytes;
}

// ---- Source receipts ----------------------------------------------------------------------

// Dispatch thread. The hop `m` was just taken for `ocb` by nextHop(). True: the read now waits
// at the worker and must not be answered here. False: answer it now, with receiptId 0.
bool toWorker(rcvid_t rcvid, EmgOcb* ocb, const emg::HopMeta& m, pid_t pid) {
    if (!gRegister || !emg::completesWindow(ocb->cursor)) return false;
    bool queued = false;
    pthread_mutex_lock(&gLock);
    for (Pending& p : gPending) {
        if (p.state != Slot::Free) continue;
        p = Pending{};
        p.state = Slot::Queued;
        p.rcvid = rcvid;
        p.ocb = ocb;
        p.m = m;
        p.overruns = ocb->cursor.overruns;
        p.pid = pid;
        p.order = ++gOrder;
        queued = true;
        break;
    }
    pthread_mutex_unlock(&gLock);
    if (!queued) return false;
    ocb->atWorker = true;
    pthread_cond_signal(&gWork);
    return true;
}

// Dispatch thread: answer every read whose registration has its answer.
void answerRegistered() {
    for (;;) {
        Pending done;
        bool any = false;
        pthread_mutex_lock(&gLock);
        for (Pending& p : gPending) {
            if (p.state != Slot::Done) continue;
            done = p;
            p = Pending{};
            any = true;
            break;
        }
        pthread_mutex_unlock(&gLock);
        if (!any) return;
        done.ocb->atWorker = false;
        iov_t iov[2];
        const std::size_t bytes = record(iov, done.m, done.overruns, done.receiptId);
        MsgReplyv(done.rcvid, static_cast<long>(bytes), iov, 2);  // a reader that died meanwhile: the reply fails
    }
}

// Dispatch thread: take the reads that match out of the worker's list and answer them with
// `error`. `ocb` null: the read with this rcvid; else every read of that open. A read the
// worker is sending for stays in the list, marked, until the worker is back; its result is
// dropped. Returns the reads answered.
int dropFromWorker(rcvid_t rcvid, const EmgOcb* ocb, int error) {
    rcvid_t answer[kPendingMax];
    int n = 0;
    pthread_mutex_lock(&gLock);
    for (Pending& p : gPending) {
        if (p.state == Slot::Free || p.cancelled) continue;
        if (ocb != nullptr ? p.ocb != ocb : p.rcvid != rcvid) continue;
        answer[n++] = p.rcvid;
        p.ocb->atWorker = false;
        if (p.state == Slot::Sending) p.cancelled = true;
        else p = Pending{};
    }
    pthread_mutex_unlock(&gLock);
    for (int i = 0; i < n; ++i) MsgError(answer[i], error);
    return n;
}

// Worker: one registration. Returns the receipt id, 0 when none was given.
std::uint64_t registerWindow(std::uint64_t hop, std::uint64_t completedNs, pid_t reader) {
    if (gSupervisor == -1) {
        gSupervisor = name_open(msg::kSupervisorName, 0);
        if (gSupervisor == -1) {
            if ((gResultSaid & 1u) == 0) {
                gResultSaid |= 1u;
                fprintf(stderr, "emg-resmgr: no supervisor name (%s): hop %llu goes out without a receipt; tried again at the next window\n",
                        strerror(errno), static_cast<unsigned long long>(hop));
            }
            return 0;
        }
    }
    msg::Receipt m{};
    m.type = msg::kReceipt;
    m.readerPid = static_cast<std::int32_t>(reader);
    m.lastHop = hop;
    m.newestNs = completedNs;
    const long n = ++gRegistrations;
    if (gRecord != nullptr) {
        fprintf(gRecord, "G %ld %llu\n", n, static_cast<unsigned long long>(hop));
        fflush(gRecord);
    }
    msg::ReceiptReply r{};
    if (MsgSend(gSupervisor, &m, sizeof m, &r, sizeof r) == -1) {
        const bool refused = errno == EPERM;
        const unsigned bit = refused ? 2u : 4u;
        if ((gResultSaid & bit) == 0) {
            gResultSaid |= bit;
            fprintf(stderr, "emg-resmgr: window registration %s (hop %llu): %s; later ones of this kind are only in the record\n",
                    refused ? "refused" : "failed", static_cast<unsigned long long>(hop), strerror(errno));
        }
        if (gRecord != nullptr) {
            fprintf(gRecord, "H %ld %s 0\n", n, refused ? "refused" : "failed");
            fflush(gRecord);
        }
        return 0;
    }
    if (gRecord != nullptr) {
        fprintf(gRecord, "H %ld %u %llu\n", n, static_cast<unsigned>(r.result), static_cast<unsigned long long>(r.receiptId));
        fflush(gRecord);
    }
    const unsigned bit = 8u << static_cast<unsigned>(r.result);
    if ((gResultSaid & bit) == 0) {
        gResultSaid |= bit;
        fprintf(stderr, "emg-resmgr: window registration answered %u (hop %llu, reader pid %d, receipt id %llu); later ones of this kind are only in the record\n",
                static_cast<unsigned>(r.result), static_cast<unsigned long long>(hop), static_cast<int>(reader),
                static_cast<unsigned long long>(r.receiptId));
    }
    return r.result == msg::Registered::Ok ? r.receiptId : 0;
}

void* worker(void*) {
    sched_param param{};
    int policy = 0;
    pthread_getschedparam(pthread_self(), &policy, &param);
    const int pulsePriority = param.sched_curpriority;
    pthread_mutex_lock(&gLock);
    for (;;) {
        Pending* next = nullptr;
        for (Pending& p : gPending)
            if (p.state == Slot::Queued && (next == nullptr || p.order < next->order)) next = &p;
        if (next == nullptr) {
            pthread_cond_wait(&gWork, &gLock);
            continue;
        }
        next->state = Slot::Sending;
        const std::uint64_t hop = next->m.hop, completedNs = next->m.completedNs;
        const pid_t reader = next->pid;
        pthread_mutex_unlock(&gLock);
        const std::uint64_t id = registerWindow(hop, completedNs, reader);
        pthread_mutex_lock(&gLock);
        const bool cancelled = next->cancelled;
        if (cancelled) {
            *next = Pending{};
        } else {
            next->receiptId = id;
            next->state = Slot::Done;
        }
        pthread_mutex_unlock(&gLock);
        if (!cancelled) MsgSendPulse(gDoneCoid, pulsePriority, gDoneCode, 0);  // lost: the timer pulse answers it
        pthread_mutex_lock(&gLock);
    }
    return nullptr;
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
    const pid_t reader = ctp->info.pid;
    if (!ocb->atWorker) {
        if (const emg::HopMeta* m = emg::nextHop(gReplay, ocb->cursor)) {
            if (toWorker(ctp->rcvid, ocb, *m, reader)) return _RESMGR_NOREPLY;
            _IO_SET_READ_NBYTES(ctp, record(ctp->iov, *m, ocb->cursor.overruns, 0));
            return _RESMGR_NPARTS(2);
        }
    }
    if (nonblock) return EAGAIN;
    gWaiters.push_back({ctp->rcvid, ocb, reader});
    return _RESMGR_NOREPLY;
}

// Every stored read whose hop is complete: answered, or handed to the worker.
void serveWaiters() {
    for (std::size_t i = 0; i < gWaiters.size();) {
        const Waiter w = gWaiters[i];
        const emg::HopMeta* m = w.ocb->atWorker ? nullptr : emg::nextHop(gReplay, w.ocb->cursor);
        if (m == nullptr) {
            ++i;
            continue;
        }
        if (!toWorker(w.rcvid, w.ocb, *m, w.pid)) {
            iov_t iov[2];
            const std::size_t bytes = record(iov, *m, w.ocb->cursor.overruns, 0);
            MsgReplyv(w.rcvid, static_cast<long>(bytes), iov, 2);  // a reader that died meanwhile: the reply fails, nothing to do
        }
        gWaiters.erase(gWaiters.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

int onTimer(message_context_t*, int, unsigned, void*) {
    produce();
    if (gRegister) answerRegistered();  // normally done on the worker's pulse; here in case one was lost
    serveWaiters();
    return 0;
}

// The worker's pulse: a registration has its answer.
int onRegistered(message_context_t*, int, unsigned, void*) {
    produce();
    answerRegistered();
    serveWaiters();  // reads of the same open that came meanwhile
    return 0;
}

// Type ids of the senders the two checked devctls are served to, found by name in the policy
// file at the start (findSenderTypes). An id is not looked up again: a policy pushed while
// this program runs that numbers its types differently is not noticed.
std::uint32_t gDefaultType = 0;                     // untyped processes; 0 also when there is no policy file
std::uint32_t gLauncherType = SECPOL_INVALID_TYPE;  // no such type: only `default` may send the fault

void findSenderTypes() {
    secpol_file_t* policy = secpol_open(nullptr, 0);  // the default file, /proc/boot/secpol.bin
    if (policy == nullptr) return;
    const std::uint32_t def = secpol_get_type_id(policy, emg::kTypeDefault);
    if (def != SECPOL_INVALID_TYPE) gDefaultType = def;
    gLauncherType = secpol_get_type_id(policy, emg::kTypeFaultSender);
    secpol_close(policy);
}

bool mayRewind(std::uint32_t type) { return type == gDefaultType; }
bool mayFault(std::uint32_t type) {
    return type == gDefaultType || (gLauncherType != SECPOL_INVALID_TYPE && type == gLauncherType);
}

int refuse(resmgr_context_t* ctp, const char* what) {
    fprintf(stderr, "emg-resmgr: %s refused: pid %d type %u\n", what, static_cast<int>(ctp->info.pid),
            static_cast<unsigned>(ctp->info.type_id));
    return EPERM;
}

int ioDevctl(resmgr_context_t* ctp, io_devctl_t* msg, void* vocb) {
    EmgOcb* ocb = static_cast<EmgOcb*>(vocb);
    const int status = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (status != _RESMGR_DEFAULT) return status;
    switch (msg->i.dcmd) {
        case DCMD_EMG_REWIND:
            if (!mayRewind(ctp->info.type_id)) return refuse(ctp, "rewind");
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
            if (!mayFault(ctp->info.type_id)) return refuse(ctp, "sensor fault");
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
        return _RESMGR_NOREPLY;
    }
    if (gRegister && dropFromWorker(ctp->rcvid, nullptr, EINTR) > 0)
        fprintf(stderr, "emg-resmgr: a read that waited for its window's registration was unblocked; its hop is not handed out again\n");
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
    if (gRegister && dropFromWorker(0, ocb, EBADF) > 0)
        fprintf(stderr, "emg-resmgr: an open closed with a read waiting for its window's registration; dropped\n");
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
    const char* recordPath = nullptr;
    for (int opt; (opt = getopt(argc, argv, "f:j:n:Rr:")) != -1;) {
        if (opt == 'f') file = optarg;
        else if (opt == 'R') gRegister = true;
        else if (opt == 'r') recordPath = optarg;
        else if (opt == 'j') joinsFile = optarg;
        else if (opt == 'n') ringHops = static_cast<std::size_t>(std::strtoul(optarg, nullptr, 10));
        else return 2;
    }
    if (file.empty() || (recordPath != nullptr && !gRegister)) {
        fprintf(stderr, "usage: emg-resmgr -f <file.emg> [-j <joins-file>] [-n <ring hops>] [-R [-r <file>.sent]]\n");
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
    if (recordPath != nullptr && (gRecord = fopen(recordPath, "w")) == nullptr) die(std::string(recordPath) + ": " + strerror(errno));

    findSenderTypes();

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

    // The worker and its pulse, before the path exists: no read can come earlier.
    if (gRegister) {
        gDoneCode = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, onRegistered, nullptr);
        if (gDoneCode == -1) die(std::string("pulse_attach: ") + strerror(errno));
        gDoneCoid = coid;
        pthread_t thread;
        const int rc = pthread_create(&thread, nullptr, worker, nullptr);
        if (rc != 0) die(std::string("pthread_create: ") + strerror(rc));
    }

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
    if (gRegister)
        fprintf(stderr, "emg-resmgr: source receipts: each window is registered with %s before its newest hop goes out; "
                        "at most %zu reads wait for that\n", msg::kSupervisorName, kPendingMax);
    else fprintf(stderr, "emg-resmgr: source receipts: off (no -R), every hop goes out with receipt id 0\n");

    dispatch_context_t* ctp = dispatch_context_alloc(dpp);
    if (ctp == nullptr) die(std::string("dispatch_context_alloc: ") + strerror(errno));
    for (;;) {
        ctp = dispatch_block(ctp);
        if (ctp == nullptr) die(std::string("dispatch_block: ") + strerror(errno));
        dispatch_handler(ctp);
    }
}
