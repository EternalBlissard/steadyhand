#!/bin/bash
# Build the G0 custom QNX 8.0 x86_64 QEMU image: stock mkqnximage image plus the
# programs in hello-msg/ and a boot self-test.
#
#   qnx/build-image.sh            build programs and image
#
# Environment:
#   QNX_SDP    SDP install directory          (default ~/qnx800)
#   IMAGE_DIR  image work directory           (default ~/qnx-img, outside the repo)
#
# IMAGE_DIR/guest_key is an SSH key used only for this local guest; it is created on
# first use and never belongs in the repo. No SDP file or built image is committed.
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

# First run creates local/snippets; later runs reuse it.
[ -d local/snippets ] || mkqnximage --type=qemu --arch=x86_64 --noprompt \
    --ssh-ident="$IMAGE_DIR/guest_key.pub" >/dev/null

sed "s|@QNX_DIR@|$QNX_DIR|g" "$QNX_DIR/image/system_files.custom.in" > local/snippets/system_files.custom
cp "$QNX_DIR/image/post_start.custom" local/snippets/post_start.custom

mkqnximage --type=qemu --arch=x86_64 --noprompt --clean --build \
    --ssh-ident="$IMAGE_DIR/guest_key.pub" | tail -n 12
echo "image: $IMAGE_DIR/output/disk-qemu.vmdk"
