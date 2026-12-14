#!/bin/sh
# T5h step 1c: the toy-policy probe, run inside the guest from /tmp as one detached command, so
# that it finishes and its record can be read after a guest restart if ssh is lost by the push.
# Needs in /tmp: toy.bin, secpolpush, secpol_target, secpol_actor. Writes /tmp/t5h-probe.out
# (its own output, by the caller's redirect), /tmp/t5h-mon.out (secpolmonitor),
# /tmp/t5h-target.*.out, /tmp/t5h-sshd.*.out and /tmp/t5h-slog.*.out. Not part of any scenario or of `make check`.
#
#   sh /tmp/toy-probe.sh [login window in s, default 30]
cd /tmp || exit 1
WINDOW=${1:-30}
POL=/tmp/toy.bin
n=0

# row <label> <target: on-options or ""> <actor: on-options or "">
row() {
    n=$((n + 1))
    echo "== row $n: $1"
    echo "   target: on $2 ./secpol_target | actor: on $3 ./secpol_actor"
    # shellcheck disable=SC2086
    on $2 ./secpol_target > /tmp/t5h-target.$n.out 2>&1 &
    sleep 1
    tpid=$(sed -n 's/^self pid \([0-9]*\) .*/\1/p' /tmp/t5h-target.$n.out)
    if [ -z "$tpid" ]; then
        echo "   target did not start:"; cat /tmp/t5h-target.$n.out; return
    fi
    pidin -p "$tpid" -f an_ | tail -1
    # shellcheck disable=SC2086
    on $3 ./secpol_actor "$tpid" 2>&1 | sed 's/^/   actor:  /'
    kill -TERM "$tpid"; echo "   untyped shell: kill -TERM target -> $?"
    sleep 1
    sed 's/^/   target: /' /tmp/t5h-target.$n.out
}

echo "# before the push: $(date -u)"
row "no policy, both untyped root" "" ""

# libsecpol reads type names from /proc/boot/secpol.bin and nowhere else; the image has no
# such file. A link in the path space, gone at the next boot.
ln -sP "$POL" /proc/boot/secpol.bin; echo "ln -sP $POL /proc/boot/secpol.bin -> $?"
echo "# push"
./secpolpush "$POL"; echo "secpolpush -> $?"
echo "# after the push: $(date -u)"
secpolmonitor -apun > /tmp/t5h-mon.out 2>&1 &
mon=$!
id; echo "id -> $?"
/proc/boot/echo spawned by the untyped shell; echo "spawn -> $?"

T="-S $POL -T toy_target_t"
A="-S $POL -T toy_actor_t"
row "target typed root, actor typed root"            "$T" "$A"
row "target typed root, actor untyped root"          "$T" ""
row "target untyped root, actor typed root"          ""   "$A"
row "target typed uid 1000, actor typed root"        "-u 1000 $T" "$A"
row "target typed root, actor typed uid 1001"        "$T" "-u 1001 $A"
row "target typed uid 1000, actor typed uid 1001"    "-u 1000 $T" "-u 1001 $A"
row "target typed uid 1000, actor typed uid 1000"    "-u 1000 $T" "-u 1000 $A"
row "target untyped root, actor untyped uid 1001"    ""   "-u 1001"

echo "# process list"
pidin -f an_
sync

# window <label>: a second sshd in debug mode on port 9100 (forwarded to the host) takes one
# connection and writes what it does to /tmp/t5h-sshd.<label>.out; the host tries new logins
# on both ports meanwhile.
window() {
    echo "# login window '$1' of $WINDOW s from $(date -u): the host tries new ssh logins now"
    /system/bin/sshd -d -e -p 9100 > /tmp/t5h-sshd.$1.out 2>&1 &
    dbg=$!
    sleep "$WINDOW"
    kill "$dbg" 2>/dev/null
    slog2info 2>&1 | grep -i sshd | tail -20 > /tmp/t5h-slog.$1.out
    echo "# window '$1' over: $(date -u)"
    sync
}
window first

# A second policy to compare, if present (/tmp/toy2.bin) and the host did not say that logins
# already work (/tmp/t5h-skip-second).
if [ -f /tmp/toy2.bin ] && [ ! -f /tmp/t5h-skip-second ]; then
    ln -sPf /tmp/toy2.bin /proc/boot/secpol.bin; echo "ln -sPf toy2 -> $?"
    echo "# second push"
    ./secpolpush /tmp/toy2.bin; echo "secpolpush toy2 -> $?"
    row "second policy: target typed root, actor typed root" "$T" "$A"
    window second
fi
kill "$mon"
echo "# done"
sync
