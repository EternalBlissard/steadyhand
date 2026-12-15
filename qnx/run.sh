#!/bin/bash
# The demo run: the pipeline in the QNX guest under `launcher -s -l`, the bridge on this
# machine, one terminal. `make run` builds the programs and calls `run.sh start`.
#
#   qnx/run.sh start [<file.emg>]
#                        start the guest if needed, copy the programs and the replay file,
#                        start the launcher over one ssh session and the bridge reading its
#                        "@" lines; prints the page's address. Ctrl-C stops both ends.
#                        Without <file.emg> the replay file is data/sample/replay_p18.emg
#                        (`make run EMG=<file.emg>` names another). Its joins file is the same
#                        path with .joins for .emg and must exist (empty for a file without a
#                        splice): the resource manager would serve a splice it is not told of
#                        as continuous EMG. Both are copied to the guest under their own base
#                        names, over a file of that name from an earlier run. The base name
#                        must be letters, digits, "_", "." and "-" ending in .emg, not
#                        starting with "-" or "."; the file and its joins file must be
#                        readable. Else one REFUSED line, exit 2, and the guest is not touched.
#                        The format is not checked here: what the launcher or emg-resmgr
#                        refuses is in run.log.
#   qnx/run.sh restart <runId>
#                        `faultctl restart <runId>` in the guest: one restart request for that
#                        run, which the launcher accepts or rejects. This is the bridge's
#                        --restart-command; the bridge adds the run id as one word it wrote
#                        itself from a number. The id must be 1 to 10 digits, else exit 2 and
#                        nothing is sent. Exit status is faultctl's: 0 accepted, 1 rejected,
#                        3 no policy or no type for faultctl, no launcher or no answer (255:
#                        ssh failed). faultctl's one line
#                        (accepted, or rejected: <reason>) is on stdout.
#   qnx/run.sh fault <action> <runId> [<classifier>]
#                        `faultctl <action> <runId> [<classifier>]` in the guest: one fault
#                        request. This is the bridge's --fault-command. <action> is one of
#                        kill-classifier, freeze-classifier (both with the classifier's
#                        number), noise, flatline, flood, rogue (all four without); the
#                        numbers 1 to 10 digits; else exit 2 and nothing is sent. Output and exit status as restart.
#   qnx/run.sh stop      SIGTERM to that launcher: it stops the pipeline and exits. No
#                        launcher is not an error.
#
# Guest directory: /data/steadyhand-run (not under root's home, which the classifier's user
# id cannot pass: docs/security.md), apart from the scenarios' directory, so a
# check and a demo run do not remove each other's files. There the launcher writes its pid to
# launcher.pid (left in place; `start` asks whether that process is alive) and, with -l, its own
# lines and everything its children print to run.log. Only "@" lines travel over ssh, so a
# bridge that stops reading holds up the launcher's writer thread and nothing else.
#
# The launcher is started with -k launcher.children, its record of the processes it started
# (launcher/main.cpp). A launcher that was killed leaves its pipeline running; before the next
# start, `launcher -K launcher.children` ends the processes that record lists and that are
# still the recorded ones, and its lines are printed here. Only then is a supervisor that is
# still running a reason to refuse: a check in progress, or a cleanup that did not succeed.
#
# A demo run: no -o, no records, no model-agreement claim (launcher/main.cpp).
#
# Every run is recorded by the bridge (host/bridge.py --record) to
# host/sessions/<UTC date and time>.jsonl; `make replay REC=<file>` serves one to the page.
# The files stay on this machine: git ignores the directory and no script removes them.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE_DIR="${IMAGE_DIR:-$HOME/qnx-img}"
GUEST_DIR=/data/steadyhand-run
PID_FILE="$GUEST_DIR/launcher.pid"
STOP_WAIT_S=10      # the launcher stops three children and waits for the supervisor
COPY_TRIES=8        # see the copy below
guest() { "$ROOT/qnx/run-guest.sh" ssh "$@"; }

usage() {
    echo "usage: run.sh start [<file.emg>]|restart <runId>|fault <action> <runId> [<classifier>]|stop" >&2
    exit 2
}

case "${1:-}" in
restart)
    [ $# -eq 2 ] || usage
    [[ "$2" =~ ^[0-9]{1,10}$ ]] || usage
    guest "cd $GUEST_DIR && ./faultctl restart $2"
    exit $?
    ;;
fault)
    # The action is matched here against the six names and written again from this script's
    # own text; the numbers are digits only. Nothing else reaches the guest's shell.
    case "${2:-}" in
    kill-classifier) action=kill-classifier; words=4 ;;
    freeze-classifier) action=freeze-classifier; words=4 ;;
    noise) action=noise; words=3 ;;
    flatline) action=flatline; words=3 ;;
    flood) action=flood; words=3 ;;
    rogue) action=rogue; words=3 ;;
    *) usage ;;
    esac
    [ $# -eq $words ] || usage
    [[ "$3" =~ ^[0-9]{1,10}$ ]] || usage
    if [ $words -eq 4 ]; then
        [[ "$4" =~ ^[0-9]{1,10}$ ]] || usage
        guest "cd $GUEST_DIR && ./faultctl $action $3 $4"
    else
        guest "cd $GUEST_DIR && ./faultctl $action $3"
    fi
    exit $?
    ;;
stop)
    [ $# -eq 1 ] || usage
    guest "kill -TERM \$(cat $PID_FILE 2>/dev/null) 2>/dev/null; true"
    exit $?
    ;;
start) [ $# -le 2 ] || usage ;;
*) usage ;;
esac

# The replay file. A path given is taken against the caller's directory; the default against
# the repository.
if [ $# -eq 2 ]; then
    EMG_GIVEN="$2"
    case "$2" in
    /*) EMG_FILE="$2" ;;
    *) EMG_FILE="$PWD/$2" ;;
    esac
else
    EMG_GIVEN=data/sample/replay_p18.emg
    EMG_FILE="$EMG_GIVEN"
fi
cd "$ROOT"
# The base name is written into the launcher's command line in the guest, so only a name of
# these characters gets there; the directory part stays on this machine, quoted. All three
# refusals come before the guest is started or asked anything.
EMG_NAME="${EMG_FILE##*/}"
plain_emg_name() {
    local LC_ALL=C
    [[ "$1" =~ ^[A-Za-z0-9_][A-Za-z0-9_.-]*\.emg$ ]]
}
if ! plain_emg_name "$EMG_NAME"; then
    printf 'run        REFUSED: %s: the name of a replay file must be letters, digits, "_", "." and "-", end in .emg and not start with "-" or "."\n' "$EMG_GIVEN" >&2
    exit 2
fi
if [ ! -f "$EMG_FILE" ] || [ ! -r "$EMG_FILE" ]; then
    printf 'run        REFUSED: %s: no such replay file, or not readable\n' "$EMG_GIVEN" >&2
    exit 2
fi
JOINS_FILE="${EMG_FILE%.emg}.joins"
JOINS_NAME="${EMG_NAME%.emg}.joins"
if [ ! -f "$JOINS_FILE" ] || [ ! -r "$JOINS_FILE" ]; then
    printf 'run        REFUSED: %s: no readable joins file %s beside it (an empty one for a file without a splice)\n' "$EMG_GIVEN" "${EMG_GIVEN%.emg}.joins" >&2
    exit 2
fi

qnx/check.sh guest-up || exit 1
if guest "kill -0 \$(cat $PID_FILE 2>/dev/null) 2>/dev/null"; then
    echo "run        REFUSED: a launcher of an earlier run is still alive in the guest (pid in $PID_FILE); stop it with qnx/run.sh stop" >&2
    exit 1
fi
# What a killed launcher of an earlier run left behind is ended by the launcher's own cleanup,
# from that launcher's record. It runs the launcher that is in the guest from that run, before
# the new programs are copied over it.
if guest "test -x $GUEST_DIR/launcher && test -f $GUEST_DIR/launcher.children"; then
    guest "cd $GUEST_DIR && ./launcher -K launcher.children" 2>&1 | sed -n 's/^launcher *[0-9]* ms  \(orphan.*\)$/run        \1/p'
    cleanup=${PIPESTATUS[0]}
    if [ "$cleanup" -ne 0 ]; then
        echo "run        the cleanup of an earlier run's processes did not succeed (launcher -K: exit $cleanup)" >&2
    fi
fi
# A supervisor that is still there: a scenario run in progress, or a cleanup that failed. A
# second supervisor could not take the name.
if guest "pidin -F '%n' | grep -q supervisor"; then
    echo "run        REFUSED: a supervisor is already running in the guest (a check in progress, or an earlier run's pipeline that the cleanup did not end); see: qnx/run-guest.sh ssh pidin" >&2
    exit 1
fi

guest "mkdir -p $GUEST_DIR && chmod 755 $GUEST_DIR" || exit 1
# The guest refuses to write over a program for about a second after its last process ended
# ("Resource busy", seen after the cleanup above), so the copy is tried again for a while.
copied=no
for _ in $(seq 1 $COPY_TRIES); do
    if said="$(scp -q -P 2222 -i "$IMAGE_DIR/guest_key" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no \
        -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR \
        build/qnx/{supervisor,hand-sim,emg-resmgr,classifier,launcher,faultctl,cpu-load,rogue} "$EMG_FILE" "$JOINS_FILE" \
        "root@127.0.0.1:$GUEST_DIR/" 2>&1)"; then
        copied=yes
        break
    fi
    sleep 1
done
if [ $copied = no ]; then
    echo "$said" >&2
    echo "run        FAILED: could not copy the programs to the guest ($COPY_TRIES tries, 1 s apart)" >&2
    exit 1
fi
echo "run        replay file $EMG_GIVEN"

# Ctrl-C reaches every process of the terminal's foreground group. The pipeline is started
# with SIGINT ignored, so ssh and the bridge live through it; this script alone takes the
# signal and stops the launcher first, in order. Whenever the bridge ends,
# `cat` goes on reading: with nobody reading, ssh would end and the launcher would be killed
# by its next "@" line (SIGPIPE) without stopping its children.
printf -v RESTART '%q restart' "$ROOT/qnx/run.sh"
printf -v FAULT '%q fault' "$ROOT/qnx/run.sh"
mkdir -p host/sessions || exit 1
RECORDING="host/sessions/$(date -u +%Y%m%dT%H%M%SZ).jsonl"
trap '' INT
guest "cd $GUEST_DIR && echo \$\$ > launcher.pid && exec ./launcher -s -l run.log -k launcher.children -b . -f $EMG_NAME -j $JOINS_NAME -t 10.0.2.2:9200" | (
    # The braces keep bash's own "Terminated" for the bridge off the terminal; the bridge's
    # stderr stays on it. Status 143: stopped by finish() below, nothing to say or do.
    { python3 host/bridge.py --launcher-lines - --restart-command "$RESTART" --fault-command "$FAULT" --record "$RECORDING" 2>&3; status=$?; } 3>&2 2>/dev/null
    if [ $status -ne 143 ]; then
        echo "run        bridge ended (status $status); stopping the run" >&2
        kill -TERM $$ 2>/dev/null
    fi
    exec cat >/dev/null
) &
READER=$!
SSH="$(jobs -p)"
echo "run        launcher in the guest, log $GUEST_DIR/run.log; Ctrl-C stops the run"
echo "run        recording to $RECORDING (make replay REC=$RECORDING)"

finish() {
    trap '' INT TERM
    echo
    echo "run        stopping"
    qnx/run.sh stop
    for _ in $(seq 1 $((STOP_WAIT_S * 10))); do
        kill -0 "$SSH" 2>/dev/null || break
        sleep 0.1
    done
    if kill -0 "$SSH" 2>/dev/null; then
        echo "run        the launcher's ssh session did not end after $STOP_WAIT_S s; closing it. Look at $GUEST_DIR/run.log" >&2
        kill "$SSH" 2>/dev/null
    fi
    pkill -TERM -P "$READER" -f host/bridge.py 2>/dev/null
    wait
    echo "run        stopped; last line of run.log: $(guest "tail -n 1 $GUEST_DIR/run.log" 2>/dev/null)"
    exit 0
}
trap finish INT TERM

# Until Ctrl-C. When the launcher ends on its own the bridge stays up and the page shows it.
wait "$SSH"
echo "run        the launcher's ssh session ended (status $?); the bridge is still up, Ctrl-C to stop" >&2
wait
