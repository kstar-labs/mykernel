# mykernel

一个基于 `kb + km + kt + ks` 的 x86_64 裸机演示内核：4 核 SMP、物理页与 slab
分配器、ELF loader、ring3 用户态、Linux syscall ABI、最小只读 ramfs，以及可交互的
BusyBox shell。

目标不是替代 Linux，而是展示一套逐步搭建的、可运行真实用户态程序的极简内核：

```text
boot
  -> high-half kernel
  -> 4 CPUs online
  -> PMM / slab
  -> ring3 + SYSCALL
  -> ks Linux syscall dispatcher
  -> ELF64 loader
  -> minimal ramfs
  -> interactive busybox shell
```

## 快速开始

需要：

- Linux x86_64 主机
- `kpm` 构建工具：https://github.com/pengzechen/kpm
- QEMU（目标默认运行 `qemu-system-x86_64`）

仓库已经包含构建所需的 `.kpm/vendor/` 生成头；不需要先执行 `kpm sync`。

```sh
kpm build
kpm run
```

启动后会在串口得到 BusyBox shell：

```text
~ # ls
bin  dev  hello
~ # ls /bin
busybox  cat  echo  ls  sh
~ # pwd
/
~ # echo done
done
~ # exit
```

`kpm run` 使用 `-serial stdio`，因此可以直接在终端输入命令。交互式输入需要等待
shell 提示符出现后再输入；如果通过管道提前灌入命令，请在命令前加一个延迟或一个
空白字节。

## 当前能力

- x86_64，Multiboot1，QEMU q35，4 个 CPU。
- 内核迁移到高半区，用户地址空间拥有独立低地址页表。
- `kb` 引导、AP bring-up、LAPIC/IOAPIC 基础支持。
- `km` bitmap PMM，以及基于 PMM 的 slab/kmalloc。
- `kt` 调度器、每 CPU idle、timer、任务上下文切换和 IPI。
- BSP TSS、ring3 入口、trap/exception 分发。
- `SYSCALL` 入口，使用 `iretq` 返回用户态。
- `ks` Linux syscall 分发，以及用户指针 copy/check。
- ELF64 `ET_EXEC` loader、Linux 风格初始栈（argc/argv/envp/auxv）。
- 只读 ramfs：`/`、`/bin`、`/dev`、`/hello`、`/bin/busybox` 等。
- BusyBox 1.37.0 静态镜像，使用 standalone shell。
- 交互式命令：`ls`、`ls /bin`、`pwd`、`echo`、`exit` 等。

## 目录结构

```text
src/                        内核与宿主 port 源码
targets/                    KPM target 构建图
linker/                     x86_64 内核链接脚本
user_test/                  嵌入式测试 ELF 的小程序
assets/busybox-x86_64       静态 x86_64 BusyBox 镜像
third_party/busybox/        BusyBox 源码与构建配置
.kpm/vendor/                KPM 生成的 k* 单头文件（已 vendored）
```

## 已知限制

- 当前实现是教学/演示性质，不是生产内核。
- 没有真正的多进程调度：`fork` 是同步子进程模型，适合当前简单前台命令。
- `execve` 尚未实现，因此需要 exec 的 applet 还没有完整支持。
- rootfs 是只读虚拟 ramfs；`chdir`、真实当前目录、文件创建和写入尚未实现。
- `fork`/`wait` 已支持简单的 `ls` 路径，但管道、后台任务和作业控制尚未实现。
- `TIOCGPGRP`、`getpgrp`、`setpgid` 等作业控制接口未实现，因此交互 shell 启动时会
  显示 `can't access tty; job control turned off`，但命令可以正常运行。
- 还没有文件系统、网络、块设备、通用驱动框架和 rootfs 镜像。
- 当前所有用户页都可执行；`EFER.NXE` 尚未启用。

## 第三方组件

- BusyBox 1.37.0：GPLv2；见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
- `.kpm/vendor/` 中的 `kb`、`ktypes`、`km`、`kt`、`ks` 生成头：请查看各自上游仓库的
  许可证和源码。

## 相关仓库

- [kpm](https://github.com/pengzechen/kpm)
- [kboot-lab](https://github.com/pengzechen/kboot-lab)
- [ktypes](https://github.com/pengzechen/ktypes)
- [mem-lab](https://github.com/pengzechen/mem-lab)
- [task-lab](https://github.com/pengzechen/task-lab)
- [ks-lab](https://github.com/pengzechen/ks-lab)
