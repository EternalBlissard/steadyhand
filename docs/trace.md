# Kernel-trace order check

The supervisor writes its own step log, so the log cannot prove its own order. For one
scenario, `trace-order`, the kernel's own record of what was delivered to the supervisor's
channel, and in which order, is compared with the log on the host (`tests/check_order.py`).

Everything here was observed in the QEMU guest (QNX 8.0.0, `procnto-smp-instr`, 2 virtual
CPUs) on a laptop. Nothing is a hardware figure, and no timing claim is made from the trace.

## Capture and print

In the guest, started and stopped by `fixtures/scenario.cpp` around the scenario:

    tracelogger -w -n 0 -f <out>/trace-order.kev     # wide events, until stopped
    kill -TERM <tracelogger pid>                     # flushes and exits 0

`-w` (wide events) is needed: only wide events carry the sender's pid and the first bytes
of the message. The capture begins before the supervisor is started and ends after it has
exited.

On the host, by `qnx/run-scenarios.sh`, with the SDP's own tool:

    traceprinter -f build/qnx/run/<selection>/trace-order.kev > .../trace-order.kev.txt

The capture and its printout stay under `build/`. They are not committed, not as a test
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
sample that its sender recorded as answered `run`, and before the next restart request.

| Receive | Step-log line | Elsewhere |
|---|---|---|
| Tick pulse, run on | one kind-0 line | |
| Tick pulse, no run | none | |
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

Not in the table because the captured scenario has none: a force sample answered `failed`,
a tick on which a run fails, a malformed command (kind 2). The script refuses a capture
that contains a `failed` answer instead of guessing.

A fixture's last send may have no answer in its record (it was killed). If the kernel shows
that send was received, it is judged by the same table.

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

## The mapping capture (2026-11-24)

Before the script was written, `kill-empty` was captured by hand (`tracelogger -w -n 0 -s 6`)
and printed on the host. The supervisor's pid had 346 `REC_MESSAGE` and 81 `REC_PULSE`
events, and 427 `MSG_RECEIVEV` exits while it was running: the same number. The pulses
were 77 with code `0x01` and 4 with `0xdf`; the trace tells them apart, gives the sender's
pid for messages, and the buffer numbers had no gap.

## What the check shows, and what it does not

For the one captured run of `trace-order`: the log has one line for every delivery that
should make one and none besides, in the kernel's order across all senders and the tick,
with the same sequence and sample numbers, and `R` exactly at each run start; the refused
deliveries are the transcript's `REFUSED` lines, by pid and in order.

It does not show:

- any other scenario; the claim is limited to this one;
- a failure inside a run: the tick on which a run fails is not covered;
- malformed commands;
- that the log's *contents* are right (the Lean replay and `check_senders.py` cover that);
- anything about timing, or about hardware. This is a QEMU guest.

`qnx/run-scenarios.sh` also damages copies of the log three ways (one tick line deleted, two
adjacent lines of different kinds swapped, the last ten lines cut) and requires the check to
fail each time.

## Guest notes

- Write captures to the scenario's output directory only for short scenarios. The guest's
  `/data` holds 64 MB; a capture of a few seconds under load can fill it.
- After a large file is deleted there, `df` shows the space only after `sync`.
