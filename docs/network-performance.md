# mykernel network performance

This note records how the klwip network path was measured and what was
optimized. All numbers are host-side measurements using QEMU user networking
(`-netdev user`) under TCG, so they are indicative of the software path rather
than a hardware NIC benchmark.

## Test setup

- x86_64 target: `x86_64-qemu-q35-multiboot1`, `virtio-net-pci-transitional`
- AArch64 target: `aarch64-qemu-virt`, `virtio-net-device` (virtio-mmio)
- Guest addressing: `10.0.2.15/24`, gateway `10.0.2.2`
- Host download server: 64 MiB TCP stream on `10.0.2.2:8001`
- Host upload sink: TCP sink on `10.0.2.2:9001`
- Guest download: `wget -q -O - http://10.0.2.2:8001/big > /dev/null`
- Guest upload: `nc 10.0.2.2 9001 < /mnt/up8.bin` (8 MiB file)
- Five runs per direction; the host server records the elapsed time between
  accepting the connection and finishing the transfer.

## Results

Representative five-run medians (host-side timing):

| Target | TCP download | TCP upload |
| --- | --- | --- |
| x86_64 before optimization (`93c58a0`) | 22.6 MB/s | 15.4 MB/s |
| x86_64 after optimization | 26.6 MB/s (25.2-28.2) | 17.8 MB/s (16.8-19.1) |
| AArch64 after optimization | 16.2 MB/s (14.6-16.9) | 6.34 MB/s (6.18-6.52) |

The pre-optimization x86_64 sample is from the same QEMU user-net setup. Host
CPU frequency scaling and shared load make the run-to-run spread noticeable;
treat the percentages as approximate.

## Optimizations applied

- Raised the socket TCP receive queue from 16 to 160 pbufs and enabled lwIP
  window scaling with a `128 * TCP_MSS` receive window ([klwip_tuning.h](../src/net/klwip_tuning.h)).
- Batched RX buffer refill notifications instead of notifying the device once per
  received frame, with a periodic flush every 32 refills and at the end of a poll.
- Switched TX to one descriptor per frame (instead of separate header/frame
  descriptors).
- Added a direct `netif->linkoutput` path that copies a pbuf chain straight into
  the virtio TX buffer, removing the klwip helper's temporary 1514-byte frame
  copy.
- Coalesced TX queue notifications across a batch of lwIP send operations while
  keeping worker-generated ACKs immediate.
- Kept the network worker on CPU1 and made the IRQ handler only clear the device
  status and wake that worker.

Experiments that were tested and not kept:

- `TCP_SND_BUF 64 * TCP_MSS` with a larger window (no stable gain).
- A 192 MSS window with receive scale 3 (slower on this workload).
- Explicit `-accel tcg,thread=multi` and `-cpu max` for AArch64 (no stable gain;
  `-cpu max` was slower).

## kvirtio extraction

The virtio status/feature, split-virtqueue and legacy bus were later extracted
into the standalone `kvirtio` k* package. The network driver now lives in the
standalone `virtio_net` GitHub package and publishes a `kd_netdev`;
[klwip_port.c](../src/net/klwip_port.c) owns the lwIP netif adapter, worker, lock
and TX fast path. Hot descriptor/ring operations are `static inline` in the
kvirtio public header.

A same-host A/B was run with the pre-extraction tree (`4d03700`) and the
kvirtio tree, both immediately before and after the change:

| Target | pre-kvirtio download | kvirtio download | pre-kvirtio upload | kvirtio upload |
| --- | --- | --- | --- | --- |
| x86_64 | 17.3 MB/s | 15.7 MB/s | 12.0 MB/s | 11.4 MB/s |
| AArch64 | 7.2 MB/s | 6.8 MB/s | 2.4 MB/s | 3.4 MB/s |

These absolute values are lower than the earlier table because the host TCG/CPU
conditions changed; the pre- and post-extraction runs were back-to-back. The
differences are within the observed run-to-run spread, and all functional
network smoke tests passed on both architectures.

After the kd class/bus and driver-package extraction, functional `ping`, HTTP
`wget`, TCP `nc` and UDP `nc` tests passed on both architectures. Network
throughput measurements are sensitive to host TCG/CPU conditions; measure pre-
and post-change runs back-to-back when making performance claims.

## Remaining bottlenecks

QEMU user networking and TCG scheduling become the dominant limits at the rates
above. Further kernel-side gains would need features such as MSI-X/multi-queue,
checksum offload (requires lwIP integration), or a different host network
backend.
