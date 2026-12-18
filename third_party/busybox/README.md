# BusyBox 1.37.0 asset

`assets/busybox-x86_64` is a static x86_64 BusyBox 1.37.0 executable built with
musl, the standalone-shell options enabled, and `-fno-pie -no-pie`.

The source tarball is included at
`third_party/busybox/busybox-1.37.0.tar.bz2`.  The exact build configuration is
in `busybox-1.37.0-standalone.config`.

Rebuild example:

```sh
tar -xjf busybox-1.37.0.tar.bz2 -C /tmp --strip-components=1
cp busybox-1.37.0-standalone.config /tmp/.config
make -C /tmp CROSS_COMPILE=x86_64-linux-musl- oldconfig
make -C /tmp CROSS_COMPILE=x86_64-linux-musl- \
    EXTRA_CFLAGS="-fno-pie" EXTRA_LDFLAGS="-no-pie"
```

BusyBox is distributed under the GNU General Public License version 2.
