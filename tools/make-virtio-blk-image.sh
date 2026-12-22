#!/bin/sh
# Rebuild assets/virtio-blk.img.
#
# Layout:
#   [0, 16 MiB)  ext4 filesystem with small marker files
#   [16 MiB, 20 MiB) zero tail reserved for the raw virtio-blk selftest
#
# The tail is intentionally outside the ext4 filesystem. The kernel can
# therefore verify raw sector read/write/flush without touching ext4 metadata.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
out=${1:-"$root/assets/virtio-blk.img"}
staging=$(mktemp -d)
trap 'rm -rf "$staging"' EXIT

mkdir -p "$staging/root/dir"
printf 'hello from virtio-blk\n' > "$staging/root/hello-from-virtio-blk.txt"
printf 'persistent-test\n' > "$staging/root/dir/nested.txt"

rm -f "$out"
truncate -s 16M "$out"
mke2fs -q -t ext4 -b 4096 -O ^has_journal -d "$staging/root" \
    -F -L mykernel "$out"
truncate -s 20M "$out"
