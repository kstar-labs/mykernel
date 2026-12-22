#!/bin/sh
# Run a target through a persistent virtio-blk working image.
#
# assets/virtio-blk.img is the pristine seed image. The first run copies it to
# build/virtio-blk.img; later runs keep that working image so files created in
# the guest persist. Remove build/virtio-blk.img (or set
# MYKERNEL_RESET_DISK=1) to start from the seed again.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"

mkdir -p build
if [ "${MYKERNEL_RESET_DISK:-0}" = "1" ] || [ ! -f build/virtio-blk.img ]; then
    cp assets/virtio-blk.img build/virtio-blk.img
fi

exec "$@"
