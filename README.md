# mykernel

这是一个使用 KPM k* 库（`kb` / `km` / `kt` / `ks` / `kproc` / `kalg` / `klwext4` / `klwip` / `kvirtio` / `kd` / `virtio_net` / `virtio_blk`）逐步实现的测试 kernel。目前可以做到：

- 从 Multiboot1 启动到高半区 x86_64 内核；AArch64 从 QEMU virt 的 raw ARM64 Image 启动到高半区内核；
- 启动 4 个 CPU 并运行 `kt` 调度器；
- 初始化 PMM 和 slab，并提供 `kmalloc`/`kfree`；
- 由 `kproc` 建立用户进程地址空间、装载 ELF64、构造 Linux 初始栈并进入 ring3 / EL0；AArch64 的 VM 页列表由 `kalg_vec` 管理；
- `kproc` 持有 Linux 每进程状态（signal/futex/task policy/credentials/process groups）、fd 表、文件对象引用和用户区 mmap/mremap；
- 通过 `ks` 分发 Linux syscall；
- 提供只读 ramfs（作为 host 文件对象和业务实现）；
- 完成 klwext4 + virtio-blk：从 QEMU raw disk 读取 ext4 镜像并挂载到 `/mnt`，无设备/挂载失败时回退到 16 MiB RAM block device；启动时做 virtio-blk raw read/write/flush 自测、ext4 自测和 4 MiB 顺序读写探针；
- 完成 klwip 网络栈：lwIP 2.2.0、VirtIO-Net（x86_64 PCI / AArch64 MMIO，中断 + 独立网络 worker）、ks TCP/UDP/RAW socket，并可用 BusyBox `ping`、`nc` 和 `wget`（HTTP）；
- 抽出 kvirtio 通用 virtio 核心（status/feature、split virtqueue、avail/used ring、queue setup/notify）和 legacy virtio bus（x86 PCI / AArch64 MMIO）；mykernel 只保留平台 IRQ/mmio 适配；
- 抽出 kd 驱动 SDK core：IRQ、event、mutex、worker、DMA 映射/分配、时间、分配、device/driver/bus 和 net/block class 接口；
- 把 virtio-net、virtio-blk 抽成独立驱动包；驱动只依赖 `kd` + `kvirtio`，mykernel 负责 lwIP/klwext4 class 适配；
- 由 `kproc_process` + `kt task_ext` 管理用户任务，支持 `fork`/`execve`/`wait`/`exit`；
- 启动可交互 BusyBox shell；嵌入的 83 个 applet 都暴露在 `/bin/` 下。

目标不是替代 Linux，而是展示一套逐步搭建的、可运行真实用户态程序的极简内核：

```text
boot
  -> high-half kernel
  -> 4 CPUs online
  -> PMM / slab
  -> kproc process / address space / ELF / Linux initial stack
  -> kproc Linux state + fd table + file mmap/mremap
  -> ring3/EL0 + SYSCALL/SVC
  -> ks Linux syscall dispatcher
  -> kproc fork/exec/wait + kt tasks
  -> minimal ramfs
  -> interactive busybox shell
```

## 快速开始

需要：

- Linux 主机
- `kpm` 构建工具：https://github.com/kstar-labs/kpm
- QEMU；x86_64 target 使用 `qemu-system-x86_64`，AArch64 target 使用 `qemu-system-aarch64`
- 使用 AArch64 target 时需要 `aarch64-linux-gnu-gcc`、`aarch64-linux-gnu-ar` 和
  `aarch64-linux-gnu-objcopy`

仓库已经包含构建所需的 `.kpm/vendor/` 生成头；不需要先执行 `kpm sync`。默认 target 是
`x86_64-qemu-q35-multiboot1`；AArch64 target 名为 `aarch64-qemu-virt`。

`kb`、`km`、`kt`、`kproc`、`ks`、`kalg`、`klwext4`、`klwip`、`kvirtio` 的单头实现单元由各自 package 的
`[build].sources` 提供；`kd` 是 header-only 的驱动 SDK core；`virtio_net`、`virtio_blk` 是独立驱动包。`kpm sync` 会把实现包 stage 到
`.kpm/vendor/<package>/kpm/`，构建时自动加入依赖该包的 compile group，因此源码树中不再保存
`*_impl.c`。`ks` 的
实现源仍依赖 mykernel 提供的 `src/host/ks_shim.h`。

`klwext4`、`klwip`、`kvirtio`、`kd`、`virtio_net`、`virtio_blk` 目前通过本地路径 `../klwext4`、`../klwip`、`../kvirtio`、`../kd`、`../virtio_net`、`../virtio_blk` 引入，vendor 中已经包含生成头；包发布到
远端后把 `kpm.toml` 中的 source 改为对应 Git commit 即可。

`ks` 的 memory/task/file/system/log 五组 host ops 都由 ks package 的
`host_contract.toml` 生成固定符号名的函数指针表和 `ks_host_ops_register()`。
mykernel 只实现 required 和需要覆盖的固定名字函数；optional ops 由 ks package 提供
weak 默认实现。file 组的回调由 `src/host/ks_file_ops.c` 转发到 VFS，再由 VFS 路由到
ramfs 或 ext4。`AGENTS.md` 和
`.kpm/vendor/ks/skills/ks-host-ops/SKILL.md` 给出了 AI coding 时遵循同一契约的流程。

```sh
# x86_64
kpm build
kpm run

# AArch64
kpm build --target aarch64-qemu-virt
kpm run --target aarch64-qemu-virt
```

启动后会在串口得到 BusyBox shell：

```text
~ # ls
bin  dev  etc  hello  mnt
~ # ls /bin
[  [[  ash  awk  ...  whoami  xargs  usertest
~ # busybox --list | wc -l
83
~ # pwd
/
~ # echo done
done
~ # cat /hello
hello from rootfs
~ # echo hello | grep hell
hello
~ # seq 1 5 | tail -2
4
5
~ # whoami
root
~ # exit
```

`kpm run` 使用 `-serial stdio`，因此可以直接在终端输入命令。交互式输入需要等待
shell 提示符出现后再输入；如果通过管道提前灌入命令，请在命令前加一个延迟或一个
空白字节。

## 启动日志

下面是一次 `kpm run` 的实际串口输出（启动阶段，省略了 QEMU 首行心跳字符）：

```text
kb: x86_64 multiboot1 entry
kb: platform=qemu-q35 cpu_count=0x0000000000000004 memory_regions=0x0000000000000009
kb: bootloader=qemu
kb: handoff -> kb_payload_entry
mykernel: kb boot ok
elf: embedded test image bytes=0x0000000000003fc8
memory: km 0.3.0
memory: usable ranges=1 managed pages=65247 free pages=64645 reserved pages=602
memory: allocated page=0x0000000000100000
memory: free pages after test=64645
memory: slab/kmalloc ready
mykernel: memory init complete
tss: BSP TSS loaded, TR=0x0000000000000030
ks: minimal host ops registered
syscall: MSRs configured
kt: time source=pit highres=0x0000000000000001 oneshot=0x0000000000000000
smp: cpu ready=0x0000000000000001
smp: cpu ready=0x0000000000000002
smp: cpu ready=0x0000000000000003
smp: all APs ready
kt: AP schedulers online
kt: controller enqueued
kt: workers joined, cpu mask=0x000000000000000f
kt: kt demo complete
klwext4: stage 1 start
virtio-blk: capacity=0x000000000000a000 sectors flush=yes
virtio-blk: raw selftest start
virtio-blk: raw selftest PASS
klwext4: vda 0x0000000000000014 MiB mounted at /mnt/
klwext4: vfs /mnt ready
klwext4: selftest PASS
klwext4: perf seq_write bytes=4194304 ns=... MiB/s=...
klwext4: perf seq_read bytes=4194304 ns=... MiB/s=...
klwext4: stage 1 PASS
klwip: selftest start
klwip: loopback stack ready
virtio-net: mac=52:54:00:12:34:56 ip=10.0.2.15/24
klwip: selftest PASS
klwip: worker started
kt: entering embedded user ELF
~ # ls
bin  dev  etc  hello  mnt
~ # pwd
/
~ # ping -c 2 10.0.2.2
PING 10.0.2.2 (10.0.2.2): 56 data bytes
64 bytes from 10.0.2.2: seq=0 ttl=255 time=... ms
64 bytes from 10.0.2.2: seq=1 ttl=255 time=... ms

--- 10.0.2.2 ping statistics ---
2 packets transmitted, 2 packets received, 0% packet loss
~ # exit
ks: user exit status=0x0000000000000000
```

AArch64 target 的串口输出示例（节选）：

```text
kb: aarch64 entry boot_el=0x0000000000000001 current_el=0x0000000000000001 vhe=0x0000000000000000 dtb=0x0000000048000000
kb: platform=qemu-virt cpu_count=0x0000000000000004 memory_regions=0x0000000000000001
kb: handoff -> kb_payload_entry
mykernel: kb boot ok
memory: km 0.3.0
syscall: AArch64 EL0 vector ready
kt: time source=cntpct highres=0x0000000000000001 oneshot=0x0000000000000001
smp: all APs ready
kt: workers joined, cpu mask=0x000000000000000f
kt: entering embedded user ELF
~ # /bin/usertest
aarch64-usertest-ok
```

## klwext4 与 virtio-blk 磁盘

`klwext4` 已作为 KPM 包接入两个 target，源码入口在：

```text
src/fs/klwext4_port.c      allocator ops、kd_blkdev class 适配、RAM block ops、全局 kt_mutex、挂载
src/fs/klwext4_selftest.c  启动自测和 4 MiB 顺序读写探针
src/fs/vfs.c               /mnt 挂载表、ramfs/ext4 分发、ext4 OFD 和元数据转换
../virtio_blk/             legacy virtio-blk 驱动包（kd_blkdev）
```

当前启动流程：

- `mykernel_virtio_init()` 探测 legacy virtio 设备；`virtio_blk` 驱动包 probe 后
  读取 capacity、建立 queue 0，并通过 `kd_blkdev_register()` 发布块设备；
- `mykernel_klwext4_init()` 从 `kd` class backend 取得 `vda`，读取 ext4 superblock，
  确定文件系统大小；如果镜像末尾有预留空间，先在预留区内执行 raw
  write/flush/read 自测，不碰 ext4 元数据；
- 注册 `vda`（512 字节扇区），把镜像中已有的 ext4 挂载到 `/mnt/`，不执行
  `ext4_mkfs`；
- 没有 virtio-blk 设备、或单独挂载失败时，回退到原来的 16 MiB RAM block device
  `ram0`，再执行 `ext4_mkfs`；
- allocator 使用 `klwext4_ops` 桥接 `mykernel_kmalloc`/`kfree`，带隐藏 size header
  以支持 `realloc`；
- 所有 ext4 调用由一把全局 `kt_mutex_t` 串行化；
- 启动时运行文件读写、rename、目录扫描和删除自测，然后运行 4 MiB 顺序写/读探针；
- 块请求由 `virtio_blk` 驱动包使用 `kd_irq`/`kd_event`/`kd_mutex`/`kd_dma_map` 完成；`ext4_cache_flush()` 之后通过 `mykernel_klwext4_flush_device()` 调用 `kd_blkdev_flush()`
  `VIRTIO_BLK_T_FLUSH`；`vfs_fsync()` 和启动自测都走这条路径；
- 为容纳 lwext4 的 64-block bcache，`km` slab 的 `max_large` 从 16 提升到 128。

磁盘镜像、QEMU 参数、请求格式和当前限制见
[docs/virtio-blk.md](docs/virtio-blk.md)。target 通过 `tools/run-qemu.sh` 把
`assets/virtio-blk.img` 作为种子复制到 `build/virtio-blk.img`，之后一直使用
这个工作镜像；用户创建的文件会持久化。删除 `build/virtio-blk.img` 或设置
`MYKERNEL_RESET_DISK=1` 可恢复种子镜像。

把该挂载暴露给用户态：

- `vfs` 用 mount table 将 `/mnt` 路由到 ext4，其余路径继续走 ramfs；
- `ks_host_file_*` 全部先进入 VFS，再按路径或 fd 所属后端分发；
- 两个架构的 syscall 入口都在完整保存 trap frame 后打开中断；timer IRQ 只记录
  `need_resched`，中断返回路径不会抢占用户进程的内核侧（syscall/trap handler），
  待处理调度在 syscall 返回边界消费；内核线程仍按可抢占模型处理；
- ext4 打开文件/目录使用独立的 OFD，挂在 `kproc_file` 上；最后一个 fd 引用释放时
  通过 release 回调关闭 ext4 句柄；
- 支持 `/mnt` 下的 open/read/write/lseek/fstat/getdents64、目录创建删除、rename、
  unlink、access、chmod/chown、utimensat、statfs、linkat/symlinkat/readlinkat 等
  host 操作；
- BusyBox 已验证可以执行 `ls`、`cat`、`echo >`、`>>`、`mkdir`、`mv`、`cp`、`rm`、
  `rmdir`、`find`、`du`、`stat`、`stat -f`、`chmod`、`chown`、`touch`、`tar`
  等操作；`tar` 解包验证了硬链接、symlink 创建和 symlink 的 readlink 显示，
  也验证了 FIFO 节点创建。`/mnt` 是可写 ext4，后端是 virtio-blk 镜像或 RAM 回退。

当前边界的要点：

- `/` 仍然是只读 ramfs，`/mnt` 是唯一挂载的 ext4 子树；rootfs 还未切到 ext4；
- QEMU target 使用 `build/virtio-blk.img` 持久化工作副本，`assets/virtio-blk.img`
  是不变种子；删除工作副本或设置 `MYKERNEL_RESET_DISK=1` 可重置。没有 virtio-blk
  时回退到每次启动重新创建的 RAM 盘；
- ext4 文件还不支持文件 mmap，poll/epoll 对 ext4 普通文件的语义也未完整接入；
- lwext4 的路径查找不解析 symlink；`symlinkat`/`readlinkat` 可以创建/查询链接，
  但 `open` 不会跟随 symlink，`mknodat` 也只创建节点而没有设备 I/O；
- `/mnt` 的 ext4 mount 由启动阶段持有，用户态 `mount(2)`/`umount2(2)` 只支持
  ramfs 挂载，不能创建或移除 ext4 mount；
- open 的 ext4 OFD 执行 fstat/fchmod/fchown 时仍按其打开时保存的路径查找；
  rename/unlink 后这些元数据操作可能不反映原 inode，open 后 unlink 也尚未实现；
- 精确墙钟时间尚未接入，当前文件时间戳基于单调时钟/开机秒数；
- virtio-blk 当前一次只提交一个同步请求、单 queue、queue size 256；还不支持
  multiqueue、discard、write-zeroes 或 zone 操作。

## kd 驱动 SDK

`kd` 0.2.0 已作为 KPM header-only 包接入两个 target，host 实现位于：

```text
src/host/kd_host.c     runtime host ops（alloc/time/DMA/event/mutex/worker/log）
src/host/kd_class.c    net/block class 设备注册存储
src/virtio/kv_platform.c mykernel kvirtio platform ops 和 IRQ 工厂
```

当前提供：

- `kd_irq_*`：IRQ 由平台/总线提供的 `struct kd_irq` 对象表示；
- `kd_event_*`：二值事件，IRQ 置位、worker/请求等待消费；
- `kd_mutex_*`：映射到 `kt_mutex`，用于 lwIP 全局锁和块设备请求锁；
- `kd_worker_*`：由宿主创建 pinned 内核线程；
- `kd_dma_map/unmap`、`kd_dma_alloc/free`：驱动不再直接调用 `km_host_virt_to_phys`；
- `kd_now_ns`、`kd_alloc/free`、`kd_log`；
- `kd_bus`/`kd_device`/`kd_driver`：通用匹配、probe/remove；
- `kd_netdev`、`kd_blkdev`：薄 class vtable，不包含 lwIP/lwext4。

当前 `virtio_net`/`virtio_blk` 驱动包分别使用这两个 class；mykernel 的
`klwip_port.c` 和 `klwext4_port.c` 是 class backend。仍不做 PM、热插拔、DTS/ACPI、
sysfs、多设备 class 后端或复杂 IRQ 域。

## klwip 网络栈与 VirtIO-Net

`klwip` 已作为 KPM 包接入两个 target，网络源码入口在：

```text
src/net/klwip_port.c       lwIP 初始化、kd_netdev class 适配、kd mutex/worker/event
src/net/klwip_selftest.c   UDP loopback 自测
src/net/klwip_socket.c     ks host-net ops（TCP/UDP/RAW ICMP socket）
src/virtio/kv_platform.c   mykernel kvirtio platform ops 和 IRQ 工厂
../virtio_net/             legacy virtio-net 驱动包（kd_netdev）
```

当前行为：

- 依赖 `klwip` 0.1.0；lwIP 2.2.0 的 NO_SYS IPv4 raw API 在启动时初始化，loopback 始终存在；
- virtio 设备状态/feature 协商、split virtqueue、descriptor/avail/used ring 与 legacy virtio bus 由 `kvirtio` 0.2.0 提供；mykernel 只提供 `kvirtio_host_ops` 的 IRQ 工厂和 AArch64 MMIO slot 枚举；
- `virtio-net`/`virtio-blk` 驱动包通过 `kd_driver` 注册到 kvirtio bus，通过 `kd_netdev`/`kd_blkdev` 发布设备；
- `now_ms` 通过 `kd_now_ns()`，随机数使用库内 xorshift32，断言失败时打印并关机；
- 网卡使用 legacy VirtIO，并接入中断：
  - x86_64 q35 使用 `virtio-net-pci-transitional` 的 I/O BAR0，PCI INTx 经 IOAPIC GSI 22 路由到 vector 0x31；
  - AArch64 virt 使用 `virtio-net-device` 的 virtio-mmio，GIC SPI 为 `16 + slot`；
  - `virtio_net` 驱动包通过 `kd_irq_request()` 注册 IRQ handler，读取并清除设备中断状态，再 signal 驱动持有的 `kd_event`；
  - [klwip_port.c](src/net/klwip_port.c) 从 `kd` class backend 取得 `kd_netdev`，包装为 lwIP netif，并通过 `kd_worker_create()` 创建 pinned 在 CPU1 的 `klwip` 内核线程；worker 等待 netdev 的 IRQ event，也会以 10 ms 超时运行 lwIP 定时器；
  - 驱动包的 RX/TX 队列各 256 项，队列和 DMA 缓冲区通过 `kd_dma_alloc()` 初始化；
  - 固定网络配置为 `10.0.2.15/24`，默认网关 `10.0.2.2`；
  - `kpm run` 自动加入 `-netdev user,id=net0` 和对应 VirtIO-Net 设备；
- 打开 `KS_ENABLE_NET=1`，启动时通过 `ks_set_net_ops()` 注册 host-net 后端；
  socket fd 是普通 `kproc_file`，因此 `dup`/`dup2`/`fork`/`close` 走现有 fd 生命周期；
- 已实现 `AF_INET` 下的 `SOCK_STREAM`、`SOCK_DGRAM` 和 `SOCK_RAW`：
  - TCP：`bind`、`listen`、`accept`、`connect`、`read`/`write`、`recv`/`send`、`shutdown`、`poll`；
  - UDP：`bind`、`connect`、`sendto`、`recvfrom`、`read`/`write`、`poll`；
  - RAW ICMP：保留 `ping` 使用的 `sendto`/`recvfrom` 路径；
  - socket 的 `read`/`write`/`fcntl`/`poll` 由 VFS 转发到 [klwip_socket.c](src/net/klwip_socket.c)；
  - 阻塞操作会等待网络 worker 的结果，并检查 `setitimer` 和 pending signal；非阻塞 fd 返回 `EAGAIN`；
- 已验证：
  - `ping -c 2 127.0.0.1` 和 `ping -c 2 10.0.2.2`；
  - `wget -O /mnt/hello.txt http://10.0.2.2:8000/hello.txt`，下载 `hello-from-host-http`；
  - `nc` TCP 连接 host、guest 内 `nc -l`/`nc` 回环收发；
  - `nc -u -l`/`nc -u` 回环 UDP 收发；
- 网络性能测量和优化记录见 [docs/network-performance.md](docs/network-performance.md)：
  - 通过 [klwip_tuning.h](src/net/klwip_tuning.h) 启用 TCP window scaling（`128 * TCP_MSS`）；
  - 批次化 RX refill/TX notify、单描述符 TX、pbuf 直写 TX buffer；
  - x86_64 64 MiB TCP 下载中位数约 26.6 MB/s，8 MiB TCP 上传约 17.8 MB/s。
- `ks` 的 `setitimer`/`getitimer` 仍返回 `ENOSYS`，mykernel 在两个架构的 syscall 分发入口
  拦截这两个号，在 `user_process` 中保存 ITIMER_REAL 状态；阻塞 socket 等待路径和
  `ramfs_poll()` 会检查到期并投递 `SIGALRM`。这是为了支持 BusyBox `ping`/`nc`/`wget`
  的周期发包、连接超时和轮询超时。

尚未实现：

- IPv6、DHCP；
- `socketpair`、SCM_RIGHTS fd 传递（`send_fds`/`recv_fds` 目前只返回无 fd 的空携带数据，
  用于兼容 `nc -u -l` 的 `IP_PKTINFO`/`MSG_PEEK` 路径）；
- `sendmsg` 的 IP_PKTINFO 等辅助数据；`wget` 的 HTTP 已验证，HTTPS 依赖的
  `socketpair`/TLS helper 尚未实现；
- `ifconfig`/`ip`/`route` 需要的 socket ioctl 和 `/proc/net`；
- 网卡 MSI-X、多队列、独立 RX/TX 中断上下文；当前是 legacy INTx/SPI 唤醒单 worker，
  worker 内串行处理 RX/TX 和 lwIP；
- `setitimer` 目前只支持 ITIMER_REAL，且到期检查发生在用户进程的阻塞等待/轮询路径，
  不是通用内核定时器。

## 当前能力

- x86_64，Multiboot1，QEMU q35，4 个 CPU；AArch64，QEMU virt raw ARM64 Image，GICv3，4 个 CPU。
- 内核迁移到高半区；用户地址空间拥有独立低地址页表（AArch64 使用 TTBR0/TTBR1）。
- `kb` 引导、AP bring-up；x86_64 支持 LAPIC/IOAPIC，AArch64 支持 GICv3。
- `km` bitmap PMM，以及基于 PMM 的 slab/kmalloc。
- `kt` 调度器、每 CPU idle、timer、任务上下文切换和 IPI；AArch64 使用 ARM Generic Timer。
- x86_64 支持 BSP TSS、ring3 入口和 trap/exception 分发；AArch64 支持 EL1 异常向量、EL0/SVC 和完整 FP/SIMD 现场保存。
- x86_64 使用 `SYSCALL`/`iretq`；AArch64 使用 EL0 sync vector 和 `eret`。
- `ks` Linux syscall 分发，以及用户指针 copy/check；AArch64 使用 AArch64 syscall 号和 ABI 帧。
- `kproc` 提供 ELF64 `ET_EXEC` 装载、Linux 风格初始栈（argc/argv/envp/auxv）、
  `brk`/匿名及文件 `mmap`/`mprotect`/`mremap`、Linux 每进程状态、fd 表、进程对象
  和 `fork`/`exec`/`wait`/`exit`。
- 只读 ramfs：`/`、`/bin`、`/dev`、`/etc`、`/hello` 等；
  `/etc/passwd`、`/etc/group` 提供 root 用户信息。
- klwext4 + virtio-blk：QEMU raw disk 的 ext4 挂载（无设备时回退 PMM RAM block
  device）、allocator/block ops、全局 FS mutex、启动自测和顺序吞吐探针；`/mnt`
  是 VFS 挂载的可写 ext4 子树。
- klwip 网络：lwIP 2.2.0 IPv4 raw API、loopback、VirtIO-Net（PCI/MMIO、INTx/SPI 中断和
  独立网络 worker）、TCP/UDP/RAW socket、`ping`/`nc`/`wget`（HTTP）；固定 IP 为
  `10.0.2.15/24`，网关 `10.0.2.2`。
- BusyBox 1.37.0 静态镜像（x86_64 和 AArch64 各一份），使用 standalone shell；
  内嵌 83 个 applet，全部以 `/bin/<applet>` 形式暴露。
- 用户进程通过 `kproc_process` 管理，`kt task_ext`（`KT_TASK_DOMAIN_UTHREAD`）
  只负责调度绑定；任务切换时同步用户页表、TSS 内核栈（x86_64）和 FS base/TLS（AArch64
  使用 TPIDR_EL0）。signal、futex、
  task policy、credentials、process groups、fd 表和 clear_child_tid 都由 `kproc`
  持有。
- `fork`/`exec`/`wait` 经 `kproc` 与 `ks` host ops 实现；`kproc` 负责地址空间克隆、
  fd 表复制、ELF/初始栈重建和 `kt` 任务回收。ramfs 与 ext4 通过 VFS 提供文件业务，
  文件对象引用由 `kproc_file` 管理。
- 通过 `ks` 的 `exec_current` 宿主操作和 `kproc_process_exec()` 支持 `execve`，
  可从 shell 执行 `/bin` 下的所有 BusyBox applet。
- `ks` 的 host task ops 大多数直接指向 `kproc` 函数，mykernel 只剩 `exec_current`、
  CPU 时间等少量 host glue。
- 交互式命令：`ls`、`cat`、`grep`、`sed`、`awk`、`seq`、`wc`、`whoami`、`vi`、`exit` 等。
- x86_64 BSP 已启用 `EFER.NXE`；AArch64 使用 4 KiB 页和 TTBR0/TTBR1 分离。用户页权限
  来自 `kproc` 的 ELF/栈/内存策略。

## 目录结构

```text
src/main.c                  内核入口
src/arch/                   x86_64 与 AArch64 架构入口、trap/CPU/SMP/中断控制器
src/arch/aarch64/           AArch64 向量、GICv3、初始用户态入口等
src/core/                   内存、串口、backtrace 和 kalg allocator 适配
src/embed/                  内嵌 BusyBox 与 usertest 镜像封装
src/fs/                     ramfs、VFS、klwext4 kernel port 和启动自测
src/host/                   kb/km/kt/ks/kd host ports、kd class backend 和注册
src/net/                    klwip host ops、lwIP 初始化、socket 层和自测
src/virtio/                 mykernel kvirtio platform ops 和 IRQ 工厂
src/user/                   kproc host port（页表/任务/镜像装载 glue）和用户模式入口
targets/                    KPM target 构建图
linker/                     x86_64 与 AArch64 内核链接脚本
user_test/                  嵌入式测试 ELF 的小程序（x86_64 与 AArch64）
assets/busybox-x86_64       静态 x86_64 BusyBox 镜像
assets/busybox-aarch64      静态 AArch64 BusyBox 镜像
assets/virtio-blk.img       20 MiB 测试磁盘（16 MiB ext4 + 4 MiB raw tail）
tools/make-virtio-blk-image.sh  重建上述种子磁盘
tools/run-qemu.sh           首次把种子复制到 build 工作镜像后启动 QEMU
third_party/busybox/        BusyBox 源码与构建配置
.kpm/vendor/                KPM 生成的 k* 单头文件（已 vendored，含 kproc、kalg）
```

## 已知限制

- 当前实现是教学/演示性质，不是生产内核。
- 用户任务目前只支持 CPU0；`CLONE_VM` 线程和跨 CPU 用户任务尚未实现。
- AArch64 目前只支持 QEMU virt、EL1、GICv3、4 KiB 页和内置设备地址；不支持其它板卡、
  EL2/VHE、DTS 解析或 64 KiB 页。
- AArch64 的基础信号帧和 `rt_sigreturn` 路径已接入，但 `SA_RESTART` 重启语义尚未实现。
- 后台任务和作业控制尚未实现；前台 `fork`/`exec`、管道和多子进程 `wait` 可用。
- `execve` 目前从 ramfs 加载嵌入的 BusyBox 镜像（`/proc/self/exe` 和 `/bin/*`
  路径），还不支持任意 ELF。
- `/` 是只读虚拟 ramfs；根目录下文件创建和写入尚未实现，`chdir`/`getcwd` 已有最小实现。
  `/mnt` 是可写 ext4（virtio-blk 或 RAM 回退）。因此 `vi` 在根目录下仍不能保存，
  需后续切换 rootfs。
- `/proc` 尚未实现，`ps`、`free` 等依赖 `/proc` 的 applet 会报告缺失；
  `ping`、`nc` 和 `wget`（HTTP）已可用，但 `ifconfig`/`ip`/`route` 仍缺少 socket
  ioctl 和 `/proc/net`。
- 当前嵌入的 BusyBox 配置包含 83 个 applet；`df`、`ln` 等未编入，需要重新构建
  BusyBox 镜像。
- `TIOCGPGRP`、`getpgrp`、`setpgid` 等作业控制接口未实现，因此交互 shell 启动时会
  显示 `can't access tty; job control turned off`，但命令可以正常运行。
- virtio-blk 已有真实块设备驱动和 ext4 挂载，但当前单请求、单 queue、queue size
  256，不支持 multiqueue/discard/write-zeroes。持久化使用 `build/virtio-blk.img`
  工作副本；种子 `assets/virtio-blk.img` 不变。ext4 文件暂不支持 mmap、poll/epoll
  语义和 open-unlink。网络侧已接入 legacy INTx/SPI 中断和独立 worker，但还不支持
  MSI-X、多队列、`socketpair`/SCM_RIGHTS fd 传递和 `wget` HTTPS。

## 第三方组件

- BusyBox 1.37.0（x86_64 与 AArch64 静态镜像）：GPLv2；见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
- `.kpm/vendor/` 中的 `kb`、`ktypes`、`km`、`kt`、`ks`、`kproc`、`kalg`、`klwext4`、`klwip`、`kvirtio`、`kd`、`virtio_net`、`virtio_blk` 生成头：
  请查看各自上游仓库的许可证和源码；`klwext4`、`klwip` 使用 BSD-3-Clause，`kvirtio`、`kd`、
  `virtio_net`、`virtio_blk` 使用 MIT；本地 checkout 分别为 `../klwext4`、`../klwip`、`../kvirtio`、`../kd`、
  `../virtio_net` 和 `../virtio_blk`。

## License

本项目使用 [MIT License](LICENSE)。

## 相关仓库

- [kpm](https://github.com/kstar-labs/kpm)
- [kb](https://github.com/kstar-labs/kb)
- [ktypes](https://github.com/kstar-labs/ktypes)
- [km](https://github.com/kstar-labs/km)
- [kt](https://github.com/kstar-labs/kt)
- [ks](https://github.com/kstar-labs/ks)
- [kproc](https://github.com/kstar-labs/kproc)
- [kalg](https://github.com/kstar-labs/kalg)
- [klwext4](https://github.com/kstar-labs/klwext4)
- [klwip](https://github.com/kstar-labs/klwip)
- [kvirtio](https://github.com/kstar-labs/kvirtio)
- [kd](https://github.com/kstar-labs/kd)
- [virtio_net](https://github.com/kstar-labs/virtio_net)
- [virtio_blk](https://github.com/kstar-labs/virtio_blk)
