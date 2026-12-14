#!/bin/bash
# Copy the first-loop programs into the running guest, run scenarios there, and bring
# the transcript, the supervisor's ordered logs and the fixtures' own records of what they sent
# back to build/qnx/run/<selection>/. The /dev/emg readers' records (*.hops) come back too and
# are checked by tests/check_emg_hops.py; the classifier's window records (*.windows) by
# tests/check_classifier.py and tests/check_classifier_windows.py. The logs are then replayed through the Lean model
# (lake exe tracecheck) and compared with the fixtures' records (tests/check_senders.py);
# tick spacing is measured for the flood scenario and one without a flood (tests/check_ticks.py).
# Scenarios trace-order and trace-order-fail also bring a kernel-trace capture each; it is
# printed here with the SDP's traceprinter and its order compared with the log
# (tests/check_order.py, docs/trace.md). Scenario starve-emg-trace brings a capture too; it is
# printed the same way and read by tests/trace_lift.py. The captures and their printouts stay
# under build/.
#
#   qnx/run-scenarios.sh [all|<scenario>|list]
#   qnx/run-scenarios.sh starve-emg      a measurement series, see below; not a check
#   qnx/run-scenarios.sh starve-trace    the traced series of arm b, see below; not a check
#
# Needs: `make qnx` done, guest running (qnx/run-guest.sh). Exit status is the scenario
# runner's: 0 only if every check passed.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE_DIR="${IMAGE_DIR:-$HOME/qnx-img}"
WHICH="${1:-all}"
# Not under root's home: the classifier runs under a user id of its own (docs/security.md) and
# the kernel resolves its program path with that id; /data/home/root lets no other user through.
GUEST_DIR=/data/steadyhand
OUT="$ROOT/build/qnx/run/$WHICH"   # one directory per selection, so a single-scenario run keeps the full run
SCP=(scp -q -P 2222 -i "$IMAGE_DIR/guest_key" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no
     -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)

# ---- `make starve-emg`: the EMG stream under classifier starvation, a measurement series ----
#
#   qnx/run-scenarios.sh starve-emg
#
# Not part of `make check`. Three arms (fixtures/scenario.cpp, starveEmg(); docs/scheduling.md):
# a  the pipeline as it is under `faultctl flood`; b  additionally a reader at FIFO 9 on CPU 0,
# so that emg-resmgr serves a read below the load; c  as b with the load at 9 (control).
# Environment: RUNS (valid runs wanted per arm, default 20), ATTEMPTS (at most, per arm,
# default 30), SWAP_LIMIT_MB (as qnx/measure.sh: a run is void above this much host swap used;
# default 1000, the standing rule since Dec 14, 500 before; another value is the owner's to give for a day).
# The guest is stopped and started first. The arms take turns (a, b, c, a, ...). Per run:
# `free -m` on the host, this script for the one scenario (records in the guest's /dev/shmem,
# the usual host checks of the records), `free -m` again. Verdict of a run:
#   VOID      a `free -m` reading had swap used above the limit or less than 1500 MB available;
#   REFUSED   the run could not be made, or a check of its records failed. Never repaired;
#   VALID     everything else.
# VOID and REFUSED runs are kept, listed, and in no figure. Output: build/measure/starve-emg/
# (<arm>/run<N>/, report.txt, report.md); an earlier series there is moved aside first. The
# report lists what was seen and chooses nothing. All times are QEMU guest times on a laptop.
#
# ---- `make starve-trace`: arm b under the kernel tracer ----
#
#   qnx/run-scenarios.sh starve-trace
#
# The same series with one arm, scenario starve-emg-trace (arm b with a kernel-trace capture
# of 600 ms inside the load, docs/trace.md "The lift under the load"). RUNS default 5,
# ATTEMPTS default 8, SWAP_LIMIT_MB and the verdicts as above. Per run the capture is printed
# on the host and read by tests/trace_lift.py (in the single-scenario part of this script); a
# `trace-lift NOT CHECKED` run is REFUSED. Output: build/measure/starve-trace/ (trace/run<N>/,
# report.txt, report.md: one row per run, the totals, one sentence). Its figures are not
# comparable with starve-emg's: tracing changes the guest's load. Order and priorities only.
if [ "$WHICH" = starve-emg ] || [ "$WHICH" = starve-trace ]; then
    if [ "$WHICH" = starve-emg ]; then ARMS="a b c"; RUNS="${RUNS:-20}"; ATTEMPTS="${ATTEMPTS:-30}"
    else ARMS="trace"; RUNS="${RUNS:-5}"; ATTEMPTS="${ATTEMPTS:-8}"; fi
    SWAP_LIMIT_MB="${SWAP_LIMIT_MB:-1000}"
    case "$SWAP_LIMIT_MB" in ''|*[!0-9]*) echo "$WHICH: SWAP_LIMIT_MB must be a whole number of MB" >&2; exit 2 ;; esac
    SERIES="$ROOT/build/measure/$WHICH"
    if [ -e "$SERIES" ]; then
        mv "$SERIES" "$SERIES-$(date -u -r "$SERIES" +%Y%m%dT%H%M%SZ)" || exit 1
    fi
    mkdir -p "$SERIES" || exit 1
    echo "$WHICH $RUNS valid runs per arm wanted, at most $ATTEMPTS attempts per arm; void above $SWAP_LIMIT_MB MB of host swap used; QEMU guest times on a laptop"
    "$ROOT/qnx/run-guest.sh" stop
    "$ROOT/qnx/check.sh" guest-up || exit 1
    {
        echo "# steadyhand measurement series: EMG stream under classifier starvation$([ "$WHICH" = starve-trace ] && echo ', arm B under the kernel tracer')"
        echo "# date:      $(date -u +%Y-%m-%dT%H:%M:%SZ)"
        echo "# revision:  $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet || echo ' (uncommitted changes)')"
        echo "# guest:     $("$ROOT/qnx/run-guest.sh" ssh uname -a)"
        echo "# qemu:      $(qemu-system-x86_64 --version | head -1), $([ -w /dev/kvm ] && echo KVM || echo TCG), 2 vCPU, 1G"
        echo "# host:      $(uname -sr)"
        echo "# void rule: host swap used above $SWAP_LIMIT_MB MB or less than 1500 MB available, at either reading"
        echo "# All times are QEMU guest times on a laptop, not hardware measurements."
    } > "$SERIES/series.txt"
    memory_ok() {  # <host.txt>: every Swap: line at or below the limit, every Mem: line with 1500 MB available
        awk -v limit="$SWAP_LIMIT_MB" '$2 == "Swap:" && $4 > limit { bad = 1 } $2 == "Mem:" && $8 < 1500 { bad = 1 } END { exit bad }' "$1"
    }
    for arm in $ARMS; do eval "valid_$arm=0; tried_$arm=0"; done
    while :; do
        progressed=0
        for arm in $ARMS; do
            eval "valid=\$valid_$arm; tried=\$tried_$arm"
            { [ "$valid" -ge "$RUNS" ] || [ "$tried" -ge "$ATTEMPTS" ]; } && continue
            progressed=1
            tried=$((tried + 1))
            RUN="$SERIES/$arm/run$tried"
            mkdir -p "$SERIES/$arm"
            before="$(free -m | sed -n 's/^\(Mem:\|Swap:\)/before \1/p')"
            "$0" "starve-emg-$arm" > "$SERIES/$arm/run$tried.log" 2>&1
            run_rc=$?
            mv "$ROOT/build/qnx/run/starve-emg-$arm" "$RUN" || exit 1
            mv "$SERIES/$arm/run$tried.log" "$RUN/run.log"
            {
                echo "run $tried"
                echo "arm $arm"
                echo "swap_limit_mb $SWAP_LIMIT_MB"
                echo "$before"
                free -m | sed -n 's/^\(Mem:\|Swap:\)/after \1/p'
                echo "checks_exit $run_rc"
            } > "$RUN/host.txt"
            if ! memory_ok "$RUN/host.txt"; then verdict=VOID
            elif [ "$run_rc" -ne 0 ] || ! grep -q "^starve-emg result arm=. made=1 " "$RUN/transcript.txt"; then verdict=REFUSED
            else verdict=VALID; valid=$((valid + 1)); fi
            echo "verdict $verdict" >> "$RUN/host.txt"
            echo "$WHICH arm $arm run $tried: $verdict"
            eval "valid_$arm=$valid; tried_$arm=$tried"
        done
        [ "$progressed" -eq 1 ] || break
    done
    if [ "$WHICH" = starve-trace ]; then
        python3 - "$SERIES" "$RUNS" > "$SERIES/report.txt" <<'PY'
import re, sys
from pathlib import Path
series, wanted = Path(sys.argv[1]), int(sys.argv[2])
head = (series / "series.txt").read_text().rstrip()
out, md = [head, ""], ["```\n" + head + "\n```\n"]
runs = sorted((series / "trace").glob("run*"), key=lambda p: int(p.name[3:])) if (series / "trace").is_dir() else []
KEYS = ["cases", "lifted", "not_lifted", "unclear", "pulses_while_receive_blocked", "held_reads", "lost_buffers"]
header = ["run", "verdict", "capture, bytes", "printed lines"] + KEYS + ["reads received at priority", "thread ran at 9", "watcher cross-check", "host memory, MB"]
rows, total, valid, apart = [], dict.fromkeys(KEYS, 0), 0, 0
for run in runs:
    host = (run / "host.txt").read_text()
    verdict = re.search(r"^verdict (\w+)", host, re.M).group(1)
    memory = "; ".join(" ".join(l.split()[:2] + l.split()[3:4] + l.split()[7:8]) for l in host.splitlines() if l.startswith(("before", "after")))
    text = (run / "transcript.txt").read_text()
    kev, printed = run / "starve-emg-trace.kev", run / "starve-emg-trace.kev.txt"
    size = str(kev.stat().st_size) if kev.exists() else "-"
    lines = str(sum(1 for _ in printed.open(errors="replace"))) if printed.exists() else "-"
    lift = re.search(r"^\s*trace-lift (cases=.*)$", text, re.M)
    refused = re.search(r"^\s*(trace-lift NOT CHECKED: .*)$", text, re.M)
    fields = dict(f.split("=", 1) for f in lift.group(1).split()) if lift else {}
    reads = re.search(r"received by the thread in the window: (.*?); the thread ran at 9: (\d+) time", text)
    cross = re.search(r"watcher cross-check: (.*)$", text, re.M)
    rows.append([run.name[3:], verdict + (f" ({refused.group(1)})" if refused else ""), size, lines] + [fields.get(k, "-") for k in KEYS] +
                [reads.group(1) if reads else "-", reads.group(2) if reads else "-", cross.group(1) if cross else "-", memory])
    if verdict == "VALID" and lift:
        valid += 1
        for k in KEYS:
            total[k] += int(fields[k])
        if cross and not re.search(r", 0 not$", cross.group(1)):
            apart += 1
out.append(f"arm B under the kernel tracer: {valid} valid run(s) of {len(runs)} made, {wanted} wanted")
for row in rows:
    out.append("")
    out.extend(f"  {h}: {c}" for h, c in zip(header, row))
md.append("| " + " | ".join(header) + " |")
md.append("|" + "---|" * len(header))
md.extend("| " + " | ".join(row) + " |" for row in rows)
totals = f"Totals over the {valid} valid run(s): " + ", ".join(f"{k} {total[k]}" for k in KEYS) + f"; runs whose watcher cross-check disagreed: {apart}."
complete = valid >= wanted
if not complete:
    sentence = f"Not shown: INCOMPLETE SERIES, {valid} valid run(s) of {wanted} wanted."
elif total["not_lifted"] > 0:
    sentence = (f"Not lifted in {total['not_lifted']} of {total['cases']} cases: the thread next ran at 9 "
                f"({total['lifted']} lifted, {total['unclear']} unclear).")
elif total["unclear"] > 0:
    sentence = f"Not shown: {total['unclear']} of {total['cases']} cases are unclear ({total['lifted']} lifted, none not lifted)."
elif total["cases"] < 20:
    sentence = f"Not shown: {total['cases']} cases, fewer than 20 (all lifted)."
else:
    sentence = (f"Lifted in every case seen: in {total['cases']} cases of {valid} valid runs the kernel made the thread ready at 30 when the "
                f"pulse was queued, and the thread next ran at 30 with the load's thread ready. Seen in a QEMU guest, not a claim of always.")
out += ["", totals, sentence, "Order and priorities only; no timing is taken from the trace. QEMU guest on a laptop."]
md += ["", totals, "", "**" + sentence + "**", "", "Order and priorities only; no timing is taken from the trace. QEMU guest on a laptop."]
print("\n".join(out))
(series / "report.md").write_text("\n".join(md) + "\n")
sys.exit(0 if complete else 1)
PY
        report=$?
        tail -n 4 "$SERIES/report.txt" | sed 's/^/starve-trace /'
        echo "starve-trace report: $SERIES/report.txt and $SERIES/report.md"
        exit "$report"
    fi
    python3 - "$SERIES" "$RUNS" > "$SERIES/report.txt" <<'PY'
import re, sys
from pathlib import Path
series, wanted = Path(sys.argv[1]), int(sys.argv[2])
NAMES = {"a": "A, pipeline as it is, load at 15", "b": "B, reader at 9 on CPU 0, load at 15", "c": "C, reader at 9 on CPU 0, load at 9 (control)"}
out, md, complete = [], [], True
head = (series / "series.txt").read_text().rstrip()
out.append(head); md.append("```\n" + head + "\n```\n")
rows = []
for arm in "abc":
    runs = sorted((series / arm).glob("run*"), key=lambda p: int(p.name[3:])) if (series / arm).is_dir() else []
    valid, listed = [], []
    for run in runs:
        host = (run / "host.txt").read_text()
        verdict = re.search(r"^verdict (\w+)", host, re.M).group(1)
        memory = "; ".join(line.strip() for line in host.splitlines() if line.startswith(("before", "after")))
        listed.append(f"  {arm}/{run.name}: {verdict}  {memory}")
        if verdict != "VALID":
            continue
        line = [l for l in (run / "transcript.txt").read_text().splitlines() if l.startswith("starve-emg result ")][-1]
        fields = dict(f.split("=", 1) for f in line.split()[2:])
        hops = [l for l in (run / "transcript.txt").read_text().splitlines() if l.strip().startswith("hops OK")]
        fields["hops_check"] = "ok" if hops else "none"
        valid.append(fields)
    if len(valid) < wanted:
        complete = False
    def most(key):
        values = [int(v[key]) for v in valid if int(v[key]) >= 0]
        return max(values) if values else "-"
    def total(key):
        values = [int(v[key]) for v in valid if int(v[key]) >= 0]
        return sum(values) if values else "-"
    def count(test):
        return sum(1 for v in valid if test(v))
    seen = {}
    for v in valid:
        for item in v["seen"].split(","):
            if ":" in item:
                key, n = item.rsplit(":", 1)
                seen[key] = seen.get(key, 0) + int(n)
    longest = most("ready_longest_us")
    at = sorted({v["ready_priority"] for v in valid if int(v["ready_longest_us"]) == longest and longest != "-" and int(v["ready_longest_us"]) > 0})
    row = [
        NAMES[arm], f"{len(valid)} of {len(runs)}",
        ", ".join(f"{k} {n}" for k, n in sorted(seen.items(), key=lambda kv: -kv[1])) or "-",
        f"{count(lambda v: int(v['ready_samples']) > 0)}",
        f"{longest}" + (f" at priority {'/'.join(at)}" if at else ""),
        f"{most('gap_max_in_load_us')}", f"{most('gap_max_outside_us')}",
        f"{total('reader_lost')} (most in one run {most('reader_lost')})",
        ("-" if arm == "a" else f"{count(lambda v: v['head_ok'] == '1' and v['hops_check'] == 'ok')} of {len(valid)}"),
        f"{count(lambda v: int(v['fallback_us']) >= 0)} of {len(valid)}",
        f"{count(lambda v: int(v['clf_overrun_lines']) > 0)} of {len(valid)}",
        f"{most('force_age_max_in_load_us')}", f"{count(lambda v: v['run_failed'] == '1')}",
    ]
    rows.append(row)
    out.append(f"\narm {NAMES[arm]}: {len(valid)} valid run(s) of {len(runs)} made, {wanted} wanted")
    out.extend(listed)
header = ["arm", "valid runs of runs made", "emg-resmgr thread 1 during the load: state@priority and samples (5 ms apart, all valid runs)",
          "runs with a READY sample", "longest READY row, us", "largest gap of completedNs, load, us", "the same outside the load, us",
          "hops lost to the reader", "hop numbers contiguous after the load and file positions right", "runs with fallback during the load",
          "runs with a classifier overrun line", "largest force age during the load, us", "runs Failed"]
out.append("\nPer arm, over its valid runs. QEMU guest times on a laptop.")
for row in rows:
    out.append("")
    out.extend(f"  {h}: {c}" for h, c in zip(header, row))
md.append("**Per arm, over its valid runs. QEMU guest times on a laptop**\n")
md.append("| " + " | ".join(header) + " |")
md.append("|" + "---|" * len(header))
md.extend("| " + " | ".join(row) + " |" for row in rows)
if not complete:
    out.append(f"\nINCOMPLETE SERIES: an arm has fewer than {wanted} valid runs.")
    md.append(f"\n**INCOMPLETE SERIES: an arm has fewer than {wanted} valid runs.**")
print("\n".join(out))
(series / "report.md").write_text("\n".join(md) + "\n")
sys.exit(0 if complete else 1)
PY
    report=$?
    tail -n 48 "$SERIES/report.txt" | sed 's/^/starve-emg /'
    echo "starve-emg report: $SERIES/report.txt and $SERIES/report.md"
    exit "$report"
fi

mkdir -p "$OUT"
# Deleted: the previous run's outputs for this selection, so no stale file is checked.
rm -f "$OUT"/*.trace "$OUT"/*.times "$OUT"/*.sent "$OUT"/*.requests "$OUT"/*.pids "$OUT"/*.kev "$OUT"/*.kev.txt \
      "$OUT"/*.kev.err "$OUT"/*.hops "$OUT"/*.windows "$OUT"/*.launcher "$OUT"/*.emg "$OUT"/*.joins "$OUT"/*.meas "$OUT"/*.watch "$OUT"/*.rogue "$OUT"/*.rogue.[0-9]* "$OUT"/transcript.txt

# The logs and the fixtures' records go to the guest's memory file system: a fixture writes its
# record before every send, and a write to the guest's emulated disk was measured to take
# 100 ms and more at times, which made a sender late and failed runs. Deleted in the guest: the
# binaries' directory and the plain files of /dev/shmem (the previous run's logs).
"$ROOT/qnx/run-guest.sh" ssh "rm -rf $GUEST_DIR && mkdir -p $GUEST_DIR && chmod 755 $GUEST_DIR; rm -f /dev/shmem/* 2>/dev/null; true" || exit 2
"${SCP[@]}" "$ROOT"/build/qnx/{supervisor,producer,force_fixture,hand-sim,emg-resmgr,emg_reader,classifier,launcher,faultctl,scenario,cpu-load,rogue} \
    "$ROOT"/data/sample/replay_p18.{emg,joins} "$ROOT"/data/sample/replay_p18_wrist.{emg,joins} "root@127.0.0.1:$GUEST_DIR/" || exit 2

{
    echo "# steadyhand first-loop transcript"
    echo "# date:      $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# revision:  $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet || echo ' (uncommitted changes)')"
    echo "# scenario:  $WHICH"
    echo "# guest:     $("$ROOT/qnx/run-guest.sh" ssh uname -a)"
    echo "# qemu:      $(qemu-system-x86_64 --version | head -1), $([ -w /dev/kvm ] && echo KVM || echo TCG), 2 vCPU, 1G"
    echo "# compiler:  q++ -Vgcc_ntox86_64_cxx, $(. "${QNX_SDP:-$HOME/qnx800}/qnxsdp-env.sh" >/dev/null && ntox86_64-gcc --version | head -1), libc++"
    echo "# params:    $(grep -E '^(name|value)' "$ROOT/common/params.toml" | paste - - | sed -E 's/name = "([^"]+)"\s+value = ([0-9]+)/\1=\2/' | tr '\n' ' ')"
    echo "# All times are QEMU guest times on a shared laptop, not hardware measurements."
    echo
} > "$OUT/transcript.txt"

"$ROOT/qnx/run-guest.sh" ssh "cd $GUEST_DIR && ./scenario -b . -o /dev/shmem $WHICH" 2>&1 | tee -a "$OUT/transcript.txt"
rc=${PIPESTATUS[0]}

"${SCP[@]}" "root@127.0.0.1:/dev/shmem/*" "$OUT/" 2>/dev/null

# Every input the supervisor processed on the target, replayed through the Lean model.
# log-full is the one scenario whose log must be refused: its step log holds
# LOG_FULL_CAPACITY records (the -n value in fixtures/scenario.cpp) and the run is longer.
LOG_FULL_CAPACITY=200
echo "model check of the target logs:" | tee -a "$OUT/transcript.txt"
for f in "$OUT"/*.trace; do
    [ -e "$f" ] || continue   # a selection without a supervisor log
    name="$(basename "$f" .trace)"
    if [ "$name" = log-full ]; then
        said="$(cd "$ROOT/lean" && lake exe tracecheck < "$f" 2>&1)"
        status=$?
        lines="$(grep -vc '^R$' "$f")"
        if [ "$status" -eq 1 ] && echo "$said" | grep -q 'INCOMPLETE' &&
           [ "$(tail -n 1 "$f")" = INCOMPLETE ] && [ "$(tail -n 1 "$OUT/$name.times")" = INCOMPLETE ] &&
           [ "$lines" -eq $((LOG_FULL_CAPACITY + 1)) ]; then
            result="rejected as expected (INCOMPLETE after $LOG_FULL_CAPACITY records)"
        else
            rc=1
            result="FAIL: an INCOMPLETE log of $LOG_FULL_CAPACITY records was expected; tracecheck exit $status, $lines lines, last line '$(tail -n 1 "$f")': $(echo "$said" | head -1)"
        fi
        printf '  %-26s %s\n' "$name" "$result" | tee -a "$OUT/transcript.txt"
        # An incomplete log is not evidence: the boundary and sender comparisons are not run on it.
        printf '  %-26s %s\n' "" "boundary and senders not compared: the log is INCOMPLETE" | tee -a "$OUT/transcript.txt"
        continue
    fi
    if [ ! -s "$f" ]; then
        result="no run started, nothing to check"
    elif result="$(cd "$ROOT/lean" && lake exe tracecheck < "$f" 2>&1)"; then
        :
    else
        rc=1
    fi
    printf '  %-26s %s\n' "$name" "$result" | tee -a "$OUT/transcript.txt"
    # Deadline rules checked on every log; the boundary scenario must show both orders.
    if [ -s "$f" ]; then
        flag=""
        [ "$name" = "deadline-boundary" ] && flag="--require-both"
        result="$(python3 "$ROOT/tests/check_boundary.py" $flag "$f" 2>&1)" || rc=1
        printf '  %-26s %s\n' "" "$result" | tee -a "$OUT/transcript.txt"
    fi
    # What each fixture says it sent, against what the supervisor logged.
    result="$(python3 "$ROOT/tests/check_senders.py" "$OUT" "$name" 2>&1)" || rc=1
    printf '  %-26s %s\n' "" "$result" | tee -a "$OUT/transcript.txt"
done

# What each /dev/emg reader was given, against the hop schedule, the synthetic file and its joins.
if compgen -G "$OUT/*.hops" >/dev/null; then
    echo "emg hop records:" | tee -a "$OUT/transcript.txt"
    for f in "$OUT"/*.hops; do
        flags=(--emg "$OUT/synthetic.emg" --joins "$OUT/synthetic.joins" --synthetic)
        case "$(basename "$f")" in
            emg-overrun.*) flags+=(--min-gaps 1) ;;
            # Hops that carry a sensor fault are not the file's samples: the scenario itself checks
            # each hop's samples against its rule (dataOk 1, 2 or 3); here the numbers only.
            emg-fault.*) flags=(--emg "$OUT/synthetic.emg" --joins "$OUT/synthetic.joins") ;;
            # The reader that sends the rewind in clf-replay reads the curated replay, not the synthetic file.
            clf-replay.*) flags=(--emg "$ROOT/data/sample/replay_p18.emg" --joins "$ROOT/data/sample/replay_p18.joins" --hops 2) ;;
            # The reader of the starvation measurement reads the curated replay under the launcher.
            starve-emg-*) flags=(--emg "$ROOT/data/sample/replay_p18.emg" --joins "$ROOT/data/sample/replay_p18.joins") ;;
        esac
        result="$(python3 "$ROOT/tests/check_emg_hops.py" "${flags[@]}" "$f" 2>&1)" || rc=1
        printf '  %s\n' "$result" | tee -a "$OUT/transcript.txt"
    done
fi

# The classifier's own record of its windows, against the hop schedule and its send record.
# clf-flatline: the flat samples of the file fixtures/scenario.cpp builds (writeFlatEmg()).
if compgen -G "$OUT/*.windows" >/dev/null; then
    echo "classifier window records:" | tee -a "$OUT/transcript.txt"
    for f in "$OUT"/*.windows; do
        flags=(--sent "${f%.windows}.sent")
        case "$(basename "$f")" in
            clf-replay.*) flags+=(--min-segments 5) ;;
            clf-overrun.*) flags+=(--min-overruns 1) ;;
            # The starved classifier lost hops: its record must say so.
            launch-starve.*) flags+=(--min-overruns 1) ;;
            clf-flatline.*) flags+=(--flat-range 5120:7680 --flat-range 7680:10240) ;;
            # The flat samples are the hops of the flatline fault, as the launcher logged them
            # from emg-resmgr's reply. Hop k is samples [b(k-1), b(k)), and the stream has not
            # wrapped or rewound by then, so these are file positions too.
            launch-sensor-faults.*)
                read -r fa fb <<<"$(sed -n 's/.*sensor fault flatline: hops \([0-9]*\) to \([0-9]*\)$/\1 \2/p' "$OUT/launch-sensor-faults.launcher" | head -1)"
                [ -n "${fb:-}" ] && flags+=(--flat-range "$(( (fa - 1) * 2048 * 50 / 1000 )):$(( fb * 2048 * 50 / 1000 ))") ;;
            # launch-all-faults: the flatline comes after the replay has wrapped, so a file
            # position would also name the first pass; the flat windows are named by the hops
            # the launcher logged. Classifier 1 is gone long before: no flat line in its record.
            launch-all-faults.producer.2.*)
                read -r fa fb <<<"$(sed -n 's/.*sensor fault flatline: hops \([0-9]*\) to \([0-9]*\)$/\1 \2/p' "$OUT/launch-all-faults.launcher" | head -1)"
                [ -n "${fb:-}" ] && flags+=(--flat-hops "$fa:$fb") ;;
        esac
        result="$(python3 "$ROOT/tests/check_classifier.py" "${flags[@]}" "$f" 2>&1)" || rc=1
        printf '  %s\n' "$result" | tee -a "$OUT/transcript.txt"
        # Every window against the training schedule of its trial and Python's class. Not for
        # clf-flatline: its file is built by the scenario and has no sidecar. Not for
        # launch-sensor-faults: under the faults the classifier's samples are not the file's.
        flags=(--emg "$ROOT/data/sample/replay_p18.emg" --sidecar "$ROOT/data/sample/replay_p18.json")
        case "$(basename "$f")" in
            clf-flatline.*) continue ;;
            launch-sensor-faults.*) continue ;;
            # The same for the classifier that lives through launch-all-faults' noise and flatline.
            launch-all-faults.producer.2.*) continue ;;
            # The second replay file, with the wrist-extension trial; both classifiers.
            launch-wrist-respawn.*) flags=(--emg "$ROOT/data/sample/replay_p18_wrist.emg" --sidecar "$ROOT/data/sample/replay_p18_wrist.json") ;;
            clf-replay.*) flags+=(--require-wrap --require-rewind) ;;
        esac
        result="$(python3 "$ROOT/tests/check_classifier_windows.py" "${flags[@]}" "$f" 2>&1)" || rc=1
        printf '  %s\n' "$result" | tee -a "$OUT/transcript.txt"
    done
fi

# Tick timing from the supervisor's own stamps: under the event-request flood no two ticks may
# be further apart than twice tickMs. kill-empty has no flood and no limit; it is the comparison.
# launch-starve (the CPU load on the classifier's CPU): no limit here; the scenario itself
# requires the tick count of the load's 2000 ms.
TICK_MS="$(grep -A1 '^name = "tickMs"' "$ROOT/common/params.toml" | sed -n 's/^value = //p')"
echo "tick spacing (guest times):" | tee -a "$OUT/transcript.txt"
for pair in "events-flood --max-ms $((2 * TICK_MS))" "kill-empty" "launch-starve"; do
    set -- $pair
    name="$1"; shift
    [ -f "$OUT/$name.trace" ] || continue
    result="$(python3 "$ROOT/tests/check_ticks.py" "$@" "$OUT" "$name" 2>&1)" || rc=1
    printf '  %-26s %s\n' "$name" "$result" | tee -a "$OUT/transcript.txt"
done

# The comparison has to notice a missing log line. Take a copy of one scenario's files, check
# that the copy agrees, delete one line from the copied log and require a disagreement. The
# line is the second of its kind and not the last: an unanswered final send may excuse the last.
dropped_line_check() {  # <trace kind> <label>; sets `verdict`
    local kind="$1" label="$2" tmp="$ROOT/build/qnx/dropped-line" f name="" line="" said
    for f in "$OUT/kill-empty.trace" "$OUT"/*.trace; do
        [ -f "$f" ] || continue
        [ "$(basename "$f")" = log-full.trace ] && continue   # incomplete on purpose
        line="$(awk -v k="$kind" '$1 == k { if (++n == 2) at = NR; if (n == 3) { print at; exit } }' "$f")"
        [ -n "$line" ] && { name="$(basename "$f" .trace)"; break; }
    done
    if [ -z "$name" ]; then
        # A single scenario may have no such line; the full set always has.
        verdict="SKIPPED (no $label line to drop)"
        [ "$WHICH" = all ] && verdict="FAIL (no $label line to drop)"
        return
    fi
    rm -rf "$tmp" && mkdir -p "$tmp"
    cp "$OUT/$name.trace" "$OUT/$name.times" "$OUT/$name".*.sent "$tmp/"
    if ! python3 "$ROOT/tests/check_senders.py" "$tmp" "$name" >/dev/null 2>&1; then
        verdict="FAIL ($label: the untouched copy of $name does not agree)"
        return
    fi
    sed -i "${line}d" "$tmp/$name.trace" "$tmp/$name.times"
    if said="$(python3 "$ROOT/tests/check_senders.py" "$tmp" "$name" 2>&1)"; then
        verdict="FAIL ($label line $line of $name dropped and not noticed)"
    else
        verdict="PASS ($label line $line of $name dropped: $(echo "$said" | head -1))"
    fi
}
for pair in "1 command" "2 rejected" "3 force"; do
    dropped_line_check $pair
    case "$verdict" in FAIL*) rc=1 ;; esac
    echo "dropped-line self-check: $verdict" | tee -a "$OUT/transcript.txt"
done

# Kernel order against the log, for the two captured scenarios. A capture is printed on the
# host; any failure to print it fails the check.

# The order check has to notice a damaged log. On copies: delete one tick line that is not
# the last, swap two adjacent lines of different kinds, cut the last ten lines; .trace and
# .times together each time. Each must turn agreement into disagreement.
damaged_log_check() {  # <label> <sed script for both log files>; uses ORDER, sets `verdict`
    local label="$1" script="$2" tmp="$ROOT/build/qnx/damaged-log" said
    # Deleted: the scratch copy of the previous damaged-log case.
    rm -rf "$tmp"
    mkdir -p "$tmp"
    cp "$OUT/$ORDER".{trace,times,pids,requests,kev.txt} "$OUT/$ORDER".*.sent "$OUT/transcript.txt" "$tmp/"
    if ! python3 "$ROOT/tests/check_order.py" "$tmp" "$ORDER" >/dev/null 2>&1; then
        verdict="FAIL ($label: the untouched copy does not agree)"
        return
    fi
    if [ -z "$script" ]; then
        verdict="FAIL ($label: no suitable line in the log)"
        return
    fi
    sed -i "$script" "$tmp/$ORDER.trace" "$tmp/$ORDER.times"
    if said="$(python3 "$ROOT/tests/check_order.py" "$tmp" "$ORDER" 2>&1)"; then
        verdict="FAIL ($label and not noticed)"
    else
        verdict="PASS ($label: $(echo "$said" | head -1))"
    fi
}
order_self_check() {  # <label> <sed script>
    damaged_log_check "$@"
    case "$verdict" in FAIL*) rc=1 ;; esac
    echo "order self-check: $ORDER: $verdict" | tee -a "$OUT/transcript.txt"
}

for ORDER in trace-order trace-order-fail; do
    if [ ! -f "$OUT/$ORDER.trace" ]; then
        if [ "$WHICH" = all ]; then
            rc=1
            echo "kernel-trace order: FAIL (scenario $ORDER left no log)" | tee -a "$OUT/transcript.txt"
        fi
        continue
    fi
    echo "kernel-trace order ($ORDER):" | tee -a "$OUT/transcript.txt"
    if [ ! -s "$OUT/$ORDER.kev" ]; then
        rc=1
        result="FAIL: no capture came back from the guest"
    elif ! (. "${QNX_SDP:-$HOME/qnx800}/qnxsdp-env.sh" >/dev/null && traceprinter -f "$OUT/$ORDER.kev" \
                > "$OUT/$ORDER.kev.txt" 2> "$OUT/$ORDER.kev.err"); then
        rc=1
        result="FAIL: traceprinter could not print the capture: $(head -1 "$OUT/$ORDER.kev.err")"
    else
        result="$(python3 "$ROOT/tests/check_order.py" "$OUT" "$ORDER" 2>&1)" || rc=1
    fi
    printf '  %-26s %s\n' "$ORDER" "$(echo "$result" | head -1)" | tee -a "$OUT/transcript.txt"
    echo "$result" | tail -n +2 | sed 's/^/                             /' | tee -a "$OUT/transcript.txt"

    total="$(wc -l < "$OUT/$ORDER.trace")"
    # Second tick line that has a later tick line; first line followed by a line of another kind.
    tick="$(awk '$1 == "0" { if (++n == 2) at = NR; if (n == 3) { print at; exit } }' "$OUT/$ORDER.trace")"
    swap="$(awk 'NR > 1 && prev != "R" && $1 != "R" && $1 != prev { print NR - 1; exit } { prev = $1 }' "$OUT/$ORDER.trace")"
    order_self_check "tick line $tick deleted" "${tick:+${tick}d}"
    swap_script=""
    [ -n "$swap" ] && swap_script="$swap{h;d};$((swap + 1)){G}"
    order_self_check "lines $swap and $((${swap:-0} + 1)) swapped" "$swap_script"
    order_self_check "last 10 of $total lines cut" "$([ "$total" -gt 10 ] && echo "$((total - 9)),\$d")"
    if [ "$ORDER" = trace-order-fail ]; then
        # The run failed on a tick: that tick and every command after it left no line. A log
        # that claims otherwise must disagree: a copy of the log's last tick line, and of its
        # last command line, appended after the last line (.trace and .times each get the
        # copy of their own line).
        tick="$(awk '$1 == "0" { at = NR } END { if (at) print at }' "$OUT/$ORDER.trace")"
        command="$(awk '$1 == "1" { at = NR } END { if (at) print at }' "$OUT/$ORDER.trace")"
        tick_script=""; command_script=""
        [ -n "$tick" ] && tick_script="${tick}h;\$G"
        [ -n "$command" ] && command_script="${command}h;\$G"
        order_self_check "tick line $tick appended after the last line" "$tick_script"
        order_self_check "command line $command appended after the last line" "$command_script"
    fi
done

# The capture of starve-emg-trace: what the kernel did with emg-resmgr's thread when its timer
# pulse was queued during a wait at 9 (tests/trace_lift.py, docs/trace.md). A capture that
# cannot be printed, or that the reader refuses (NOT CHECKED), fails the run.
LIFT=starve-emg-trace
if [ -f "$OUT/$LIFT.pids" ]; then
    echo "kernel trace of the lift ($LIFT):" | tee -a "$OUT/transcript.txt"
    if [ ! -s "$OUT/$LIFT.kev" ]; then
        rc=1
        result="FAIL: no capture came back from the guest"
    elif ! (. "${QNX_SDP:-$HOME/qnx800}/qnxsdp-env.sh" >/dev/null && traceprinter -f "$OUT/$LIFT.kev" \
                > "$OUT/$LIFT.kev.txt" 2> "$OUT/$LIFT.kev.err"); then
        rc=1
        result="FAIL: traceprinter could not print the capture: $(head -1 "$OUT/$LIFT.kev.err")"
    else
        result="$(python3 "$ROOT/tests/trace_lift.py" "$OUT/$LIFT.kev.txt" "$OUT/$LIFT.pids" --watch "$OUT/$LIFT.watch" 2>&1)" || rc=1
        result="capture $(wc -c < "$OUT/$LIFT.kev") bytes, printed as $(wc -l < "$OUT/$LIFT.kev.txt") lines
$result"
    fi
    echo "$result" | sed 's/^/  /' | tee -a "$OUT/transcript.txt"
fi

echo "transcript: $OUT/transcript.txt"
exit "$rc"
