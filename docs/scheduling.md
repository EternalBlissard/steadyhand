# Scheduling: priorities and CPUs of the real pipeline

Every process and thread of the pipeline that the launcher starts has an explicit scheduling
policy, priority and CPU. The numbers live in one place, `common/sched.h`. This page gives the
table, the reason for each row, how the values are set, what the kernel reported when they
were read back, and the classifier starvation experiment that uses the load's row.

Everything here is a setting for the QEMU guest this project runs in: QNX 8.0 x86_64 with 2
virtual CPUs on a shared laptop (`docs/qemu-timing.md`). It is not a design for hardware, and
every time on this page is a QEMU guest time on a laptop, never a hardware figure.

## The table

All rows are `SCHED_FIFO`.

| Process, thread | Priority | CPU | Reason |
|---|---|---|---|
| supervisor | 40 | 0 | Highest: above everything it supervises. |
| emg-resmgr, every thread | 30 | 1 | The replay keeps its cadence while the classifier is starved. |
| hand-sim, thread 1 (physics and force exchange) | 20 | 0 | Required force-feedback work; above the load. |
| starvation load (`cpu-load`, on request only) | 15 | 1 | Above the classifier, below everything else of the data path, on the classifier's CPU. |
| classifier | 10 | 1 | Untrusted; lowest of the data path. |
| launcher, both threads | 8 | not pinned | Low. Either CPU, so a load on CPU 1 cannot hold it. |
| hand-sim, thread 2 (telemetry) | 5 | 0 | Lowest: output only. |
| `faultctl` (reserved, sets nothing itself yet) | 5 | not pinned | Lowest. |

The order is the one the plan's process table fixes: supervisor highest, emg-resmgr high,
hand-sim's physics thread medium, classifier low-medium, launcher low, hand-sim's telemetry
thread and `faultctl` lowest. The numbers and CPUs are choices made for this guest.

The load's row is applied only when a load is asked for:

- **Load, 15 on CPU 1.** The bounded load of the classifier starvation experiment (below,
  "Starvation experiment"). It has to compete with the classifier (same CPU, higher priority)
  and must not compete with the supervisor or the force exchange (CPU 0, higher priority) or
  hold the launcher (not pinned).

One row is reserved and nothing applies it yet:

- **`faultctl`, 5.** `faultctl` runs today at whatever its caller runs at (10, round-robin, from
  a shell in the guest).

## How it is set

- **Launcher.** Before it starts anything it gives itself `SCHED_FIFO` 8 and a run mask and
  inherit mask of every CPU, so its writer thread (with `-s`) gets the same. If the machine
  cannot apply a row (a CPU it does not have, a priority outside the policy's range) it says
  which row and why and starts nothing (exit 1).
- **Children.** Policy, priority and run mask are `posix_spawn` attributes built from the
  child's row. The kernel applies them as part of the spawn or the spawn fails; there is no
  fallback to inherited values. The launcher's log has one line per child with what it asked
  for (`scheduling: emg-resmgr pid … started with FIFO priority 30, CPU 1`). A respawned
  classifier gets the same row.
- **Supervisor.** Also sets 40 itself at start (`supervisor/wrapper.cpp`), as before, from the
  same table. Its channel is a fixed-priority channel and its tick pulse is sent at 40, so its
  receive loop does not take on the priority of a sender. The supervisor's status carries the
  priority the receive loop last ran at; the launcher logs it for the first status and whenever
  it differs from the line before.
- **hand-sim's telemetry thread.** Created with explicit `SCHED_FIFO` 5 from the table. It
  inherits the process's run mask.

Programs started without the launcher (the scenarios that start the supervisor or hand-sim
themselves, the fixtures) get no row: they run at what their parent has, with two exceptions
that are in the programs themselves: the supervisor's 40 and the telemetry thread's 5.

## Read back from the kernel

Scenario `launch-sched` (`make scenarios SCENARIO=launch-sched`, part of `make check`) starts
the pipeline through the launcher with telemetry and status lines on, waits for an ACTIVE run,
and reads every thread of the launcher and of its four children from `/proc/<pid>/as`: policy
and priority with `DCMD_PROC_TIDSTATUS`, run mask and inherit mask with `DCMD_PROC_THREADCTL`
(the thread-control command that returns the masks and changes nothing when it is handed zero
masks). Nothing is taken from what a process prints about itself. It then has classifier 1
killed through `faultctl`, reads classifier 2, and reads the others a second time. Each
process is read 10 times, 20 ms apart (emg-resmgr 40 times).

As read on 2026-12-10 in the QEMU guest (2 virtual CPUs):

| Process | Thread | Policy | Priority | Run mask | Inherit mask |
|---|---|---|---|---|---|
| launcher | 1 (loop) | FIFO | 8 | CPU 0, 1 | CPU 0, 1 |
| launcher | 2 (writer) | FIFO | 8 | CPU 0, 1 | CPU 0, 1 |
| supervisor | 1 | FIFO | 40 | CPU 0 | CPU 0 |
| emg-resmgr | 1 (dispatch) | FIFO | 30 in 33 of 40 reads, 10 in 7 | CPU 1 | CPU 1 |
| emg-resmgr | 2 (registration worker, since it is started with `-R`) | FIFO | 30 in 40 of 40 reads | CPU 1 | CPU 1 |
| hand-sim | 1 | FIFO | 20 | CPU 0 | CPU 0 |
| hand-sim | 2 (telemetry) | FIFO | 5 | CPU 0 | CPU 0 |
| classifier 1 | 1 | FIFO | 10 | CPU 1 | CPU 1 |
| classifier 2 (after the kill) | 1 | FIFO | 10 | CPU 1 | CPU 1 |

The supervisor's receive priority was 40 in every status of the run. Each of the five programs
has the threads listed and no other. The same values were seen by hand with `pidin`.

By hand, with a probe program outside the repository: `posix_spawn` with a run mask of CPU 7
fails in this guest with `EINVAL` and starts nothing; so does a priority of 0 or 255.

## What the priority of a message-serving thread means

A QNX thread that receives a message on an ordinary channel runs from then on at the sender's
priority, and the kernel reports that number as the thread's priority until the thread receives
the next message or pulse. Two rows of the table are affected:

- **emg-resmgr** has two threads when it registers windows (`-R`, as the launcher starts
  it): the dispatch thread (thread 1: timer, reads, devctls) and the worker that sends each
  window's registration to the supervisor (thread 2). The worker is created by `main()` with
  default attributes and so starts with the process's row, 30 on CPU 1; it serves no channel,
  so its priority does not follow a client's. Its send reaches the supervisor at 30, below
  the supervisor's own 40. When the worker has an answer it sends the dispatch thread a pulse
  at its own priority (30), so the read that waited for the registration is answered at 30;
  a read whose hop completes no window is answered as before. No new priority and no new row.
  The dispatch thread serves the classifier's reads at the classifier's 10 and the launcher's fault
  request at the launcher's 8. Its timer pulse arrives at 30, so the replay's own step runs at
  30. That is why the read-back shows 30 in most reads and 10 in the rest. The table's 30 is
  the priority of the cadence, not of the work done for a client. What that does to the stream
  when a read is served below a load was measured: "Starvation experiment" below. The baseline timing figures (`docs/qemu-timing.md`, "Baseline,
  unloaded pipeline") were measured with this as it is.
- **launcher.** A control request is received and answered at the client's priority (10 from a
  shell today). Left alone, the loop stayed at 10 afterwards (seen in the first version of the
  scenario). The loop now sets its own priority again after every pass's receive, and the
  scenario's second read checks that it is back at 8.

The supervisor is not affected (fixed-priority channel); hand-sim and the classifier only send.

## Starvation experiment

The question: when something above the classifier takes the classifier's CPU, does the
supervisor fall back in time while force stays fresh, does the same classifier resume when the
load is over, and does a starved classifier also starve the EMG stream?

### The load

`cpu-load` (`load/main.cpp`) is one thread that spins for 2000 ms and exits 0. It takes no
argument and sets no priority or CPU itself; it prints what the kernel reports for it. It has
two bounds, both its own:

1. the loop reads the clock on every pass and ends after 2000 ms;
2. a one-shot timer set before the loop ends the process at 2500 ms (`SIGALRM`, default action).

Neither needs the launcher, a client or any other process to run. `faultctl flood <runId>`
asks the launcher for it (control action 6). The launcher starts it with the load's row as
spawn attributes, as it starts a child, and from then on only collects it
(`load ended: exit 0 after N ms`); it sends the load no signal while the pipeline runs. One
load at a time (`rejected: load active`). The request names the current run and nothing else:
no duration, priority, CPU or count. A stop request ends a load that still runs, with the
other children. The load is not in the launcher's record of started children (`-k`): a killed
launcher's load ends by itself, at the latest 2500 ms after its start.

### What `make check` shows (scenarios `load-alone`, `launch-starve`)

`load-alone`: `cpu-load` at 15 on CPU 1 with no pipeline and nothing sent to it exits 0 after
2000 ms; started again with its clock check switched off by a test-only environment variable,
its timer ends it at 2500 ms (signal 14).

`launch-starve`, on the real pipeline under the launcher:

1. **Control first.** The scenario starts the same program for the same 2000 ms on the same CPU
   at priority 9, one below the classifier. Required: no change of mode or run, the classifier
   goes on sending windows, no overrun line in its record.
2. **Load at 15** through `faultctl flood`. Required: the kernel reports FIFO 15 on CPU 1 for
   it; the supervisor leaves ACTIVE by the command deadline (80 ms, with 150 ms of slack);
   run 1 stays Running; no command arrives between the fallback and the load's end; a second
   `flood` is answered `load active`.
3. **The end.** The load ends by itself (2000 ms within 100 ms by its own clock and by the
   launcher's stamps); the launcher's log has no stop line for it. Then RECOVERING, then
   ACTIVE, with the same classifier process: no end, no respawn, one authorization.
4. **Force and ticks.** From the supervisor's own records: 200 ticks (within 3) in the load's
   2000 ms, force samples keep arriving, none as old as `forceMaxAgeMs`, the run never Failed.

The replay has a join every 5 s, at which the supervisor leaves ACTIVE for about 0.3 s on the
unloaded pipeline too (one window is dropped). The control is placed before the first join and
the load after the recovery from it, so neither contains one.

As seen on 2026-12-10 in the QEMU guest, one run of `launch-starve` (QEMU guest times):

| What | Value |
|---|---|
| Control load at 9 | 40 windows sent in its 2000 ms, 200 ticks, mode ACTIVE after every input |
| Load at 15: start to fallback | 48 ms (step log); the launcher's status showed it 54 ms after its spawn line |
| Commands between fallback and the load's end | 0 |
| Ticks in the load's 2000 ms | 200 |
| Load length | 2000 ms by its own clock; collected by the launcher 2012 ms after the spawn |
| Load's end to ACTIVE | 409 ms (recorded, not required) |
| Classifier | same process; one overrun line in its record after the load |

In the 40 runs of the series below that had the load at 15, the fallback came 53 to 80 ms
after the load's start and ACTIVE 421 to 440 ms after its end.

### Does a starved classifier starve the EMG stream? (`make starve-emg`)

emg-resmgr has one thread here (the series starts it without `-R`, so there is no worker and
nothing is registered) and an ordinary channel. Its 10 ms timer pulse arrives at 30; a read
is received at the reader's priority (above). A reader below the load therefore has its read
served below the load, on the load's CPU. The series measures what that does. It is outside
`make check`: `make starve-emg` (`qnx/run-scenarios.sh starve-emg`) restarts the guest and
makes 20 valid runs of each of three arms, taking turns, with `free -m` on the host before and
after every run and the void rule of the baseline series (`docs/qemu-timing.md`).

In every arm a watcher thread of the scenario program at FIFO 35 on CPU 0 reads the state and
priority of emg-resmgr's thread from `/proc/<pid>/as` every 5 ms during the load. It asks the
process manager; emg-resmgr gets no message from it. A reader above the load is not used as an
observer: its request would lift emg-resmgr to its own priority and hide the effect.

- **A, the pipeline as it is.** `faultctl flood`. The classifier is the only reader.
- **B, a read served below the load.** As A, and `emg_reader` at FIFO 9 on CPU 0 reads all the
  time. It is never starved itself (CPU 0), so each of its reads reaches emg-resmgr during the
  load and is served on CPU 1 at 9, below the load at 15.
- **C, control.** As B, with the load at 9, started by the scenario.

Series of 2026-12-10, started 11:16 UTC, code at `31cca30` plus this task's changes, guest
started fresh. 20 valid runs of 20 made in each arm; none VOID, none REFUSED; no run Failed.
Swap limit of the void rule 1000 MB (the project owner's limit for that day; standing limit
500 MB): host swap in use was 801 MB at every reading, available memory 2.9 to 3.0 GB. By the
standing limit every run would be VOID. All figures are QEMU guest times on a laptop.

| | A | B | C (control) |
|---|---|---|---|
| Load | 15, by the launcher | 15, by the launcher | 9, by the scenario |
| Reader at 9 on CPU 0 | no | yes | yes |
| Samples of emg-resmgr's thread during the load, all runs | 8000 | 8001 | 8000 |
| of these: waiting for a message (RECEIVE), at 30 | 7939 | 6642 | 6598 |
| waiting for a message, at 10 or 9 (the last client's priority) | 0 | 0 | 1304 |
| ready, not running, at 9 | 0 | 1312 | 56 |
| ready, not running, at 30 or 10 | 29 | 3 | 15 |
| running | 32 | 44 | 27 |
| Runs with a ready-not-running sample | 1 | 20 | 15 |
| Longest unbroken row of ready samples | 5 ms at 30 | 15 ms at 9 | 10 ms at 9 |
| Largest time between two hop completions (`completedNs`) during the load; nominal 50 ms | no reader | 50.8 ms | 50.4 ms |
| The same outside the load, same runs | no reader | 50.8 ms | 50.5 ms |
| Hops lost to the reader | no reader | 0 | 0 |
| Hop numbers contiguous after the load, file positions as the file gives them | no reader | 20 of 20 | 20 of 20 |
| Runs in which the supervisor fell back during the load | 20 | 20 | 0 |
| Runs with an overrun line in the classifier's record | 20 | 20 | 0 |

A row of ready samples is counted from its first sample to the first sample after it, so it
overstates the time by up to one 5 ms step.

**Finding.** In 20 valid runs of each arm the EMG stream did not stall under a starved read:
with every read of a reader served at 9 below the load at 15 (arm B), emg-resmgr's thread was
ready and not running at 9 in 16 % of the samples, for at most 15 ms at a time by the 5 ms
samples, and hop completions stayed 50 ms apart (largest 50.8 ms, the same as outside the load)
with no hop lost.

What else the figures say, and what they do not:

- In arm B the thread was never seen ready at 9 for longer than about one period of its own
  10 ms timer pulse, and after such a row it was seen at 30 again. That fits a queued pulse at
  30 lifting the thread. The kernel trace taken afterwards shows exactly that in every case it
  holds, 60 of 60 in five runs ("Kernel trace of arm B" below): seen in a QEMU guest, not a
  claim that it is always so. The thread was never sampled while running at 9, and in the
  trace it never ran at 9 during the load.
- What a read below the load costs is delay of that read's handling, up to about one timer
  period, not the cadence: the head moves by the clock at the pulse, and a waiting read is
  answered from the pulse.
- Arm A says little about the question. The starved classifier is not waiting in emg-resmgr:
  its read was answered and it cannot run. emg-resmgr holds no read of its during the load.
  After the load the classifier's record shows the hops it lost: its last window before the
  load ended at hop 16 and the overrun line names hop 48, in all 20 runs; it then opens the
  stream again and sends windows.
- Arm C is not a clean "nothing happens" control for the reader: a read at 9 arrives behind a
  load at 9, and among equal FIFO priorities the one that runs keeps the CPU. emg-resmgr was
  seen ready at 9 there too (56 samples), ended by the classifier's read at 10 or the pulse.
  The stream figures of C and B do not differ.
- The classifier itself: in A and B it missed its commands for the whole load in every run;
  in C in none.

No fix is proposed here. The options for emg-resmgr are the ones named before: leave it as it
is, or give it a fixed-priority channel as a task of its own. The project owner decides.

### Kernel trace of arm B (`make starve-trace`)

Arm B again, with the kernel's own record of 600 ms inside each load (`docs/trace.md`, "The
lift under the load": window, events, rules, and why not the whole load). Outside
`make check`. Order and priorities only; no time is taken from the trace, and this series'
other figures do not join the table above, because tracing changes the guest's load.

Series of 2026-12-10, started 12:10 UTC, code at `df68c6c` plus this task's changes, guest
started fresh: 5 valid runs of 5 made, none VOID, none REFUSED, no buffer lost. Swap limit of
the void rule 1000 MB (the project owner's limit for that day; standing limit 500 MB): host
swap in use was 879 MB at every reading, available memory 2.9 to 3.0 GB. By the standing
limit every run would be VOID.

| Per run, the same in all five | |
|---|---|
| Waits at 9: the reader's send made the receive-blocked thread ready at 9 | 12 |
| Cases: the timer pulse was queued during such a wait | 12 |
| LIFTED: the thread was made ready at 30 and next ran at 30, the load's thread ready | 12 |
| NOT LIFTED (next ran at 9) / UNCLEAR | 0 / 0 |
| Pulses queued while the thread was receive-blocked | 49 |
| The reader's reads received by the thread: at 30 / at 9 | 12 / 0 |
| Times the thread ran at 9 | 0 |
| LIFTED cases in which the load's thread ran again before the thread blocked in its receive | 0 |
| Watcher samples READY at 9 in the window, all inside a wait at 9 of the trace | 12 to 24 |

**Result.** In all 60 cases of the five runs, the kernel made emg-resmgr's thread ready at 30
when the pulse was queued, and the thread next ran at 30, taking the CPU from the load.

What the trace adds to the sampled picture, and corrects in the wording above:

- Under the load the read is not "received at 9 and then served at 9". The reader's send makes
  the receive-blocked thread ready at 9, and the kernel reports 9 from then on, but the thread
  does not run: the load has the CPU. It has received nothing yet.
- When the pulse is queued the thread is made ready at 30 and runs. It then receives the
  reader's message first, then the pulse, and blocks in its receive again at 30. The load's
  thread did not run in between in any case. So in these runs every read that arrived during
  the load was taken and handled at the pulse's priority, at the next timer pulse.
- Where this page says a read is "served at 9, below the load" (arm B's description, the
  finding), read: it waits at 9 below the load until the next pulse. The delay of up to about
  one timer period stays as measured.
- Not shown: why the kernel does this, what happens without a pending pulse within the
  wait (there always was one within a period), a channel with several threads, or hardware.

The row on the load's thread running again was produced after the series, by running
`tests/trace_lift.py` by hand on the five kept printouts; every other row is the series' own
report (`build/measure/starve-trace/report.md`).

### Limits of the experiment

- QEMU guest, 2 virtual CPUs under nested KVM on a shared laptop; no hardware claim and no
  worst case. "Not seen in 20 runs of 2 s of load" is all the stream figures say.
- One load length (2000 ms), one load priority, one CPU, one reader priority. A load on CPU 0,
  a longer load, several loads and a load above emg-resmgr were not run.
- The thread's state is sampled every 5 ms by a thread at 35 on CPU 0, which itself takes a
  little time from hand-sim (20). Anything shorter than a sample step can be missed.
- Host swap in use was above the standing 500 MB limit throughout (801 MB). What that does to
  the figures was not examined.
- Any untyped process in the guest (`faultctl`, the scenario harness, an ssh login) can ask
  for the load: asked again and again, the classifier gets its CPU only between two loads. The
  supervisor's fallback is what covers that. The security policy closes the launcher's control
  name to the pipeline's own types only: the kernel refuses the connect to a process of the
  classifier's type (scenario `policy-denied`, `docs/security.md`).
- The distributions of every timing quantity under this load are in `docs/qemu-timing.md`,
  "Under the starvation load: all quantities" (`make measure-load`). The same under a flood
  of refused event requests is there too, "Under an event-request flood: refused requests"
  (`make measure-events`). The kernel trace under the load covers 600 ms of arm B per run,
  five runs ("Kernel trace of arm B"); arms A and C and the rest of the load were not traced.
  No limit is chosen on this page. The limits chosen from all these measurements, with their
  margins, are in `docs/qemu-timing.md`, "Limits chosen".

## Limits

- QEMU guest, 2 virtual CPUs, on a shared laptop. No hardware claim. Which host CPU a virtual
  CPU runs on is the host's choice.
- The values of the read-back table were read in one scenario per `make check`; they are
  settings, not measurements of latency or jitter. The starvation experiment has its own
  limits, in its section.
- Threads are not a security boundary. hand-sim's two threads differ in priority only: the
  telemetry thread shares the address space and every right of the physics thread. The lower
  priority keeps output from delaying the force exchange; it isolates nothing.
- Nothing stops a process from changing its own priority or run mask, or another's, until the
  security policy exists. The table is what the launcher asks for and what was read back, not
  something the kernel enforces afterwards.
- The scenario runner, the fixtures and `faultctl` are outside the table. In `launch-sched` the
  scenario itself runs at 10 round-robin, not pinned.
- A classifier whose spawn fails is tried again after the respawn delay, as before; the other
  three end the start.
