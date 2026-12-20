# BusyBox 1.37.0 assets

`assets/busybox-x86_64` and `assets/busybox-aarch64` are static BusyBox 1.37.0
executables built with musl, the standalone-shell options enabled, and
`-fno-pie -no-pie`. Both use the same architecture-neutral configuration.

The source tarball is included at
`third_party/busybox/busybox-1.37.0.tar.bz2`.  The exact build configuration is
in `busybox-1.37.0-standalone.config`.

Rebuild examples:

```sh
# x86_64
rm -rf /tmp/bb-x86_64 && mkdir -p /tmp/bb-x86_64
tar -xjf busybox-1.37.0.tar.bz2 -C /tmp/bb-x86_64 --strip-components=1
cp busybox-1.37.0-standalone.config /tmp/bb-x86_64/.config
make -C /tmp/bb-x86_64 CROSS_COMPILE=x86_64-linux-musl- oldconfig
make -C /tmp/bb-x86_64 CROSS_COMPILE=x86_64-linux-musl- \
    EXTRA_CFLAGS="-fno-pie" EXTRA_LDFLAGS="-no-pie"

# AArch64
rm -rf /tmp/bb-aarch64 && mkdir -p /tmp/bb-aarch64
tar -xjf busybox-1.37.0.tar.bz2 -C /tmp/bb-aarch64 --strip-components=1
cp busybox-1.37.0-standalone.config /tmp/bb-aarch64/.config
make -C /tmp/bb-aarch64 CROSS_COMPILE=aarch64-linux-musl- oldconfig
make -C /tmp/bb-aarch64 CROSS_COMPILE=aarch64-linux-musl- \
    EXTRA_CFLAGS="-fno-pie" EXTRA_LDFLAGS="-no-pie"
```

BusyBox is distributed under the GNU General Public License version 2.
