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
  Every lwIP entry point must hold `mykernel_klwip_lock()`; host syscall paths use
  the sleeping `kt_mutex`, not an IRQ-off spinlock.
- `ks` socket syscalls are enabled with `KS_ENABLE_NET=1`. The host-net table is
  registered through `ks_set_net_ops()` from `src/net/klwip_socket.c`; it is not
  part of the generated host-ops contract.
- Socket fds are ordinary `kproc_file` objects. `recvfrom` blocks by polling
  lwIP and the NIC, checking pending signals on each pass.
- The only implemented socket family is `AF_INET`/`SOCK_RAW`/`ICMP`. QEMU user
  networking is wired through legacy VirtIO-Net (PCI I/O BAR0 on x86_64,
  virtio-mmio on AArch64) with a fixed `10.0.2.15/24` address.
- `ks` still returns `ENOSYS` for getitimer/setitimer. Both architecture syscall
  dispatchers intercept those numbers and call `user_process_itimer_syscall()`.
  ITIMER_REAL state lives in `user_process`; the blocking socket loop raises
  SIGALRM when due. Keep this in mind before moving timer checks to a generic
  background path.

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
