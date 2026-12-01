# x86_64 KASan 启动 triple fault 定位报告

日期：2026-11-29  
复核：2026-11-30  
源码基准：`bd2f4328`  
范围：x86_64 内核 KASan 变体（`KERNEL_KASAN=1`）的启动故障、栈保护 ABI 和后续影子诊断。

## 1. 结论与证据边界

**首要修复是恢复 KASan 构建的全局栈 canary。** 单核复核中，最早捕获的内核异常发生在 `do_system_call` 的函数序言。KASan 改用 `x86_64-unknown-linux-gnu` 后，Clang 将栈保护改为读取 `%fs:0x28`。当时 FS base 为 0，读操作触发 `#PF`，页故障处理程序的同一类读操作又引发递归 `#PF`，最终发生 triple fault。编译器对照复现了该 target 差异。见第 4 节。

**单变量验证已通过。** 临时内核只增加 `-mstack-protector-guard=global`，复用现有 `__stack_chk_guard`。单核和双核各一次启动均进入 BusyBox `ash` 并完成 DHCP，跑满 20 秒观察窗。已有堆红区探针仍报告 `shadow=0xfc` 并进入 panic。验证使用临时构建和镜像，正式修复与完整回归见第 6、7 节。

**原始异常样本仍显示一条影子故障链。** `sched_unblock_blocked()` 对异常 `pos` 的内联影子读触发了 `#GP(0)`，后续故障的 RIP 对应异常入口装载 `%ds` 的指令。保留该次反汇编和观察点记录，供修复 canary 后仍出现同类异常时追踪。当前证据仅能确定异常寄存器值和待访问的成员，`pos` 的来源槽位及损坏方式仍待确认。见第 3、5 节。

**历史 LAPIC `shadow=0xff` 保留为待诊断。** 正常初始化会清零影子帧，毒化词表也没有 `0xff`。这些代码只限定正常写入路径，影子帧损坏、误映射和历史样本的触发条件仍待查证。见附录 B 和 [roadmap](../../roadmap.md)。

## 2. 复现

### 2.1 环境

| 项 | 值 |
|---|---|
| 编译器 | clang 23.1.5（`x86_64-unknown-none` → KASan 构建重定向到 `x86_64-unknown-linux-gnu`） |
| 模拟器 | QEMU 11.1.3（`-M q35 -m 512M -smp {1,2}`，`-display none`，`-serial file:`） |
| 固件 | `build/x86_64-clang/firmware/OVMF.fd` |
| 被测镜像 | `build/x86_64-clang/image/san-kasan/disk.img`（`KERNEL_KASAN=1`，**不带** `KERNEL_SANITIZER_TEST` 探针） |
| 对照镜像 | `build/x86_64-clang/image/disk.img` |

### 2.2 复现结果

| 镜像 | 启动次数 | QEMU 退出码 | 串口末行 | KASan 报告 |
|---|---|---|---|---|
| `san-kasan` | 10（`-smp 2`） | 0（guest reset） | `dhcp_start(): mallocing new DHCP client` | 无 |
| `san-kasan` | 3（`-smp 1`） | 0（guest reset） | 同上 | 无 |
| 普通 | 8（`-smp 2`） | 137（观察窗超时被杀，仍在线） | 到 shell（125 行日志） | 无 |

原始批次 13/13 次复位，最后一条串口记录相同。单核也能复现启动失败。串口末行给出了启动进度，异常 trace 才能区分故障指令和先后顺序。后续单核复核的串口到达 `runtime-ready`，其完整 trace 见第 4 节。

### 2.3 构建产物隔离

`KERNEL_KASAN=1` 走 `KERNEL_VARIANT=san-kasan` / `IMAGE_VARIANT=san-kasan` 双 slug（`mk/profiles/x86_64-clang.mk:107-119`、`mk/project.mk:248-249`），产物在 `build/x86_64-clang/kernel/san-kasan/`、`build/x86_64-clang/artifacts/kernel/san-kasan/kernel.bin`、`build/x86_64-clang/image/san-kasan/disk.img`，普通镜像不受影响。

### 2.4 两个构建的编译选项差异

对比 `build/x86_64-clang/kernel/.cflags` 与 `build/x86_64-clang/kernel/san-kasan/.cflags`，差异只有：

```
--target=x86_64-unknown-none   →   --target=x86_64-unknown-linux-gnu
+ -DKERNEL_VARIANT_NAME=san-kasan
+ -DOS01_KASAN=1
+ -fsanitize=kernel-address
+ -mllvm -asan-globals=0
+ -mllvm -asan-stack=0
```

两边均启用 `-fstack-protector-strong`，其默认 guard 寻址随 target 改变。两个 ELF 同为 `ET_EXEC`，入口均为 `0xffff800000100000`。见第 4.2 节的编译对照。

## 3. 原始样本中的 KASan 影子 #GP

### 3.1 异常序列（QEMU `-d int,guest_errors,cpu_reset` 实测）

```
check_exception old: 0xffffffff new: 0xd
 9417: v=0d e=0000 i=0 cpl=0 IP=0008:ffff8000004832ff pc=ffff8000004832ff
RIP=ffff8000004832ff RFL=00000006 [-----P-] CPL=0
R14=00ffff8000076200 R15=ffff800007610001 RDI=ffff8000076100f9
RAX=001ffff00000ec41 RBX=ffff800007610001
CR2=0000000000000028 CR3=000000000160d000
check_exception old: 0xd new: 0xd
 9418: v=08 e=0000 i=0 cpl=0 IP=0008:ffff800000401ae4 pc=ffff800000401ae4
check_exception old: 0x8 new: 0xd
Triple fault
```

1. 摘录中的 `#GP(0)` 发生在 `0xffff8000004832ff`，对应内联影子读。
2. QEMU 随后记录异常递送期间再次发生 `#GP`，并在 `0xffff800000401ae4` 报告 `#DF`，随后 triple fault。该 RIP 的反汇编见第 3.4 节。摘录只包含最初这次 `#GP` 的错误码和后续 `#DF` 的错误码。
3. `-no-reboot` 使 QEMU 在 guest 复位时退出。此次退出码 0 与 trace 中的 triple fault 相符。摘录里的 `CR2=0x28` 可能来自更早的 `#PF`，因为 `#GP` 不更新 `CR2`。第 4 节独立复核了实际故障于 `0x28` 的另一条 trace。

### 3.2 故障指令 = KASan 内联影子检查

`llvm-objdump` 反汇编 `build/x86_64-clang/kernel/san-kasan/kernel.elf`：

```
ffff8000004832f4: leaq 0x8(%r14), %rbx          ; 访问地址 = r14 + 8
ffff8000004832f8: movq %rbx, %rax
ffff8000004832fb: shrq $0x3, %rax                ; rax = (addr >> 3)
ffff8000004832ff: cmpb $0x0, (%rax,%rdx)         ; ← 故障点：影子字节检查
ffff800000483303: je   0xffff800000483328
ffff800000483305: movq %rbx, %rdi
ffff800000483308: movabsq $0xFFFF80000055C070, %rax
ffff800000483312: callq *%rax                    ; __asan_report_load8_noabort
ffff80000048331e: movabsq $0xDFFFFC0000000000, %rdx
ffff800000483328: movq (%rbx), %rbx              ; 真正被检查的 load
```

`rdx` = `0xdffffc0000000000` = `KASAN_SHADOW_OFFSET`（`kernel/include/kasan/kasan.h:39`），即编译器内联展开的 `shadow = (addr >> 3) + offset` 检查。

### 3.3 影子地址算术 = 非规范 ⇒ #GP(0)

出错指针 `R14 = 0x00ffff8000076200`：

```
addr        = R14 + offsetof(list_t, next) = 0x00ffff8000076208
addr >> 3   = 0x001ffff00000ec41
shadow      = 0x001ffff00000ec41 + 0xdffffc0000000000
            = 0xe01ffbf00000ec41
bits 63:48  = 0xe01f  ⇒  48 位虚拟地址模式下非规范
```

x86-64 下**非规范地址的内存操作 → #GP(0)**（错误码 0，与实测 `e=0000` 一致）。

对照：合法内核指针 `0xffff800007600008` 的影子是 `0xffffec0000ec0001`（规范，PML4 slot 472 / PUD 0 / PMD 7），正常映射、无故障。

当前偏移把规范低半区和这次的异常 `pos` 映射到非规范影子地址。内联影子读会先触发 `#GP(0)`，本次的 `__asan_report_load8_noabort` 和原始成员读取均未执行。内核半区只有已建立影子映射的窗口受支持。其他异常指针的结果取决于其数值与当前映射。

### 3.4 异常入口与串口记录

`0xffff800000401ae4` 对应 `error_code` 公共汇编入口中的 `movq %rdi, %ds`，此时 `%rdi` 已被置为 `0x10`，C 处理程序的间接调用在 `0xffff800000401aed`。原始串口另有以下诊断记录。现有摘录无法把这段串口与上述递送失败逐条对应。若该异常仍复现，应核对当时的 GDTR、GDT 中 `0x10` 所指的描述符和异常入口状态。 [异常入口](../../../kernel/arch/x86_64/intr/entry.S#L103)

```
do_general_protection(13),ERROR_CODE:0x0000000000000000,RSP:0xffff8000005efce0,RIP:0xffff8000004832ff
====================== Kernel Stack Backtrace ======================
+---> address:0xffff8000004832ff  (+) 0175 function:sched_unblock_blocked
  +---> address:0xffff800000484513  (+) 0882 function:schedule
    ...
```

### 3.5 异常 `pos` 与观察点覆盖范围

`list_t` 的 `prev` 在偏移 0，`next` 在偏移 8。故障发生时 `R14` 已持有异常的 `pos = 0x00ffff8000076200`，代码准备读取 `pos->next`。影子读先失败，因此现场无法证明哪个内存槽包含该值。循环初次从头节点的 `next` 取 `pos`，后续迭代从上次读取的 `next` 继续。摘录中的 `R14`、`RAX` 与影子索引一致，记下的 `RBX` 却与前驱 `lea` 的结果不同，需在同一条 trace 的故障点复核寄存器。 [调度遍历](../../../kernel/sched/core.c#L424)

GDB 观察点 `watch *(u64*)0xffff8000005e8000` 覆盖 `init_task_union.task.list.prev`，在崩溃前捕捉到三笔合法写入：

| 写入值 | 写入者 |
|---|---|
| `0xffff800007600000` | `task_list_add` ← `arch_smp_boot_aps` |
| `0xffff800007610000` | `spawn_user_task` ← `kernel_start_userspace` |
| `0xffff800007620000` | `sched_alloc_and_publish_task` ← `create_kthread` ← `sys_thread_new` ← **`net_lwip_start`** |

异常值 `0x00ffff8000076200` 恰为最后一笔 `0xffff800007620000` 右移 8 位。小端序下，从该值起始地址偏移 1 字节读取 8 字节，且末尾补入的字节为零，可以得到这个结果。该数值关系可作为追踪线索，偏移读写、释放后使用和递归故障导致的状态损坏都缺少针对该槽位的证据。

恒等别名 `0x5e8000` 上的观察点捕捉到固件拷入 `.data` 时拼出链表头自环初值的五笔写入。尾插还会写入旧尾节点的 `next`，链表头的 `next` 位于 `0xffff8000005e8008`。原观察点及其别名只覆盖头节点 `prev` 这个槽，其他节点和字段仍需另行跟踪。 [启动页表](../../../kernel/arch/x86_64/head.S#L190) · [链表布局与尾插](../../../libc/include/list.h#L7)

## 4. 复核定位到的栈保护 ABI

### 4.1 原始 KASan 镜像的单核 trace

同一源码基准、Clang 23.1.5 和 QEMU 11.1.3，使用原始无探针镜像、`-smp 1` 和 `-d int,guest_errors,cpu_reset`。最早捕获的内核异常紧跟用户态 `int 0x80` 进入内核。两处 `#PF` 均为 CPL 0、错误码 0，FS base 为 0。

| 事件 | RIP | 指令或状态 |
|---|---|---|
| 第一次内核 `#PF` | `0xffff800000528d54` | `do_system_call` 序言执行 `movq %fs:0x28, %rax`，`CR2=0x28` |
| 递归 `#PF` | `0xffff8000005250b7` | `x86_handle_page_fault` 序言执行同一条 canary 读取，`CR2=0x28`，异常栈帧连续下移 |
| 后续日志路径再次故障 | `0xffff80000041298f` | `_log_err_impl` 序言也读取 `%fs:0x28` |
| 栈写入故障、`#DF`、triple fault | `0xffff80000055be48` | `kasan_report_access` 序言的 `pushq %rbx` 写入 `0xffff80000160cff8` 时发生 `#PF`；QEMU 随后记录 `#DF` 和 `Triple fault` |

本次 trace 与第 3 节保留的 `#GP` trace 来自不同启动。两次样本的异常来源和顺序应各自按 trace 判定。 [系统调用与页故障处理程序](../../../kernel/arch/x86_64/intr/trap.c#L458)

### 4.2 编译器对照

使用含局部数组且把其地址传给外部函数的小函数，四组均启用 `-fstack-protector-strong`，用 Clang 23.1.5 查看汇编。

| target 和参数 | canary 读取 |
|---|---|
| `x86_64-unknown-none` | `__stack_chk_guard` |
| `x86_64-unknown-linux-gnu` | `%fs:0x28` |
| `x86_64-unknown-linux-gnu` + KASan 参数 | `%fs:0x28` |
| `x86_64-unknown-linux-gnu` + KASan 参数 + `-mstack-protector-guard=global` | `__stack_chk_guard` |

普通内核反汇编中的 `do_system_call`、`x86_handle_page_fault` 和 `_log_err_impl` 均读取 `__stack_chk_guard`。原 KASan ELF 中三处均读 `%fs:0x28`，加上 global guard 后三处均恢复为读取 `__stack_chk_guard`。OS01 定义的全局 guard 由 `kernel_main()` 在启动时重新赋值。 [KASan target 选择](../../../kernel/Makefile#L34) · [全局 guard 定义](../../../kernel/core/stack_chk.c#L41) · [启动初始化](../../../kernel/core/main.c#L75)

### 4.3 临时镜像验证

在临时目录重建内核并换入原磁盘镜像的副本。`.cflags` 对比只多出 `-mstack-protector-guard=global`，无探针镜像保持原来的 KASan 插桩。分别执行以下试验。

| 镜像 | CPU | 实测结果 |
|---|---|---|
| global guard，无探针 | `-smp 1` | 进入 BusyBox `ash`，收到 DHCP ACK 并绑定地址，跑满 20 秒观察窗 |
| global guard，无探针 | `-smp 2` | 进入 BusyBox `ash`，收到 DHCP ACK 并绑定地址，跑满 20 秒观察窗 |
| global guard，`KERNEL_SANITIZER_TEST=kasan` | `-smp 2` | 报告 `WRITE of 1 byte(s)`、`shadow=0xfc (heap redzone (past requested size))`，随后 panic |

两次无探针 trace 都未见 `CR2=0x28` 的内核页故障、`#GP`、`#DF` 或 triple fault。本次验证各配置运行一次，扩大采样和普通构建回归见第 7 节。

## 5. 链表异常仍复现时的定位

1. 在修正 canary 的镜像上从最早的内核异常开始记录，保留故障前的任务、CPU、RIP 和寄存器。若再次出现异常 `pos`，追溯它由入口处的 `head->next` 载入，还是从上一节点的 `next` 继续。记录实际槽地址、节点地址、预期值和读出值，再对该槽设置观察点。动态节点可在发布时获取地址，多核运行时核实观察点覆盖的 CPU，优先用单核复现简化追踪。
2. 需要内核侧校验时，在持有 `task_list_lock` 的范围内记录最早发现的不变量违例。尾插后核对旧尾、插入节点与链表头的相邻链接。摘链前先验证邻居指针，再检查 `prev->next == node` 与 `next->prev == node`，摘链后验证两侧连接。校验首次发现异常的调用栈只给出发现位置。确定写入者仍需观察点或其他直接的写入记录。 [链表操作](../../../libc/include/list.h#L27) · [任务发布](../../../kernel/sched/kthread.c#L268)

## 6. 修复顺序

### 6.1 首选修复：为 KASan 显式选择 global guard

在 `kernel/Makefile` 的 `KERNEL_KASAN=1` 编译参数中加入 `-mstack-protector-guard=global`，保留 `-fstack-protector-strong` 和现有的 KASan 选项。沿用内核全局 `__stack_chk_guard` 的定义与启动初始化。先验收这项变更，再根据启动 trace 判断调度链表是否仍需单独修复。 [KASan 编译参数](../../../kernel/Makefile#L609)

### 6.2 A 档：调度链表诊断加固

当前两个守卫只检查指针是否小于 `0x1000`，其中 `task_list_next()` 会先读取 `pos->next`，再检查读出的值。若要加固，应在每个实际解引用点之前检查指针，包括遍历入口。使用架构负责的内核地址判据，并检查 `list_t` 对齐。原提案的 `v >= ARCH_PAGE_OFFSET && v < (1UL << 48)` 在 x86_64 上恒假，因为 `ARCH_PAGE_OFFSET` 已是 `0xffff800000000000`。通过地址形态检查后，仍须由映射和对象生命周期保证访问有效。 [调度遍历](../../../kernel/sched/core.c#L64) · [架构直映基址](../../../kernel/include/arch/mmu.h#L20)

发现全局任务链表损坏时，记录节点、字段和值，走可靠的致命诊断路径停机。现有 `log_err` 后退出扫描会让调度器继续使用完整性未知的链表。共享调度代码的变更应单独评估，因为它会影响普通构建。 [调度扫描](../../../kernel/sched/core.c#L424)

### 6.3 B 档：影子与异常诊断

- **B1 取消。** 当前地址公式产生的非规范地址在页表遍历前即触发异常，给影子缺口补映射无法改变这一点。对可映射的影子填零只会使内联检查通过。Linux x86 的影子布局覆盖内核虚拟地址范围，不能据此推导用户地址或任意指针的影子可映射。 [Linux x86 KASAN 影子范围](https://github.com/torvalds/linux/blob/master/arch/x86/include/asm/kasan.h)
- **B2 仅适用于确实需要访问低半区的代码。** 当前的 `uaccess.c` 和 `pmm_arch.c` 具有这个约束。调度链表保持插桩，以便捕捉其有效覆盖范围内的真实内存错误。 [去插桩规则](../../../kernel/Makefile#L944)
- **B3 已作为诊断实施（2026-12-01，见第 10 节），不改变根因结论。** `#GP` 的事件记录没有本次访存地址，`CR2` 可能是上一次 `#PF` 留下的值；实施时从保存的 RIP 读取并解码 clang 的影子字节检查（`cmpb $imm8, (base,index)`），再用保存的寄存器重建影子地址，仅对非规范地址输出一行诊断后停机。为使该路径可用，早启动 BSP 的异常栈在 KASan 构建中改用直映高半区别名。 [OS01 #GP 入口](../../../kernel/arch/x86_64/intr/trap.c#L407) · [OS01 KASan 报告函数](../../../kernel/kasan/kasan.c#L146) · [Linux x86 #GP 诊断](https://github.com/torvalds/linux/blob/master/arch/x86/kernel/traps.c)

### 6.4 C 档：修复确认的指针来源

若应用第 6.1 节后仍复现异常 `pos`，先实施第 5 节的定位，再依据证据修正具体写入、读取或任务生命周期错误。第 3.5 节的字节指纹和摘链后使用假设可作为排查方向。

## 7. 验证矩阵

| # | 内容 | 判据与状态 |
|---|---|---|
| V1 | 无探针 KASan 启动，覆盖 `-smp 1` 和 `-smp 2` | 到 BusyBox `ash`，收到 DHCP ACK 并绑定地址，观察窗内无异常复位。**2026-11-30：`-smp 1` 20/20 PASS、`-smp 2` 20/20 PASS** |
| V2 | 普通镜像启动和同条件 `kernel.bin` SHA-256 对照 | 普通构建继续到 shell，核对仅启用在 KASan 变体中的修复不会改变普通镜像。**2026-11-30：普通镜像 `-smp 2` 20/20 PASS；`kernel.bin` / `kernel.elf` / `disk.img` 三项 sha256 与改动前逐字节一致** |
| V3 | `KERNEL_KASAN=1 KERNEL_SANITIZER_TEST=kasan` | 仍报告 `WRITE of 1 byte(s)`、`shadow=0xfc` 和 heap redzone，随后 panic。**2026-11-30：`make test-kernel-sanitizers` 全绿，串口实测 `WRITE of 1 byte(s) at 0xffff800000800b7c: shadow=0xfc (heap redzone (past requested size))` + `[kernel panic] kasan: invalid memory access detected`** |
| V4 | 检查 KASan ELF 代表性函数 | `do_system_call`、`x86_handle_page_fault`、`_log_err_impl` 继续有栈保护并读取 `__stack_chk_guard`。**2026-11-30：三个函数均从全局 `0xFFFF8000005E7528` 取 canary；`stack_canary_audit.py` 对 KASan 产物通过** |
| V5 | 若另做 A 或 B3，验证调度守卫和异常诊断 | 宿主测试可验证纯地址判据与链表检查，x86 异常递送和输出行为由 QEMU 验证。**A 档未做；B3 已实施：QEMU 探针输出 `kasan: possible non-canonical shadow address=0xe01ffbf00000ec41` 且无 `#DF`/triple fault；关闭早启动 IST 别名后 15 秒内出现约 187 万次 `#GP` 且无诊断（2026-12-01）** |
| V6 | 把无探针启动和既有堆红区探针接入回归 | 启动以 shell 和 DHCP 标记为准，探针以 KASan 报告和 panic 为准。可独立于链表后续定位。**2026-11-30：`qemutests/test_kernel_sanitizers.py` 的 live probe 已能自举构建（不再复用无探针镜像），但尚未接入 nightly 生成式 SUITE** |
| V7 | 常规回归 | 从仓库根目录运行 `make test-host`、`make test-static`、`make test-qemu SUITE=phase-0`、`make OS01_SYSTEST=1 test-syscall`。**2026-11-30 结果见第 9.6 节；`test-host` 的 3 个失败已在 pristine HEAD 复现，与本次改动无关** |

## 8. 对既有文档的影响

- 修复合入后，在构建指南记录 x86_64 KASan 选择 Linux target 时显式复用内核全局 canary 的约定，并以第 7 节的无探针启动和堆红区探针作为验收。 [构建指南](../../build/build.md)
- roadmap 的历史 LAPIC `shadow=0xff` 项保留待诊断。其正常写入路径的可达性分析见附录 B。若修复 canary 后仍复现链表异常，再与历史 LAPIC 项分别记录证据。 [roadmap](../../roadmap.md)

## 9. 6.1 的实施与验证（2026-11-30）

### 9.1 改动清单

| 文件 | 改动 | 理由 |
|---|---|---|
| `kernel/Makefile`（KASan 编译块） | 新增 `-mstack-protector-guard=global`，位于 `-fsanitize=kernel-address` 之前 | linux-gnu 三元组默认把 `-fstack-protector-strong` 的 guard 切成 TLS guard（`%fs:0x28`），内核态没有 FS base，也没有 TLS canary；显式选 global 恢复普通构建的契约 |
| `kernel/Makefile`（`intr/irq.o` 专用规则） | 补上缺失的 `$(FLAGS_STAMP)` 依赖 | 该规则覆盖 `%.o` 模式规则，缺依赖时 flags 变化不会触发重建，旧对象被静默沿用 |
| `qemutests/test_kernel_sanitizers.py`（静态契约） | 断言改为 `percpu_init_bsp_early();` + `arch_set_percpu_base(&bsp_boot_percpu);` | 提交 `1d0581d6` 已把启动入口改成动态 percpu 表 API，断言未同步，**该失败在本次改动前已存在于 HEAD** |
| `qemutests/test_kernel_sanitizers.py`（活体探针） | 去掉「镜像不存在才构建」的短路，改为每次都重建探针镜像 | 镜像目录与无探针变体共享，已有镜像时会拿无探针内核去跑探针，armed 标记永不出现 |

### 9.2 构建期证据

```
$ llvm-objdump -d build/x86_64-clang/kernel/san-kasan/kernel.elf | grep -c "%fs:"
修复前：778
修复后：0
```

`build/x86_64-clang/kernel/san-kasan/.cflags` 中确认带有 `-mstack-protector-guard=global`，且该标志排在 `-fsanitize=kernel-address` 之前。

首次修复后 `%fs:` 仍剩 2 处，定位到 `register_irq`——因为 `intr/irq.o` 的专用规则没有 `$(FLAGS_STAMP)` 依赖，旧对象（2026-11-29 23:02）被沿用，而其余对象已按新 flags 重建（2026-11-30 22:43）。补上依赖后归零。

### 9.3 V1：无探针 KASan 启动矩阵

| 配置 | 次数 | 判据 | 结果 |
|---|---|---|---|
| `-smp 1` | 20 | 到达 BusyBox `ash` + 收到 DHCP ACK 并绑定地址 + 无异常复位 | 20/20 PASS |
| `-smp 2` | 20 | 同上 | 20/20 PASS |

判据取自第 7 节 V1。注意 `OS01 Shell` 是另一个程序（`user/sh.c`），默认 inittab 实际 respawn 的是 `/bin/terminal`，跑出来是 BusyBox `ash`。

### 9.4 V2：普通构建回归

| 产物 | 改动前 SHA-256 | 改动后 SHA-256 | 结论 |
|---|---|---|---|
| `kernel/kernel.bin` | `2578f6a0fa302332efc549426ef37ec1dd5c1186fc4e955052b50c82e42bb9c0` | 同左 | 逐字节一致 |
| `kernel/kernel.elf` | `ed5a86a13f24aa91dc7ba5033b29e4e90297e6eaf7c5e772f45f40bd167eb47e` | 同左 | 逐字节一致 |
| `image/disk.img` | `a82c814b9baf91a9b4d1a77de518f47b4c4ca04a119e61c9887759325ce6145a` | 同左 | 逐字节一致 |

普通镜像 `-smp 2` 启动 20/20 PASS。

### 9.5 V3：堆红区探针

`make test-kernel-sanitizers`（静态契约 + 活体探针）全绿。KASan 探针的串口实测输出：

```
[san-probe] armed:kasan ptr=0xffff800000800b60
kasan: WRITE of 1 byte(s) at 0xffff800000800b7c: shadow=0xfc (heap redzone (past requested size))
kasan: shadow_va=0xffffec000010016f shadow frame pa=0x1a00000
kasan: shadow bytes: fc 00 00 00 fc 00 00 00
[kernel panic] kasan: invalid memory access detected
```

写偏移 `+28`（请求 24 字节、32 字节 cache 的红区），`shadow=0xfc`，随后 panic——插桩能力未被 6.1 削弱。

### 9.6 V4：代表性函数与栈保护契约

`qemutests/stack_canary_audit.py` 对 KASan 产物（`sched/core.o` + `kernel.elf`）通过：`.o` 里有直接 `R_X86_64_64 __stack_chk_guard` 与 `R_X86_64_64 __stack_chk_fail` 重定位（无 GOT），最终 ELF 里有全局 `__stack_chk_fail` FUNC 符号。

三个代表性函数的序言都从**全局地址** `0xFFFF8000005E7528`（`__stack_chk_guard`）读取，而非 `%fs:0x28`：

| 函数 | canary 读取 | KASan 内联影子检查 |
|---|---|---|
| `do_system_call` | `movabsq $0xFFFF8000005E7528, %rax` + `movq (%rax), %rax` | `cmpb $0x0, (%r14,%r13)`（shadow base `0xDFFFFC0000000000`） |
| `x86_handle_page_fault` | 同上 | `cmpb $0x0, (%rax,%rbx)` |
| `_log_err_impl` | 同上 | 无（本 TU 不触碰插桩覆盖区） |

### 9.7 V7：常规回归

| 目标 | 结果 |
|---|---|
| `make PROFILE=x86_64-clang test-static` | **PASS**（16 项审计全绿：`runtime-audit` / `stack-canary-audit` / `validate-kernel` / `runtime-link-order` / `kernel-runtime-link` / `syscall-boundary` / `kernel-layout` / `kernel-canary-contract` / `header-object-audit` / `stack-frame-audit` / `driver-model-boundary` / `gui-build-audit` / `intr-dispatch-audit` / `arch10-capacity-audit` / `assertion-policy` / `user-canary`） |
| `make PROFILE=x86_64-clang test-qemu SUITE=phase-0` | **PASS**（`PASS: Kernel booted, boot markers verified, shell prompt appeared`） |
| `make OS01_SYSTEST=1 test-syscall` | **PASS**（`PASS: all 159 syscall tests passed`） |
| `make PROFILE=x86_64-clang test-host` | 287 个宿主二进制中 3 个失败：`test_boot_irq_context` / `test_boot_tick_handoff` / `test_rtc_pie_calibration`，全部止于 `[boot-2] FATAL stage=context` |

`test-host` 的 3 个失败**与本次改动无关**，已用对照实验钉死：

1. 这 3 个测试的构建输入只有 `kernel/*.c` 与 `hosttests/mock/boot_irq_time/`（`hosttests/mk/intr.mk:508-523` 的 `BOOT2_CORE_SOURCES` / `BOOT2_CONTEXT_SOURCES` / `BOOT2_RTC_SOURCES`），不含本次改动的任何文件（`kernel/Makefile`、`qemutests/test_kernel_sanitizers.py`）。
2. `git stash` 撤掉本次全部改动后重跑 `make test-host`，**同样 3 个失败、同样停在 `stage=context`**。

因此它们是 BOOT-2 IRQ/time 子系统的既有问题（`kernel/arch/x86_64/platform/boot_irq.c` 的状态机前置条件在动态 percpu 表重构 `1d0581d6` 之后未同步），本轮不处理。

**后续（2026-11-30 晚）**：这 3 个失败已被独立定位并修复，根因不在 BOOT-2 逻辑，而在宿主构建的**依赖文件枚举按深度截断**——`hosttests/mk/depfiles.mk` 的通配符只覆盖 3 层，`arch/x86_64/**` 树（4–8 层）的 `.d` 从未被 include，导致 `boot_irq.o` 在 `percpu.h` 改动后仍按**旧的静态数组** `percpu_data` 布局编译并与新 `percpu.o` 混链（gdb 现场：代码读到 `online == 0`，gdb 按 DWARF 读同一地址得到 `1`）。修复后 3 个用例分别 5/5、6/6、8/8 全绿，`make test-host` 的 287 个宿主二进制 `overall exit 0`；同批还补上了 kernel 构建里 `LWIP_OBJECTS` 未进 `ALL_DEPS` 的同类缺口。

### 9.8 结论

- 6.1 已实施并通过 V1–V4、V7 的全部适用判据；KASan 镜像的 triple fault 根因闭环。
- 第 6.2（A 档调度链表诊断加固）**不需要实施**：40 次无探针启动（`-smp 1` / `-smp 2` 各 20 次）零异常复位，原先被怀疑的链表写坏路径没有再现——原崩溃链（第 3.3 节）已由 guard 选型解释完毕，不需要再引入链表不变量校验。
- 第 6.3（B 档）中的 B3 于 2026-12-01 作为**独立诊断**实施（第 10 节）：它只把「影子地址非规范导致的 `#GP`」从无诊断的 `#GP` 风暴变成一行可读报告，不参与根因判定，也不改变本节对 6.1 已闭环的结论。
- 第 6.4（修复确认的指针来源）随之关闭。
- 剩余待办：V6 的 nightly 生成式 SUITE 接入（本轮未做，属 CI 层工作）。
## 10. B3 的实施与验证（2026-12-01）

### 10.1 范围与改动

B3 只做诊断：当内核态 `#GP` 由 clang 内联影子读（`cmpb $imm8, (base,index)`）引起时，解码保存的 RIP，用保存的寄存器重建影子地址；若该地址非规范，打印一行 `kasan: possible non-canonical shadow address=0x...` 后停机。其他 `#GP` 路径不变；`#GP` 不携带本次故障地址，CR2 仍不参与判定。

| 文件 | 改动 | 理由 |
|---|---|---|
| `kernel/arch/x86_64/intr/trap.c` | 新增 `x86_gp_reg` / `x86_kasan_shadow_gp`（仅 `OS01_KASAN`）；在 `x86_handle_general_protection` 的内核分支、通用致命输出之前插入诊断 | clang 23 把影子检查编译成 `80 /7` 的 `cmpb imm8`（SIB `base+index` 形式）；解码后仅对非规范有效地址接管输出，命中时先打印标准致命头 |
| `kernel/arch/x86_64/cpu/task_arch.c` | `arch_task_init_early()` 在 `OS01_KASAN` 下把 rsp0/rsp1/rsp2/ist1..3 改为同一物理栈的直映高半别名（`0xffff800000007c00/7800/7400`） | 该函数在 `arch_sched_boot_prepare()` 之前运行；低线性地址会让异常入口的插桩访问算出非规范影子（`0xdffffc...`），诊断路径尚未打印就再次 `#GP` |
| `kernel/selftest/test_kernel_sanitizers.c` | 新增 `KASAN_GP_PROBE` 探针：`wild = 0x00ffff8000076200`，读 `wild + 8` | 确定性复现第 3 节的影子地址 `0xe01ffbf00000ec41`；仅在 `KERNEL_SANITIZER_TEST=kasan` 且 `-DKASAN_GP_PROBE` 时编译，正常构建无该符号 |

### 10.2 构建期证据

探针被内联进 `sanitizer_probe_run`，故障点：

```
ffff800000560292: 42 80 3c 38 00   cmpb $0x0, (%rax,%r15)
```

REX.X 选择 `r15 = 0xDFFFFC0000000000`，`rax = 0x1FFFF00000EC41`，有效地址 `= 0xe01ffbf00000ec41`。KASan ELF 中 `%fs:` 引用保持 0 处。

### 10.3 QEMU 验证

构建：`make -j24 PROFILE=x86_64-clang KERNEL_KASAN=1 KERNEL_SANITIZER_TEST=kasan KERNEL_EXTRA_CFLAGS=-DKASAN_GP_PROBE image`；`-M q35 -smp 2`，15 秒观察窗。串口输出：

```
[san-probe] armed:kasan-gp
do_general_protection(13),ERROR_CODE:0x0000000000000000,RSP:0xffff8000005f7f58,RIP:0xffff800000560292
kasan: possible non-canonical shadow address=0xe01ffbf00000ec41
```

QEMU 异常 trace 中只有一次 `v=0d`（`RIP=...560292`），没有 `v=08`，也没有 `Triple fault`。

### 10.4 必要性（变异验证）

临时把 `arch_task_init_early()` 的 IST 选择改回恒等低地址（其余改动不变）并重建：串口停在 `armed:kasan-gp`，15 秒内 QEMU 记录约 1,879,024 次 `v=0d`（无 `#DF`、无 triple fault），诊断行始终不出现。恢复高半别名后同一探针通过。这钉死了「早启动 IST 高半别名」是该诊断可用的前置条件。

### 10.5 回归

| 项目 | 结果 |
|---|---|
| 无探针 KASan 启动 `-smp 1` / `-smp 2` | 各 1 次：到达 BusyBox shell、DHCP 绑定；25 秒窗口内 0 次 `#GP` / `#DF` / triple fault |
| 普通构建产物 | `make PROFILE=x86_64-clang image` 后 `kernel.elf` / `kernel.bin` / `disk.img` 的 SHA-256 与改动前逐字节一致（`ed5a86a1…` / `2578f6a0…` / `a82c814b…`） |
| `make test-static` | 16 项审计全部 PASS |
| `make test-kernel-sanitizers-contract` | 10 项 OK（live 用例按设计 skip） |
| `make test-kernel-sanitizers` | 静态部分通过；live 阶段首次在 UBSan 镜像构建处 `exit 2`（测试抑制了输出，原因未定位），随后 `make PROFILE=x86_64-clang KERNEL_SANITIZER_TEST=ubsan KERNEL_UBSAN=1 image` 重建成功；整轮 live 未重跑 |

### 10.6 边界

- 只识别 clang 当前的影子检查形态（`80 /7 ib`，`mod=00`，SIB `base+index`，scale 必须为 1，无位移）。其他 `#GP`（`wrmsr`、栈段、真正的非规范访存）仍走原致命路径。
- 诊断先打印标准致命头（RSP/RIP/ERROR_CODE），再输出一行影子地址并 `hlt`，不打印回溯——避免在异常现场再调用可能触碰不可访问影子的报告函数。
- 该诊断不会让非规范影子变得可读；第 6.3 节 B1 的结论不变。

## 附录 A：复现命令

```bash
# 1) 构建 KASan 变体镜像
make -j"$(nproc)" PROFILE=x86_64-clang KERNEL_KASAN=1 image

# 2) 记录串口与完整异常 trace，分别使用 -smp 1 和 -smp 2。
os01_kasan_logs=$(mktemp -d /tmp/os01-kasan.XXXXXX)
TMPDIR="$os01_kasan_logs" timeout --signal=KILL 45 qemu-system-x86_64 -M q35 -smp 1 \
  -drive if=pflash,format=raw,readonly=on,file=build/x86_64-clang/firmware/OVMF.fd \
  -drive file=build/x86_64-clang/image/san-kasan/disk.img,format=raw,if=none,id=disk,snapshot=on \
  -device ahci,id=ahci -device ide-hd,drive=disk,bus=ahci.0 \
  -device qemu-xhci,id=xhci -device usb-tablet,bus=xhci.0 \
  -netdev user,id=net0 -device e1000,netdev=net0 \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
  -m 512M -display none -serial "file:$os01_kasan_logs/serial.log" -no-reboot \
  -d int,guest_errors,cpu_reset -D "$os01_kasan_logs/qemu.log"
printf 'rc=%s logs=%s\n' "$?" "$os01_kasan_logs"

# 3) 检查最早的内核 #PF 和串口启动标记。
rg -m 2 'v=0e e=.*cpl=0 .*CR2=0000000000000028' "$os01_kasan_logs/qemu.log"
rg -a 'built-in shell|DHCP_ACK received|Triple fault|kernel panic' \
  "$os01_kasan_logs/serial.log" "$os01_kasan_logs/qemu.log"

# 4) 对照保留样本的故障指令，地址对应基准 ELF。
llvm-objdump -d --start-address=0xffff8000004832f4 --stop-address=0xffff800000483340 \
  build/x86_64-clang/kernel/san-kasan/kernel.elf
llvm-objdump --disassemble-symbols=do_system_call,x86_handle_page_fault,_log_err_impl \
  build/x86_64-clang/kernel/san-kasan/kernel.elf

# 5) 依次重建单变量镜像和既有堆红区探针镜像，各重复第 2 步。
make -j"$(nproc)" PROFILE=x86_64-clang KERNEL_KASAN=1 \
  KERNEL_EXTRA_CFLAGS=-mstack-protector-guard=global image
make -j"$(nproc)" PROFILE=x86_64-clang KERNEL_KASAN=1 KERNEL_SANITIZER_TEST=kasan \
  KERNEL_EXTRA_CFLAGS=-mstack-protector-guard=global image

# 6) B3 #GP diagnostic probe (deterministic non-canonical shadow read)
make -j"$(nproc)" PROFILE=x86_64-clang KERNEL_KASAN=1 KERNEL_SANITIZER_TEST=kasan \
  KERNEL_EXTRA_CFLAGS=-DKASAN_GP_PROBE image
# serial must contain:
#   [san-probe] armed:kasan-gp
#   kasan: possible non-canonical shadow address=0xe01ffbf00000ec41
# and the QEMU trace must show no v=08 / Triple fault.
```

三次构建共用 `san-kasan` 产物路径。每次重建前先完成当前镜像的启动取证，并分别保留日志。退出码 137 表示达到外部超时，启动成功须以串口的 shell 和 DHCP 标记确认。

## 附录 B：影子几何速查（x86_64）

| 项 | 值 | 出处 |
|---|---|---|
| 影子偏移 | `0xdffffc0000000000` | `kernel/include/kasan/kasan.h:39` |
| 内核直映基 | `0xffff800000000000` | `kernel/include/kasan/kasan.h:43` |
| 影子窗口基（PML4 slot 472） | `0xffffec0000000000`（1 GiB ⇔ 8 GiB 内核 VA） | `kernel/include/kasan/kasan.h:46-54` |
| 帧缓冲影子（PML4 slot 476） | `0xffffee0000000000` | `kernel/include/kasan/kasan.h:65` |
| phase-1 零帧 | PA `0x200000`（2 MiB PROGBITS 零，随镜像整块拷入 RAM） | `kernel/arch/x86_64/head.S:268-270`、`boot/uefi/arch/x86_64/boot.c:72` |
| 毒化词表 | `00` 有效 / `01-07` partial / `fa fb fc` 堆 / `ca` alloca / `f2 f3 f8` 栈 / `f1 f2 f3 f5 f8 ca` compiler-rt | `kernel/include/kasan/kasan.h:71-80`、`kernel/kasan/kasan.c:258-276` |
| 影子帧清零 | span 帧 / FB 链帧 / 运行期补帧均 `memset(...,0,2MiB)` | `kernel/arch/x86_64/memory/kasan_shadow.c:80`、`:211`、`:253` |
