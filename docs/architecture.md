# Architecture: processes and messages

The tables behind the drawing in the [README](../README.md#architecture). Everything here is
read from the code as built; the file named in each table is the place to look. All of it is a
setting for a QEMU guest with 2 virtual CPUs on a laptop, not a design for hardware.

## Processes

In the guest. Priorities and CPUs are in `common/sched.h` ([scheduling.md](scheduling.md)),
security types in `qnx/image/secpol/steadyhand.secpol` ([security.md](security.md)). All
`SCHED_FIFO`.

| Process | Source | Priority, CPU | Security type, user | What it does |
|---|---|---|---|---|
| launcher | `launcher/` | 8, not pinned | `sh_launcher_t`, root | Starts the four below with their type, user, priority and CPU; tells the supervisor which pid may act in which role; starts the next classifier when one ends; takes fault and restart requests on its own name; prints the supervisor's status and events as lines. |
| supervisor | `supervisor/` | 40, CPU 0 | `sh_supervisor_t`, root | Owns the channel `steadyhand-supervisor` and a 10 ms timer. The wrapper (`wrapper.cpp`, `run_control.cpp`, `receipts.cpp`, `event_ring.cpp`) decides who may send what, keeps the run's status and turns messages and timer pulses into inputs; `step()` (`step.cpp`) is the only code that changes the control state. |
| emg-resmgr | `emg-resmgr/` | 30, CPU 1 | `sh_resmgr_t`, root | Resource manager `/dev/emg`: plays a recorded sEMG file at its sampling rate, one 50 ms hop per read; registers each window with the supervisor. |
| classifier | `classifier/` | 10, CPU 1 | `sh_classifier_t`, user 2001 | Untrusted. Reads `/dev/emg`, scores each window with the exported model (`common/model.h`), sends one command per window. |
| hand-sim | `hand-sim/` | 20, CPU 0; telemetry thread 5, CPU 0 | `sh_handsim_t`, root | Simulated hand and object: sends a force sample every 10 ms, moves its joints toward the targets in the reply. A second thread sends telemetry lines to the host; it takes nothing back. |
| cpu-load | `load/` | 15, CPU 1 | `sh_load_t`, root | Only on a `flood` request: spins for 2000 ms above the classifier on the classifier's CPU, then ends itself. |
| faultctl | `faultctl/` | its caller's | `sh_faultctl_t` (taken by itself), root | Client of the launcher's name: one request, one answer, exit. |
| rogue | `fixtures/rogue.cpp` | 10, CPU 1 | `sh_classifier_t`, user 2001 | Only on a `rogue` request or in scenario `policy-denied`: tries four things the classifier's type and user are refused, prints one line each. |

On the host:

| Program | Source | What it does |
|---|---|---|
| bridge | `host/bridge.py` | Listens for hand-sim's telemetry (TCP, port 9200), reads the launcher's `@status` and `@events` lines from the ssh session, serves the page and pushes frames to it (server-sent events), records every frame. Passes a restart or fault request from the page on as one `faultctl` command through `qnx/run.sh` and ssh. |
| page | `host/dashboard.html` | Shows hand, force, mode, run, events; sends `POST /restart` and `POST /fault/<word>`. |
| checkers | `lean/TraceCheck.lean`, `tests/check_senders.py`, `tests/check_order.py` | Read the files an audit run leaves; not part of the running system. |

The guest reaches the host at 10.0.2.2 (QEMU user-mode network); the host reaches the guest by
ssh on port 2222.

## Messages to the supervisor

`common/messages.h`. Each is a blocking send to the supervisor's channel, answered at once.
The supervisor never sends; it only replies. A message from a process that is not the one
named for its role is refused: no state changes, a counter and one event-ring entry record it.

| Type | Sender (role) | Reply | What it can change |
|---|---|---|---|
| `kCommand` | classifier (producer) | `CommandReply`: run id, run status, the step's answer, mode, admission of the cited receipt | One `step()` input: a command, or `rejected` when it is malformed or its receipt is not admitted. Answered "no run" while no run is active. |
| `kForce` | hand-sim (force source) | `ForceReply`: run id, generation, run status, five joint targets, force limit, pending run id | One `step()` input: a force reading. Starts a pending run when it carries that run's echo. A bad or stale sample fails the run. |
| `kReceipt` | emg-resmgr (source) | `ReceiptReply`: receipt id, run id, run status, result | Stores one source receipt in the wrapper's registry. Not a `step()` input, no line in the step log. |
| `kAuthorize` | launcher | ok, or an error | Names the pid for a role. A new producer is the `step()` input "session replaced". |
| `kRestart` | launcher | ok, or an error | Ends the current run and announces the next run id as pending. |
| `kStatus` | launcher | `StatusReply` | Nothing: a snapshot. |
| `kEvents` | launcher | `EventsReply`: up to 16 entries from a cursor, lost range if any | Nothing in the control state; at most 4 ring reads are served per tick. |
| `kQuit` | launcher | empty | The supervisor writes its logs and exits. |
| timer pulse | the supervisor's own timer, every 10 ms | none | One `step()` input: a tick. Also the check of the force sample's age. |

"Launcher" is the supervisor's parent process; the supervisor takes these five from no one else.

## Other paths

| Path | From, to | Carries |
|---|---|---|
| `read()` of `/dev/emg` | classifier (or any reader) from emg-resmgr | One hop: header (hop number, source index, time, overruns, receipt id) and samples. |
| `DCMD_EMG_FAULT` | launcher to emg-resmgr | 40 hops of noise (fixed seed) or of a flat signal. Refused to the other pipeline types by emg-resmgr's own check. |
| `DCMD_EMG_REWIND` | test harness only, to emg-resmgr | Refused to every pipeline type. |
| name `steadyhand/launcher` | faultctl to launcher | One request (action, run id, classifier number), one reply (`accepted`, or `rejected` with a reason); the launcher replies before it acts. Actions: restart, kill-classifier, freeze-classifier, noise, flatline, flood, rogue. |
| signals | launcher to classifier | SIGKILL (kill), SIGSTOP and SIGCONT (freeze). |
| telemetry lines | hand-sim to bridge, TCP | Pose, force, limit, run id; output only. |
| `@status`, `@events` lines | launcher's stdout over ssh to bridge | The supervisor's status about every 250 ms and its event batches. |

## Outputs of the supervisor

| Output | When | Bound | Used for |
|---|---|---|---|
| Step log | Audit runs only (`supervisor -o`) | A fixed number of records, printed in the transcript; when full, control continues and the log ends with `INCOMPLETE` | Replay in the Lean model, sender counts, kernel-trace order. The evidence for the model-agreement claim. |
| Event ring | Every run | 1024 entries, the oldest overwritten; a reader is told the lost range | The page's event list. No claim rests on it. |
| Status | Every run, on request | one fixed-size reply | The page's mode, run and counters; the launcher's decisions on requests. |

## The model beside `step()`

`lean/Steadyhand/Step.lean` is the model of `supervisor/step.cpp`; the two are changed
together. Parameters of both are generated from `common/params.toml` (`make params`).

- Model to code: `lake exe tracegen` writes traces from the model (inputs with the model's
  state and output after each); `make trace` runs them through the host build of `step.cpp`,
  `make trace-qnx` through the QNX build in the guest. `make coverage` requires the traces to
  reach every line and branch of `step.cpp` outside a written list.
- Running code to model: `lake exe tracecheck` runs the model over a step log from the guest.
- Proofs: `lean/Steadyhand/Proofs.lean`, `lean/Steadyhand/Bounds.lean`; `make proofs` fails on
  `sorry` or an axiom beyond Lean's standard three.

What none of this covers is listed in [correspondence.md](correspondence.md).
