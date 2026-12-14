// launcher: the trusted process that starts the pipeline and owns the sender sessions.
//
//   launcher -b <bin dir> -f <file.emg> [-j <joins>] [-o <prefix>] [-c <ms>] [-z <ms>]
//            [-t <ipv4>:<port>] [-s [-l <file>]] [-k <record>]
//   launcher -K <record>
//
// It starts the supervisor (and so is the parent the supervisor takes its launcher requests
// from), then hand-sim, emg-resmgr and the classifier, and authorizes hand-sim as the force
// source, emg-resmgr as the source (of the windows it registers: source receipts, which the
// supervisor requires in every run this launcher starts) and the classifier as the producer.
// emg-resmgr is named right after its spawn, before /dev/emg is awaited, so before any read
// can complete a window. When the classifier ends it starts the next one
// after -c ms (default 300) and makes it the producer session. hand-sim, emg-resmgr and the
// supervisor are never started again, and no restart is sent without a request.
//
// With -o: audit run. The supervisor writes its step log under <prefix>, hand-sim and each
// classifier their own records (<prefix>.force.1.sent, <prefix>.producer.<n>.sent and
// .windows), emg-resmgr its record of window registrations (<prefix>.source.1.sent), hand-sim also its measurement record (<prefix>.force.1.meas, hand-sim's -m; the
// supervisor writes <prefix>.meas on its own), and the launcher's lines also go to
// <prefix>.launcher. Without -o: demo run, no
// file is written by anyone and no model-agreement claim can be made for the run.
//
// With -t: hand-sim is started with the same -t and sends its telemetry lines there
// (hand-sim/telemetry.h), in audit and demo runs alike. The launcher passes the text on as it
// is and opens no socket itself; a text hand-sim refuses ends hand-sim, and with it the start.
//
// With -s: the supervisor's status and its event batches also go to stdout as lines starting
// "@status " and "@events " (status_lines.h), for a reader on the host. The loop asks for the
// status as always and, at most once per loop, for one batch of events from its cursor; it
// formats the lines and hands them to a writer thread, which is the only code that writes
// them. The loop never waits for that thread or for the reader. Without -s nothing of this
// runs and the output is as before. Without -l the launcher's ordinary lines (say) and the
// children's own lines still go to stdout directly and still wait for a reader that has
// stopped reading.
//
// With -l <file> (only with -s): before anything is printed or started, the stdout the
// launcher was given is kept on a descriptor of its own, closed in every child, and <file>
// (created, emptied) takes the place of stdout and stderr. From then on the writer thread
// alone writes to the kept stdout, "@" lines only; the launcher's ordinary lines and
// everything the children print go to <file>. So a reader of the "@" lines that has stopped
// reading holds up the writer thread and nobody else, the supervisor's output included.
//
// Requests. A restart, a classifier kill, a classifier freeze, a sensor fault (noise,
// flatline), the CPU load or the rogue is asked for with a message on
// the launcher's own name (control.h; the client is faultctl). The loop takes at most one such
// message per pass, never waits for one longer than the pass, and replies before it acts;
// lifecycle.cpp decides from the supervisor's newest status and the launcher's own record.
// Who may open that name: control.h.
//
// Freeze: the launcher sends SIGSTOP to the classifier it spawned and, -z ms later (default
// 1000, 100..10000), SIGCONT to the same pid. The loop does not wait in between: the continue
// is decided on a later pass, so status, requests and collected exits go on. A classifier that
// ends while stopped gets no SIGCONT. A launcher killed during a freeze leaves the classifier
// stopped until the next launcher with -k ends it (control.h). SIGTERM or SIGINT stops the
// classifier, emg-resmgr and hand-sim, asks the supervisor to quit and exits with the
// supervisor's status. SIGUSR1 is ignored: it was the restart request before the channel.
//
// Sensor fault: for an accepted noise or flatline request the launcher opens /dev/emg, sends
// one devctl (DCMD_EMG_FAULT, 40 hops) and closes it. It never reads the stream, and it does
// not end the fault: emg-resmgr does, after those hops, whatever becomes of the launcher. The
// devctl has the time limit of every other send (200 ms); the open has none (control.h). The
// line after the request line gives the hops emg-resmgr named, or why it was refused.
//
// CPU load: for an accepted `flood` request the launcher starts cpu-load (load/main.cpp, no
// arguments) with the load's row of the table, as it starts a child. The load ends by itself
// (its loop after 2000 ms, its own timer at 2500 ms); the launcher sends it no signal while the
// pipeline runs, collects it like any child (`load ended: exit 0 after N ms`) and until then
// rejects another (`load active`). A stop request ends a load that still runs with the other
// children. The load is not in the -k record: a killed launcher's load ends by itself (control.h).
//
// Rogue: for an accepted `rogue` request the launcher starts rogue (fixtures/rogue.cpp) with
// the classifier's type, user id, group id and row, and two arguments of its own making:
// hand-sim's pid and the fixed name control::kRogueName. In an audit run the rogue's output
// goes to <prefix>.rogue.<n>, a file the launcher opens and hands over as stdout and stderr;
// in a demo run it goes where the launcher's goes. The launcher does not read it. The rogue
// ends by itself and is collected like any child (`rogue ended: exit 0 after N ms`); one not
// collected control::kRogueBoundMs after the request gets SIGKILL once, on a later pass: the
// loop never waits for it. Until it is collected another is rejected (`rogue active`). A stop
// request ends a rogue that still runs with the other children. Not in the -k record (control.h).
//
// With -k <record>: the launcher keeps a record of the children it started (lifecycle.h): one
// line after every start, one after every child it collected, and the header alone after a
// stop that collected them all. A launcher that is killed leaves its four children running,
// with no parent that could ask the supervisor to quit and with the supervisor's name taken.
// So before it starts anything, and holding its own name (no other launcher is alive), a
// launcher with -k reads the record an earlier one left and ends, with SIGKILL, every listed
// process that is still the recorded one: alive, with the start time the record gives. The
// supervisor is ended last and like the others; what an audit run had not yet written is lost.
// A listed pid that is gone or belongs to another process now is left alone and said so. If a
// process does not go, or the record is not well formed, nothing is started: exit 1. Until
// then nothing ends an orphaned pipeline: its supervisor goes on without a launcher. The
// record is a file any process that can write there could forge, to have a process ended
// whose pid and start time it knows. The security policy does not close that: no type is
// limited in the files it may open (docs/security.md); only file permissions stand against
// the classifier's user id, and an untyped root process writes anywhere. Without -k: no
// record, no cleanup.
//
// With -K <record> and nothing else: that cleanup alone, then exit 0 (nothing listed, or
// every listed process ended, gone or not the recorded one) or 1. Nothing is started.
//
// Scheduling (common/sched.h, docs/scheduling.md). Before it starts anything the launcher makes
// itself SCHED_FIFO at its own row's priority with every CPU in its run mask, so the writer
// thread created later has the same. Each child is started with SCHED_FIFO, its row's priority
// and a run mask of its row's one CPU, all three as posix_spawn attributes: the kernel applies
// them or the spawn fails, and a child that was not given them does not exist. A row this
// machine cannot apply (a CPU it does not have) is found before the first start, and then
// nothing is started: exit 1. A control request is received at the client's priority (the name's
// channel is not a fixed-priority one) and answered at it; the loop sets its own priority again
// after every pass's receive. The launcher's lines name what was asked for; what the kernel
// then reports is read by scenario launch-sched, not by the launcher.
//
// Security policy (qnx/image/secpol/steadyhand.secpol, docs/security.md). Before it attaches its
// name or starts anything the launcher takes its own type, sh_launcher_t; with no policy in
// force, or one that does not let it, it says so in one line and exits 1. Each child gets its
// type (launch::typeFor, the load launch::kLoadType) as a posix_spawn attribute, like its row:
// a type that cannot be set is a failed spawn, and no child is ever started untyped. The spawn
// lines name the type asked for; what the kernel reports is read by scenario launch-types.
// The classifier alone also gets a user id and group id of its own (launch::credFor) the same
// way, named on its spawn line, and in an audit run its two record files are made here and
// given to that user first (handOver): ids or files that cannot be set are a failed spawn too.
// A control request is answered only to a caller whose message carries the type id of
// sh_faultctl_t (launch::kFaultctlType), looked up in the policy file before the name is
// attached; a policy without that type: one line, nothing started, exit 1 (launcher/control.h).
//
// Only the four fixed programs under -b and, on request, cpu-load and rogue are started, with arguments built here; nothing a
// caller says selects a program or a pid. Only pids this process spawned are authorized or
// killed, with the one case above: a pid from the record, checked against its start time
// (orphanVerdict). Every decision is in lifecycle.cpp; this file carries the actions out. The loop
// does not block on a child: exits are collected with WNOHANG, and every send to the
// supervisor has a time limit. The two stop signals stay blocked and are taken only at the
// loop's own wait, so no send is interrupted by one.
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <fcntl.h>
#include <string>
#include <vector>

#include <pthread.h>
#include <devctl.h>
#include <sched.h>
#include <secpol/secpol.h>
#include <spawn.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/syspage.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../common/emg_stream.h"
#include "../common/messages.h"
#include "../common/sched.h"
#include "control.h"
#include "lifecycle.h"
#include "status_lines.h"

using namespace steadyhand;
using launch::Role;

extern char** environ;

namespace {

constexpr long kLoopMs = 10;
constexpr std::uint64_t kSendLimitMs = 200;   // one request to the supervisor
constexpr std::uint64_t kStopLimitMs = 1000;  // a killed child to be gone
constexpr std::uint64_t kQuitLimitMs = 2000;  // the supervisor to write its logs and exit
constexpr std::uint64_t kStatusLineMs = 250;  // -s: a status line at least this often
constexpr useconds_t kWriterPeriodUs = 5000;  // -s: the writer looks at the hand-over this often
constexpr std::size_t kRecordReadMax = 8192;  // -k, -K: more bytes than a record can have
const char* const kEmgPath = "/dev/emg";

static_assert(control::kSensorFaultHopMs == emg::kHopMs && control::kSensorFaultHops <= emg::kFaultMaxHops &&
                  control::kSensorModeNoise == emg::kFaultNoise && control::kSensorModeFlatline == emg::kFaultFlatline,
              "control.h's sensor fault numbers are those of common/emg_stream.h");

int linesFd = STDOUT_FILENO;   // where the writer thread writes; with -l the kept stdout

const char* const kModeNames[] = {"ACTIVE", "HOLD_SAFE", "RELAX_SAFE", "RECOVERING"};
const char* const kRunNames[] = {"WaitingForForce", "Running", "Failed"};

struct Child {
    pid_t pid = -1;
    int number = 0;  // classifier only
    bool recorded = false;  // -k: its line is in the record and no gone line yet
};

struct Launcher {
    std::string bin = ".";
    launch::Config cfg;
    launch::Lifecycle lc;
    Child children[4];
    pid_t loadPid = -1;              // the CPU load this launcher started and has not collected
    std::uint64_t loadStartMs = 0;   // sinceStart() at its spawn
    pid_t roguePid = -1;             // the rogue this launcher started and has not collected
    std::uint64_t rogueStartMs = 0;  // sinceStart() at its spawn
    int coid = -1;
    launch::Await await = launch::Await::None;
    std::deque<launch::Event> pending;
    std::uint64_t startMs = 0;
    FILE* log = nullptr;

    // -k only.
    std::string recordPath;
    int recordFd = -1;
    bool recordFailed = false;

    bool haveStatus = false;
    bool statusFailed = false;
    msg::StatusReply status{};
    std::uint64_t statusMs = 0;      // monotonicMs() when `status` arrived
    bool priorityFailed = false;     // said once: the loop could not go back to its own priority
    bool prioritySaid = false;       // a line gave `saidPriority` as the supervisor's receive priority
    std::uint32_t saidPriority = 0;

    // The control channel, and the request being answered in this pass (rcvid -1: none).
    name_attach_t* control = nullptr;
    rcvid_t requestRcvid = -1;
    control::Request request{};
    int requestPid = 0;
    std::uint32_t requestType = 0;    // the caller's type id, as the kernel put it into the message
    std::uint32_t faultctlType = 0;   // id of launch::kFaultctlType in the policy (findFaultctlType)

    // -s only.
    bool lines = false;
    launch::Handover hand;
    bool linePut = false;            // some status line reached the hand-over
    msg::StatusReply lineStatus{};   // the reply of the newest such line
    std::uint64_t lineHeld = 0;      // and its "held"
    std::uint32_t lineClassifier = 0;  // and its "classifier"
    std::uint64_t lineMs = 0;        // and when
    msg::EventCursor cursor{0, 0};   // the next event wanted
    bool eventsFailed = false;
};

std::uint64_t monotonicMs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000ull + static_cast<std::uint64_t>(ts.tv_nsec) / 1000000ull;
}

std::uint64_t sinceStart(const Launcher& l) { return monotonicMs() - l.startMs; }

void say(Launcher& l, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void say(Launcher& l, const char* fmt, ...) {
    char text[400];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    const unsigned long long ms = sinceStart(l);
    printf("launcher   %6llu ms  %s\n", ms, text);
    if (l.log != nullptr) {
        fprintf(l.log, "launcher   %6llu ms  %s\n", ms, text);
        fflush(l.log);
    }
}

Child& child(Launcher& l, Role role) { return l.children[static_cast<int>(role)]; }

std::string label(Role role, const Child& c) {
    std::string s = launch::program(role);
    if (role == Role::Classifier) s += " " + std::to_string(c.number);
    return s;
}

// -k: one line to the record, in one write. A failure is said once; the run goes on.
bool recordWrite(Launcher& l, const std::string& text) {
    if (l.recordFd == -1) return false;
    if (write(l.recordFd, text.data(), text.size()) == static_cast<ssize_t>(text.size())) return true;
    if (!l.recordFailed) say(l, "record %s: write FAILED: %s; children may be missing from it", l.recordPath.c_str(), strerror(errno));
    l.recordFailed = true;
    return false;
}

// -k: the record becomes its header line alone.
bool recordReset(Launcher& l) {
    if (l.recordFd == -1) return false;
    if (ftruncate(l.recordFd, 0) == -1) {
        say(l, "record %s: cannot empty it: %s", l.recordPath.c_str(), strerror(errno));
        return false;
    }
    return recordWrite(l, std::string(launch::kRecordHeader) + "\n");
}

// -k: this launcher collected the child.
void recordGone(Launcher& l, Child& c) {
    if (c.recorded) recordWrite(l, launch::goneLine(static_cast<std::int32_t>(c.pid)));
    c.recorded = false;
}

// What the kernel has for `pid`: whether there is such a process and, if so, its start time.
launch::Observed observe(pid_t pid) {
    launch::Observed o;
    o.pid = static_cast<std::int32_t>(pid);
    o.alive = kill(pid, 0) == 0 || errno != ESRCH;
    if (!o.alive) return o;
    char path[40];
    snprintf(path, sizeof path, "/proc/%d/as", static_cast<int>(pid));
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd == -1) return o;
    procfs_info info;
    if (devctl(fd, DCMD_PROC_INFO, &info, sizeof info, nullptr) == EOK) {
        o.haveStartTime = true;
        o.startTime = info.start_time;
    }
    close(fd);
    return o;
}

// One request to the supervisor, given up after kSendLimitMs.
bool request(Launcher& l, const void* m, std::size_t size, void* reply = nullptr, std::size_t replySize = 0) {
    if (l.coid == -1) {
        errno = ENOTCONN;
        return false;
    }
    sigevent unblock;
    SIGEV_UNBLOCK_INIT(&unblock);
    std::uint64_t limitNs = kSendLimitMs * 1000000ull;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, &unblock, &limitNs, nullptr);
    return MsgSend(l.coid, m, size, reply, replySize) != -1;
}

// posix_spawn of `path` with `row`, the policy type `type` and, when `cred` has them, a user
// id and group id as attributes. `outFd` other than -1 becomes the child's stdout and stderr.
// Returns 0 and the pid, or the error.
int spawnWithRow(const std::string& path, const std::vector<std::string>& args, const sched::Entry& row, const char* type,
                 const launch::Cred& cred, pid_t* out, int outFd = -1) {
    std::vector<char*> argv;
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    // The child starts with no signal blocked and SIGUSR1, SIGTERM and SIGINT at their defaults.
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t none, defaults;
    sigemptyset(&none);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGUSR1);
    sigaddset(&defaults, SIGTERM);
    sigaddset(&defaults, SIGINT);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &defaults);

    // Policy, priority and run mask from the table, applied by the kernel as part of the spawn.
    // An attribute that cannot be set counts as a failed spawn: nothing is started without it.
    std::uint32_t flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM;
    sched_param sp{};
    sp.sched_priority = row.priority;
    int rc = posix_spawnattr_setschedpolicy(&attr, SCHED_FIFO);
    if (rc == 0) rc = posix_spawnattr_setschedparam(&attr, &sp);
    if (rc == 0 && row.cpu != sched::kNotPinned) {
        flags |= POSIX_SPAWN_EXPLICIT_CPU;
        rc = row.cpu >= 0 && row.cpu < 64 ? pthread_spawnattr_setrunmask_np(&attr, std::uint64_t{1} << row.cpu) : EINVAL;
    }
    // The user id and group id, applied by the kernel as part of the spawn like the row. Read
    // back below with the flags: ids that were not set are a failed spawn, never a start as root.
    if (rc == 0 && cred.set) {
        flags |= POSIX_SPAWN_SETCRED;
        rc = posix_spawnattr_setcred(&attr, static_cast<uid_t>(cred.uid), static_cast<gid_t>(cred.gid));
    }
    if (rc == 0) rc = posix_spawnattr_setxflags(&attr, flags);

    // The type, applied by the kernel as part of the spawn like the row. After setxflags, not
    // before: the library call sets the type-id flag itself and a later setxflags would drop
    // it. With no policy in force the call does nothing and reports success, so the flag and
    // the type id are read back: a type that was not set is a failed spawn, never an untyped
    // start.
    if (rc == 0 && secpol_posix_spawnattr_settypeid(nullptr, &attr, type, SECPOL_TYPE_NAME) != 0) rc = errno != 0 ? errno : EINVAL;
    if (rc == 0) {
        std::uint32_t now = 0, typeId = SECPOL_INVALID_TYPE;
        if (posix_spawnattr_getxflags(&attr, &now) != 0 || (now & POSIX_SPAWN_SETTYPEID) == 0 || (now & flags) != flags ||
            posix_spawnattr_gettypeid(&attr, &typeId) != 0 || typeId == SECPOL_INVALID_TYPE) {
            rc = ENOTSUP;
        }
        if (rc == 0 && cred.set) {
            uid_t uid = 0;
            gid_t gid = 0;
            if (posix_spawnattr_getcred(&attr, &uid, &gid) != 0 || uid != static_cast<uid_t>(cred.uid) ||
                gid != static_cast<gid_t>(cred.gid)) {
                rc = ENOTSUP;
            }
        }
    }

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (rc == 0 && outFd != -1) {
        rc = posix_spawn_file_actions_adddup2(&fa, outFd, STDOUT_FILENO);
        if (rc == 0) rc = posix_spawn_file_actions_adddup2(&fa, outFd, STDERR_FILENO);
    }
    if (rc == 0) rc = posix_spawn(out, path.c_str(), outFd != -1 ? &fa : nullptr, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    return rc;
}

// Creates `path` empty, mode 0644, and gives it to `cred`: a record file a non-root child
// opens for writing in a directory only root may write. Returns 0 or the error.
int handOver(const std::string& path, const launch::Cred& cred) {
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd == -1) return errno;
    int rc = 0;
    if (fchmod(fd, 0644) == -1 || fchown(fd, static_cast<uid_t>(cred.uid), static_cast<gid_t>(cred.gid)) == -1) rc = errno;
    close(fd);
    return rc;
}

void doSpawn(Launcher& l, Role role, int number) {
    const std::vector<std::string> args = launch::childArgs(l.cfg, role, number);
    const std::string path = l.bin + "/" + launch::program(role);
    const sched::Entry row = launch::schedFor(role);
    const char* type = launch::typeFor(role);
    const launch::Cred cred = launch::credFor(role);
    const std::string ids = cred.set ? " uid " + std::to_string(cred.uid) : "";
    pid_t pid = -1;
    // A child with ids of its own cannot create its record files where root made the
    // directory: they are made here and handed over. One that cannot be is a failed spawn.
    int rc = 0;
    std::string what = path;
    if (cred.set) {
        for (const std::string& file : launch::ownedRecordFiles(l.cfg, role, number)) {
            rc = handOver(file, cred);
            if (rc != 0) {
                what = "record file " + file;
                break;
            }
        }
    }
    if (rc == 0) rc = spawnWithRow(path, args, row, type, cred, &pid);

    Child& c = child(l, role);
    c.number = number;
    if (rc != 0) {
        c.pid = -1;
        say(l, "spawn %s FAILED: %s with %s, type %s%s: %s", label(role, c).c_str(), what.c_str(), launch::schedText(row).c_str(), type,
            ids.c_str(), strerror(rc));
        launch::Event failed;
        failed.kind = launch::EventKind::SpawnFailed;
        failed.nowMs = sinceStart(l);
        failed.role = role;
        l.pending.push_back(failed);
        return;
    }
    c.pid = pid;
    c.recorded = false;
    if (l.recordFd != -1) {   // before anything else is done with the child
        const launch::Observed o = observe(pid);
        if (o.alive && o.haveStartTime) {
            c.recorded = recordWrite(l, launch::recordLine({role, role == Role::Classifier ? number : 0, o.pid, o.startTime}));
        } else {
            say(l, "record: no start time for %s pid %d; it is not in the record", label(role, c).c_str(), static_cast<int>(pid));
        }
    }
    std::string line;
    for (std::size_t i = 1; i < args.size(); ++i) line += " " + args[i];
    say(l, "spawn %s pid %d type %s%s:%s", label(role, c).c_str(), static_cast<int>(pid), type, ids.c_str(),
        line.empty() ? " (no arguments)" : line.c_str());
    say(l, "scheduling: %s pid %d started with %s", label(role, c).c_str(), static_cast<int>(pid), launch::schedText(row).c_str());
}

void feed(Launcher& l, launch::EventKind kind, Role role);

// The CPU load: the one fixed program, no arguments, the load's row. Not written to the record.
void doSpawnLoad(Launcher& l) {
    const std::string path = l.bin + "/" + launch::kLoadProgram;
    const sched::Entry row = launch::loadSched();
    pid_t pid = -1;
    const int rc = spawnWithRow(path, {launch::kLoadProgram}, row, launch::kLoadType, launch::Cred{}, &pid);
    if (rc != 0) {
        say(l, "spawn load FAILED: %s with %s, type %s: %s", path.c_str(), launch::schedText(row).c_str(), launch::kLoadType, strerror(rc));
        launch::Event gone;
        gone.kind = launch::EventKind::LoadGone;
        gone.nowMs = sinceStart(l);
        l.pending.push_back(gone);
        return;
    }
    l.loadPid = pid;
    l.loadStartMs = sinceStart(l);
    say(l, "spawn load pid %d type %s: %s (no arguments), ends by itself after %llu ms, its own timer at %llu ms", static_cast<int>(pid),
        launch::kLoadType, launch::kLoadProgram, static_cast<unsigned long long>(control::kLoadMs), static_cast<unsigned long long>(control::kLoadBoundMs));
    say(l, "scheduling: load pid %d started with %s", static_cast<int>(pid), launch::schedText(row).c_str());
}

// The rogue: the one fixed program, started as a process of the classifier's kind, with
// hand-sim's pid from this launcher's own spawn and the fixed name. Not written to the record.
// Nothing here reads what it prints.
void doSpawnRogue(Launcher& l, int number) {
    const auto gone = [&l] {
        launch::Event ev;
        ev.kind = launch::EventKind::RogueGone;
        ev.nowMs = sinceStart(l);
        l.pending.push_back(ev);
    };
    const Child& hand = child(l, Role::HandSim);
    if (hand.pid == -1) {
        say(l, "rogue %d not started: hand-sim is not running, no pid to give it", number);
        gone();
        return;
    }
    const std::string path = l.bin + "/" + launch::kRogueProgram;
    const sched::Entry row = launch::schedFor(Role::Classifier);
    const char* type = launch::typeFor(Role::Classifier);
    const launch::Cred cred = launch::credFor(Role::Classifier);
    const std::vector<std::string> args = launch::rogueArgs(static_cast<std::int32_t>(hand.pid));
    const std::string file = launch::rogueOutputFile(l.cfg, number);
    int outFd = -1;
    if (!file.empty()) {
        outFd = open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (outFd == -1) {
            say(l, "spawn rogue %d FAILED: output file %s: %s", number, file.c_str(), strerror(errno));
            gone();
            return;
        }
    }
    pid_t pid = -1;
    const int rc = spawnWithRow(path, args, row, type, cred, &pid, outFd);
    if (outFd != -1) close(outFd);
    if (rc != 0) {
        say(l, "spawn rogue %d FAILED: %s with %s, type %s uid %u: %s", number, path.c_str(), launch::schedText(row).c_str(), type, cred.uid,
            strerror(rc));
        gone();
        return;
    }
    l.roguePid = pid;
    l.rogueStartMs = sinceStart(l);
    say(l, "spawn rogue %d pid %d type %s uid %u: %s %s, output %s; not authorized; killed if not collected after %llu ms", number,
        static_cast<int>(pid), type, cred.uid, args[1].c_str(), args[2].c_str(), file.empty() ? "with the launcher's" : file.c_str(),
        static_cast<unsigned long long>(control::kRogueBoundMs));
    say(l, "scheduling: rogue pid %d started with %s", static_cast<int>(pid), launch::schedText(row).c_str());
}

void doAuthorize(Launcher& l, Role role) {
    const Child& c = child(l, role);
    const msg::Role sender = role == Role::Classifier ? msg::Role::Producer
                             : role == Role::Resmgr ? msg::Role::Source : msg::Role::ForceSource;
    const char* as = role == Role::Classifier ? "producer" : role == Role::Resmgr ? "source" : "force source";
    if (c.pid == -1) {
        say(l, "authorize %s: %s is not running, nothing sent", as, label(role, c).c_str());
        return;
    }
    const msg::Authorize m{msg::kAuthorize, sender, static_cast<std::int32_t>(c.pid)};
    if (request(l, &m, sizeof m)) say(l, "authorize %s: %s pid %d: ok", as, label(role, c).c_str(), static_cast<int>(c.pid));
    else say(l, "authorize %s: %s pid %d: FAILED: %s", as, label(role, c).c_str(), static_cast<int>(c.pid), strerror(errno));
}

std::string describeEnd(int st) {
    if (WIFSIGNALED(st)) return "signal " + std::to_string(WTERMSIG(st));
    return "exit status " + std::to_string(WEXITSTATUS(st));
}

// Wait for one child without blocking for longer than `limitMs`. True if it was collected.
bool collect(pid_t pid, std::uint64_t limitMs, int* st) {
    const std::uint64_t start = monotonicMs();
    for (;;) {
        if (waitpid(pid, st, WNOHANG) == pid) return true;
        if (monotonicMs() - start > limitMs) return false;
        usleep(2000);
    }
}

void doStop(Launcher& l, Role role) {
    Child& c = child(l, role);
    if (c.pid == -1) return;
    kill(c.pid, SIGKILL);
    int st = 0;
    const bool gone = collect(c.pid, kStopLimitMs, &st);
    say(l, "stop %s pid %d: %s", label(role, c).c_str(), static_cast<int>(c.pid),
        gone ? "ended" : "NOT collected after the limit");
    if (gone) recordGone(l, c);   // not collected: its line stays, for the next launcher
    c.pid = -1;
}

// Only in a stop: the load that still runs is ended with the other children.
void doStopLoad(Launcher& l) {
    if (l.loadPid == -1) return;
    kill(l.loadPid, SIGKILL);
    int st = 0;
    const bool gone = collect(l.loadPid, kStopLimitMs, &st);
    say(l, "stop load pid %d: SIGKILL sent: %s", static_cast<int>(l.loadPid), gone ? "ended" : "NOT collected after the limit");
    l.loadPid = -1;
}

// The bound has passed: one SIGKILL. The loop collects it (reap) and says how it ended.
void doKillRogue(Launcher& l) {
    if (l.roguePid == -1) return;
    kill(l.roguePid, SIGKILL);
    say(l, "kill rogue pid %d: not collected %llu ms after the request: SIGKILL sent", static_cast<int>(l.roguePid),
        static_cast<unsigned long long>(control::kRogueBoundMs));
}

// Only in a stop: the rogue that still runs is ended with the other children.
void doStopRogue(Launcher& l) {
    if (l.roguePid == -1) return;
    kill(l.roguePid, SIGKILL);
    int st = 0;
    const bool gone = collect(l.roguePid, kStopLimitMs, &st);
    say(l, "stop rogue pid %d: SIGKILL sent: %s", static_cast<int>(l.roguePid), gone ? "ended" : "NOT collected after the limit");
    l.roguePid = -1;
}

[[noreturn]] void leave(Launcher& l, int code, const char* why) {
    say(l, "exit %d (%s)", code, why);
    if (l.log != nullptr) fclose(l.log);
    exit(code);
}

void doExitWithSupervisor(Launcher& l) {
    Child& sup = child(l, Role::Supervisor);
    if (sup.pid == -1) leave(l, 1, "no supervisor to wait for");
    int st = 0;
    if (!collect(sup.pid, kQuitLimitMs, &st)) {
        kill(sup.pid, SIGKILL);
        if (collect(sup.pid, kStopLimitMs, &st)) recordGone(l, sup);
        leave(l, 1, "the supervisor did not exit after the quit request and was killed");
    }
    recordGone(l, sup);
    bool anyLeft = false;
    for (const Child& c : l.children) anyLeft = anyLeft || c.recorded;
    if (!anyLeft) recordReset(l);   // every child this launcher recorded was collected
    const int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    leave(l, code, "the supervisor's status");
}

// The answer to the control request of this pass, and its log line.
void doReply(Launcher& l, control::Reason reason) {
    if (l.requestRcvid == -1) return;
    const bool accepted = reason == control::Reason::None;
    const control::Reply r{static_cast<std::uint16_t>(accepted ? 1 : 0), static_cast<std::uint16_t>(reason)};
    MsgReply(l.requestRcvid, EOK, &r, sizeof r);
    l.requestRcvid = -1;
    char what[80];
    if (!control::knownAction(l.request.action)) {
        snprintf(what, sizeof what, "action %u run %u", static_cast<unsigned>(l.request.action), l.request.runId);
    } else if (const control::Action action = static_cast<control::Action>(l.request.action);
               action == control::Action::Restart || control::sensorAction(action) || action == control::Action::CpuLoad ||
               action == control::Action::Rogue) {
        snprintf(what, sizeof what, "%s run %u", control::actionName(action), l.request.runId);   // the run only
    } else {
        snprintf(what, sizeof what, "%s run %u classifier %u", control::actionName(action), l.request.runId, l.request.classifier);
    }
    if (accepted) say(l, "request: %s from pid %d type %u: accepted", what, l.requestPid, l.requestType);
    else say(l, "request: %s from pid %d type %u: rejected: %s", what, l.requestPid, l.requestType, control::reasonText(reason));
}

// One open, one devctl, one close on /dev/emg; never a read. The outcome is one line.
void doSensorFault(Launcher& l, std::uint32_t mode) {
    const char* name = emg::faultName(mode);
    const int fd = open(kEmgPath, O_RDONLY | O_CLOEXEC);
    if (fd == -1) {
        say(l, "sensor fault %s: refused: %s: %s", name, kEmgPath, strerror(errno));
        return;
    }
    emg::FaultIo io{};
    io.request = emg::FaultRequest{mode, control::kSensorFaultHops};
    sigevent unblock;
    SIGEV_UNBLOCK_INIT(&unblock);
    std::uint64_t limitNs = kSendLimitMs * 1000000ull;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, &unblock, &limitNs, nullptr);
    const int rc = devctl(fd, DCMD_EMG_FAULT, &io, sizeof io, nullptr);
    close(fd);
    if (rc != EOK) {
        say(l, "sensor fault %s: refused: %s", name, strerror(rc));
        return;
    }
    say(l, "sensor fault %s: hops %llu to %llu", name, static_cast<unsigned long long>(io.reply.firstHop),
        static_cast<unsigned long long>(io.reply.lastHop));
}

void execute(Launcher& l, const launch::Action& a) {
    using launch::ActionKind;
    switch (a.kind) {
        case ActionKind::Spawn: doSpawn(l, a.role, a.number); break;
        case ActionKind::Authorize: doAuthorize(l, a.role); break;
        case ActionKind::Wait: l.await = a.await; break;
        case ActionKind::SendRestart: {
            const msg::Simple m{msg::kRestart, 0};
            if (request(l, &m, sizeof m)) say(l, "restart sent to the supervisor: ok");
            else say(l, "restart sent to the supervisor: FAILED: %s", strerror(errno));
            break;
        }
        case ActionKind::Stop: doStop(l, a.role); break;
        case ActionKind::SendQuit: {
            const msg::Simple m{msg::kQuit, 0};
            if (request(l, &m, sizeof m)) {
                say(l, "quit sent to the supervisor: ok");
            } else {
                say(l, "quit sent to the supervisor: FAILED: %s", strerror(errno));
                const Child& sup = child(l, Role::Supervisor);
                if (sup.pid != -1) kill(sup.pid, SIGKILL);
            }
            break;
        }
        case ActionKind::ExitWithSupervisor: doExitWithSupervisor(l); break;
        case ActionKind::Exit: leave(l, a.exitCode, "launcher's own decision"); break;
        case ActionKind::Say: say(l, "%s", a.text.c_str()); break;
        case ActionKind::Reply: doReply(l, a.reason); break;
        case ActionKind::Kill: {
            const Child& c = child(l, a.role);
            if (c.pid == -1) {
                say(l, "kill %s: not running, nothing sent", label(a.role, c).c_str());
            } else {
                kill(c.pid, SIGKILL);
                say(l, "kill %s pid %d: SIGKILL sent", label(a.role, c).c_str(), static_cast<int>(c.pid));
            }
            break;
        }
        case ActionKind::Freeze:
        case ActionKind::Thaw: {
            const bool stop = a.kind == ActionKind::Freeze;
            const char* what = stop ? "freeze" : "continue";
            const char* sig = stop ? "SIGSTOP" : "SIGCONT";
            const Child& c = child(l, a.role);
            if (c.pid == -1) {
                say(l, "%s %s: not running, nothing sent", what, label(a.role, c).c_str());
            } else if (kill(c.pid, stop ? SIGSTOP : SIGCONT) == -1) {
                say(l, "%s %s pid %d: %s FAILED: %s", what, label(a.role, c).c_str(), static_cast<int>(c.pid), sig, strerror(errno));
            } else if (stop) {
                say(l, "freeze %s pid %d: SIGSTOP sent, continue in %llu ms", label(a.role, c).c_str(), static_cast<int>(c.pid),
                    static_cast<unsigned long long>(l.cfg.freezeMs));
            } else {
                say(l, "continue %s pid %d: SIGCONT sent", label(a.role, c).c_str(), static_cast<int>(c.pid));
            }
            break;
        }
        case ActionKind::SensorFault: doSensorFault(l, static_cast<std::uint32_t>(a.number)); break;
        case ActionKind::SpawnLoad: doSpawnLoad(l); break;
        case ActionKind::StopLoad: doStopLoad(l); break;
        case ActionKind::SpawnRogue: doSpawnRogue(l, a.number); break;
        case ActionKind::KillRogue: doKillRogue(l); break;
        case ActionKind::StopRogue: doStopRogue(l); break;
    }
}

void feed(Launcher& l, const launch::Event& first) {
    l.pending.push_back(first);
    while (!l.pending.empty()) {
        const launch::Event ev = l.pending.front();
        l.pending.pop_front();
        for (const launch::Action& a : launch::handle(l.lc, l.cfg, ev)) execute(l, a);
    }
}

void feed(Launcher& l, launch::EventKind kind, Role role) {
    launch::Event ev;
    ev.kind = kind;
    ev.nowMs = sinceStart(l);
    ev.role = role;
    feed(l, ev);
}

// At most one message from the control channel, waited for no longer than `limitMs`. A
// request is answered here, in this pass, before anything it leads to is carried out.
void takeRequest(Launcher& l, std::uint64_t limitMs) {
    union {
        std::uint16_t type;
        _pulse pulse;
        control::Request request;
        char room[64];   // more than a request, so a message that is too long is seen as such
    } in;
    _msg_info info;
    sigevent unblock;
    SIGEV_UNBLOCK_INIT(&unblock);
    std::uint64_t limitNs = limitMs * 1000000ull;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, &unblock, &limitNs, nullptr);
    const rcvid_t rcvid = MsgReceive(l.control->chid, &in, sizeof in, &info);
    if (rcvid == -1) return;   // nothing came in time
    if (rcvid == 0) {
        if (in.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(in.pulse.scoid);
        return;   // every other pulse: nothing is held for a client, so nothing to release
    }
    if (in.type == _IO_CONNECT) {   // name_open
        MsgReply(rcvid, EOK, nullptr, 0);
        return;
    }
    if (static_cast<std::size_t>(info.msglen) != sizeof(control::Request) || in.type != control::kRequestType) {
        say(l, "request: rejected: not a control request (%d byte(s), type 0x%04x) from pid %d type %u",
            static_cast<int>(info.msglen), static_cast<unsigned>(in.type), static_cast<int>(info.pid),
            static_cast<unsigned>(info.type_id));
        MsgError(rcvid, EINVAL);
        return;
    }
    l.requestRcvid = rcvid;
    l.request = in.request;
    l.requestPid = static_cast<int>(info.pid);
    l.requestType = info.type_id;
    // Who may ask comes before what is asked: only a caller of faultctl's type gets a verdict
    // on its request (launcher/control.h, "Who can open this name").
    if (const control::Reason who = launch::callerVerdict(info.type_id, l.faultctlType); who != control::Reason::None) {
        doReply(l, who);
        return;
    }
    if (!control::knownAction(in.request.action)) {
        doReply(l, control::Reason::UnknownAction);
        return;
    }
    launch::Event ev;
    ev.kind = launch::EventKind::ControlRequest;
    ev.nowMs = sinceStart(l);
    ev.action = static_cast<control::Action>(in.request.action);
    ev.runId = in.request.runId;
    ev.classifier = in.request.classifier;
    ev.view.haveStatus = l.haveStatus;
    ev.view.ageMs = monotonicMs() - l.statusMs;
    ev.view.runId = l.status.runId;
    ev.view.run = l.status.run;
    feed(l, ev);
    if (l.requestRcvid != -1) {   // lifecycle.cpp answers every request; never leave a caller waiting
        say(l, "request: no verdict was given");
        MsgError(l.requestRcvid, EAGAIN);
        l.requestRcvid = -1;
    }
}

// Children that ended on their own. Never waits.
void reap(Launcher& l) {
    for (;;) {
        int st = 0;
        const pid_t pid = waitpid(-1, &st, WNOHANG);
        if (pid <= 0) return;
        if (pid == l.loadPid) {
            const unsigned long long ran = sinceStart(l) - l.loadStartMs;
            if (WIFSIGNALED(st)) say(l, "load ended: signal %d after %llu ms (pid %d)", WTERMSIG(st), ran, static_cast<int>(pid));
            else say(l, "load ended: exit %d after %llu ms (pid %d)", WEXITSTATUS(st), ran, static_cast<int>(pid));
            l.loadPid = -1;
            feed(l, launch::EventKind::LoadGone, Role::Supervisor);
            continue;
        }
        if (pid == l.roguePid) {
            const unsigned long long ran = sinceStart(l) - l.rogueStartMs;
            if (WIFSIGNALED(st)) say(l, "rogue ended: signal %d after %llu ms (pid %d)", WTERMSIG(st), ran, static_cast<int>(pid));
            else say(l, "rogue ended: exit %d after %llu ms (pid %d)", WEXITSTATUS(st), ran, static_cast<int>(pid));
            l.roguePid = -1;
            feed(l, launch::EventKind::RogueGone, Role::Supervisor);
            continue;
        }
        for (int i = 0; i < 4; ++i) {
            const Role role = static_cast<Role>(i);
            Child& c = l.children[i];
            if (c.pid != pid) continue;
            say(l, "%s pid %d ended (%s)", label(role, c).c_str(), static_cast<int>(pid), describeEnd(st).c_str());
            recordGone(l, c);
            c.pid = -1;
            feed(l, launch::EventKind::ChildExited, role);
            break;
        }
    }
}

// The supervisor's status, logged whenever run, run id or mode differ from the last line.
// True when this call got a reply.
bool pollStatus(Launcher& l) {
    if (l.coid == -1 || child(l, Role::Supervisor).pid == -1) return false;
    const msg::Simple m{msg::kStatus, 0};
    msg::StatusReply r{};
    if (!request(l, &m, sizeof m, &r, sizeof r)) {
        if (!l.statusFailed) say(l, "status request FAILED: %s", strerror(errno));
        l.statusFailed = true;
        return false;
    }
    l.statusFailed = false;
    // The priority the supervisor's receive loop last ran at: a line for the first status and
    // for every status in which it differs from the line before, so one line covers the run.
    if (!l.prioritySaid || r.receivePriority != l.saidPriority) {
        say(l, "scheduling: supervisor's receive loop ran at priority %u%s", r.receivePriority,
            r.receivePriority == static_cast<std::uint32_t>(sched::kSupervisor.priority) ? "" : ": NOT the table's");
        l.prioritySaid = true;
        l.saidPriority = r.receivePriority;
    }
    const bool changed = !l.haveStatus || r.run != l.status.run || r.runId != l.status.runId || r.mode != l.status.mode;
    l.status = r;
    l.statusMs = monotonicMs();
    l.haveStatus = true;
    if (!changed) return true;
    const unsigned run = static_cast<unsigned>(r.run);
    say(l, "status run=%s runId=%u mode=%s", run < 3 ? kRunNames[run] : "?", r.runId, r.mode < 4 ? kModeNames[r.mode] : "?");
    return true;
}

// The status line's "classifier": the number a kill or freeze request must name to pass
// verdict() (launcher/lifecycle.cpp) now, 0 while it would answer "no classifier".
std::uint32_t classifierNumber(const launch::Lifecycle& lc) {
    return lc.respawnPending ? 0 : static_cast<std::uint32_t>(lc.classifiers);
}

// -s, after a status reply in this loop: a status line when a field of the line changed, and
// at least every kStatusLineMs. A line the hand-over did not take is offered again next loop.
void statusLine(Launcher& l) {
    const msg::StatusReply& r = l.status;
    const msg::StatusReply& p = l.lineStatus;
    const std::uint64_t now = sinceStart(l);
    const std::uint32_t classifier = classifierNumber(l.lc);
    const bool changed = !l.linePut || r.runId != p.runId || r.run != p.run || r.failReason != p.failReason ||
                         r.mode != p.mode || r.target != p.target || r.unauthorized != p.unauthorized ||
                         l.hand.held != l.lineHeld || classifier != l.lineClassifier;
    if (!changed && now - l.lineMs < kStatusLineMs) return;
    char line[launch::kLineMax];
    const std::size_t n = launch::formatStatus(r, now, l.hand.held, classifier, line, sizeof line);
    if (n == 0 || !l.hand.putStatus(line, n)) return;
    l.linePut = true;
    l.lineStatus = r;
    l.lineHeld = l.hand.held;
    l.lineClassifier = classifier;
    l.lineMs = now;
}

// -s: at most one event request per loop, and none while an events line still waits for the
// writer. A throttled reply repeats the cursor, so the same request goes out next loop.
void pollEvents(Launcher& l) {
    if (l.coid == -1 || child(l, Role::Supervisor).pid == -1) return;
    if (!l.hand.eventsReady()) return;
    const msg::EventsRequest m{msg::kEvents, 0, l.cursor};
    msg::EventsReply r{};
    if (!request(l, &m, sizeof m, &r, sizeof r)) {
        if (!l.eventsFailed) say(l, "event request FAILED: %s", strerror(errno));
        l.eventsFailed = true;
        return;
    }
    l.eventsFailed = false;
    if ((r.flags & msg::kEventsThrottled) != 0) return;
    if (r.count == 0 && (r.flags & msg::kEventsLost) == 0) {
        l.cursor = r.next;
        return;
    }
    char line[launch::kLineMax];
    const std::size_t n = launch::formatEvents(r, sinceStart(l), line, sizeof line);
    if (n == 0) {   // a count above kEventBatchMax: not a reply of this supervisor
        say(l, "event reply with count %u: no line written, cursor kept", r.count);
        return;
    }
    l.cursor = r.next;
    l.hand.putEvents(line, n);
}

// All of `text` to the "@" lines' descriptor. This is where a reader that has stopped reading
// is waited for.
void writeAll(const char* text, std::size_t n) {
    while (n > 0) {
        const ssize_t wrote = write(linesFd, text, n);
        if (wrote == -1) {
            if (errno == EINTR) continue;
            return;   // the reader is gone; the loop finds out on its own
        }
        text += wrote;
        n -= static_cast<std::size_t>(wrote);
    }
}

// -s: the writer thread. The only code that writes "@" lines; it touches nothing else.
void* writerMain(void* arg) {
    launch::Handover& hand = *static_cast<launch::Handover*>(arg);
    static char events[launch::kLineMax];
    static char status[launch::kLineMax];
    for (;;) {
        std::size_t eventsN = 0, statusN = 0;
        hand.take(events, eventsN, status, statusN);
        if (statusN != 0) writeAll(status, statusN);
        if (eventsN != 0) writeAll(events, eventsN);
        if (eventsN == 0 && statusN == 0) usleep(kWriterPeriodUs);
    }
    return nullptr;
}

void checkAwait(Launcher& l) {
    bool done = false;
    switch (l.await) {
        case launch::Await::None: return;
        case launch::Await::SupervisorName:
            l.coid = name_open(msg::kSupervisorName, 0);
            done = l.coid != -1;
            if (done) say(l, "supervisor name open");
            break;
        case launch::Await::RunRunning:
            done = l.haveStatus && !l.statusFailed && l.status.run == msg::Run::Running;
            break;
        case launch::Await::EmgPath:
            done = access(kEmgPath, F_OK) == 0;
            if (done) say(l, "%s is there", kEmgPath);
            break;
    }
    if (!done) return;
    l.await = launch::Await::None;
    feed(l, launch::EventKind::StepDone, Role::Supervisor);
}

// The launcher's own row, and whether this machine can apply every row a child is started
// with. Called before anything is started and before the writer thread exists. False, after a
// line that says which row and why: the launcher must not start.
bool applyOwnScheduling(Launcher& l) {
    const int cpus = static_cast<int>(_syspage_ptr->num_cpu);
    const int lo = sched_get_priority_min(SCHED_FIFO), hi = sched_get_priority_max(SCHED_FIFO);
    std::string problem = launch::schedProblem(sched::kLauncher, cpus, lo, hi);
    if (!problem.empty()) {
        say(l, "scheduling: launcher: %s cannot be applied: %s", launch::schedText(sched::kLauncher).c_str(), problem.c_str());
        return false;
    }
    for (int i = 0; i < 4; ++i) {
        const Role role = static_cast<Role>(i);
        problem = launch::schedProblem(launch::schedFor(role), cpus, lo, hi);
        if (problem.empty()) continue;
        say(l, "scheduling: %s: %s cannot be applied: %s", launch::program(role), launch::schedText(launch::schedFor(role)).c_str(),
            problem.c_str());
        return false;
    }
    problem = launch::schedProblem(launch::loadSched(), cpus, lo, hi);
    if (!problem.empty()) {
        say(l, "scheduling: load: %s cannot be applied: %s", launch::schedText(launch::loadSched()).c_str(), problem.c_str());
        return false;
    }
    // Run mask and inherit mask: every CPU, whatever the process that started the launcher had.
    // The layout is the one sys/neutrino.h gives for this command: size, run mask, inherit mask.
    const int words = RMSK_SIZE(cpus);
    std::vector<unsigned> mask(static_cast<std::size_t>(1 + 2 * words), 0u);
    mask[0] = static_cast<unsigned>(words);
    for (int cpu = 0; cpu < cpus; ++cpu) {
        const unsigned bit = 1u << (cpu % __INT_BITS__);
        mask[static_cast<std::size_t>(1 + cpu / __INT_BITS__)] |= bit;
        mask[static_cast<std::size_t>(1 + words + cpu / __INT_BITS__)] |= bit;
    }
    if (ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET_INHERIT, mask.data()) == -1) {
        say(l, "scheduling: launcher: a run mask of all %d CPU(s) cannot be set: %s", cpus, strerror(errno));
        return false;
    }
    sched_param sp{};
    sp.sched_priority = sched::kLauncher.priority;
    const int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) {
        say(l, "scheduling: launcher: %s cannot be applied: %s", launch::schedText(sched::kLauncher).c_str(), strerror(rc));
        return false;
    }
    say(l, "scheduling: launcher pid %d runs with %s (%d CPUs); children get theirs at spawn (common/sched.h)",
        static_cast<int>(getpid()), launch::schedText(sched::kLauncher).c_str(), cpus);
    return true;
}

// The launcher's own type of the security policy (docs/security.md), taken by the launcher
// itself before it attaches its name or starts anything. False, after one line that says why:
// no policy is in force in this guest, or the policy in force does not let this process
// become launch::kLauncherType. The launcher must not start then.
bool takeOwnType(Launcher& l) {
    std::uint32_t policy = SECPOL_POLICY_ID_NO_POLICY;
    if (secpol_get_policy_id(&policy) != 0 || policy == SECPOL_POLICY_ID_NO_POLICY) {
        say(l, "policy: no security policy is in force in this guest (make guest-up pushes it): nothing started");
        return false;
    }
    if (secpol_transition_type(nullptr, launch::kLauncherType, SECPOL_TYPE_NAME) != 0) {
        say(l, "policy: the launcher cannot take the type %s under policy id %u: %s: nothing started", launch::kLauncherType, policy,
            strerror(errno));
        return false;
    }
    say(l, "policy: launcher pid %d runs as type %s (policy id %u); children get theirs at spawn (launcher/lifecycle.cpp)",
        static_cast<int>(getpid()), launch::kLauncherType, policy);
    return true;
}

// The id of faultctl's type in the policy in force, read once from the policy file
// (/proc/boot/secpol.bin, the only place libsecpol reads type names from). A request is
// answered only to a caller whose message carries this id (takeRequest). False, after one
// line: the policy has no such type, so no caller could be told from another.
bool findFaultctlType(Launcher& l) {
    std::uint32_t id = SECPOL_INVALID_TYPE;
    if (secpol_file_t* policy = secpol_open(nullptr, 0); policy != nullptr) {
        id = secpol_get_type_id(policy, launch::kFaultctlType);
        secpol_close(policy);
    }
    if (id == SECPOL_INVALID_TYPE) {
        say(l, "policy: the policy file has no type %s, the only one a control request is answered to: nothing started",
            launch::kFaultctlType);
        return false;
    }
    l.faultctlType = id;
    return true;
}

int usage() {
    fprintf(stderr, "usage: launcher -b <bin dir> -f <file.emg> [-j <joins>] [-o <prefix>] [-c <ms>] [-z <ms>] [-t <ipv4>:<port>] "
                    "[-s [-l <file>]] [-k <record>]\n"
                    "       launcher -K <record>\n");
    return 2;
}

// -k, -K: ends what the record at `path` lists and is still the recorded process. Called with
// the launcher's name held and before anything is started. False: the launcher must not start
// (a process did not go, or the record cannot be read or is not well formed).
bool endOrphans(Launcher& l, const std::string& path) {
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd == -1) {
        if (errno == ENOENT) {
            say(l, "orphan: record %s: no such file, nothing listed", path.c_str());
            return true;
        }
        say(l, "orphan: record %s: cannot be read: %s; nothing ended", path.c_str(), strerror(errno));
        return false;
    }
    std::string text;
    char buf[1024];
    ssize_t n = 0;
    while (text.size() <= kRecordReadMax && (n = read(fd, buf, sizeof buf)) > 0) text.append(buf, static_cast<std::size_t>(n));
    const int readErrno = errno;
    close(fd);
    if (n == -1) {
        say(l, "orphan: record %s: cannot be read: %s; nothing ended", path.c_str(), strerror(readErrno));
        return false;
    }
    if (text.size() > kRecordReadMax) {
        say(l, "orphan: record %s: BAD RECORD (more than %zu bytes); nothing ended", path.c_str(), kRecordReadMax);
        return false;
    }
    const launch::Record record = launch::parseRecord(text);
    std::vector<launch::Observed> observed;
    for (const launch::Recorded& r : record.listed) observed.push_back(observe(static_cast<pid_t>(r.pid)));
    const launch::OrphanPlan plan = launch::orphanVerdict(record, observed, static_cast<std::int32_t>(getpid()));
    if (plan.badRecord) {
        say(l, "orphan: record %s: BAD RECORD (%s); nothing ended", path.c_str(), plan.why.c_str());
        return false;
    }
    say(l, "orphan: record %s: %zu listed", path.c_str(), plan.lines.size());
    bool allGone = true;
    for (const launch::Orphan& o : plan.lines) {
        const pid_t pid = static_cast<pid_t>(o.rec.pid);
        const std::string who = launch::orphanLabel(o.rec);
        if (o.verdict == launch::OrphanVerdict::AlreadyGone) {
            say(l, "orphan %s pid %d: already gone", who.c_str(), static_cast<int>(pid));
            continue;
        }
        if (o.verdict == launch::OrphanVerdict::NotThatProcess) {
            say(l, "orphan %s pid %d: not that process, left alone", who.c_str(), static_cast<int>(pid));
            continue;
        }
        // Not a child of this process: nothing to collect, so ask until the pid is gone.
        kill(pid, SIGKILL);
        const std::uint64_t from = monotonicMs();
        bool gone = false;
        for (;;) {
            gone = kill(pid, 0) == -1 && errno == ESRCH;
            if (gone || monotonicMs() - from > kStopLimitMs) break;
            usleep(2000);
        }
        say(l, "orphan %s pid %d: %s", who.c_str(), static_cast<int>(pid), gone ? "ended" : "NOT gone after the limit");
        allGone = allGone && gone;
    }
    return allGone;
}

// -l: keeps the given stdout for the "@" lines and puts `path` in the place of stdout and
// stderr, for this process and every child. False, with a line on the old stderr, on failure.
bool moveOutput(const char* path) {
    const int kept = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
    if (kept == -1) {
        fprintf(stderr, "launcher: -l: cannot keep stdout: %s\n", strerror(errno));
        return false;
    }
    const int file = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    if (file == -1) {
        fprintf(stderr, "launcher: -l %s: %s\n", path, strerror(errno));
        return false;
    }
    if (dup2(file, STDOUT_FILENO) == -1 || dup2(file, STDERR_FILENO) == -1) {
        const int error = errno;   // stderr may already be the file; the kept stdout is not
        dprintf(kept, "launcher: -l %s: %s\n", path, strerror(error));
        return false;
    }
    if (file != STDOUT_FILENO && file != STDERR_FILENO) close(file);
    linesFd = kept;
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    static Launcher l;   // static: the writer thread keeps using its hand-over
    bool haveBin = false;
    std::string outputFile, cleanupOnly;
    for (int opt; (opt = getopt(argc, argv, "b:f:j:o:c:z:t:sl:k:K:")) != -1;) {
        if (opt == 'k') {
            l.recordPath = optarg;
        } else if (opt == 'K') {
            cleanupOnly = optarg;
        } else if (opt == 'b') {
            l.bin = optarg;
            haveBin = true;
        } else if (opt == 'f') {
            l.cfg.emgFile = optarg;
        } else if (opt == 'j') {
            l.cfg.joins = optarg;
        } else if (opt == 'o') {
            l.cfg.prefix = optarg;
        } else if (opt == 't') {
            l.cfg.telemetry = optarg;
        } else if (opt == 's') {
            l.lines = true;
        } else if (opt == 'l') {
            outputFile = optarg;
        } else if (opt == 'c') {
            char* end = nullptr;
            const long ms = strtol(optarg, &end, 10);
            if (end == optarg || *end != '\0' || ms < 0 || ms > 60000) {
                fprintf(stderr, "launcher: -c wants a delay of 0..60000 ms\n");
                return 2;
            }
            l.cfg.respawnMs = static_cast<std::uint64_t>(ms);
        } else if (opt == 'z') {
            char* end = nullptr;
            const long ms = strtol(optarg, &end, 10);
            if (end == optarg || *end != '\0' || ms < 100 || ms > 10000) {
                fprintf(stderr, "launcher: -z wants a freeze time of 100..10000 ms\n");
                return 2;
            }
            l.cfg.freezeMs = static_cast<std::uint64_t>(ms);
        } else {
            return usage();
        }
    }
    if (!cleanupOnly.empty()) {   // -K <record> and nothing else
        if (argc != 3 || optind != argc) return usage();
        setvbuf(stdout, nullptr, _IOLBF, 0);
        l.startMs = monotonicMs();
        say(l, "cleanup only (-K), nothing will be started; launcher pid %d", static_cast<int>(getpid()));
        if (!takeOwnType(l)) leave(l, 1, "no type for the launcher");
        l.control = name_attach(nullptr, control::kLauncherName, 0);
        if (l.control == nullptr) {
            say(l, "control: cannot attach the name %s: %s", control::kLauncherName, strerror(errno));
            leave(l, 1, "a launcher may be alive: nothing ended");
        }
        if (!endOrphans(l, cleanupOnly)) leave(l, 1, "orphaned pipeline not ended");
        // What was listed is dealt with: an existing record becomes its header alone.
        l.recordPath = cleanupOnly;
        l.recordFd = open(cleanupOnly.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC);
        if (l.recordFd != -1 && !recordReset(l)) leave(l, 1, "the record could not be emptied");
        leave(l, 0, "cleanup only");
    }
    if (!haveBin || l.cfg.emgFile.empty() || optind != argc) return usage();
    if (!outputFile.empty() && !l.lines) {
        fprintf(stderr, "launcher: -l is only for a run with -s\n");
        return usage();
    }
    if (!outputFile.empty() && !moveOutput(outputFile.c_str())) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    l.startMs = monotonicMs();

    if (launch::auditRun(l.cfg)) {
        const std::string path = l.cfg.prefix + ".launcher";
        l.log = fopen(path.c_str(), "w");
        if (l.log == nullptr) {
            fprintf(stderr, "launcher: %s: %s\n", path.c_str(), strerror(errno));
            return 1;
        }
        say(l, "audit run, records under %s.*; launcher pid %d", l.cfg.prefix.c_str(), static_cast<int>(getpid()));
    } else {
        say(l, "demo run, not model-checked: no step log, no records; launcher pid %d", static_cast<int>(getpid()));
    }
    say(l, "classifier respawn delay %llu ms, classifier freeze %llu ms, start step limit %llu ms",
        static_cast<unsigned long long>(l.cfg.respawnMs), static_cast<unsigned long long>(l.cfg.freezeMs),
        static_cast<unsigned long long>(l.cfg.startTimeoutMs));
    say(l, "sensor fault %u hops, counted as running for %llu ms", control::kSensorFaultHops,
        static_cast<unsigned long long>(control::kSensorFaultCountedMs));

    if (!takeOwnType(l)) leave(l, 1, "no type for the launcher");
    if (!findFaultctlType(l)) leave(l, 1, "no type for faultctl");
    if (!applyOwnScheduling(l)) leave(l, 1, "the scheduling table cannot be applied: nothing started");

    // The control channel, before anything is started: a second launcher cannot take the name.
    l.control = name_attach(nullptr, control::kLauncherName, 0);
    if (l.control == nullptr) {
        say(l, "control: cannot attach the name %s: %s", control::kLauncherName, strerror(errno));
        leave(l, 1, "no control channel");
    }
    say(l, "control: requests on the name %s; refused by the kernel to the classifier's and hand-sim's types; answered only to a caller of type %s (id %u)",
        control::kLauncherName, launch::kFaultctlType, l.faultctlType);
    signal(SIGUSR1, SIG_IGN);
    say(l, "SIGUSR1 is ignored");

    // -k: holding the name, so no other launcher is alive. First end what an earlier launcher
    // left, then start this launcher's own record.
    if (!l.recordPath.empty()) {
        if (!endOrphans(l, l.recordPath)) leave(l, 1, "orphaned pipeline not ended");
        l.recordFd = open(l.recordPath.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (l.recordFd == -1) {
            say(l, "record %s: %s", l.recordPath.c_str(), strerror(errno));
            leave(l, 1, "no record of the children");
        }
        if (!recordReset(l)) leave(l, 1, "no record of the children");
        say(l, "record of started children: %s", l.recordPath.c_str());
    }

    // Stop requests arrive as signals. They stay blocked and are taken at the end of each loop.
    sigset_t requests;
    sigemptyset(&requests);
    sigaddset(&requests, SIGTERM);
    sigaddset(&requests, SIGINT);
    sigprocmask(SIG_BLOCK, &requests, nullptr);

    if (l.lines) {   // after the mask is set: the writer inherits it and takes no request signal
        pthread_t writer;
        const int rc = pthread_create(&writer, nullptr, writerMain, &l.hand);
        if (rc != 0) {
            say(l, "status lines: no writer thread: %s; carrying on without them", strerror(rc));
            l.lines = false;
        } else {
            pthread_detach(writer);
            say(l, "status lines on: @status and @events");
        }
    }

    feed(l, launch::EventKind::Begin, Role::Supervisor);
    for (;;) {
        reap(l);
        const bool replied = pollStatus(l);
        if (l.lines) {
            if (replied) statusLine(l);
            pollEvents(l);
        }
        checkAwait(l);
        feed(l, launch::EventKind::Tick, Role::Supervisor);

        // The pass's wait is the wait for a request; what is left of it after one came is
        // spent on the stop signals, so requests cannot make the loop run faster.
        const std::uint64_t waitFrom = monotonicMs();
        takeRequest(l, kLoopMs);
        // The kernel runs this thread at the priority of the client whose message it received,
        // and leaves it there after the reply. Back to the launcher's own row before the pass
        // goes on, so no client chooses what the loop runs at.
        if (const int rc = pthread_setschedprio(pthread_self(), sched::kLauncher.priority); rc != 0 && !l.priorityFailed) {
            say(l, "scheduling: launcher: cannot go back to priority %d: %s", sched::kLauncher.priority, strerror(rc));
            l.priorityFailed = true;
        }
        const std::uint64_t spent = monotonicMs() - waitFrom;
        const long leftMs = spent >= static_cast<std::uint64_t>(kLoopMs) ? 0 : kLoopMs - static_cast<long>(spent);
        const timespec wait{0, leftMs * 1000000L};
        const int sig = sigtimedwait(&requests, nullptr, &wait);
        if (sig == SIGTERM || sig == SIGINT) {
            say(l, "request: stop (%s)", sig == SIGTERM ? "SIGTERM" : "SIGINT");
            feed(l, launch::EventKind::StopRequest, Role::Supervisor);
        }
    }
}
