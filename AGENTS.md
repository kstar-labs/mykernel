# mykernel AI coding notes

## ks host ops

When implementing, reviewing, or changing ks host ops, read:

- `.kpm/vendor/ks/host/host_contract.toml`
- `.kpm/vendor/ks/include/ks_host_ops.h`
- `.kpm/vendor/ks/skills/ks-host-ops/SKILL.md`

Memory/task/file/system/log host ops tables are generated from the ks host
contract. Required functions use the fixed symbol names from `ks_host_ops.h`.
Optional memory/task symbols have weak kproc defaults in the ks package; optional
system/log symbols have weak no-op/error defaults. File ops are all required in the
current experiment and are forwarded to `src/fs/vfs.c`, which dispatches to
ramfs (root/pseudo filesystems) or the ext4 mount under `/mnt`.

Do not hand-edit `.kpm/vendor/ks/build/kpm/ks_host_ops.c`; change the contract and
run `kpm sync`. When an adapter is later extracted, move those forwarding functions
out of mykernel rather than reintroducing a hand-written ops table.

After changing host ops, run `kpm build`, `kpm doctor`, and the x86_64/AArch64 QEMU
smoke tests. Missing required symbols must fail at link time.

## Syscall and scheduling context

Syscall entry saves the full trap frame and then enables interrupts on both
x86_64 and AArch64. Timer/reschedule IRQs may run during a syscall, but a user
process's kernel-side execution is not preempted on the IRQ return path; pending
scheduling is consumed at the syscall return boundary. Kernel threads remain
preemptible. Use sleeping `kt_mutex` locks in syscall paths (not long IRQ-off
spinlock sections), and keep spinlocks IRQ-safe.

## Network and interval timers

- lwIP is owned by `klwip` and initialized through `mykernel_klwip_init()`.
  Every lwIP entry point must hold `mykernel_klwip_lock()`; the lock is a
  `kd_mutex` backed by a sleeping `kt_mutex`, not an IRQ-off spinlock.
- `ks` socket syscalls are enabled with `KS_ENABLE_NET=1`. The host-net table is
  registered through `ks_set_net_ops()` from `src/net/klwip_socket.c`; it is not
  part of the generated host-ops contract.
- Socket fds are ordinary `kproc_file` objects. VFS forwards `read`/`write`/
  `fcntl`/`poll` for socket fds to `src/net/klwip_socket.c`.
- `AF_INET` TCP, UDP and raw ICMP sockets are implemented. TCP uses the lwIP raw
  API callbacks and an accept queue; UDP and raw keep packet queues. Blocking
  operations wait for the network worker and check pending signals/itimers.
- QEMU user networking is wired through legacy VirtIO-Net: x86_64 I/O BAR0 with
  PCI INTx routed through IOAPIC GSI 22 to vector 0x31, AArch64 virtio-mmio with
  GIC SPI `16 + slot`. The `virtio_net` driver package registers the IRQ through
  `kd_device.irq`, clears the device status and signals a driver-owned
  `kd_event`. `klwip_port.c` attaches the published `kd_netdev` as an lwIP netif
  and creates the CPU1-pinned `klwip` worker with `kd_worker_create()`; the
  worker waits on the netdev IRQ event and also polls every 10 ms for lwIP
  timers.
- `kd` 0.2.0 is the driver SDK core. `src/host/kd_host.c` implements runtime ops
  with km, kt and the direct map; `src/host/kd_class.c` stores the registered
  net/block class devices. Drivers use `kd_bus`/`kd_device`/`kd_driver`,
  `kd_netdev`/`kd_blkdev`, `kd_irq_*`, `kd_event_*`, `kd_mutex_*`,
  `kd_worker_*`, `kd_dma_map`, `kd_dma_alloc` and `kd_now_ns`. Do not make
  driver packages call `kt_wait_queue`, `kt_mutex`, `kt_task_create_kthread`,
  `km_host_virt_to_phys`, or include `kb`/`ks`/`klwip`/`klwext4`.
- `kd_event` is a binary event: signal sets it, a successful wait consumes it.
  IRQ handlers only signal; workers/requesters consume. A driver gets its
  `kd_irq` from `kd_device.irq` and never encodes vectors/SPIs.
- Virtio device state/feature negotiation, split virtqueues and the legacy
  virtio bus live in `kvirtio` 0.2.0. `src/virtio/kv_platform.c` only supplies
  the platform IRQ factory and AArch64 MMIO slot mapping. `virtio_net` and
  `virtio_blk` are standalone GitHub driver packages; they publish class devices and
  do not include lwIP or klwext4. Do not move net/block protocol semantics or
  lwIP/lwext4 policy into `kvirtio`.
- `recvmsg` control data is treated by ks as SCM_RIGHTS. `recv_fds` returns zero
  fds and forwards the receive; this makes BusyBox `nc -u -l`'s `IP_PKTINFO` +
  `MSG_PEEK` path work without real fd passing. Actual SCM_RIGHTS and socketpair
  are still unsupported.
- mykernel tunes lwIP through `KLWIP_CONFIG_HEADER=net/klwip_tuning.h`. The
  tuning enables TCP window scaling (`TCP_RCV_SCALE 2`, `TCP_WND 128 * TCP_MSS`)
  because the default 16-bit window is the throughput limit on this path.
- The `virtio_net` driver package batches RX refill and TX notify operations,
  uses one TX descriptor per frame, and consumes TX segment lists. The host
  `klwip_port.c` implements `netif->linkoutput` by turning a pbuf chain into
  `kd_net_segment`s, so the driver copies pbuf data directly into its TX buffer.
  The IRQ handler only clears the device status and signals the driver event;
  ACKs generated in the worker are not TX-batched. Hot queue operations
  (`kvirtio_queue_push`, used pop, descriptor alloc/free and IRQ ack) are
  `static inline` in the kvirtio public header; keep that placement unless a new
  measurement proves otherwise.
- `ks` still returns `ENOSYS` for getitimer/setitimer. Both architecture syscall
  dispatchers intercept those numbers and call `user_process_itimer_syscall()`.
  ITIMER_REAL state lives in `user_process`; blocking socket loops and
  `ramfs_poll()` raise SIGALRM when due. Keep this in mind before moving timer
  checks to a generic background path.

## virtio-blk and the ext4 disk

- The standalone `../virtio_blk` driver package owns the block request protocol
  (header/data/status chains, `IN`/`OUT`/`FLUSH`), serializes one synchronous
  request with a `kd_mutex`, and waits on a `kd_event` woken by the block IRQ.
  It publishes a `kd_blkdev`; `klwext4_port.c` is the host block adapter. The
  block IRQ is vector `0x32` on x86_64 and the virtio-mmio SPI on AArch64; both
  are hidden behind `kd_device.irq`.
- `tools/run-qemu.sh` copies the pristine seed `assets/virtio-blk.img` to
  `build/virtio-blk.img` if the working image is missing, then QEMU attaches
  that working copy through `virtio-blk-pci-transitional` (x86_64) or
  `virtio-blk-device` (AArch64). The working image is persistent; reset it by
  deleting `build/virtio-blk.img` or setting `MYKERNEL_RESET_DISK=1`. Rebuild the
  seed with `tools/make-virtio-blk-image.sh`.
- The image is 16 MiB ext4 plus a 4 MiB zero tail. `klwext4_port.c` reads the
  ext4 superblock size and runs the raw write/flush/read selftest only in the
  tail through `kd_blkdev_*`, then mounts `vda` read-write at `/mnt/`. If the
  device is absent or the mount fails, the boot falls back to the RAM `ram0` +
  `ext4_mkfs` path.
- `ext4_cache_flush()` is followed by `mykernel_klwext4_flush_device()` in
  `vfs_fsync()` and the boot selftest. The controller also calls
  `mykernel_klwext4_sync()` after the user shell exits so ext4 data and the device
  cache are flushed before poweroff. Do not add cache flushes that bypass the
  virtio-blk request path.
- Legacy virtio-pci exposes the queue size as a device-defined read-only
  register; QEMU reports 256 for both net and block. The kvirtio legacy bus
  rejects a requested size that does not match the register. Keep both drivers
  on 256-entry queues unless the queue allocation is taught to adapt to the
  device size.
- Current block limits: one outstanding request, no multiqueue, no discard or
  write-zeroes, and the raw selftest requires a tail beyond the ext4 filesystem.

## kalg

`kalg` is a ktypes-only data-structure library. mykernel currently uses
`kalg_vec` for the AArch64 user VM page list in `src/user/user_vm_aarch64.c`.

- Allocator: use `mykernel_kalg_allocator` from `src/core/kalg_alloc.c`; it wraps
  `mykernel_kmalloc`/`mykernel_kfree`.
- `mykernel_kmalloc` takes the memory lock internally. Do not call allocating
  container operations while holding a container lock unless the lock ordering
  is deliberate; reserve capacity first and use the non-allocating operation.
- The adapter guarantees small-object alignment up to the km slab minimum (16
  bytes) and page alignment for large objects; larger unsupported alignments
  are rejected.
- Keep fixed-storage `kalg_*_init_buffer` paths free of allocator calls.
