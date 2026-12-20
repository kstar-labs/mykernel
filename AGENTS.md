# mykernel AI coding notes

## ks host ops

When implementing, reviewing, or changing ks host ops, read:

- `.kpm/vendor/ks/host/host_contract.toml`
- `.kpm/vendor/ks/include/ks_host_ops.h`
- `.kpm/vendor/ks/skills/ks-host-ops/SKILL.md`

Required host functions use the fixed symbol names from `ks_host_ops.h`. Optional
memory/task symbols have weak kproc defaults in the ks package. Do not hand-edit
`.kpm/vendor/ks/build/kpm/ks_host_ops.c`; change the contract and run `kpm sync`.

After changing host ops, run `kpm build`, `kpm doctor`, and the x86_64/AArch64 QEMU
smoke tests. Missing required symbols must fail at link time.
