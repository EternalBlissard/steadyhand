#!/bin/bash
# Build the custom QNX 8.0 x86_64 QEMU image: stock mkqnximage image plus the programs in
# hello-msg/, a boot self-test, and the project's security policy (docs/security.md):
# compiled here with `secpolcompile -m` (the same call qnx/secpol-push.sh makes, so the same
# bytes), placed in the boot image as /proc/boot/secpol.bin with the SDP's secpolpush beside
# it, and pushed by one line of ours in the boot script before any service starts
# (image/ifs_files.custom, image/ifs_start.custom). mkqnximage's own --policy and --secpol stay
# at none and no: those modes type the system's services, which this project does not do.
#
# The build replaces the image and with it the guest's disk (/tmp, /data/steadyhand-run).
#
#   qnx/build-image.sh            build programs and image
#
# Environment:
#   QNX_SDP    SDP install directory          (default ~/qnx800)
#   IMAGE_DIR  image work directory           (default ~/qnx-img, outside the repo)
#
# IMAGE_DIR/guest_key is an SSH key used only for this local guest; it is created on
# first use and never belongs in the repo. No SDP file, built image or compiled policy is
# committed: the image's policy is IMAGE_DIR/local/misc_files/steadyhand-secpol.bin.
set -euo pipefail

QNX_DIR="$(cd "$(dirname "$0")" && pwd)"
QNX_SDP="${QNX_SDP:-$HOME/qnx800}"
IMAGE_DIR="${IMAGE_DIR:-$HOME/qnx-img}"

# shellcheck disable=SC1091
source "$QNX_SDP/qnxsdp-env.sh" >/dev/null

cd "$QNX_DIR/hello-msg"
qcc -Vgcc_ntox86_64 -Wall -Wextra -Werror -O1 -o hello_msg hello_msg.c
qcc -Vgcc_ntox86_64 -Wall -Wextra -Werror -O1 -o net_probe net_probe.c -lsocket

mkdir -p "$IMAGE_DIR"
cd "$IMAGE_DIR"
[ -f guest_key ] || ssh-keygen -q -t ed25519 -N '' -C qnx-guest-local -f guest_key

# First run creates local/snippets; later runs reuse it. --force: the directory already holds
# guest_key by then, and mkqnximage refuses to start an image in a directory that is not empty.
[ -d local/snippets ] || mkqnximage --type=qemu --arch=x86_64 --noprompt --force \
    --ssh-ident="$IMAGE_DIR/guest_key.pub" >/dev/null

sed "s|@QNX_DIR@|$QNX_DIR|g" "$QNX_DIR/image/system_files.custom.in" > local/snippets/system_files.custom
cp "$QNX_DIR/image/post_start.custom" local/snippets/post_start.custom
cp "$QNX_DIR/image/ifs_files.custom" local/snippets/ifs_files.custom
secpolcompile -m -o local/misc_files/steadyhand-secpol.bin "$QNX_DIR/image/secpol/steadyhand.secpol"
echo "policy: $(cksum <local/misc_files/steadyhand-secpol.bin) (checksum and size of /proc/boot/secpol.bin in this image)"

mkqnximage --type=qemu --arch=x86_64 --noprompt --clean --build \
    --ssh-ident="$IMAGE_DIR/guest_key.pub" | tail -n 12
echo "image: $IMAGE_DIR/output/disk-qemu.vmdk"
