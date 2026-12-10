#!/usr/bin/env python3
"""Read from a kernel trace of `starve-emg-trace` what happens to emg-resmgr's one thread
when its timer pulse is queued while the thread waits at the reader's priority under the
CPU load (docs/trace.md, "The lift under the load"; docs/scheduling.md).

    tests/trace_lift.py <printout> <pids file> [--watch <watch file>]

    <printout>    the capture, printed by traceprinter (format: docs/trace.md)
    <pids file>   <program> <pid> <anything>: emg-resmgr, emg_reader, cpu-load are needed
    <watch file>  the scenario's watcher samples: S <cyclesBefore> <cyclesAfter> <state> <priority>

Everything is taken in capture order and counted inside the load window: from the first to
the last `THREAD :THRUNNING` of the load's pid. Events used:

    THREAD :<state> pid:<emg-resmgr> tid:1 priority:<p>   the thread's state and priority
    THREAD :<state> pid:<load> ...                        the load's thread
    COMM :SND_MESSAGE ... pid:<emg-resmgr>                a send to emg-resmgr's channel; the
                                                          sender is the thread running on that CPU
    COMM :SND_PULSE_EXE ... pid:<emg-resmgr>              a pulse is queued on its channel
    KER_EXIT :MSG_RECEIVEV with rcvid and info->pid       what the thread received, and from whom

Rules (the words are docs/trace.md's):

  * a wait at 9: the thread is READY or RUNNING at priority 9 after a send of the reader;
    it lasts until the thread's next state or priority;
  * a case: a pulse is queued on emg-resmgr's channel during a wait at 9;
  * LIFTED: the thread's next THRUNNING is at priority 30 and the load's thread is alive
    and READY at that moment (it was taken off the CPU, it did not give it up);
    NOT LIFTED: the thread's next THRUNNING is at priority 9;
    UNCLEAR: anything else, with the capture line and the reason.

Prints one line

    trace-lift cases=<n> lifted=<n> not_lifted=<n> unclear=<n> pulses_while_receive_blocked=<n> held_reads=<n> lost_buffers=0

then the capture lines of the first case of each kind, how many reads of the reader the
thread received at which priority, how often it ran at 9, in how many LIFTED cases the load's
thread ran again before the thread blocked in its next receive, and the watcher cross-check: every
watcher sample READY at 9 inside the window must overlap a wait at 9 of the trace (the
watcher's ClockCycles() values are the trace's clock). A disagreement is printed, not
repaired.

`trace-lift NOT CHECKED: <why>` and exit 1 on: a lost trace buffer or a DROPPED event
anywhere in the capture, a pid missing from the pids file or from the capture, no case at
all. It never guesses. Exit 0 otherwise, whatever the classes are: the classes are the
result. No timing is taken from the trace. QEMU guest only.
"""
import re
import sys

READ_PRIORITY = 9     # the reader of arm B: one below the classifier (fixtures/scenario.cpp)
PULSE_PRIORITY = 30   # emg-resmgr's timer pulse (common/sched.h)
MAX_SHOWN = 5

EVENT = re.compile(r"^t:0x([0-9a-f]+) CPU:(\d+) (\S+)\s+:(\S+)\s*(.*)$")
FIELD = re.compile(r"^\s+(\S+?):(.*)$")
THREAD = re.compile(r"pid:(\d+) tid:(\d+)(?: priority:(\d+))?")


class NotChecked(Exception):
    pass


def read_pids(path):
    pids = {}
    with open(path) as fh:
        for line in fh:
            parts = line.split()
            if len(parts) >= 2 and parts[1].lstrip("-").isdigit():
                pids[parts[0]] = int(parts[1])
    for name in ("emg-resmgr", "emg_reader", "cpu-load"):
        if pids.get(name, -1) <= 0:
            raise NotChecked(f"no pid of {name} in {path}")
    return pids


def read_events(path, emg, load):
    """The events the rules need, in capture order, as tuples; and the lost-buffer count."""
    events, lost = [], 0
    last_buffer, running = {}, {}
    receive = None  # [line, t, fields] while the continuation lines of emg-resmgr's receive are read
    seen = set()

    def close():
        nonlocal receive
        if receive is not None:
            n, t, fields = receive
            receive = None
            rcvid, sender = fields.get("rcvid"), fields.get("info->pid", "")
            if rcvid is None:
                raise NotChecked(f"capture line {n}: receive without rcvid")
            events.append(("receive", n, t, int(rcvid, 16), int(sender) if sender.isdigit() else -1))

    with open(path, errors="replace") as fh:
        for n, line in enumerate(fh, 1):
            m = EVENT.match(line)
            if m is None:
                if receive is not None:
                    fm = FIELD.match(line)
                    if fm is not None:
                        receive[2].setdefault(fm.group(1), fm.group(2).strip())
                continue
            close()
            t, cpu, cls, event, rest = int(m.group(1), 16), m.group(2), m.group(3), m.group(4), m.group(5)
            if cls == "CONTROL":
                if event == "BUFFER":
                    seq = re.search(r"sequence = (\d+)", rest)
                    if seq is None:
                        raise NotChecked(f"capture line {n}: buffer header without a sequence number")
                    seq = int(seq.group(1))
                    if cpu in last_buffer and seq != last_buffer[cpu] + 1:
                        lost += 1
                    last_buffer[cpu] = seq
                elif event == "DROPPED":
                    lost += 1
            elif cls == "THREAD":
                tm = THREAD.search(rest)
                if tm is None:
                    continue
                pid, tid = int(tm.group(1)), int(tm.group(2))
                priority = int(tm.group(3)) if tm.group(3) is not None else -1
                if event == "THRUNNING":
                    running[cpu] = (pid, tid)
                if pid == emg and tid == 1:
                    seen.add(emg)
                    events.append(("emg", n, t, event, priority))
                elif pid == load:
                    seen.add(load)
                    events.append(("load", n, t, event, priority))
            elif cls == "COMM" and re.search(rf"pid:{emg}\b", rest):
                if event == "SND_PULSE_EXE":
                    events.append(("pulse", n, t, 0, 0))
                elif event == "SND_MESSAGE":
                    events.append(("send", n, t, running.get(cpu, (-1, -1))[0], 0))
            elif cls == "KER_EXIT" and event.startswith("MSG_RECEIVEV") and running.get(cpu) == (emg, 1):
                receive = [n, t, {}]
        close()
    if not last_buffer:
        raise NotChecked("no trace buffer header in the printout")
    for pid, name in ((emg, "emg-resmgr"), (load, "cpu-load")):
        if pid not in seen:
            raise NotChecked(f"no thread event of {name} (pid {pid}) in the capture")
    return events, lost


def analyse(events, reader):
    runs = [e for e in events if e[0] == "load" and e[3] == "THRUNNING"]
    if not runs:
        raise NotChecked("the load's thread never runs in the capture")
    first, last = runs[0][1], runs[-1][1]
    r = {
        "cases": 0, "lifted": 0, "not_lifted": 0, "unclear": 0, "receive_blocked": 0, "other_pulses": 0,
        "held": 0, "firsts": {}, "unclear_why": [], "read_at": {}, "ran_at_9": 0, "waits": [],
        "window": (runs[0][2], runs[-1][2]), "before_state": 0, "load_ran_before_block": 0,
    }
    state, priority = None, -1
    load_state = None
    sender = -1          # who sent the latest message to emg-resmgr's channel
    wait_from = None     # t at which the present wait at 9 began
    case = None          # {"pulse": line, "ready": line or None} while a case is open
    serving = False      # after a LIFTED case, until the thread blocks in its receive again

    def settle(kind, n, why=""):
        nonlocal case
        r[kind] += 1
        entry = dict(case, at=n)
        r["firsts"].setdefault(kind, entry)
        if kind == "unclear":
            r["unclear_why"].append(f"pulse at capture line {case['pulse']}: {why} (capture line {n})")
        case = None

    for kind, n, t, a, b in events:
        inside = first <= n <= last
        if kind == "load":
            load_state = a
            if serving and a == "THRUNNING":
                r["load_ran_before_block"] += 1
                serving = False
        elif kind == "send":
            sender = a
        elif kind == "receive":
            if inside and a != 0 and b == reader:
                r["read_at"][priority] = r["read_at"].get(priority, 0) + 1
        elif kind == "pulse":
            if not inside:
                continue
            if state is None:
                r["before_state"] += 1
            elif state in ("THREADY", "THRUNNING") and priority == READ_PRIORITY:
                if case is not None:
                    settle("unclear", n, "a second pulse was queued before the thread ran")
                r["cases"] += 1
                case = {"pulse": n, "ready": None}
                if sender != reader:
                    settle("unclear", n, f"the wait at {READ_PRIORITY} does not follow a send of the reader (sender pid {sender})")
            elif state == "THRECEIVE":
                r["receive_blocked"] += 1
            else:
                r["other_pulses"] += 1
        elif kind == "emg":
            waiting = state in ("THREADY", "THRUNNING") and priority == READ_PRIORITY
            now = a in ("THREADY", "THRUNNING") and b == READ_PRIORITY
            if now and not waiting:
                wait_from = t
                if inside and sender == reader:
                    r["held"] += 1
            if waiting and not now and wait_from is not None:
                r["waits"].append((wait_from, t))
                wait_from = None
            if inside and a == "THRUNNING" and b == READ_PRIORITY:
                r["ran_at_9"] += 1
            if case is not None:
                if a == "THREADY" and b == PULSE_PRIORITY and case["ready"] is None:
                    case["ready"] = n
                elif a == "THRUNNING" and b == PULSE_PRIORITY:
                    if load_state == "THREADY":
                        settle("lifted", n)
                        serving = True
                    else:
                        settle("unclear", n, f"the thread ran at {PULSE_PRIORITY} while the load's thread was {load_state}")
                elif a == "THRUNNING" and b == READ_PRIORITY:
                    settle("not_lifted", n)
                else:
                    settle("unclear", n, f"the thread's next event was {a} at priority {b}")
            if a == "THRECEIVE":
                serving = False
            state, priority = a, b
    if case is not None:
        settle("unclear", last, "the capture ends before the thread runs")
    if wait_from is not None:
        r["waits"].append((wait_from, events[-1][2]))
    return r


def cross_check(path, r):
    """Watcher samples READY at 9 inside the window against the trace's waits at 9."""
    begin, end = r["window"]
    inside = agree = 0
    apart = []
    with open(path) as fh:
        for line in fh:
            p = line.split()
            if len(p) != 5 or p[0] != "S":
                continue
            before, after = int(p[1]), int(p[2])
            if before < begin or after > end or p[3] != "READY" or int(p[4]) != READ_PRIORITY:
                continue
            inside += 1
            if any(a <= after and before <= b for a, b in r["waits"]):
                agree += 1
            else:
                apart.append(f"0x{before:x}..0x{after:x}")
    return inside, agree, apart


def main(argv):
    watch = None
    if "--watch" in argv:
        at = argv.index("--watch")
        watch = argv[at + 1]
        argv = argv[:at] + argv[at + 2:]
    if len(argv) != 3:
        print(__doc__.split("\n\n")[1], file=sys.stderr)
        return 2
    try:
        pids = read_pids(argv[2])
        events, lost = read_events(argv[1], pids["emg-resmgr"], pids["cpu-load"])
        if lost:
            raise NotChecked(f"{lost} lost trace buffer(s) or DROPPED event(s) in the capture")
        r = analyse(events, pids["emg_reader"])
        if r["cases"] == 0:
            raise NotChecked(f"no pulse was queued during a wait at {READ_PRIORITY} inside the load window "
                             f"({r['held']} wait(s), {r['receive_blocked']} pulse(s) while receive-blocked)")
    except NotChecked as e:
        print(f"trace-lift NOT CHECKED: {e}")
        return 1
    except OSError as e:
        print(f"trace-lift NOT CHECKED: {e}")
        return 1
    print(f"trace-lift cases={r['cases']} lifted={r['lifted']} not_lifted={r['not_lifted']} unclear={r['unclear']} "
          f"pulses_while_receive_blocked={r['receive_blocked']} held_reads={r['held']} lost_buffers=0")
    for kind, label in (("lifted", "LIFTED"), ("not_lifted", "NOT LIFTED"), ("unclear", "UNCLEAR")):
        c = r["firsts"].get(kind)
        if c is not None:
            ready = f", ready at {PULSE_PRIORITY} at line {c['ready']}" if c["ready"] else ""
            print(f"  first {label}: pulse queued at capture line {c['pulse']}{ready}, settled at line {c['at']}")
    for why in r["unclear_why"][:MAX_SHOWN]:
        print(f"  UNCLEAR: {why}")
    reads = ", ".join(f"{n} at priority {p}" for p, n in sorted(r["read_at"].items())) or "none"
    print(f"  reads of the reader received by the thread in the window: {reads}; the thread ran at {READ_PRIORITY}: {r['ran_at_9']} time(s); "
          f"pulses in any other state: {r['other_pulses']}, before the thread's first event: {r['before_state']}")
    print(f"  LIFTED cases in which the load's thread ran again before the thread blocked in its receive: {r['load_ran_before_block']}")
    if watch is not None:
        try:
            inside, agree, apart = cross_check(watch, r)
        except (OSError, ValueError) as e:
            print(f"  watcher cross-check: not made: {e}")
        else:
            print(f"  watcher cross-check: {inside} sample(s) READY at {READ_PRIORITY} in the window, {agree} inside a wait at {READ_PRIORITY} of the trace, "
                  f"{len(apart)} not" + (": " + ", ".join(apart[:MAX_SHOWN]) if apart else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
