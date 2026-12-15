# steadyhand

An sEMG prosthetic-hand controller on **QNX 8.0**, as a simulation: an untrusted gesture
classifier runs under a small supervisor whose step function is modelled in Lean 4, with
proofs about that model and a replay that compares the model with the C++ code.

> **This is a simulation.** The hand is simulated, the force feedback is simulated, the sEMG
> signal is recorded data (GRABMyo) played back from a file, and everything runs in a QEMU
> guest on a laptop. There is no hardware and no patient, and this is not a medical device.
> Every time in this repository is a QEMU guest time on a laptop, never a hardware figure and
> never a worst case.

## Idea

A prosthetic hand driven by a machine-learning model must stay safe when the model crashes,
hangs or guesses wrong. Here the model is one unprivileged QNX process. A supervisor at the
highest priority is the only process that answers the simulated hand with targets and a force
limit; it checks every command and enforces a command deadline.

What the scenarios show of this, in the QEMU guest:

- The classifier is killed or stopped while the simulated hand grips: the supervisor goes to
  `HOLD_SAFE` (scenarios `kill-holding`, `hang-holding`, `launch-all-faults`). With an empty
  hand it goes to `RELAX_SAFE` (`kill-empty`, `hang-empty`).
- A hold does not last for ever: after `holdTimeout` (5 s) the hand relaxes (`hold-timeout`).
- When a classifier sends again, the supervisor returns to `ACTIVE` only after a full streak
  of valid commands (`kill-empty`, `launch-kill-recover`, `launch-freeze-recover`).
- When the force feedback is lost the run fails and stays failed until an explicit restart
  (see [Restart](#restart)).

Nothing here says what a real hand, a real object or a real user would do.

## What runs now

Each line names the command that shows it. Figures are those of the last full check quoted
here: 2026-12-11, commit `0bf3567`, QEMU guest on a laptop.

| What | Command | Result quoted |
|---|---|---|
| Lean model and proofs build, no `sorry`, no axiom beyond Lean's standard three | `make proofs` | passes |
| Traces generated from the Lean model give the same results in `supervisor/step.cpp` | `make trace` (host), `make trace-qnx` (guest) | 294575 steps in 82 traces, 0 mismatches |
| Every line and branch of `step.cpp` is run by those traces, apart from a written list | `make coverage` | passes |
| Host tests (C++ and Python; includes the three rows above) | `make check-host` | 595 passed |
| The pipeline in the guest: supervisor, emg-resmgr, classifier, hand-sim, launcher; 49 scenarios | `make check` | 49 scenarios, 0 failed checks |
| Step logs of the audit runs replayed in the Lean model | `make check`, line `model` | 41 logs agree, 0 with a mismatch or violation |
| Sender records compared with those logs | `make check`, line `senders` | 42 logs agree; self-check 3/3 |
| Kernel trace compared with the log's order | `make check`, line `order` | `trace-order` and `trace-order-fail` agree; self-check 8/8 |
| The exported model gives the same scores in the guest as in Python | `make check`, line `parity` | 388 + 34 + 34 windows; largest score difference 2.9e-06 (limit 1e-05) |
| Live page: hand, force, mode, events, restart and five fault buttons | `make run` | not part of `make check`; the fault buttons were checked by script, not by a person's hand |
| The page's layout and states in headless Chromium | `make dashboard-check` | not part of `make check` |
| A recorded run on the page, no actions accepted | `make replay REC=<file>` | |

`make check`, `make run` and everything else that touches the guest need a local QNX SDP 8.0
and a guest image built on the same machine; neither is in this repository, and none of it
runs on a CI or cloud machine (QNX non-commercial licence). `make check-host` needs no QNX.

## Build and run

```
make check-host        # host half: Lean proofs, trace replay, coverage, host tests; needs no QNX
qnx/build-image.sh     # once, with your own QNX SDP 8.0: the guest image, outside the repository
make check             # host half, then the scenarios and the model parity in the QEMU guest
```

What each needs, the lines to expect and what to do with a red are in
[docs/reproduce.md](docs/reproduce.md). A fresh clone was shown to pass `make check-host`
(2026-12-11) and, with an image it built itself, `make check` (2026-12-14) on the development
laptop, where the SDP was already installed. `make run` starts the demo and prints the page's
address.

## Architecture

```
        HOST (laptop)                    :         QNX 8.0 GUEST (QEMU, 2 virtual CPUs)
                                         :         every process SCHED_FIFO; (priority, CPU)
 +---------------------+                 :
 | page                |                 :
 | host/dashboard.html |                 :
 +---------------------+                 :
    ^ frames     | POST /restart         :
    | (SSE)      v POST /fault/<word>    :
 +---------------------+ qnx/run.sh, ssh :  +----------+ request  +--------------------------+
 | bridge              |-----------------:->| faultctl |--------->| launcher   (8, any CPU)  |
 | host/bridge.py      |                 :  +----------+   reply  | starts, types and        |
 |                     |<----------------:------------------------| authorizes the others    |
 +---------------------+ "@status" and   :                        +--------------------------+
    ^      |             "@events" lines :                           | kAuthorize, kRestart, |
    |      v             (ssh stdout)    :                           | kStatus, kEvents,     | DCMD_EMG_FAULT
    |   host/sessions/*.jsonl            :                           v kQuit                 | (noise, flatline)
    |   (recording)                      :  +----------------------------------------+       |
    |                                    :  | supervisor                 (40, CPU 0) |       |
    |                                    :  |  wrapper: run control, source receipts,|       |
    |                                    :  |           event ring                   |       |
    |                                    :  |  step() <- 10 ms timer pulse           |       |
    |                                    :  +----------------------------------------+       |
    |                                    :     ^ kForce         ^ kCommand       ^ kReceipt  |
    |                                    :     | reply:         | reply:         | reply:    |
    |                                    :     | targets,       | mode,          | receipt   |
    |                                    :     | force limit    | admission      | id        v
    |   telemetry lines,                 :  +-------------+  +-------------+  +--------------------+
    +------------------------------------:--| hand-sim    |  | classifier  |  | emg-resmgr         |
        TCP to 10.0.2.2:9200             :  | (20, CPU 0) |  | (10, CPU 1) |<-| (30, CPU 1)        |
                                         :  | telemetry   |  | user 2001,  |  | /dev/emg: replay   |
                                         :  | thread (5)  |  | untrusted   |  | of a recorded file |
                                         :  +-------------+  +-------------+  +--------------------+
                                         :                   read(/dev/emg): one 50 ms hop a read

 Evidence path (the step log exists in audit runs only; a demo run has none):

   lean/Steadyhand/Step.lean  --lake exe tracegen: 82 traces-->  supervisor/step.cpp
   (model; Proofs.lean,                                          make trace, make trace-qnx:
    Bounds.lean)                                                 same result at every step
          ^
          | lake exe tracecheck: every logged input replayed in the model
          |
   step log  <-- supervisor -o: one record per step() input, INCOMPLETE if it fills
          ^
          +-- tests/check_senders.py: counts and sequence numbers against the senders' records
          +-- tests/check_order.py:   order against a kernel trace (trace-order, trace-order-fail)

 Event ring (every run): 1024 entries in the supervisor, read by the launcher with kEvents,
 printed as "@events" lines. Bounded: old entries are overwritten and reported as a lost range.
```

Every arrow into the supervisor is a blocking send that the supervisor answers; the
supervisor never sends to anyone. The step log and the event ring are two separate outputs:
the step log is the evidence of an audit run, the event ring is what the page shows. The
tables behind this drawing (each process with its priority, CPU, security type and user id;
each message type with its sender, its reply and what it can change) are in
[docs/architecture.md](docs/architecture.md). The security policy is described in
[docs/security.md](docs/security.md), priorities in [docs/scheduling.md](docs/scheduling.md).

## What is checked

The claim: the target log agrees with the model, with sender counts and, for one scenario, with the kernel's own record of message order.

The one scenario is `trace-order`. A second capture, `trace-order-fail` (a run that fails on a
tick inside the capture), has since been added and is checked by the same tool; no other
scenario has a kernel trace.

The claim "the running supervisor agrees with the Lean model" covers audit runs only: runs
where the supervisor is started with `-o` and keeps a step log of every input it processed.
The claim reaches as far as the log's capacity, which the supervisor prints in the run
transcript (`step log: <n> records (audit run)`). If the log fills, control continues, the
log ends with a line `INCOMPLETE`, and the trace checker rejects it: that run is not
evidence. Demo and dashboard runs carry no step log, and no model-agreement claim is made
for them.

The named audit runs are the 41 scenarios of `make check` below, each with the number of
logged steps in the check of 2026-12-11 (the count differs a little from run to run; the log's
capacity was 400000 records in each). The claim is about these runs at these lengths and no
others:

`clf-flatline` 1210, `clf-overrun` 702, `clf-replay` 5182, `clf-restart` 409,
`deadline-boundary` 928, `events-flood` 573, `events-old-run` 110, `events-overflow` 102,
`events-slow-reader` 144, `force-future-timestamp` 151, `force-loss-empty` 51,
`force-loss-gripping` 97, `force-repeated-sample` 151, `hang-empty` 43, `hang-holding` 182,
`hold-timeout` 1042, `kill-empty` 159, `kill-holding` 83, `launch-all-faults` 8026,
`launch-freeze-recover` 876, `launch-kill-recover` 541, `launch-orphan-cleanup` 149,
`launch-sched` 978, `launch-sensor-faults` 1239, `launch-starve` 1795, `launch-types` 734,
`launch-wrist-respawn` 4426, `policy-denied` 308, `receipts` 1048, `restart-gripping` 142,
`sim-consumer-loss` 100, `sim-force-loss-empty` 58, `sim-force-loss-gripping` 99,
`sim-grip` 746, `sim-restart-gripping` 151, `sim-telemetry` 1057,
`sim-telemetry-stalled` 769, `source-failures` 129, `trace-order` 107,
`trace-order-fail` 47, `unauthorized` 53.

Two more scenarios belong to the same check without adding a log to the 41: `log-full` runs
with a capacity of 200 records and must be rejected as `INCOMPLETE`; `no-initial-force` starts
no run, so only its sender record is compared. The remaining six scenarios (`emg-live-head`,
`emg-overrun`, `emg-reopen`, `emg-rewind-joins`, `emg-fault`, `load-alone`) run no supervisor.

What each check adds:

- **Model replay** (`lake exe tracecheck`): the Lean model is run over the inputs in the step
  log, and every state and output the supervisor logged must equal what the model computes.
- **Sender counts** (`tests/check_senders.py`): the log holds what the senders say they sent.
  Each fixture, classifier, hand-sim and emg-resmgr writes its own record of every send and
  its answer; counts and sequence numbers must match the log, so an input the supervisor
  handled but did not log, or logged but never got, is found.
- **Kernel trace** (`tests/check_order.py`): for the two captured runs, the order of the log's
  lines is the order in which the kernel delivered the messages and the timer pulse to the
  supervisor. What this check shows and does not show is in
  [docs/trace.md](docs/trace.md#what-the-check-shows-and-what-it-does-not).

What the proofs state, property by property and in plain words, is in the header of
[lean/Steadyhand/Proofs.lean](lean/Steadyhand/Proofs.lean). They are statements about the
model's `step`: a force limit never above `forceCap`, a safe mode on the tick that crosses the
command deadline (in ticks, not milliseconds), `ACTIVE` only after a streak of valid commands,
a held target changed only after `releaseStreak` valid commands in a row. What lies outside
the model and the replay (the supervisor's wrapper, the timer, the simulated plant, the
compiler, the classifier) is listed in
[docs/correspondence.md](docs/correspondence.md#what-is-outside-the-replay-and-the-proofs).

## Restart

When the force feedback is lost (no fresh sample for `forceMaxAgeMs`, 100 ms), or a force
sample is out of order, stamped in the future, out of range or malformed, the supervisor fails
the run. The failure is latched: commands are answered as "no run", the force limit sent to
hand-sim is 0, and feedback that returns does not resume the run. Only an explicit restart
request ends this state (page button "Restart simulated trial", or `faultctl restart <runId>`;
the bridge and the launcher each refuse a request that does not name the current run or names
a run that is not failed).

A restart starts a new simulated trial. The supervisor starts again from the model's initial
state and announces a new run id; hand-sim resets its simulated plant to the rest pose when it
sees that pending id and echoes it; the run starts on the first valid force sample that
carries the echo. The page shows the new trial number and a row "Trial N started". Scenarios:
`force-loss-gripping`, `force-loss-empty`, `restart-gripping`, `sim-force-loss-gripping`,
`sim-restart-gripping` (run 2 starts with force 0 and all joints at rest).

This is not a physical recovery. A real hand cannot jump to the rest pose, and a real object
in it does not vanish; nothing here says what a real hand should do when its force reading is
lost or after it comes back. The failed run defines a failed simulated experiment, nothing
more.

On the page, the mode badge of a failed run shows the supervisor's mode at the moment of the
failure (it can read `ACTIVE`); a failed run disables commands whatever the mode shows.

## Known limits

All figures are QEMU guest times on a laptop, as seen in the runs named; none is a bound.

**The simulation and the classifier**

- Classifier respawn during wrist extension. While the model predicts wrist extension the
  classifier keeps sending its last finger gesture, so a grip is kept. That memory lives in
  the classifier process: a classifier started anew during wrist extension sends rest. In
  scenario `launch-wrist-respawn` the held grip was then released: the target changed from
  hand close to rest at the new classifier's command 8, about 0.6 s after it became the
  producer. The first commands are spent on the recovery to `ACTIVE`; `releaseStreak` counts
  only once the supervisor is `ACTIVE` again. The release is recorded by the scenario, not
  prevented.
- The demo replay is a curated sequence of trials, not continuous EMG (below). Each join
  between trials makes the pipeline leave `ACTIVE` for about 0.3 s.
- The first window a classifier sends after it was kept off its CPU for 2 s is about 2 s old.
  The supervisor refuses its command as expired (`receiptMaxAgeMs`, 100 ms); the classifier
  still sends it.
- A source receipt shows that a fresh window was available to the classifier, never that the
  command was computed from it.
- Fault `dropout` is not built. The page has buttons for kill, freeze, flood (CPU load), noise
  and flatline; `rogue` exists as a `faultctl` word only.

**The supervisor and the pipeline**

- Refused event requests are not throttled: each costs the supervisor one event-ring entry and
  one log line, so the log grows without bound under such a flood. Measured with an outside
  flooder at rising rates: the event record stayed whole up to 1500 refused requests a second;
  2% of the entries were lost at 2000, 51% at 4000, 94% at about 36000 (back to back). No run
  failed at any rate. See [docs/qemu-timing.md](docs/qemu-timing.md), "Event-request flood at
  rising rates".
- No kernel trace was taken under the event-request flood; what the kernel did there was not
  examined. The kernel was traced under the CPU load only.
- Two 32-bit counters wrap in a very long run, and neither wrap is repaired or tested.
  `ForceReply.generation` wraps after 2^32 steps of one run: about 226 days at the nominal 220
  steps a second, about 33 h if a producer sent 36052 commands a second the whole time (an
  assumed rate: the one the flood reached with refused requests). After it hand-sim refuses
  every later reply of that run and keeps its last targets and force limit. The event ring's
  sequence number wraps after 2^32 entries in one run: about 33 h at 36052 refused requests a
  second; after it the page's event list would be wrong, the run control is not affected. A
  restart starts both counts again. Details:
  [docs/correspondence.md](docs/correspondence.md), items 2f and 2g.
- emg-resmgr's registration of a window with the supervisor has no time limit. While the
  supervisor does not answer, readers of `/dev/emg` are held.
- The launcher's record of started children is refused as a bad record above 64 lines. That is
  about 30 classifier respawns of one launcher. If such a launcher is then killed, the next
  launcher's cleanup finds nothing to end and the orphaned pipeline stays. A launcher that
  stops normally empties the record.
- A launcher killed during a classifier freeze leaves the classifier stopped until the next
  launcher's cleanup; a killed launcher leaves a running CPU load or rogue to end by itself.
- Security policy: one type's denials are shown (the classifier's, scenario `policy-denied`);
  the launcher answers a fault or restart request only to a caller of `faultctl`'s own type,
  but any untyped root process in the guest can take that type or start `faultctl`, so it can
  still ask. The full list is in [docs/security.md](docs/security.md), "Not shown,
  and limits".

**The QEMU setup, the bridge and the page**

- The guest can stand still when the host is short of memory (seen: 214 ms on both virtual
  CPUs, up to 439 ms on one). That is longer than `forceMaxAgeMs` and fails the run. Such a
  run is kept, called a stall and run again; it never counts as a pass.
- The guest's clock and the host's move against each other: arrival time minus the guest's
  stamp moved by up to 234 ms within a 120 s run without a flood, and by seconds in the
  highest flood steps. The cause was not examined. The bridge's "late" figure for event lines
  contains this movement.
- No timing figure includes the bridge or the browser.
- Two host-side time limits are not measured values and are marked `PROVISIONAL` in the code:
  `FAULT_COMMAND_LIMIT_S` 5.0 s (`host/bridge.py`: how long the bridge waits for the answer to
  a fault request) and `RESTART_WAIT_MS` 6000 ms (`host/dashboard.html`: how long the page
  waits for a new run after a restart was sent).
- Paste the address that `make run` prints into the browser. A click on it in the VS Code
  terminal may open a forwarded port instead, and that page shows no data.

## Not claimed

- No agreement with the model for a demo or dashboard run (`make run`): such a run keeps no
  step log.
- No agreement for any audit run beyond the named ones, or beyond the length of its log.
- The kernel's order of delivery for the two captured scenarios only, and only order: nothing
  about timing.
- Nothing about hardware timing, worst-case execution time or a deadline in milliseconds. The
  proofs count ticks; that a tick comes every 10 ms is the timer's and the scheduler's job and
  is measured in a QEMU guest only ([docs/qemu-timing.md](docs/qemu-timing.md)).
- Nothing about a real hand, a real grip or a real user: not after a restart, not in a safe
  mode, not at any time. The force the proofs bound is the limit the supervisor commands, not
  a force a hand applies.
- Nothing about the supervisor's wrapper, the launcher, emg-resmgr or hand-sim being proved:
  they are tested, by host tests and the scenarios.
- Classifier accuracy only as far as the evaluation reports go
  ([docs/ml-evaluation.md](docs/ml-evaluation.md),
  [docs/ml-final-evaluation.md](docs/ml-final-evaluation.md)): one model per person on GRABMyo
  windows. Final evaluation on session 3, run once: accuracy 0.774 when trained on session 1,
  per person from 0.495 to 0.964. The exported weights the demo runs (participant 18) reach
  0.838 on that participant's session 3, with pinch recall 0.532; that figure is from a NumPy
  forward pass, and the guest's classifier is shown to give the same scores as Python on the
  demo replay's windows and two noise files only (`parity` above). No claim about other people, electrodes, days or live EMG.
- That the security policy is complete or minimal.

## Demo replay data

The demo replays `data/sample/replay_p18.emg`, four GRABMyo trials (rest, hand open, hand close,
rest) spliced end to end and looped: participant 18 was chosen because its session 1 → session 2
accuracy was the highest (0.992), and the file is a curated sequence, not naturally continuous
EMG (see [data/sample/README.md](data/sample/README.md)). A second file,
`data/sample/replay_p18_wrist.emg`, has a wrist-extension trial after hand close; the target
scenario `launch-wrist-respawn` plays it, and the demo does when it is named:
`make run EMG=data/sample/replay_p18_wrist.emg` (any replay file with its `.joins` file beside
it). `make run` alone plays the four-trial file.

## Target

- QNX SDP 8.0 (QNX Everywhere), QEMU x86_64, 2 virtual CPUs
- Toolchain: `qcc` from SDP 8.0; target code builds with `-std=gnu++20`
- Lean 4 for the model and the proofs (version pinned in `lean/lean-toolchain`)

## Licence

Apache-2.0. Sample data derived from GRABMyo (CC BY 4.0); see [NOTICE](NOTICE).
