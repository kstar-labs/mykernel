# virtio-blk and the ext4 disk image

`src/block/virtio_blk.c` is the mykernel virtio-blk driver. It uses the common
legacy transport in `src/virtio/virtio_transport.c` and the status/feature/queue
core from `kvirtio`.

## Disk image layout

`assets/virtio-blk.img` is a 20 MiB raw image:

- `[0, 16 MiB)` is an ext4 filesystem with `hello-from-virtio-blk.txt` and
  `dir/nested.txt`;
- `[16 MiB, 20 MiB)` is a zero tail outside the ext4 filesystem.

The tail is used by the driver-level raw read/write/flush selftest. The kernel
reads the ext4 superblock to determine the filesystem size and only tests a
sector after the filesystem, so the test does not touch ext4 metadata.

Rebuild the image with:

```sh
./tools/make-virtio-blk-image.sh
```

## QEMU wiring

The targets run through `tools/run-qemu.sh`, which first copies the pristine
seed `assets/virtio-blk.img` to `build/virtio-blk.img` when the working image does
not exist. QEMU then uses the working copy:

```text
-drive if=none,id=blk0,format=raw,file=build/virtio-blk.img
```

plus `virtio-blk-pci-transitional,drive=blk0` on x86_64 and
`virtio-blk-device,drive=blk0` on AArch64.

The working image is persistent across QEMU runs; the tracked seed in `assets/`
is never modified. Delete `build/virtio-blk.img`, or run with
`MYKERNEL_RESET_DISK=1`, to start again from the seed.

## Request path

- One queue, queue 0, 256 entries;
- one synchronous request at a time, serialized by a `kt_mutex`;
- a request is a descriptor chain of header, data pages and status;
- data buffers are split at page boundaries and each page is described by its
  physical address;
- IRQ routing uses vector `0x32` on x86_64 (IOAPIC GSI for the block PCI slot)
  and the virtio-mmio GIC SPI on AArch64;
- the interrupt handler acknowledges the device and wakes a wait queue; the
  waiting request checks the used ring and inspects the status byte;
- supported requests: `VIRTIO_BLK_T_IN`, `VIRTIO_BLK_T_OUT`,
  `VIRTIO_BLK_T_FLUSH`.

Legacy virtio-pci exposes the queue size as a device-defined read-only register.
QEMU reports 256 entries for both virtio-net and virtio-blk, so both mykernel
drivers use a 256-entry queue. The transport rejects a requested size that does
not match the register instead of letting the used ring layout mismatch.

## Ext4 integration

`mykernel_klwext4_init()` first tries `mykernel_virtio_blk_init()`:

- if a device is present, it reads the capacity and superblock, runs the raw
  selftest in the tail, registers `vda`, and mounts the existing ext4 filesystem
  at `/mnt/` without calling `ext4_mkfs`;
- if no device is present or the mount fails, it falls back to the original
  16 MiB RAM block device (`ram0`) and creates a filesystem there.

`mykernel_klwext4_flush_device()` issues `virtio_blk_flush` after
`ext4_cache_flush`. It is called by the boot selftest and by `vfs_fsync`.

## Verification

A boot log shows:

```text
virtio-blk: capacity=0x000000000000a000 sectors flush=yes
virtio-blk: raw selftest start
virtio-blk: raw selftest PASS
klwext4: vda 0x0000000000000014 MiB mounted at /mnt/
klwext4: vfs /mnt ready
klwext4: selftest PASS
```

The shell can then read the host marker and write new files:

```text
~ # cat /mnt/hello-from-virtio-blk.txt
hello from virtio-blk
~ # echo user-write > /mnt/user.txt
~ # cat /mnt/user.txt
user-write
```

The controller calls `mykernel_klwext4_sync()` after the user shell exits. This
runs `ext4_cache_flush()` and then the virtio-blk flush request before poweroff,
so files created in the shell survive the next boot.

## Current limits

- one outstanding request per device (no request queueing);
- no multiqueue, discard, write-zeroes or zone operations;
- persistence is provided by `build/virtio-blk.img`; the seed in `assets/` stays
  pristine, so delete the build copy to reset the guest filesystem;
- the raw selftest needs a tail beyond the ext4 filesystem and is skipped if the
  image has no reserved tail.
