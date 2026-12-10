# Scheduling: priorities and CPUs of the real pipeline

Every process and thread of the pipeline that the launcher starts has an explicit scheduling
policy, priority and CPU. The numbers live in one place, `common/sched.h`. This page gives the
table, the reason for each row, how the values are set, and what the kernel reported when they
were read back.

Everything here is a setting for the QEMU guest this project runs in: QNX 8.0 x86_64 with 2
virtual CPUs on a shared laptop (`docs/qemu-timing.md`). It is not a design for hardware, and
nothing on this page is a timing measurement.

## The table

All rows are `SCHED_FIFO`.

| Process, thread | Priority | CPU | Reason |
|---|---|---|---|
| supervisor | 40 | 0 | Highest: above everything it supervises. |
| emg-resmgr, every thread | 30 | 1 | The replay keeps its cadence while the classifier is starved. |
| hand-sim, thread 1 (physics and force exchange) | 20 | 0 | Required force-feedback work; above the load. |
| starvation load (reserved, not built) | 15 | 1 | Above the classifier, below everything else of the data path, on the classifier's CPU. |
| classifier | 10 | 1 | Untrusted; lowest of the data path. |
| launcher, both threads | 8 | not pinned | Low. Either CPU, so a load on CPU 1 cannot hold it. |
| hand-sim, thread 2 (telemetry) | 5 | 0 | Lowest: output only. |
| `faultctl` (reserved, sets nothing itself yet) | 5 | not pinned | Lowest. |

The order is the one the plan's process table fixes: supervisor highest, emg-resmgr high,
hand-sim's physics thread medium, classifier low-medium, launcher low, hand-sim's telemetry
thread and `faultctl` lowest. The numbers and CPUs are choices made for this guest.

Two rows are reserved and nothing applies them yet:

- **Load, 15 on CPU 1.** The slot for the bounded load of the classifier-starvation experiment.
  It has to compete with the classifier (same CPU, higher priority) and must not compete with
  the supervisor or the force exchange (CPU 0, higher priority) or hold the launcher (not
  pinned).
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
| emg-resmgr | 1 | FIFO | 30 in 33 of 40 reads, 10 in 7 | CPU 1 | CPU 1 |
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

- **emg-resmgr** serves the classifier's reads at the classifier's 10 and the launcher's fault
  request at the launcher's 8. Its timer pulse arrives at 30, so the replay's own step runs at
  30. That is why the read-back shows 30 in most reads and 10 in the rest. The table's 30 is
  the priority of the cadence, not of the work done for a client. Whether a queued pulse at 30
  lifts the thread while it serves a starved client's read has not been examined; it matters
  for the starvation experiment. The baseline timing figures (`docs/qemu-timing.md`, "Baseline,
  unloaded pipeline") were measured with this as it is.
- **launcher.** A control request is received and answered at the client's priority (10 from a
  shell today). Left alone, the loop stayed at 10 afterwards (seen in the first version of the
  scenario). The loop now sets its own priority again after every pass's receive, and the
  scenario's second read checks that it is back at 8.

The supervisor is not affected (fixed-priority channel); hand-sim and the classifier only send.

## Limits

- QEMU guest, 2 virtual CPUs, on a shared laptop. No hardware claim. Which host CPU a virtual
  CPU runs on is the host's choice.
- The values were read in one scenario per `make check`; they are settings, not measurements of
  latency or jitter. No load, starvation or flood was run for this page.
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
