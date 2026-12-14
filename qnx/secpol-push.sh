#!/bin/bash
# Compile the project's security policy and push it into the running guest (docs/security.md).
#
#   qnx/secpol-push.sh          push unless this same policy is already in force
#   qnx/secpol-push.sh force    push in any case
#
# Called by `make guest-up` (qnx/check.sh, guest_up) after the guest answers. Steps:
#   1. host: `secpolcompile -m` of qnx/image/secpol/steadyhand.secpol into
#      build/secpol/steadyhand.bin (mutable, so a changed policy can be pushed over it);
#   2. already in force? The guest's /proc/boot/secpol.bin and the mark of a completed push
#      (/proc/boot/steadyhand-secpol.pushed, a second link to the pushed file) both have the
#      checksum of that file. Both are links in the path space, gone at a boot as the pushed
#      policy is (the guest's /tmp and its files are on disk and stay). Then nothing is done;
#   3. remove the mark; copy the policy to the guest's /tmp under a second name and rename it
#      there (the old file is what /proc/boot/secpol.bin shows until then), and the SDP's
#      secpolpush (the image has none) unless the guest has that same file: a secpolpush that
#      ran a moment ago cannot be written over ("dest open: Failure", seen Dec 11);
#   4. `ln -sP` the policy to /proc/boot/secpol.bin, the only place libsecpol reads type
#      names from, then `secpolpush`. In this order, and with the policy's
#      `derive_type default privsep default;`: without them no new ssh login is accepted
#      after the push and only a guest restart helps (docs/qnx-feature-check.md);
#   5. a new ssh login must answer; then the mark is made.
# Exit status 0: the policy is in force. Anything else: it is not known to be; `make guest-up`
# fails then. Nothing compiled and no SDP file is kept in the repository (build/ is ignored).
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
IMAGE_DIR="${IMAGE_DIR:-$HOME/qnx-img}"
QNX_SDP="${QNX_SDP:-$HOME/qnx800}"
SRC=qnx/image/secpol/steadyhand.secpol
BIN=build/secpol/steadyhand.bin
GUEST_BIN=/tmp/steadyhand.bin
MARK=/proc/boot/steadyhand-secpol.pushed
SCP=(scp -q -P 2222 -i "$IMAGE_DIR/guest_key" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no
     -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
guest() { qnx/run-guest.sh ssh "$@"; }
fail() { echo "policy     NOT in force: $*"; exit 1; }

mkdir -p build/secpol
if ! (. "$QNX_SDP/qnxsdp-env.sh" >/dev/null && secpolcompile -m -o "$BIN.new" "$SRC") >build/secpol/compile.log 2>&1; then
    sed 's/^/           /' build/secpol/compile.log
    fail "$SRC does not compile"
fi
mv "$BIN.new" "$BIN"
want="$(cksum <"$BIN")"

if [ "${1:-}" != force ]; then
    have="$(guest "cksum < /proc/boot/secpol.bin 2>/dev/null; cksum < $MARK 2>/dev/null" 2>/dev/null | tr '\n' '|')"
    if [ "$have" = "$want|$want|" ]; then
        echo "policy     already in force (steadyhand.secpol, checksum ${want%% *})"
        exit 0
    fi
fi

guest "rm -f $MARK; test ! -e $MARK" || fail "the mark of the earlier push could not be removed"
PUSH="$QNX_SDP/target/qnx/x86_64/bin/secpolpush"
"${SCP[@]}" "$BIN" "root@127.0.0.1:$GUEST_BIN.new" || fail "copy of the policy to the guest failed"
if [ "$(guest "cksum < /tmp/secpolpush 2>/dev/null" 2>/dev/null)" != "$(cksum <"$PUSH")" ]; then
    "${SCP[@]}" "$PUSH" root@127.0.0.1:/tmp/secpolpush || fail "copy of secpolpush to the guest failed"
fi
# One command, so that link and push are not separated by a login that could fail between them.
if ! guest "mv -f $GUEST_BIN.new $GUEST_BIN && chmod 755 /tmp/secpolpush && ln -sPf $GUEST_BIN /proc/boot/secpol.bin && /tmp/secpolpush $GUEST_BIN" >build/secpol/push.log 2>&1; then
    sed 's/^/           /' build/secpol/push.log
    fail "link or secpolpush failed in the guest"
fi
got="$(guest "cksum < /proc/boot/secpol.bin" 2>/dev/null)"
[ "$got" = "$want" ] || fail "no new ssh login after the push, or /proc/boot/secpol.bin is not the pushed file; restart the guest (make guest-down, make guest-up)"
guest "ln -sP $GUEST_BIN $MARK" || fail "the mark of the push could not be made"
echo "policy     pushed (steadyhand.secpol, checksum ${want%% *}); new ssh logins answer"
