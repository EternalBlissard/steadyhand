# Kernel-trace order check

The supervisor writes its own step log, so the log cannot prove its own order. For two
scenarios, `trace-order` and `trace-order-fail` (a run that fails on a tick for stale
force), the kernel's own record of what was delivered to the supervisor's channel, and in
which order, is compared with the log on the host (`tests/check_order.py`).

Everything here was observed in the QEMU guest (QNX 8.0.0, `procnto-smp-instr`, 2 virtual
CPUs) on a laptop. Nothing is a hardware figure, and no timing claim is made from the trace.

## Capture and print

In the guest, started and stopped by `fixtures/scenario.cpp` around the scenario:

    tracelogger -w -n 0 -f <out>/<scenario>.kev      # wide events, until stopped
    kill -TERM <tracelogger pid>                     # flushes and exits 0

`-w` (wide events) is needed: only wide events carry the sender's pid and the first bytes
of the message. The capture begins before the supervisor is started and ends after it has
exited.

On the host, by `qnx/run-scenarios.sh`, with the SDP's own tool:

    traceprinter -f build/qnx/run/<selection>/<scenario>.kev > .../<scenario>.kev.txt

The captures and their printouts stay under `build/`. They are not committed, not as a test
fixture either; `tests/test_check_order.py` uses small hand-written inputs in this format.

## Which kernel event is "received on the supervisor's channel"

The receive side, not the send side: the return of the supervisor's `MsgReceive`.

    t:0xd46e6f7a565f CPU:00 KER_EXIT        :MSG_RECEIVEV/14
                         rcvid:0x0000001a
                       rmsg[0]:"" (0x00040116 0x00004000 0x00000005)
                     info->pid:35463194

A `KER_EXIT MSG_RECEIVEV` line does not name the thread that returns. The script follows
`THREAD :THRUNNING pid:<n>` per CPU and takes the exits that happen while the supervisor's
pid is the running one on that CPU. As a cross-check, their number must equal the number of
`COMM :REC_MESSAGE` and `COMM :REC_PULSE` events that carry the supervisor's pid (in these
two events `pid:` is the owner of the channel, not the sender). The supervisor has one
thread and one receive call, so the order of these exits is the order in which it took its
inputs. Send-side events (`SND_MESSAGE`, `SND_PULSE_EXE`) are not used: a send says when a
sender queued, not when the supervisor received.

Fields used:

| Field | Meaning |
|---|---|
| `rcvid` | `0x00000000`: a pulse. Anything else: a message. |
| `rmsg[0]`, first word | Messages: low 16 bits are the message type (`common/messages.h`; `0x0100` is `_IO_CONNECT` from `name_open`). |
| `rmsg[0]`, second word | Pulses: low byte is the pulse code. `0x01` is the tick (`kTickPulse`), `0xdf` is `_PULSE_CODE_DISCONNECT`. |
| `info->pid` | Messages: the sender's pid. For a pulse the field is left over from an earlier message and is ignored. |
| `t:` | Must not go backwards from one receive to the next. |

What each message was beyond its type comes from the sender's own record, never from the
supervisor: the k-th receive from a pid is that process's k-th send. Fixtures write
`<name>.<role>.<n>.sent`; the launcher writes `<name>.requests` (running number, type, and
role and pid for an authorize) before each send; `<name>.pids` names the processes.
The supervisor never annotates the trace.

## Mapping from kernel events to log lines

This describes what `supervisor/wrapper.cpp` does today. "Run on" means: after a force
sample that its sender recorded as answered `run`, and before the next restart request or
the tick on which the run fails, whichever comes first.

| Receive | Step-log line | Elsewhere |
|---|---|---|
| Tick pulse, run on | one kind-0 line | |
| Tick pulse, no run | none | |
| Tick pulse on which the run fails | **none** | `RUN n FAILED` on stdout |
| Tick pulse or command after it, until a restart | none | |
| Disconnect pulse | none | |
| `_IO_CONNECT` (any sender) | none | |
| Force sample answered `run`, no run on | `R`, then one kind-3 line with its sample number | `RUN n started` on stdout |
| Force sample answered `run`, run on | one kind-3 line with its sample number | |
| Force sample answered `waiting` | none | |
| Command answered `run` | one kind-1 line with its sequence number | |
| Command answered `norun` | none | |
| Command or force sample answered `refused` | none | one `REFUSED … from pid <n>` line on stdout |
| Authorize, producer, run on | **one kind-4 line** (replace-session) | |
| Authorize, producer, no run | none | |
| Authorize, force source | none | |
| Restart | none; ends the run | |
| Status | none | |
| Event read | none | |
| Quit | none | |

The authorize row differs from the decision record's summary, which lists authorize among
the requests without a step line. The code feeds a replace-session input when a producer is
authorized during a run, and the table follows the code.

Not in the table because the captured scenarios have none: a force sample answered
`failed`, a run failed by a bad force sample, a malformed command (kind 2). The script
refuses a capture that contains a `failed` answer instead of guessing.

A fixture's last send may have no answer in its record (it was killed). If the kernel shows
that send was received, it is judged by the same table.

## The tick on which a run fails

On a tick with the last force sample older than `forceMaxAgeMs` the supervisor fails the
run and makes no step: that tick has no log line, later ticks have none, later commands are
answered `norun`, and the log ends with the last line before that tick. The supervisor
does not mark the tick in the trace, and the script may not find it by looking where the
log stops. It finds it from the kernel order and the senders' records alone:

- a producer command answered `norun` while a run is on, with no restart request before
  it, means the run failed;
- the failing tick is a tick pulse received after the last message answered `run` (any
  sender) and before that first `norun` command;
- exactly one tick pulse there: it is the failing tick. It gets no line, every tick before
  it keeps its line, and nothing after it gets a line until a restart;
- no tick pulse there, or more than one, or a force sample received between the two: the
  tick cannot be named. The script prints `kernel order NOT CHECKED: <n> ticks between ...`
  and fails. It never guesses.

The `stdout` line `RUN n FAILED` is the supervisor's own and is not used. For each run that
failed on a tick the script prints the receive number and capture line of the failing tick,
the number of tick pulses between the last force receive and it, that sample's number, and
how many commands after it were answered `norun`. The tick count is reported, not required,
and no timing is taken from the trace.

In `trace-order-fail` the producer sends every 5 ms, half the tick period, so that normally
one tick at most lies between two commands. A capture in which the guest delivers two ticks
between two commands around the failure is reported as NOT CHECKED and fails the check.

## Markers

The window is the whole step log. Marker 1 is the launcher's first status request, sent
before any fixture is started: no run can exist, so no log line precedes it. Marker 2 is
the launcher's quit request: the receive loop ends on it, so no log line follows it. Both
are found through `<name>.requests`. A capture without both receives fails the check, and
so does a fixture message outside them. No marker message type exists and the supervisor
is untouched.

## How buffer loss shows up

Each trace buffer starts with a per-CPU header that carries a running number:

    t:0xd46e6f3c9d20 CPU:00 CONTROL         :BUFFER             sequence = 24, num_events = 1008

A lost buffer is a gap in that number on one CPU. The kernel may also insert

    t:0xd48f24063a14 CPU:01 CONTROL         :DROPPED            dropped_events = 1558

and `tracelogger` prints `warning, dropped <n> kernel buffers` when it exits. The script
counts gaps and `DROPPED` events anywhere in the capture and fails on the first one; it
does not try to decide whether the loss was inside the window.

Loss was provoked once on purpose to see this (2026-11-24): `tracelogger -k 2 -b 6` during
`events-flood`, writing to the guest's disk, dropped 3972 buffers; the printout had 527 and
526 sequence gaps on the two CPUs and one `DROPPED` event. With the defaults the
`trace-order` capture (about 1.5 MB for half a second of guest time) lost none in any run.

## The failing capture (2026-12-10)

One capture of `trace-order-fail`, QEMU guest: 1.1 MB, printed as 69464 lines; 154 receives
inside the window, 47 log lines, 0 lost buffers, 1 run, which failed on a tick. The failing
tick was receive 120; 10 tick pulses lay between the last force receive (sample 9) and it;
18 commands after it were answered `norun`. It is the last of 20 runs of the scenario in a row
with nothing else working on the laptop: 20 agreed, 0 NOT CHECKED, 0 lost buffers, and the
count of tick pulses before the failing tick was 10 in every one. That count is what this
guest did in these runs, not a timing figure.

## The mapping capture (2026-11-24)

Before the script was written, `kill-empty` was captured by hand (`tracelogger -w -n 0 -s 6`)
and printed on the host. The supervisor's pid had 346 `REC_MESSAGE` and 81 `REC_PULSE`
events, and 427 `MSG_RECEIVEV` exits while it was running: the same number. The pulses
were 77 with code `0x01` and 4 with `0xdf`; the trace tells them apart, gives the sender's
pid for messages, and the buffer numbers had no gap.

## What the check shows, and what it does not

For the captured run of each of the two scenarios: the log has one line for every delivery
that should make one and none besides, in the kernel's order across all senders and the
tick, with the same sequence and sample numbers, and `R` exactly at each run start; the
refused deliveries are the transcript's `REFUSED` lines, by pid and in order.

For `trace-order-fail` in addition: the last force sample received, the tick on which the
run failed (it has no log line), and that no tick and no command received after it left a
log line; every such command was answered `norun` by its sender's record.

It does not show:

- any other scenario; the claim is limited to these two;
- a force sample answered `failed` (the force source continuing after the failure), or a
  run failed by a bad force sample;
- a failing tick that cannot be named by the rule above (reported as NOT CHECKED);
- malformed commands;
- that the log's *contents* are right (the Lean replay and `check_senders.py` cover that);
- anything about timing, or about hardware. This is a QEMU guest.

`qnx/run-scenarios.sh` also damages copies of each log three ways (one tick line deleted,
two adjacent lines of different kinds swapped, the last ten lines cut) and requires the
check to fail each time. For `trace-order-fail` two more: a tick line appended after the
last line (the log claims the failing tick was stepped) and a command line appended after
the last line (the log claims a command was accepted after the failure). Eight in all.

## The lift under the load (third use, 2026-12-10)

A different question, same tools: under the CPU load, what does the kernel do with
emg-resmgr's one thread when its 10 ms timer pulse (priority 30) is queued while the thread
waits at a reader's priority 9, below the load at 15 (`docs/scheduling.md`, "Kernel trace of
arm B")? Scenario `starve-emg-trace` is arm B of `make starve-emg` with one capture;
`make starve-trace` makes five valid runs of it; `tests/trace_lift.py` reads each printout.
Neither is part of `make check`. Order and priorities only: no timing is taken from the trace,
and the series' other figures are not comparable with the untraced series (tracing changes
the guest's load).

### Capture window

Not the whole load. `tracelogger` empties each CPU's kernel buffers with a thread of its own
bound to that CPU, at tracelogger's priority. Started at FIFO 10, its CPU 1 thread does not
run while the load at 15 has CPU 1, wherever tracelogger itself was started. CPU 1 then has
the kernel's 8 buffers of about 1000 events and no more until the load ends. A first trial
around the whole load (5.9 MB, 407762 printed lines) lost 5440 events on CPU 1: the second
half of the load. The load itself makes almost no events (its clock reads are not kernel
calls here: 534 lines for its pid in that trial, nearly all thread states).

The scenario therefore starts `tracelogger -w -n 0 -f /dev/shmem/starve-emg-trace.kev` at
FIFO 10 on CPU 0 300 ms after the load's start and sends it SIGTERM 600 ms after its file
appeared. It exits after the load, when its CPU 1 thread has run. Such a capture holds about
60 timer periods and 12 reads of the reader; the five captures of the series were 0.71 to
0.78 MB, 48236 to 52477 printed lines, 4 buffers on CPU 1, none lost.

The scenario also writes `starve-emg-trace.pids` (emg-resmgr, emg_reader, cpu-load,
classifier, tracelogger, scenario) and `starve-emg-trace.watch`: every sample of its watcher
thread with `ClockCycles()` before and after the request. `ClockCycles()` is the clock of the
trace's `t:` values in this guest.

### Events used

One read of the reader under the load, as printed (pids replaced by names, lines of other
CPUs and most `info->` fields left out):

    CPU:00 COMM   :SND_MESSAGE    rcvid:0x00000003 pid:<emg-resmgr>
    CPU:00 THREAD :THREPLY        pid:<reader> tid:1 priority:9 policy:1
    CPU:00 THREAD :THREADY        pid:<emg-resmgr> tid:1 priority:9 policy:1
      ... the load runs on CPU 1 ...
    CPU:01 THREAD :THREADY        pid:<load> tid:1 priority:15 policy:1
    CPU:01 SYSTEM :TIMER          pid:<emg-resmgr> tid:0 timer_id:0 ...
    CPU:01 COMM   :SND_PULSE_EXE  scoid:0x00010001 pid:<emg-resmgr>
    CPU:01 THREAD :THREADY        pid:<emg-resmgr> tid:1 priority:30 policy:1
    CPU:01 THREAD :THRUNNING      pid:<emg-resmgr> tid:1 priority:30 policy:1
    CPU:01 COMM   :REC_MESSAGE    rcvid:0x00000003 pid:<emg-resmgr>
    CPU:01 KER_EXIT :MSG_RECEIVEV/14
                         rcvid:0x00000003
                     info->pid:<reader>
                info->priority:9
    CPU:01 KER_CALL :MSG_RECEIVEV/14
    CPU:01 COMM   :REC_PULSE      scoid:0x00010001 pid:<emg-resmgr>
    CPU:01 KER_EXIT :MSG_RECEIVEV/14
                         rcvid:0x00000000
    CPU:01 KER_CALL :MSG_RECEIVEV/14
    CPU:01 THREAD :THRECEIVE      pid:<emg-resmgr> tid:1 priority:30 policy:1
    CPU:01 THREAD :THRUNNING      pid:<load> tid:1 priority:15 policy:1

- **The reader's send** is `COMM :SND_MESSAGE` with emg-resmgr's pid (the channel's owner);
  the sender is the thread running on that CPU. The receive-blocked thread becomes
  `THREADY` at 9 at once, on the reader's CPU. It has not received anything yet.
- **"The pulse arrives"** is `COMM :SND_PULSE_EXE` with emg-resmgr's pid, straight after the
  `SYSTEM :TIMER` event: the queueing itself is in the trace. The load's thread is `THREADY`
  before it, taken off the CPU by the clock interrupt's thread.
- **The lift** is the `THREADY` of emg-resmgr's thread at 30 that follows the queueing, and
  its `THRUNNING` at 30.
- **What it then receives** is the `KER_EXIT :MSG_RECEIVEV` blocks while it runs: the
  reader's message first (`rcvid` not 0, `info->pid` the reader), then the pulse (`rcvid` 0).

### Rules of `tests/trace_lift.py`

Counted inside the load window, from the first to the last `THRUNNING` of the load's pid:

1. **A wait at 9**: the thread is `THREADY` or `THRUNNING` at priority 9 after a send of
   the reader, until its next state or priority. (The task was written expecting "a read
   received at 9 and held"; the trace shows the thread waiting at 9 before the receive.)
2. **A case**: a pulse is queued on emg-resmgr's channel during a wait at 9.
3. **LIFTED**: the thread's next `THRUNNING` is at 30 while the load's thread is alive and
   `THREADY`. **NOT LIFTED**: its next `THRUNNING` is at 9. **UNCLEAR**: anything else (a
   second pulse first, the load's thread in another state, a wait at 9 after another
   sender, the capture's end), with the capture line.
4. One line per run: `trace-lift cases=<n> lifted=<n> not_lifted=<n> unclear=<n>
   pulses_while_receive_blocked=<n> held_reads=<n> lost_buffers=<n>` (`held_reads` are the
   waits at 9), the capture lines of the first case of each kind, at which priority the
   reader's reads were received, how often the thread ran at 9, and in how many LIFTED
   cases the load's thread ran again before the thread blocked in its receive.
5. A lost buffer or `DROPPED` event anywhere, a pid missing from the pids file or the
   capture, or no case: `trace-lift NOT CHECKED: <why>`, exit 1. In the series such a run
   is REFUSED, kept and listed.
6. Cross-check, printed and never repaired: every watcher sample READY at 9 inside the
   window must overlap a wait at 9 of the trace.

`tests/test_trace_lift.py` covers these on hand-written inputs.

### What it does not show

- Why the kernel does it, or that it always does: the result is a count of cases seen in a
  QEMU guest.
- The thread's priority between two thread-state events: the trace prints a priority only
  with a state. That the thread stayed above the load after receiving the reader's message
  is taken from the load's thread not running before the thread's next `THRECEIVE`.
- Anything outside the 600 ms window, arms A and C, the event flood, or any timing.

## Guest notes

- `tracelogger` has one thread per CPU for that CPU's buffers. A load above tracelogger's
  priority on a CPU stops that CPU's buffers from being emptied; after 8 full buffers the
  kernel drops events there.

- Write captures to the scenario's output directory only for short scenarios. The guest's
  `/data` holds 64 MB; a capture of a few seconds under load can fill it.
- After a large file is deleted there, `df` shows the space only after `sync`.
