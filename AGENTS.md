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
current experiment and are forwarded to ramfs in `src/host/ks_file_ops.c`.

Do not hand-edit `.kpm/vendor/ks/build/kpm/ks_host_ops.c`; change the contract and
run `kpm sync`. When an adapter is later extracted, move those forwarding functions
out of mykernel rather than reintroducing a hand-written ops table.

After changing host ops, run `kpm build`, `kpm doctor`, and the x86_64/AArch64 QEMU
smoke tests. Missing required symbols must fail at link time.
