#!/bin/bash
# The demo run: the pipeline in the QNX guest under `launcher -s -l`, the bridge on this
# machine, one terminal. `make run` builds the programs and calls `run.sh start`.
#
#   qnx/run.sh start     start the guest if needed, copy the programs and the replay segment,
#                        start the launcher over one ssh session and the bridge reading its
#                        "@" lines; prints the page's address. Ctrl-C stops both ends.
#   qnx/run.sh restart <runId>
#                        `faultctl restart <runId>` in the guest: one restart request for that
#                        run, which the launcher accepts or rejects. This is the bridge's
#                        --restart-command; the bridge adds the run id as one word it wrote
#                        itself from a number. The id must be 1 to 10 digits, else exit 2 and
#                        nothing is sent. Exit status is faultctl's: 0 accepted, 1 rejected,
#                        3 no launcher or no answer (255: ssh failed).
#   qnx/run.sh stop      SIGTERM to that launcher: it stops the pipeline and exits. No
#                        launcher is not an error.
#
# Guest directory: /data/home/root/steadyhand-run, apart from the scenarios' directory, so a
# check and a demo run do not remove each other's files. There the launcher writes its pid to
# launcher.pid (left in place; `start` asks whether that process is alive) and, with -l, its own
# lines and everything its children print to run.log. Only "@" lines travel over ssh, so a
# bridge that stops reading holds up the launcher's writer thread and nothing else.
#
# A demo run: no -o, no records, no model-agreement claim (launcher/main.cpp).
#
# Every run is recorded by the bridge (host/bridge.py --record) to
# host/sessions/<UTC date and time>.jsonl; `make replay REC=<file>` serves one to the page.
# The files stay on this machine: git ignores the directory and no script removes them.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE_DIR="${IMAGE_DIR:-$HOME/qnx-img}"
GUEST_DIR=/data/home/root/steadyhand-run
PID_FILE="$GUEST_DIR/launcher.pid"
STOP_WAIT_S=10      # the launcher stops three children and waits for the supervisor
guest() { "$ROOT/qnx/run-guest.sh" ssh "$@"; }

usage() {
    echo "usage: run.sh start|restart <runId>|stop" >&2
    exit 2
}

case "${1:-}" in
restart)
    [ $# -eq 2 ] || usage
    [[ "$2" =~ ^[0-9]{1,10}$ ]] || usage
    guest "cd $GUEST_DIR && ./faultctl restart $2"
    exit $?
    ;;
stop)
    [ $# -eq 1 ] || usage
    guest "kill -TERM \$(cat $PID_FILE 2>/dev/null) 2>/dev/null; true"
    exit $?
    ;;
start) [ $# -eq 1 ] || usage ;;
*) usage ;;
esac

cd "$ROOT"
qnx/check.sh guest-up || exit 1
if guest "kill -0 \$(cat $PID_FILE 2>/dev/null) 2>/dev/null"; then
    echo "run        REFUSED: a launcher of an earlier run is still alive in the guest (pid in $PID_FILE); stop it with qnx/run.sh stop" >&2
    exit 1
fi
# A supervisor without that launcher: a scenario run in progress, or what a launcher that was
# killed left behind. A second supervisor could not take the name.
if guest "pidin -F '%n' | grep -q supervisor"; then
    echo "run        REFUSED: a supervisor is already running in the guest (a check in progress, or left by a killed launcher); see: qnx/run-guest.sh ssh pidin" >&2
    exit 1
fi

guest "mkdir -p $GUEST_DIR" || exit 1
scp -q -P 2222 -i "$IMAGE_DIR/guest_key" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no \
    -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR \
    build/qnx/{supervisor,hand-sim,emg-resmgr,classifier,launcher,faultctl} data/sample/replay_p18.{emg,joins} \
    "root@127.0.0.1:$GUEST_DIR/" || { echo "run        FAILED: could not copy the programs to the guest" >&2; exit 1; }

# Ctrl-C reaches every process of the terminal's foreground group. The pipeline is started
# with SIGINT ignored, so ssh and the bridge live through it; this script alone takes the
# signal and stops the launcher first, in order. Whenever the bridge ends,
# `cat` goes on reading: with nobody reading, ssh would end and the launcher would be killed
# by its next "@" line (SIGPIPE) without stopping its children.
printf -v RESTART '%q restart' "$ROOT/qnx/run.sh"
mkdir -p host/sessions || exit 1
RECORDING="host/sessions/$(date -u +%Y%m%dT%H%M%SZ).jsonl"
trap '' INT
guest "cd $GUEST_DIR && echo \$\$ > launcher.pid && exec ./launcher -s -l run.log -b . -f replay_p18.emg -j replay_p18.joins -t 10.0.2.2:9200" | (
    # The braces keep bash's own "Terminated" for the bridge off the terminal; the bridge's
    # stderr stays on it. Status 143: stopped by finish() below, nothing to say or do.
    { python3 host/bridge.py --launcher-lines - --restart-command "$RESTART" --record "$RECORDING" 2>&3; status=$?; } 3>&2 2>/dev/null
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
