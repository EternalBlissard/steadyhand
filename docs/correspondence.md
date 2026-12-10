# Model and code: what the replay covers, and what it does not

`lean/Steadyhand/Step.lean` is the model the proofs are about. `supervisor/step.cpp` is the
code that runs. Nothing proves that the two compute the same values. They are compared by
replaying traces: `lean/TraceGen.lean` runs the model and prints, for every step, the input
and the state and output the model gives; `tests/trace_replay.cpp` feeds the same inputs to
`step()` and compares the whole state and output after every step.

This file says how much of `step.cpp` that replay runs, how that is checked, and what lies
outside both the replay and the proofs. Every guest run mentioned here is a run in a QEMU
guest (QNX 8.0) on a laptop, never on hardware.

## The traces (10 December 2026)

- 42 directed traces and 40 random ones (fixed seeds), 82 in all, 294575 steps. The directed
  traces by themselves: 68545 steps.
- `make trace`: host `g++`, `-O2`. 0 mismatches.
- `make trace-qnx`: the same file through the QNX build (`q++`, `-O2`) in the guest. The
  guest's report must equal the host's line for line. Not part of `make check`. Directed
  traces 36 to 42 were added on 10 December and have not yet been replayed in the guest.

## What is checked about coverage

`make coverage` is part of `make test-host`, and so of `make check`. It fails on a gap.

1. Counts kept by the replay itself (`tests/trace_replay.cpp`, so also in the guest). The
   replay ends with status 1 when one of these is 0:
   - each of the 9 events;
   - each of the 8 mode changes the state machine can make; any other mode change fails too;
   - each of the 5 input kinds (tick, command, rejected, force, replaceSession);
   - each input kind in each of the 4 modes, the mode being the one before the step: 20
     pairs;
   - a tick that finds the command age already at `counterMax` (see "Limits", point 1).
2. Lines: every line of `supervisor/step.cpp` that `gcov` reports as executable ran at least
   once in a replay of the whole trace file. 193 lines.
3. Branches: every branch outcome `gcov -b` reports for `step.cpp` was taken at least once.
   104 outcomes.
4. Gaps under 2 and 3 are accepted only from `tests/step_coverage_allowed.txt` (below).
5. All of 1 to 4 a second time for the directed traces alone (`lake exe tracegen directed`,
   `build/trace-directed.txt`: the start of the whole file, without the random traces), so
   that nothing is left to the random traces only.

The checker is `tests/check_step_coverage.py`; its own tests are
`tests/test_check_step_coverage.py`. Result of the day, the same line for the whole file
and for the directed traces alone: `coverage: 193 lines, 104 branches, 14 allowed, 0 gaps`.

### What the coverage report says about itself

- Lines and branches are measured on a host `g++` 13 build at `-O0 --coverage`
  (`build/coverage/trace_replay`). That build also replays with 0 mismatches.
- The binary whose results are compared with the model is the `-O2` one. The QNX binary
  replays the same traces in the guest. No coverage is measured for either of them.
- "Branch" means a branch record of `gcov` at `-O0`. It is not MC/DC, and it is not a
  statement about the machine code of the `-O2` or QNX binaries.

### Limits of the measurement

1. `satSucc` (`n < counterMax ? n + 1 : counterMax`) has no branch record: `g++` compiles
   that conditional without a branch even at `-O0`, so `gcov` cannot tell whether a counter
   ever stayed at `counterMax`. It is the only condition in `step.cpp` without a record
   (checked by hand against the report of the day, not by the checker). The replay therefore
   counts that outcome itself, for the command age; the other three counters that use
   `satSucc` go through the same function. One directed trace reaches it (`counterMax + 10`
   ticks); no random trace does.
2. `case Mode::HoldSafe:` and `case Mode::RelaxSafe:` share one statement in `stepRejected`
   and in `stepReplace`, and `gcov` has one record for the pair. The 20 input-and-mode
   pairs show that both modes were seen for every input kind.
3. `approach` calls `std::min` and `std::max`. Their two outcomes each (step reaches the
   goal, or does not) are branches of the library header, not of `step.cpp`, and the checker
   does not look at them. In the report of the day all four were taken.
4. What depends on a single trace. For the whole file only the saturation trace (directed
   trace 30) is needed: with any other one of the 82 removed that check still passes,
   because the random traces run the same code. The random traces alone leave only the
   saturation count at 0. The directed traces alone leave no gap. Until 10 December they
   left nine, which only the random traces closed: six in the `gcov` report (poses 3 and 4
   as a target, 4 records; a recovery from `relaxSafe` that misses the command deadline, 2
   records) and three counts of the replay (`rejected` in `HOLD_SAFE` and in `RELAX_SAFE`,
   `replaceSession` in `HOLD_SAFE`). Directed traces 36 to 42 close them. In the check of
   the directed traces alone 12 of the 42 are each needed (4, 11, 16, 18, 19, 21, 30, 34,
   35, 40, 41, 42: removing one leaves a gap); each of the other 30 runs code that another
   directed trace runs as well. Measured on 10 December by removing one trace at a time,
   not by a test.

### The allowed gaps

`tests/step_coverage_allowed.txt`, 14 entries. An entry is matched by function name and
source text, never by line number, and must name exactly one gap; an entry that names
nothing, or two gaps, fails the check. A gap that some input can reach is closed with a
directed trace, never with an entry.

- 6 lines: the `return` after a `switch` that names every enumerator, in `limitFor`,
  `tickModes`, `stepValid`, `stepRejected`, `stepReplace` and `step`. Every `case` returns,
  so no input reaches the line.
- 6 branches: the outcome "no `case` matched" of those same six `switch` statements. There
  is no fifth `Mode` and no sixth `InputKind`; the replay refuses a trace line that names
  one.
- 2 branches: exception edges `g++` records for calls in `advanceJoints` and `step`. They
  belong to no condition in the source. `step.cpp` has no `throw` and allocates nothing.

No line or branch of `step.cpp` was found that an input could reach and the traces do not
run, and none whose result differs from the model's.

## What is outside the replay and the proofs

The replay and the proofs are about `step()`: one input, one state, one result. Everything
that decides which inputs `step()` gets, and when, is outside. So is everything that
happens to its output.

### 1. Wrapper

Files: `supervisor/wrapper.cpp`, `supervisor/run_control.cpp`, `supervisor/receipts.cpp`,
`supervisor/event_ring.cpp`.

Outside the replay and the proofs:

- Sender and session authentication: who may send a command or a force reading. Identity
  comes from the kernel's message information.
- The run-level FAILED latch and the run lifecycle (waiting, running, failed, restart).
  The latch is not a mode of the model: a failed run stops calling `step()`, and the mode
  stays what it was.
- Force freshness (`forceMaxAgeMs`), order, timestamp and range (`forceSensorMax`). A
  reading that fails one of them fails the run and never becomes an input.
- The order in which messages become inputs: one receive loop, inputs in the order
  `MsgReceive` returns them.
- Which message becomes which input kind, for example an authorized command of the wrong
  length becoming `rejected`.
- The event ring and the launcher's read-only requests.
- Source receipts. Built in the supervisor: the source session registers each window
  (`msg::Receipt`), the supervisor keeps at most `receiptCapacity` of them in a private
  registry (`supervisor/receipts.cpp`, the oldest evicted first, ids never reused), and a
  command is admitted only if it cites a registered, unused receipt whose window is at most
  `receiptMaxAgeMs` old and later than the last one cited (`supervisor/run_control.cpp`).
  A command that is not admitted becomes the input `rejected`, the same input as a
  malformed command; `step()` and the model did not change for it, so the figures of
  `make coverage` are the same. What `rejected` does in the model is the theorem
  `rejected_gives_nothing`; that the wrapper produces it for the right commands is not
  proved. Consequences of using the existing input: such a command does not use up its
  sequence number, and its line in the step log carries no sequence number.
  - Checked on the host only: `make receipts` (`tests/receipts_test.cpp`) for the registry,
    `make run-control` for every answer of the registration rule and of the admission rule,
    the order of their checks, the age at the limit and one above it, and when the registry
    is emptied.
  - Checked on the target by one scenario, `receipts` (`fixtures/scenario.cpp`), the only
    target run whose supervisor requires receipts. The scripted producer (`producer -R`)
    registers windows and cites them. Shown there, each answer read from the producer's own
    record by its place in the script: admission Admitted, Missing, Unknown (evicted; never
    issued; registered for an earlier session), Used, Expired and NotIncreasing; a command
    with a good receipt that `step()` rejects still consumes it; registrations not stored for
    a repeated hop number, a stamp in the future, a reader that is not the producer, a short
    message and no run; a process named in no role is refused for both messages; commands
    that cite no receipt, and their registrations, let the command deadline pass
    (HOLD_SAFE, streak 0). `tests/check_senders.py` matches every command that was not
    admitted to a `rejected` line of the step log, in order, and compares the supervisor's
    three closing counts with the records.
  - What `receipts` does not show: the producer there is one process named as producer and
    as source at once, so it registers the windows it then cites. Source and producer as two
    processes is the real pipeline, below. Admission
    Future and registration Exhausted cannot be provoked from outside and stay host-only.
    A registration has no line in the step log: registrations are compared as totals, not
    one by one. The reason a command was not admitted for is in the producer's record and
    the supervisor's first-occurrence lines, not in the step log.
  - The real pipeline. The launcher names emg-resmgr as the source right after its spawn
    and starts the supervisor without `-u`: every run it starts (`launch-*`, `make run`,
    the measure series) requires receipts, and its ready line says so. emg-resmgr (`-R`)
    registers a hop that completes a window for the open that reads it, before it hands that
    hop out, and puts the id into the hop's header (`emg::HopHeader::receiptId`, 0 for every
    other hop); the classifier cites the id of its window's newest hop as it is. Which hop
    completes a window is decided per open in `emg-resmgr/replay.cpp`
    (`emg::completesWindow`: four consecutive hops handed to that open, no overrun skip
    between them, none of the last three a segment start) and checked on the host by
    `make emg-replay`, against the rule written out on the list of hops handed out (warmup,
    sliding, join, wrap, rewind, overrun, two opens). The window is stamped with the hop's
    `completedNs`, set when the replay produced its last sample, not when it is registered.
    The reader's pid is the one the kernel gives for the read. The registration is sent by a
    worker thread of emg-resmgr, never by the thread that runs the replay's timer and
    answers reads; at most 8 reads wait for one (a resource bound, `kPendingMax` in
    `emg-resmgr/main.cpp`); with the list full, or on any answer but stored, the hop goes
    out with id 0. No time limit on a registration exists: none is decided.
  - Checked on the target in every `launch-*` scenario: `tests/check_senders.py` reads
    emg-resmgr's own record of its registrations (role `source`, written by the worker) and
    the classifiers' records, matches every command that was not admitted to a `rejected`
    line of the step log, and compares the supervisor's three closing counts with the
    records. Not checked there one by one: which registration belongs to which command
    (the `W` line of the classifier's record carries no receipt id).
  - The window held through a gap, required by two scenarios: in `launch-freeze-recover`
    (the launcher's freeze, 1000 ms) and `launch-starve` (the CPU load above the classifier,
    2000 ms) classifier 1's record must hold exactly one sent window older than
    `receiptMaxAgeMs`, at least the gap minus 100 ms old; its command must be answered
    Rejected with admission Expired; every other in-run answer must be Admitted; and the step
    log must hold exactly one `rejected` line, after the fallback with no command line
    between, with a mode after it that is neither ACTIVE nor RECOVERING, ACTIVE returning
    only after later command lines. In `launch-starve` that line's stamp must lie after the
    load's own end stamp, and the control load must show no old window and no `rejected`
    line. A run in which the classifier was stopped in the middle of a send has no such
    window and fails as not shown. Seen in seven runs (QEMU guest times): window ages of
    0.97 to 1.00 s after the freeze and 1.97 to 1.98 s after the load, the rejected line
    0.9 to 1.4 ms after the load's end.
  - A registration that fails, shown by the scenario `source-failures` (emg-resmgr `-R`,
    readers `emg_reader -i`, a supervisor that requires receipts): with no supervisor name,
    with a supervisor that refuses the registration (emg-resmgr not named as the source),
    with no run, and after the supervisor has ended (the send fails), a reader gets its
    hops on time, consecutive, with receipt id 0; with a run and the reader named as the
    producer the ids are nonzero and rising again.
  - A supervisor that does not answer, shown as built by the same scenario (SIGSTOP for
    600 ms, no run): no time limit is set on a registration, so the worker and every reader
    whose hop completes a window are held for as long as the supervisor is silent. With
    nine readers eight are held (the worker's list of `kPendingMax`) and one goes on with
    id 0; a place freed by a held reader that is killed is taken by the next read whose hop
    completes a window, so the reader that went on is then held too (seen, printed, not
    required). emg-resmgr answers the killed readers' reads and stays up. After the
    continue the held readers get the hop that waited, then a hop that counts the hops the
    ring lost meanwhile, then consecutive hops. The timer and the head go on throughout.
  - After a failed send emg-resmgr does not open the supervisor's name again: in the
    launcher's pipeline the end of the supervisor ends the pipeline, so it never meets a
    second supervisor. A limit, not exercised beyond the hops going on.
  - Not shown on the target: which of the eight held reads the worker was sending for; an
    unblock without a close (the reader fixture ends when it is killed); `Registered`
    results 2 to 6 through emg-resmgr (the scenario `receipts` shows them with the producer
    fixture); the measure series under a load with the expired command counted (T5if).
  - The other target runs start the supervisor with `-u` (receipts not required; its ready
    line and status reply say so): the scenario harness passes `-u` for the fixture
    scenarios for good, and in the `clf-*` scenarios emg-resmgr runs without `-R`, so the
    classifier cites id 0 there and admission is not exercised.
  - `receiptMaxAgeMs` (100) and `receiptCapacity` (16) are stand-ins, not measured.
  - A receipt shows that a fresh window was available to the producer. It does not show
    that the classifier computed its command from that window: the classifier is handed the
    id with the hop and may cite it for any command.
- Sequence numbers run out, as the header of `lean/Steadyhand/Bounds.lean` states: after a
  command with number 2^32 - 1 no later command of that session is valid, the supervisor
  falls back at the deadline, and only a session replacement restarts the numbers. No
  wrapper rule prevents or repairs this.

Why: the wrapper has state the model does not have (identities, run id, clock readings),
and it is not modelled.

Checks that exist: `make run-control` (`tests/run_control_test.cpp`), `make receipts`
(`tests/receipts_test.cpp`) and `make event-ring` (`tests/event_ring_test.cpp`) on the host. In the guest, `make scenarios`: the step log of
each audit run is replayed through the model (`lake exe tracecheck`), compared with what
the senders recorded (`tests/check_senders.py`), and for the scenario `trace-order` with the
kernel's own order of receives (`tests/check_order.py`, `docs/trace.md`). These are tests on
chosen scenarios, not proofs. No coverage is measured for the wrapper.

### 2. Timer

Outside: a tick is an input of the model. Nothing in the model or the proofs says that a
tick arrives every 10 ms, on time, or at all. Property 2 is a bound in ticks, not in
milliseconds.

Why: the model has no clock.

Checks that exist: `tests/check_ticks.py`, run by `make scenarios`, measures the spacing of
ticks in the step log of two scenarios in the QEMU guest. That is a measurement of those
runs. A general bound on tick lateness: not checked.

### 3. Plant

Files: `hand-sim/` (the simulated hand and its force source).

Outside: the model sees a force number in a `force` input and gives joint targets and a
force limit. It does not see the simulated hand, how the force reading comes about, or
whether the hand obeys the limit. Property 1 bounds the limit the supervisor commands, not
a force that is applied. The pose table in `step.cpp` (`pose`) is marked PROVISIONAL; the
model has the same table, so the two agree, but the table itself is not a claim about a
hand.

Why: the plant is a separate process and is not modelled.

Checks that exist: `make plant` (`tests/plant_test.cpp`) and `make telemetry` on the host,
for the simulator's own rules. That a real hand behaves like the simulator: not checked.

### 4. Compiler

Outside: agreement between model and code is tested on 82 traces per binary (host `g++`,
QNX `q++`; for the QNX binary see the note on `make trace-qnx` under "The traces"), not proved for all inputs. No claim is made about the compilers, the C++
library or the Lean toolchain. Coverage is measured on the host `-O0` build only.

Why: testing shows agreement on the inputs that were run.

Checks that exist: `make trace`, `make trace-qnx`, `make coverage`, and `lake exe
tracecheck` on the step logs of the guest scenarios. Equivalence of the compiled code and
the model: not checked.

### 5. Classifier

Files: `classifier/`.

Outside: the classifier is untrusted. The model takes a gesture number, a sequence number
and a confidence as given; whether the gesture is what the person intended is not a
question the model can ask. Two behaviours live in the classifier and nowhere in the model:
while it predicts wrist extension it keeps sending the last finger gesture
(`classifier/hold.h`); and a respawned classifier starts by sending rest, so a grip may be
released after `releaseStreak` such commands.

Why: the supervisor exists so that the classifier need not be trusted. The properties hold
for any sequence of commands.

Checks that exist: `make classifier` (`tests/classifier_test.cpp`), `make model-parity` and
`make model-parity-qnx` for the classifier's own arithmetic. The respawn during wrist
extension is a scenario in the guest, `launch-wrist-respawn` (in `make check`), on a second
replay file with one wrist-extension trial after hand close
(`data/sample/replay_p18_wrist.emg`). Checked there: the first classifier sends its wrist
windows (class 5) as gesture 2 and the supervisor stays ACTIVE with target 2; after a kill
inside the trial the respawned classifier's first window is class 5 sent as gesture 0, and so
is every wrist window after it; run 1 goes on and is ACTIVE again; and if the target then
changed to rest, at least `releaseStreak` commands of the new classifier came before. Only
recorded, not required: whether the grip is released, when, and after how many commands. As
seen on 2026-12-10 in the QEMU guest, three runs of three: the target went from 2 to rest at
the new classifier's command 8 (its first commands are spent on the recovery to ACTIVE), 568
to 573 ms after it became the producer, and the force was at or below `holdThreshold` about
0.1 s later. Not checked: a respawn in the first or last 0.5 s of the trial, other
participants, the page during the trial.
