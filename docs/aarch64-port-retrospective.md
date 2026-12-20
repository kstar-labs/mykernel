# mykernel AArch64 移植总结与 k* 库建议

> 日期：2026-12-20  
> 分支：`linux-abi-kproc`  
> 关联提交：mykernel `b97e921`；ks `5cefe1d`  
> cxc：`ks 0.5.0` 的 ref 已更新为 `5cefe1d`，版本号未升级。

已完成并推送：

- mykernel：`b97e921 feat: add AArch64 QEMU virt target`
- ks：`5cefe1d feat: support AArch64 single-header and signal delivery`
- cxc 中 `ks 0.5.0` 的 `ref` 已更新到 `5cefe1d`，版本号保持 `0.5.0`

## 一、总体思路

这次没有新建一个 AArch64 分支体系，而是让 `k*` 库边界保持稳定：

- **kb**：继续负责启动、MMU 初始映射、PSCI 和 AP 启动；
- **km**：负责物理页、slab 和 AArch64 4 KiB 页表格式；
- **kt**：继续通过 host port 依赖架构，自身不直接包含 AArch64 汇编；
- **kproc**：继续持有 Linux 每进程状态、fd、ELF、mmap 等架构无关语义；
- **ks**：补上 AArch64 的 ABI 帧、单头和信号支持；
- **mykernel**：承担 AArch64 的异常向量、GICv3、Generic Timer、TTBR0/TTBR1、上下文切换和 host glue。

最终 mykernel 的 AArch64 target 是：

```text
aarch64-qemu-virt
  arch     = aarch64
  platform = qemu-virt
  boot     = arm64-image
```

使用 QEMU EL1、GICv3、4 个 CPU、4 KiB 页。默认 target 仍然是 x86_64。

## 二、关键设计决策

### 1. 采用高半区内核 + TTBR0/TTBR1 分离

AArch64 没有沿用 x86 的“把内核映射复制进每个用户页表”的做法，而是：

- 内核通过 TTBR1 运行在高半区；
- 用户进程通过 TTBR0 使用独立的低地址页表；
- 内核直接访问 RAM 时走高半区直接映射；
- 设备 MMIO 通过高地址别名访问。

这样做的主要原因是：如果用户页表也要包含内核映射，就需要在每个用户进程里复制 kernel low mapping，既复杂又容易出权限问题。QEMU virt 的 RAM 从 `0x40000000` 开始，配合 `KB_VMA_OFFSET=0xffff000000000000` 和 `KB_LOAD_BASE=0x40080000` 可以比较自然地工作。

### 2. 内核编译使用 `-mgeneral-regs-only`，但异常帧保存用户 FP/SIMD

内核 C 代码不主动使用 FP/SIMD，减少内核上下文切换的复杂度；但用户程序可能使用浮点或 NEON，所以异常帧按 816 字节保存：

```text
x0..x30
SP_EL0
ELR_EL1
SPSR_EL1
TPIDR_EL0
q0..q31
FPCR
FPSR
```

这个布局同时供 ks 的 AArch64 ABI 使用。

### 3. AArch64 用户页表使用 km 的 AArch64 4 KiB 格式

用户地址空间通过 `km_page_format_aarch64_4k` 创建。由于 km 目前没有提供叶子页枚举和内存类型属性，mykernel 在 host 侧维护了一个已映射用户页列表 `vm_state`，用于：

- 地址空间 clone；
- 地址空间 destroy；
- 用户页释放；
- mremap 等操作的页面复制。

也就是说，**页表树的创建由 km 负责，叶子页的生命周期由 mykernel 追踪**。

### 4. 首次进入 EL0 时关中断

这是这次最关键的一个稳定性决策。初始用户任务进入 EL0 时，需要同时完成：

- 切换到用户 TTBR0；
- 切换 SP_EL1；
- 恢复完整用户寄存器；
- `eret`。

一开始这些步骤在开启中断的情况下执行。结果在特定输入时序下会出现 EL1 data abort：x0/x9 等寄存器看起来被破坏，最终在 `mykernel_enter_user_frame` 里访问空 frame。后来在切换 TTBR0/SP 前屏蔽中断，并在 `eret` 时通过 SPSR 恢复用户中断状态，问题消失。多次提前输入的压力测试也不再出现该异常。

### 5. ks 单头从“仅 x86_64”扩展为多架构

原来的 `ks` 单头 prelude 明确假设 x86_64，AArch64 的 `ks_abi` 分支是空的。因此这次实际上做了三类改动：

- 单头按 `__x86_64__` / `__aarch64__` 选择架构；
- AArch64 的 `ks_abi`、trap frame、`NUM_REGS`、`ks_abi_ret` 进入生成结果；
- 补上 AArch64 信号帧、`rt_sigreturn` 和 `signal_deliver_from_trap`。

由于 mykernel 使用的是 `ks` 的 STB 单头，而不是直接编译 ks 的模块化源文件，这部分是绕不开的。

### 6. AArch64 BusyBox 使用同一份配置重新构建

没有直接复制 avatar-next 的 AArch64 BusyBox，而是用 mykernel 已有的 BusyBox 1.37.0 配置和 `aarch64-linux-musl-gcc` 重新构建。这样 x86_64 和 AArch64 的 BusyBox applet 集合保持一致，实际验证了 83 个 applet。

## 三、遇到的问题与修复

### 1. 内存上限仍按 x86 的 1 GiB 计算

AArch64 QEMU virt 的 RAM 从 `0x40000000` 开始，原代码把可用区间裁到 1 GiB 以下，结果得到空区间：

```text
memory: no usable range below 1 GiB
```

已将 AArch64 的直接映射上限调整为 2 GiB。

### 2. 128 位除法引入 `__udivti3`

AArch64 定时器换算一度使用 `__uint128_t` 除法，结果 freestanding 链接缺少 libgcc 的 `__udivti3`。改成带溢出检查的 64 位运算后解决。

### 3. ks 单头原本不能用于 AArch64

生成的 `ks.h` 虽然带有 AArch64 的 ABI 头，但 prelude 只允许 x86_64，AArch64 分支是空的。修复后：

- x86_64 和 AArch64 可以共用同一个 `ks.h`；
- `KS_HOST_SHIM` 下允许宿主提供 `trap_frame_t`；
- AArch64 默认 prelude 也提供 816 字节 trap frame。

### 4. AArch64 信号路径原本只有 x86

`deliver_pending_signals`、`signal_deliver_from_trap` 原来只有 x86 实现；`sigreturn_handler` 还直接访问 `frame->rax`。现在增加了 AArch64 sigframe 和 `ks_abi_ret`。

目前仍有一个已知缺口：**AArch64 的 `SA_RESTART` 重启语义尚未实现**。

### 5. `kproc` 的 `fs_base` 与 AArch64 的 TPIDR_EL0 不同步

这是这次最值得记录的架构契约问题。

AArch64 用户态程序可以直接写 `TPIDR_EL0`，musl 正是这样设置 TLS 的；但 `kproc` 的 `process->fs_base` 只通过 host 回调更新，并不自动反映用户直接写入的 TPIDR_EL0。

这导致我第一次修 fork 时做了一个错误假设：

- 我以为子进程的 `start_frame.tpidr_el0` 应该取 `child->fs_base`；
- 但父进程通过用户态写 TPIDR_EL0 设置了 TLS，`kproc` 中的 `fs_base` 仍然是 0；
- 结果 fork 出来的子进程 TPIDR_EL0 被清零，BusyBox 的 `_Fork` 在访问 TLS 时崩溃，FAR 为 `0xffffffffffffff58`。

修正方式是：

- 默认保留父进程 trap frame 中的 `tpidr_el0`；
- 只有 `CLONE_SETTLS` 时才用 `child->fs_base` 覆盖子进程 frame。

这暴露了一个更深的问题：**`kproc` 需要明确“进程 TLS 基址”这一字段是权威状态，还是仅作缓存**，以及 AArch64 上 host 应该在何时同步它。

### 6. x86 构建误把 AArch64 user test 编译进去

`kpm` 的 `sources = ["user_test"]` 会递归扫描目录，新加的 `user_test/aarch64/start.S` 因此被 x86 编译器尝试汇编，直接报错。最后的处理是让 x86 target 显式列出：

```toml
sources = ["user_test/start.S", "user_test/test.c"]
```

这是一个 kpm 源文件选择语义的问题，后面在建议里会展开。

### 7. 空汇编对象缺少 `.note.GNU-stack`

我把 x86 和 AArch64 的汇编文件放进架构 `#if` 后，另一架构下的 `.S` 会编译成空对象。`.note.GNU-stack` 如果也在 `#if` 内，链接时会出现：

```text
missing .note.GNU-stack section implies executable stack
```

已把所有 `.note.GNU-stack` 移到架构 guard 外。

### 8. AArch64 信号 fallback 会依赖可执行栈

ks 的 AArch64 信号代码在没有 restorer 时会在用户栈上生成一段 `rt_sigreturn` trampoline。但 mykernel 的用户栈是 NX 的，因此这个 fallback 不能直接执行。

我的 AArch64 usertest 使用了 `SA_RESTORER`，由用户二进制里的 restorer 执行 `svc #0`，这条路径已经验证通过。这个问题本身对 k* 库有参考价值：**信号 restorer 策略应该和 NX 栈策略一起定义**。

### 9. 高半区下 kb_debug 的串口地址问题

kb 的 debug console 直接使用 `console_base`。如果内核高半区、而用户进程的 TTBR0 已经是自己的页表，低地址物理串口不一定在用户页表中。因此 AArch64 target 把：

```text
KB_CONFIG_AARCH64_DEBUG_UART_BASE
```

设置为高地址别名。这是可行的，但本质上是一个 workaround：kb 的日志接口没有直接提供“高半区 MMIO 别名”的抽象。

## 四、验证结果

- `kpm doctor`：0 error，0 warning；
- x86_64 和 AArch64 两个 target 都完成过干净构建；
- AArch64 QEMU：
  - BusyBox shell 正常启动；
  - `echo`、`uname -m`、`ls /`、`exit` 正常；
  - `/bin/usertest` 输出 `aarch64-usertest-ok`；
  - usertest 覆盖 `brk`、`mmap`、`mprotect`、`openat`、信号 handler/restorer；
  - `busybox --list | wc -l` 为 83；
  - 4 个 CPU 全部 online，kt worker 正常结束；
- x86_64 QEMU：`/bin/usertest mm` 仍然输出 `mm-ok`，没有回归；
- ks：`make test-all` 通过，`make lib-aarch64` 和 `make audit ARCH=aarch64` 通过。

目前 AArch64 的范围仍然是：

- 仅 QEMU virt；
- EL1，不使用 EL2/VHE；
- GICv3；
- 4 KiB 页；
- 用户任务仍仅在 CPU0；
- 线程/`CLONE_VM` 尚未支持；
- `SA_RESTART` 未实现。

## 五、对 k* 库的建议

### 跨库建议

1. **建议增加一个 type-only 的 `kabi`/`karch` 库。**
   - 放置 trap frame 布局、静态偏移断言、`ks_abi_*`、寄存器访问、架构选择宏；
   - 只依赖 `ktypes`，不依赖 `ks`/`kproc`；
   - `ks` 和 host kernel 都使用它，避免现在 `ks` prelude 和 mykernel `struct trap_frame` 各自维护一份 816 字节布局。
   - 依赖方向仍保持 `ks -> kabi`、`ks -> kproc`、`kproc` 不反向依赖 `ks`，不会产生环。

2. **把架构支持当作“需要测试的能力”，而不是 manifest 上的一个字符串。**
   - ks 的 `arch = ["any"]` 在当前单头实现下并不完全准确：单头只声明支持 x86_64/AArch64，RISC-V 仍被 prelude 拒绝；
   - 建议要么收窄 `arch` 列表，要么在 `kpackage.toml` 增加 capability 字段，例如 `supported_arches`、`single_header_arches`、`signal_sa_restart` 等；
   - 至少要保证每个列出的架构有 CI 编译和运行时覆盖。

3. **建立跨库 AArch64 测试矩阵。**
   - `ks` 目前的 AArch64 覆盖主要是编译检查；
   - 建议在 `ks` 仓库内加入 `qemu-aarch64`/`qemu-aarch64-static` 运行时测试，把这次手工验证过的 signal、`rt_sigreturn`、fork/fd/mmap 路径变成可重复测试；
   - `kproc`/`kt`/`km`/`kb` 也应至少在 `ARCH=aarch64` 下跑编译和最小运行时测试。

4. **建议建立跨库 porting checklist。**
   - 可以固定为：boot、console、MMIO 别名、IRQ 控制器、timer、IPI、context switch、exception frame、syscall entry、TLS、用户页表、设备映射、cache/TLB、CI target；
   - 这次 AArch64 端口是按这些方面逐项完成的，写成文档会减少下一个端口的工作量。

### ks 的建议

5. **补齐 AArch64 信号的完整语义。**
   - 目前缺 `SA_RESTART`；
   - 建议增加 AArch64 的 `sigaltstack`、`SA_ONSTACK`、`rt_sigreturn`、`signal_deliver_from_trap` 运行测试；
   - `sigreturn_handler` 已经改用 `ks_abi_ret`，这个方向正确。

6. **明确 restorer 与 NX 栈的契约。**
   - 建议 AArch64 在没有 restorer 时优先使用 host 的 `sigret_page`，而不是默认在用户栈上生成可执行 trampoline；
   - 如果坚持要维护 stack trampoline，需要在文档中明确“要求可执行栈”，否则会和 NX 栈策略冲突；
   - 这次 usertest 使用 `SA_RESTORER`，实际验证了 restorer 路径。

7. **简化单头 prelude 的宿主契约。**
   - 目前 `KS_HOST_SHIM` 下宿主仍必须提供 `trap_frame_t`、`NUM_REGS` 和架构宏；
   - 如果引入 `kabi`，ks 单头可以直接包含共享 trap frame，宿主 shim 会更薄；
   - 也建议明确写出“宿主必须在 `ks.h` 之前定义架构宏”的顺序要求。

### kproc 的建议

8. **明确 thread pointer / TLS 的权威来源。**
   - 建议把 `fs_base` 抽象成架构无关的 `thread_pointer`/`tls_base`，并定义：
     - 用户态直接修改 TPIDR_EL0 时，kernel 如何看到它；
     - trap entry/exit 是否同步；
     - `clone(CLONE_SETTLS)` 时 child frame 如何更新；
     - `exec` 时如何清零。
   - 这次 mykernel 的修正是 host 侧临时处理，长期看应有明确的 kproc 契约。

9. **扩展 `kproc_space_ops` 的页表能力，或提供一个参考的 km 适配层。**
   - 目前 `kproc` 只管理进程语义，地址空间操作全部交给 host；
   - mykernel 为此实现了 `user_vm` 和 `user_vm_aarch64`，其中有大量重复的页表遍历、clone、释放逻辑；
   - 如果将来有多个 k* 内核使用 km，建议抽一个独立的 `kproc-km` 适配库：
     - 页表创建与销毁；
     - 叶子页枚举；
     - clone；
     - 用户页权限；
     - 页表格式选择。
   - 依赖方向可以是 `kproc-km -> kproc + km`，不会污染 `kproc` 核心。

10. **为 `KPROC_CLONE_SETTLS`、`KPROC_CLONE_VM`、`KPROC_CLONE_THREAD` 的当前限制建立更明确的文档和测试。**
    - 目前 `CLONE_VM`/`CLONE_THREAD` 是受限或不支持的；
    - 对 AArch64，TLS 帧传播尤其需要测试。

### km 的建议

11. **扩展 PTE 内存类型属性。**
    - `km_pte_attrs` 目前主要表达 read/write/execute/user/global/accessed/dirty；
    - AArch64 设备内存需要 normal/device、cacheability、shareability 属性；
    - 这次用户页表只用 normal memory，设备映射依赖 kb 的初始高地址映射。若未来要在用户或更复杂的 host 映射里使用 km，应该能显式表达这些属性。

12. **提供页表叶子枚举、clone 或 leaf-destroy 回调。**
    - `km_pgtable_destroy` 会释放中间表，但不释放叶子页；
    - 目前每个 host 都要自己维护已映射页列表；
    - 建议增加 `walk_leaves`、`clone` 或 `free_leaf` 回调，让 host 的地址空间实现不必重复造轮子。

13. **明确 AArch64 没有 read-disable 位的语义。**
    - `read=false` 在 AArch64 stage-1 无法直接编码；
    - kproc 的 `PROT_NONE` 会走 unmap，所以目前没问题；
    - 如果 `protect_page` 被单独调用为 `read=false`，host 只能返回 unsupported 或 unmap。建议把这个语义写进 API 文档。

### kb 的建议

14. **提供 VMA-aware 的 console/MMIO 接口。**
    - 这次为了让 kb_debug 在用户 TTBR0 激活时仍然可写，只能把 `KB_CONFIG_AARCH64_DEBUG_UART_BASE` 覆盖成高地址别名；
    - 建议 kb 提供类似：
      - `kb_pa_to_va()`；
      - `kb_console_base_vma()`；
      - 或者一个高半区 console 配置项；
    - 这样 payload 不需要依赖“把物理参数偷偷改成虚拟地址”的 workaround。

15. **把高半区 + 用户 TTBR0 切换的约束写进 AArch64 文档。**
    - debug console、设备映射、payload 直接访问物理地址等场景都需要明确：哪些地址必须在 TTBR1 高别名上；
    - 这次在目标层面通过高 UART 别名解决，但下一次 port 可能踩同样的问题。

16. **继续保留 `arch_state` 中的 `ttbr0_pa`/`ttbr1_pa`/`vma_offset`/`vector_base` 等信息。**
    - 这次很实用；
    - 建议在公共 API 层面也提供通用访问器，让 payload 不需要直接理解 kb 内部结构。

### kt 的建议

17. **在 kt 仓库中提供一个 AArch64 参考 port。**
    - 现在 AArch64 的 GICv3、Generic Timer、context switch 等参考实现主要分布在库外的 demo/宿主里；
    - 如果能提供 `port/aarch64/` 参考实现或一个最小可跑的 AArch64 host，会显著降低下一个内核的移植成本；
    - 这次 mykernel 的 `kt_ports_aarch64.c` 和 `kt_time_aarch64.c` 基本就是这样的参考 port。

18. **把 `-mgeneral-regs-only` 与上下文切换布局作为显式契约。**
    - kt 目前的 AArch64 宿主 port 依赖内核关闭 FP/SIMD；
    - 建议在文档和 porting 模板里明确这一点，避免宿主在上下文切换中漏保存 FP 状态。

### kpm 的建议

19. **给 compile group 的 `sources` 增加架构/平台过滤或 `exclude`。**
    - 这次 `sources = ["user_test"]` 递归把 AArch64 的 `start.S` 编进 x86 target，直接导致构建失败；
    - 建议支持：
      - `sources = ["user_test", { path = "user_test/aarch64", arch = "aarch64" }]`；
      - 或简单的 `exclude = ["user_test/aarch64"]`；
      - 这样不必为不同架构维护手工文件列表。

20. **把 `.incbin` 资源建模成构建输入。**
    - BusyBox、usertest 这类 embedded asset 不在编译单元里，但它们实际影响生成镜像；
    - 目前可以通过 `needs` 间接声明 usertest 依赖，但建议支持显式的 `assets`/`inputs` 字段，或自动扫描 `.incbin`；
    - 这样替换 BusyBox 镜像时一定能触发重新链接/重建。

21. **给 generator 提供显式的依赖 include 路径环境。**
    - ks 的 generator 仍依赖 `../ktypes/include`、`../kproc/include` 这样的相邻源码目录布局；
    - 这在 kpm 的 source cache 布局下不一定稳定；
    - 建议 kpm 为 generator 提供类似 `KPM_DEP_INCLUDE_<NAME>`、`KPM_SOURCE_<NAME>` 的环境变量，或生成一个统一的 include staging 目录；
    - 这样库的 generator 不再需要猜测源码目录树。

22. **明确 registry 的可变 ref / 发布版本策略。**
    - 按你的要求这次没有升级 ks 版本，cxc 的 `ks 0.5.0` ref 被原地改了；
    - 这适合开发阶段，但从发布角度，建议区分：
      - 开发分支 ref（可变）；
      - release tag / commit（不可变）；
    - cxc 的版本条目最好对应固定 commit/tag，避免同一版本指向不同内容。

23. **增加 QEMU smoke 命令或标准 smoke 输入脚本。**
    - 现在 AArch64 验证需要手工等 shell 提示符后输入命令；
    - 如果 kpm 支持一个简单的 target smoke 配置，例如等待某个串口标记、发送命令列表、检查输出，会更适合 CI；
    - 这次 QEMU 的早期输入会命中 shell 尚未就绪的时序，自动化时要等待提示符或使用固定握手。

### mykernel 与文档建议

24. **把 AArch64 target 加入组织首页的项目说明。**
    - 当前 mykernel 的 README 已经补充 AArch64 target 和日志；
    - 但 kstar-labs 组织首页的 mykernel 行目前主要写的是 kproc 分支，没有明确提 AArch64；
    - 如果希望外部看到这个能力，建议在首页同步加一句。

25. **继续把 AArch64 的 QEMU 验证自动化。**
    - 目前已经能手工验证 shell、usertest、signal、83 个 applet；
    - 下一步可以做一个固定脚本，在 QEMU 启动后等待 `~ #`，依次执行 `echo`、`uname -m`、`/bin/usertest`、`exit`，并检查 `aarch64-usertest-ok`；
    - 这样每次改反射/用户态代码都能回归。

26. **长期考虑把 x86_64/AArch64 的 `user_vm` 公共逻辑合并。**
    - 这次为了避免破坏 x86，选择新增 AArch64 实现，x86 实现保持原样；
    - 但从复用角度看，页表创建、页跟踪、clone、copy-string 等逻辑可以抽象成同一套通用实现；
    - 或者直接由前面提到的 `kproc-km` 适配库承担。

## 建议优先级

如果只做三件事，我建议：

1. **先做 `kabi` + trap frame/ABI 共享**，解决当前 `ks` prelude、mykernel、host 各自维护 trap frame 的问题；
2. **补 ks 的 AArch64 运行时测试和 `SA_RESTART`/sigret 语义**，把这次手工验证过的信号路径固化；
3. **补 `kproc` TLS/TPIDR 契约和 `km` 页表叶子/内存类型能力**，避免每个 host 都重复处理这次踩过的坑。

整体上，k* 的分层方向是对的：`kproc` 的进程语义确实是架构无关的，`ks` 的 host ops 边界也足够清晰。这次 AArch64 移植的主要难点不在 kproc 核心，而在 **跨库的 ABI 契约、生成器环境、页表适配和运行测试** 上。
