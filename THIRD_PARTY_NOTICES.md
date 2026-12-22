# Third-party notices

## BusyBox 1.37.0

- Binaries: `assets/busybox-x86_64`, `assets/busybox-aarch64`
- Source: `third_party/busybox/busybox-1.37.0.tar.bz2`
- Configuration: `third_party/busybox/busybox-1.37.0-standalone.config`
- License: GNU General Public License version 2

## KPM package artifacts

`.kpm/vendor/` contains generated single-header artifacts from the
`kb`, `ktypes`, `km`, `kt`, `ks`, `kproc`, `kalg`, `klwext4`, `klwip`, `kvirtio`,
`kd`, `virtio_net` and `virtio_blk` projects. See their upstream repositories for
source and license details:

- https://github.com/kstar-labs/kb
- https://github.com/kstar-labs/ktypes
- https://github.com/kstar-labs/km
- https://github.com/kstar-labs/kt
- https://github.com/kstar-labs/ks
- https://github.com/kstar-labs/kproc
- https://github.com/kstar-labs/kalg
- https://github.com/kstar-labs/klwext4 (local checkout `../klwext4`; BSD-3-Clause,
  derived from the Avatar OS lwext4 fork; see `../klwext4/PROVENANCE.md`)
- https://github.com/kstar-labs/klwip (local checkout `../klwip`; BSD-3-Clause)
- https://github.com/kstar-labs/kvirtio (local checkout `../kvirtio`; MIT)
- https://github.com/kstar-labs/kd (local checkout `../kd`; MIT)
- https://github.com/kstar-labs/virtio_net (local checkout `../virtio_net`; MIT)
- https://github.com/kstar-labs/virtio_blk (local checkout `../virtio_blk`; MIT)
