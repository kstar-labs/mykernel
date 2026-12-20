---
name: ks-host-ops
description: Use when implementing, reviewing, or changing ks host ops in a kernel. Read the ks host contract first, implement the fixed required symbols, rely on weak kproc defaults for optional ops, and verify with kpm build and link checks.
---

# ks host ops

## Read first

Before changing any host ops, read:

- `host_contract.toml` — the machine-readable ops contract;
- `host/ks_host_ops.h` — the fixed host symbol prototypes;
- `kpm/ks_host_defaults.c` — the weak kproc defaults for optional ops;
- the generated source in the consumer's `.kpm/vendor/ks/build/kpm/ks_host_ops.c` after `kpm sync`.

Never hand-edit the generated table. Change `host_contract.toml`, the prototypes,
or the defaults, then run `kpm sync --update`.

## Current generated contract

The experiment currently generates five tables: `ks_host_memory_ops`,
`ks_host_task_ops`, `ks_host_file_ops`, `ks_host_system_ops`, and
`ks_host_log_ops`. The generated function is `ks_host_ops_register()`.

Required memory symbols:

- `ks_host_memory_copy_from_user`
- `ks_host_memory_copy_to_user`
- `ks_host_memory_copy_string_from_user`
- `ks_host_memory_copy_string_to_user`
- `ks_host_memory_user_range_accessible`
- `ks_host_memory_total_pages`
- `ks_host_memory_free_pages`
- `ks_host_memory_page_size`
- `ks_host_memory_sigret_page`
- `ks_host_memory_alloc`
- `ks_host_memory_free`

Required task symbols:

- `ks_host_task_current_cpu_times`
- `ks_host_task_exec_current`

All 40 file fields are required. Required system fields are `monotonic_ns`,
`uptime_ms`, `delay_ms`, `current_cpu`, `cpu_count`, `reboot`, and `shutdown`;
`syscall_latency` is optional. The log fields `vprintf` and `vformat` are optional;
`write` is required.

Optional fields have weak defaults in `kpm/ks_host_defaults.c`. Memory/task
optional fields default to kproc; the optional system/log fields have no-op or
error-returning weak stubs. The host may override any of them by defining a
strong function with the same fixed name.

## Rules

1. Use the exact fixed symbol names from `ks_host_ops.h`; functions must have
   external linkage, not `static`.
2. Include `ks_host_ops.h` in every file that defines or calls these symbols so
   the compiler checks the prototypes.
3. Do not implement optional symbols unless the kernel needs different behavior.
   The weak kproc defaults already cover them.
4. Register all generated tables with `ks_host_ops_register()` at boot, before any
   `ks` syscall can run.
5. If a required symbol is missing, the generated table must fail at link time
   with an undefined reference. Do not add a weak stub for a required op.
6. file/system/log ops are generated too. File ops are all required in the current
   experiment; if you add an optional file default, put it in the package defaults
   and update this skill.

## Semantic checks

- `copy_from_user` / `copy_to_user` / string copies must operate through the
  user page table and return 0 or a negative error; they must not fault on bad
  user addresses.
- `user_range_accessible` must not have side effects.
- `exec_current` must leave the process unchanged on failure and switch the
  image/frame on success.
- `current_cpu_times` may be called from syscall context; fill both outputs when
  non-NULL.
- The optional memory/task defaults are only defaults. If overriding one, preserve
  the documented kproc/ks semantics, especially for signals/futex, task policy,
  TLS, `clone`, `wait`, and `exec`.
- File ops must preserve the documented fd/path, permission, buffer, and errno
  semantics; they are currently direct ramfs adapters in mykernel.
- `ks_host_log_write` must be safe in syscall/log context; the optional log
  formatting hooks may be left to their weak defaults.

## Verification

Run, as applicable:

```sh
kpm sync --update
kpm build
kpm doctor
```

For mykernel, also run the x86_64 and AArch64 QEMU smoke tests. To verify the
link-time contract itself, remove or rename a required symbol and confirm the
link fails with an undefined reference to the fixed name.
