# x86 用户态缺页「陈旧翻译」缺陷交接（2026-12-09）

> 状态：**已闭环（2026-12-10 修复落地）。** 本文档是调查过程档案，
> 不描述生效行为；生效行为见 `kernel/arch/x86_64/intr/trap.c`
> （向量 14 interrupt gate + CR2RACE canary）与 `docs/changelog.md`。
> 修复内容：向量 14 转正为 interrupt gate；入口桩 CR2 快照 +
> `do_page_fault` 比对保留为常驻断言（`pf_entry_cr2` /
> `_Static_assert` / `CR2RACE` 日志）；全部临时诊断（PFDUMP / PFRING /
> PTE 跃迁环 / 各埋点）清除。三处旧行为 pin 同步更新（静态审计
> `intr_dispatch_audit.py`、元测试 `test_intr_dispatch_audit.py`、
> 内核自测 `test_x86_intr.c` 的 IDT 期望表）。
> 门禁全绿：构建 / 宿主 / 静态审计 18 项 / 元测试 88 项 /
> phase-0 / monitor 1/2/8 core / intr-x86 / driver-model /
> 内核自测 49 项；清理后镜像 churn 压测 8 boot × 400 轮 = 3200 轮
> **0 误杀、0 CR2RACE**（对照修复前 trap gate 每 ~75 轮 1 次误杀）。
> 调查全程证据链见下文 §1–§11（§11 为第二会话独立复核）。

## 1. 结论与现状

- 目标 run：<https://github.com/aagu/OS01/actions/runs/48319795713>
  （`workflow_dispatch`，head SHA `9e4659231ef4719e474ae9c77da4223e6707ec8e`）
- 唯一失败 job：`full CPU/RAM/fault matrix`（job id `148358892734`），
  step 9 `x86 guest nightly suites`，实际失败点是
  `make test-qemu SUITE=monitor` 的 **1-core** 用例：
  `[monitor] 1-core FAIL: 1-core: timed out waiting for test_monitor churn 9 RESULT`
- 其余 4 个 job（build contract / x86_64 checks / aarch64 checks /
  framework regression）全部成功。
- **根因已确认（2026-12-10，QEMU 配对）：#PF 入口竞态。** 窗口在
  「CPU 投递异常 → 入口桩第 2 条指令 `mov %cr2,%rax`」。LAPIC 定时器
  （`v=38`）打在入口桩**首条指令边界**（向量 14 是 trap gate，IF=1），随后
  重调度切走，另一个任务（`churn` 刚 fork 出的子进程，pid = 受害 pid + 1）
  缺页并改写 CR2；受害者恢复后才读 CR2，处理程序于是在**错误的 VA** 上查表
  → 误杀。9 次误杀全部同型，证据见 §10。
- **A 臂（§9.3）零命中的原因**：覆盖发生在入口桩快照**之前**，入口快照与
  `do_page_fault` 两次读值必然相同——A 臂对该窗口**结构性盲视**，不是假阴性。
- **「陈旧翻译」假设已推翻**：§3.1 的「叶子可写却写保护 / present 却
  not-present」是在错误 VA 上查表的假象，CPU 从未描述过那个地址；
  `flush_tlb()` 的整表失效语义（无 PCID / 无 PGE）没有问题。
- **修复方向**（§9.4）：入口必须**关中断**读 CR2（interrupt gate，或桩内
  `cli` + 读 CR2 + `sti`）；**单独入口快照不够**——A 臂已实测证明。
- **B 臂已执行（§9.3）**：向量 14 改 interrupt gate 后，8 boot × 400 轮 =
  **3200 轮 0 误杀**；对照同样诊断下的 trap gate 配对轮（755 轮 10 次误杀）。
- **当前决定（2026-12-10）：先更新文档，不改代码。** B 臂的 interrupt gate
  改动与全部临时诊断**保持现状**（不转正、不回退、不清理），修复落地留待
  后续决定；落地前必须做的验证清单见 §9.4。
- CI 耗时优化**完全未实施**，仅完成测量与方案分析（见 §7）。

## 2. 失败点证据链

1. 失败 job 日志：`gh run view 48319795713 --repo aagu/OS01 --job 148358892734 --log`
2. artifact `full-matrix-test-logs` 中的 guest 串口日志：
   `x86_64-clang/logs/tests/monitor/20261209T142247Z-c3eb6e9ea0c946908e0307b910e8df6b/cpu1/stdout.log`
3. guest 内 `test_monitor churn 9`（pid=10）被内核杀死：
   ```
   PF: pid=10 rip=00004052FCDD008D rsp=0000000907DEEB18 cr2=0000000907DEECB8 err=0x7 (unhandled-present)
   ```
4. 本地复现得到的三个签名与 CI 完全同源（同一栈页、同一偏移）：
   `err=0x7`（写保护）、`err=0x14`（取指 / not-present）、
   `err=0x14`（取指 / not-present）。

### 2.1 故障地址的强确定性

所有观测到的崩溃都落在**同一个栈页**：

- `cr2 == mm->start_stack + 0x1EECB8`，即 2 MiB 用户栈
  （`USER_PRODUCT_STACK_BYTES 0x200000`，512 个 4 KiB 常驻叶子）中的
  **第 494 页**（`l3=494`），页内偏移 `0xCB8`。
- `rsp` 紧邻其下：`cr2 == rsp + 0x120` 或 `rsp + 0x1A0`，
  一次观测到 `rsp == cr2`。
- 栈基址随 ASLR 变化，因此 `l2`（180 / 11 / 453）不同，但 `l3` 恒为 494。

## 3. 根因进展

### 3.1 已证实（可直接作为结论使用）

> **2026-12-09 追加警示**：本节的观察本身是事实，但**结论已不再是首选解释**。
> 若 §9 的入口竞态成立，下面「CPU 与页表不一致」是在**错误 CR2** 上查表的
> 假象——页表从未描述过那个 VA。
> **2026-12-10 结论（QEMU 配对，§10）**：入口竞态**已证实**，本节观察确认为
> **在错误 VA 上查表的假象**——CPU 投递时的 CR2 与处理程序使用的 CR2 不同
> （§10.2 表）。因此「陈旧 TLB / 陈旧分页结构缓存」**不是本缺陷的成因**；
> `flush_tlb()` 的整表失效语义（无 PCID / 无 PGE，`arch_flush_tlb_all()` 就是
> `mov cr3→cr3`，`kernel/include/arch/mmu.h:31`）没有问题，也没有证据表明
> flush 被跳过或乱序。本节保留为观测记录。

**CPU 与页表不一致。** 故障时刻用 `vmm_pt_walk()` 读到的叶子始终是
present + writable，而 CPU 报的是相反的权限：

| 观测 | CPU 报告 | 内存中的叶子 |
| --- | --- | --- |
| `err=0x7`（P=1, W=1） | 写保护 | `800000000306D067` = P\|W\|U\|A\|D（可写） |
| `err=0x14`（P=0, I/D=1） | 不存在 | `800000000306D067` = present |

- present 叶子不可能产生 not-present 缺页；可写非 COW 叶子不可能产生
  写保护缺页。两者都只能来自**陈旧翻译**（TLB 项或分页结构缓存）。
- x86_64 未启用 PCID 与 PGE（`kernel/arch/x86_64/trampoline.S:50-52`、
  `head.S:69-71` 只置 `CR4_PAE|CR4_OSFXSR|CR4_OSXMMEXCPT`），
  因此 `flush_tlb()`（`kernel/include/arch/mmu.h:31`，
  `mov cr3 → cr3`）是**整表失效**，语义上足够。
- 1-core 用例下不存在跨 CPU 同步问题（`kernel/memory/tlb.c` 的
  shootdown 协议在此不参与）。

**跃迁历史（临时环形日志）显示故障前刚发生一次 COW resolve：**
```
-18  old=8000000003056465 new=800000000306D007 tag=trap-vma-cow
-38  old=8000000003056067 new=8000000003056465 tag=fork-demote
```
即 `fork()` 把父进程可写栈叶子降级为只读+COW，随后 trap 内 COW resolve
换上新物理页并置可写。**两者都调用了 `flush_tlb()`。**

### 3.2 已排除（勿重复排查）

| 路径 | 位置 | 结论 |
| --- | --- | --- |
| trap 无 VMA image COW | `trap-img-cow` 埋点（现 `trap.c:747`） | 写后 `flush_tlb()`（:750） |
| trap VMA COW | `trap-vma-cow` 埋点（现 `trap.c:855`） | 写后 `flush_tlb()`（:862） |
| 内核侧 `copy_to_user` COW | `memory/uaccess.c:324` | 写后 `flush_tlb()`（:326） |
| fork pass-2 降级 | `sched/fork.c:548` | 写后 `flush_tlb()`（:557） |
| fork 回滚恢复可写 | `sched/fork.c:211` | 写后 `flush_tlb()`（:219） |
| `mprotect` | `memory/mmap.c:282-293` | 写后 `flush_tlb()`（:298） |
| heap grow / tail COW | `memory/brk.c:224,313` | 有 flush（`:185/231/262/313`） |
| exec 建栈 | `sched/exec.c:737` | 全新 pgdir，无历史翻译 |
| `x86_user_stack_install` | `memory/user_stack.c:110` | 未发布根，无翻译 |
| 中间层 W 位 | `pte.h:57-59` | `PAGE_USER_PGD/PUD` 均含 `PAGE_WRITE` |

`x86_vmm_map_4k`（`memory/vmm.c:388-399`）是**唯一写可写用户叶子且不
flush** 的函数；其调用方为 `user_stack.c`（未发布根）、
`vma.c:183 x86_map_private_demand`（拒绝 `VMA_STACK`/`VMA_HEAP`）、
`uaccess.c:153`（仅 shared backing）、`brk.c:162`（外层 flush）、
`elf.c:388,477`（加载期，未发布根）。**均无法解释栈页上的陈旧翻译。**

### 3.3 未决（下一步的关键缺口）

1. ~~未找到漏失效的具体路径~~ **已解决**：根因是入口竞态（§10），不是漏失效；
   陈旧翻译已排除（§3.1）。
2. **「RIP ≠ CR2」已解释**：QEMU 投递时 CR2 **确实等于 RIP**（硬件正确），
   处理程序读到的是覆盖者写入的外来地址（§10.2 表中 5 例 `err=0x14` 的
   投递 CR2 都等于 RIP）。**仍未解释**：`PFDUMP userstack@rsp` 读到合法
   x86 机器码——可能与错址 COW resolve 有关（§9.5），需单独确认。
3. **「独立缺陷」可能同源**：`/bin/terminal`（pid=4）的 `no-vma` + 空 PGD 链
   崩溃，在 b85 中呈现与 §10 完全同型的序列（投递 CR2 ≠ 处理 CR2，其间有
   `v=38` 打在入口桩上），但该次事件环在 dump 期间被后续缺页覆盖，
   **配对未严格验证**（§10.3）。不应再当作独立缺陷处理。

## 4. 本地复现方法

需要宿主争用（多 QEMU 并发）才能稳定触发。

```bash
# 1. 构建镜像（含诊断）
cd /home/aagu/OS01 && make -j24 disk.img

# 2. 8 并发 × 400 轮，日志落 /tmp/churnN-b<boot>.log
for b in 31 32 33 34 35 36 37 38; do
  (python3 -u /tmp/churn_stress2.py 1 400 $b > /tmp/churnN-b$b.log 2>&1 &)
done

# 3. 汇总
grep -hE 'SUMMARY'            /tmp/churnN-b*.log
grep -hE 'STALEPROBE|KILL>'   /tmp/churnN-b*.log
sed -n '/^PF: pid=/,/^Killing task/p' /tmp/churnN-b*.log
```

**QEMU 配对（§10）用的脚本与日志**

- `/tmp/churn_stress3.py`：同 `churn_stress2.py`，但在 `_qemu_argv()` 结果后
  追加 `-d int -D /tmp/churn10-b<boot>.int`，并把完整串口文本写到
  `/tmp/churn10-b<boot>.serial`。
- `/tmp/pf_verdict.py`、`/tmp/pf_fix.py`、`/tmp/pf_focus.py`：配对分析器。
  `pf_verdict.py` 逐误杀给判定；`pf_fix.py` 对三元组重复的误杀用事件环做
  **序列对齐**挑出正确的投递点；`pf_focus.py` 打印投递点前后的原始异常序列。
- 本轮日志：`/tmp/churn10-b{81..88}.{int,serial,log}`（约 400 MB）。

`/tmp/churn_stress2.py`（**临时脚本，随 `/tmp` 一起丢失，需重建**）要点：

- 用 `qemutests.harness.process.ProcessSession` +
  `qemutests.monitor_test._qemu_argv(cpus, image, firmware)` 启动。
- prompt 判定：`t.rstrip().endswith("#")`。
- 每轮 `s.send(b"/bin/test_monitor churn 9\n")`，用 `s.observe(1.0)`
  轮询直到 RESULT 计数增加。
- 崩溃后打印含 `PF:` / `Killing task` / `PFDUMP` / `PTETRACE` 的行。

复现率（8 并发 × 400 轮）：单轮压力约 40–230 秒内出现 1–3 次 kill。

**已验证无效的做法（勿重试）**

- `time.sleep()` 等 guest 输出：`ProcessSession` 只在 `wait_for()` /
  `observe()` 内读管道。
- 单行 shell 循环命令：命令未送达 guest；命令回显含标记会让 `wait_for`
  立即误匹配。
- 4 并发 × 150 轮：0 复现。
- `pkill -f churn_stress2.py`：会匹配到调用它的 shell 自身。
  用 `pkill -f 'churn_stress[2]'` / `pkill -f 'os01-churn[2]'`，
  且命令里不要再出现裸串。

## 5. 工作区未提交的临时诊断改动

**当前 `git status` 有 10 个已修改文件（10 files changed, 306 insertions(+), 3 deletions(-)），
全部是临时诊断，不可提交。** 修复前必须清除（或转正为正式
`log_debug`/`log_warn`）。

```
 M kernel/arch/x86_64/intr/entry.S      |  13 ++++
 M kernel/arch/x86_64/intr/trap.c      | 192 ++++++++++++++++++++++++++++++++++++
 M kernel/arch/x86_64/memory/brk.c      |   2 +
 M kernel/arch/x86_64/memory/mmap.c     |   4 +
 M kernel/arch/x86_64/memory/uaccess.c  |   3 +
 M kernel/arch/x86_64/memory/vmm.c      |  57 +++++
 M kernel/arch/x86_64/sched/fork.c      |  16 +-
 M kernel/include/arch/context.h        |   6 ++
 M kernel/include/arch/x86_64/vmm.h     |   7 +
 M kernel/include/sched/task.h          |   9 ++
```

清单：

| 文件 | 内容 | 清除方式 |
| --- | --- | --- |
| `kernel/include/arch/x86_64/vmm.h` | `x86_pte_trace` / `x86_pte_trace_dump` 声明 | 删该段 |
| `kernel/arch/x86_64/memory/vmm.c` | 1024 项跃迁环形日志 + 实现；`x86_vmm_map_4k` / `x86_vmm_take_4k` / `x86_user_resident_take` 三处埋点；新增 `#include <log/log.h>` | 删 `X86_PTE_TRACE_CAP` 段与 3 处埋点 |
| `kernel/arch/x86_64/intr/trap.c` | `g_stale_probe_hits`；`pf_dump_context()`（含四级页表链、vma 计数、跃迁历史）；两处 COW 埋点；权限检查前的 stale 探测（flush + 重试，上限 64 次）；末尾旧的窄探测已移除 | 删 `pf_dump_context` 及其调用、`g_stale_probe_hits`、两处埋点、探测块 |
| `kernel/arch/x86_64/memory/uaccess.c` | `uaccess-cow` 埋点 | 删 3 行 |
| `kernel/arch/x86_64/memory/brk.c` | `heap-tail-cow` 埋点 | 删 2 行 |
| `kernel/arch/x86_64/memory/mmap.c` | `mprotect` / `mmap-dev` 埋点 | 删 4 行 |
| `kernel/arch/x86_64/sched/fork.c` | `fork-demote` / `fork-rollback` 埋点；`x86_fork_rollback_mm()` 签名新增 `mm_t *parent_mm` 首参（两处调用点已同步） | 删埋点并把签名改回 `(pid_t parent_pid, struct arch_fork_child *child)` |
| `kernel/include/sched/task.h` | `task_t` 新增 `pf_entry_cr2`（偏移 **0x648**）与 `pf_cr2_raced`（**0x650**）；`sizeof(task_t)` = 0x658 | 删这两个字段 |
| `kernel/include/arch/context.h` | `#define OS01_TASK_PF_ENTRY_CR2 0x648`（汇编可见） | 删该 define |
| `kernel/arch/x86_64/intr/entry.S` | `ENTRY(page_fault)` 尽早快照 CR2：`push %rax` → `mov %cr2,%rax` → `push %rdx` / `GET_CURRENT(%rdx)` / `mov %rax,0x648(%rdx)` / `pop %rdx` → 原序列。**`pt_regs` 布局未动** | 还原为原来的 4 条指令 |
| `kernel/arch/x86_64/intr/trap.c`（追加） | `_Static_assert(offsetof(task_t,pf_entry_cr2) == OS01_TASK_PF_ENTRY_CR2)`；`pf_race_path()`；`do_page_fault` 的 CR2 比对 + `CR2RACE` 日志；`kill_user_pf` / 两处 COW / demand 的 `CR2RACE-PATH` 上报 | 删上述各块 |
| `kernel/arch/x86_64/intr/trap.c`（B 臂实验，**当前生效**） | 向量 14 由 `set_trap_gate(14,0,page_fault)` 改为 `set_intr_gate_raw(14,0,page_fault)`（`trap.c:1348`，带 TEMPORARY 注释） | **当前决定：保留不动**（不改代码）；落地修复时再决定转正或改回 trap gate |
| `kernel/arch/x86_64/intr/trap.c`（再追加，§10 配对用） | **#PF 事件环**：`PF_RING_CAP 64`（:103）、`pf_ring_record()`（:120）、`pf_ring_dump()`（:136）、`kill_user_pf` 里的 dump 调用（:245）、`do_page_fault` 里的 record 调用（:981）；每条记录 seq/pid/cs/rip/rsp/err/entry_cr2/late_cr2 | 删这 5 处 |

最省事的清除方式：`git checkout -- <上述 10 个文件>`（确认没有其它真实
改动混入后再执行）。

> **注意 1**：`trap.c` 里原先的 stale 探测会 `flush_tlb()` 并**重试指令**，
> 会**掩盖**缺陷并让 monitor 套件转绿。它是诊断手段，**不是修复**；
> 用它验证过的任何「转绿」都不算修复。
> **注意 2（2026-12-10）**：该 flush+重试探针**已关闭**（改为注释占位），
> 因为 §9.3 A 臂要求只观测对照——重试会吃掉要观察的误杀。
> **注意 3**：`_Static_assert` 是**故意保留**的安全网：偏移一旦与 `task_t`
> 布局脱节就编译失败，而不是静默写坏快照。清除时与 `OS01_TASK_PF_ENTRY_CR2`
> 一起删。
> **注意 4（2026-12-10）**：本文记录的 `trap.c` 行号来自 2026-12-09，A 臂与
> 事件环诊断让该文件增加约 190 行，**行号已偏移**。当前锚点：
> `PF_RING_CAP` :103、`pf_ring_record()` :120、`pf_ring_dump()` :136、
> `kill_user_pf()` :237、`x86_handle_page_fault()` :719、
> `trap-img-cow` 埋点 :802、`trap-vma-cow` 埋点 :910、
> `do_page_fault()` :956、`set_trap_gate(14,…)` :1345。
> 引用时优先用函数名或埋点 tag。
> **注意 5（2026-12-10）**：事件环有两个已知缺陷，分析时必须绕开：
> (a) `pf_ring_dump()` 的 `k` 有**差一**（记录写 `s % CAP`，dump 读
> `(seq-1-k) % CAP`），**顺序必须用记录里存的 `seq`，不能信 `k`**；
> (b) dump **非原子**——64 行串口输出约 0.5 s，期间别的任务缺页会覆盖环，
> 因此 `maxseq > head` 的那一组（b85）不可信。若保留这段诊断，两处都应修。

## 6. 下一步建议（按优先级）

### 6.1 QEMU 配对（**已执行，2026-12-10 —— 根因确认**）

**结论：入口竞态证实。** 9 次误杀全部满足「QEMU 投递时的 CR2 ≠ 处理程序
使用的 CR2」，且投递后紧跟一条打在入口桩**首条指令边界**上的 LAPIC 定时器
中断（`v=38`，`IP=FFFF800000105C48`）。完整证据、逐例表与复现方法见 **§10**。

方法说明（已按 §10 的实际做法更新）：

A 臂（§9.3）排除了「处理程序内部窗口内 CR2 被覆盖」。剩下的唯一窗口是
「CPU 投递异常 → 入口桩 `mov %cr2,%rax`」，**A 臂结构上看不到它**：若 CR2
在入口之前就被改写，入口快照与 `do_page_fault` 读到的值**相同**，`CR2RACE`
依然是 0。

**已实测确认 QEMU 能提供独立参照**（2026-12-10，QEMU 11.1.4）：

```bash
qemu-system-x86_64 ... -d int -D /tmp/os01-qemu-int.log
```

`-d int` 对每一次 #PF 都打印一行，**含 QEMU 投递该异常时使用的 CR2**：

```
385: v=0e e=0007 i=0 cpl=3 IP=002b:000000000d1679ec pc=000000000d1679ec SP=0033:00000005877ffde0 CR2=00000005877ffdd8
```

字段：`v=0e` 向量 14、`e=` 错误码、`cpl=`、`IP=<cs>:<rip>`、
`SP=<ss>:<rsp>`、`CR2=`；行首数字是 QEMU 侧的异常序号。实测 30 秒空载启动
就产生 1362 行 `v=0e`、7.9 MB 日志——churn 下会大得多，`-D` 要指向有空间的
位置，事后只 `grep 'v=0e'`。

**配对方法（不需要新的 guest 代码）**：误杀时 guest 已打印
`PF: pid=… rip=… rsp=… cr2=… err=…`。在 QEMU 日志里找同一次异常——匹配
`IP=<cs>:<rip>` 与 `e=<err>`，取最后一条匹配行，比较它的 `CR2=` 与 guest 的
`cr2`：

| 结果 | 判读 |
| --- | --- |
| QEMU `CR2` ≠ guest `cr2` | **残余窗口竞态证实**：CR2 在入口桩执行前已被改写 |
| QEMU `CR2` == guest `cr2` | CR2 正确，入口竞态整体排除；方向转为 §6.3（陈旧翻译）与 §6.4（控制流 / 栈内容） |

可选增强：误杀时把 `task_t->pf_entry_cr2`（偏移 0x648）一并打印，即可区分
「入口前被覆盖」与「入口后被覆盖」——后者已被 A 臂排除。字段已存在（§9.3），
当前只在两次读值不同时才输出。

**接入方式**：`/tmp/churn_stress2.py` 用 `qemutests.monitor_test._qemu_argv()`
（`monitor_test.py:298-311`）构造参数，在返回值后面追加 `-d int -D <file>`；
串口仍走 `-serial stdio`，与 `-D` 文件互不干扰。

### 6.2 陈旧翻译探针（**已关闭，2026-12-10**）

`trap.c` 权限检查前的探测曾扩展为「P 位与内存不一致」：CPU 报 not-present
而叶子 present、或 CPU 报写保护而叶子可写且非 COW → 判 stale，命中后
`flush_tlb()` 并 `return` 重试指令（上限 64 次）。

**现状：该探针已关闭**（`trap.c` 中改为注释占位），因为 §9.3 A 臂要求
只观测对照——flush+重试会吃掉要观察的误杀。判定依据也已被 §9 推翻：

- **重试成功（不再缺页）** → **不能**单独证明存在陈旧翻译。若第一次处理
  用错了 CR2（§9），原指令重试后会再次缺页，这一次拿到正确地址并正常
  处理，最终同样表现为进程继续运行。该结果与入口竞态**兼容**。
- **重试仍以 `err=0x15`（P=1 + NX）失败** → 说明进程确实跳进了栈，
  方向应转为控制流 / 栈内容被破坏（见 §3.3 第 2 点）。

> 若后续要重新启用，务必先确认它不会掩盖 §6.1 QEMU 配对要观察的现象。

### 6.3 若确证陈旧翻译（**已推翻，2026-12-10**：§3.1、§10.3）

1. 给环形日志补上**中间层（PGD/PUD/PMD）写入**记录。
   现状只记叶子；`err=0x14`（not-present）更可能来自**分页结构缓存**，
   而 `x86_vmm_prepare_4k_range`（`vmm.c:839`）写中间层且不 flush。
2. 审 `kernel/arch/x86_64/fs/elf.c`（`:150/308/368/450/764`）里直接经
   `vmm_pt_walk` 写 PTE 的路径——尚未纳入跃迁日志。
3. 审页表页生命周期：`vmm_free_user_map_impl`（`vmm.c:258-330`）
   `kfree(pt/pmd/pud)` 与 `x86_user_mm_release`（`vma.c:46`）的
   释放时机。**页表页被提前释放并复用**可同时解释
   「叶子可写却写保护」与「叶子本该常驻却 not-present」两种签名。
4. 解释 b77 dump 里的两处异常（见 §9.2 末尾）：resolve 之后 A|D 位被谁置上，
   以及另一个 root 在 `-6` 把共享 COW 页**原地改回可写、没有复制**。

### 6.4 若确证控制流被破坏（**仅剩「栈上出现合法机器码」一项未解释**）

1. 查 `user_vm_cow_prepare()` / `user_vm_cow_finish()` 复制源物理页是否
   可能读到已被复用的旧页（会直接把别的页内容拷进用户栈）。
2. 复核 fork pass-1（`fork.c:427-521`）在 `existing_cow` / `first_cow`
   两条分支下的引用计数与 `child_pte` 写入次序。

### 6.5 独立缺陷（**可能同源**，见 §10.4）

`/bin/terminal` 的 `no-vma` + 空 PGD 链崩溃（§3.3 第 3 点）复现极快
（12 秒），适合单独开一条线：先确认它是否就是本 run 之外的既有问题，
再查 `mmap` 返回值 / `MAP_FIXED` 事务 / `user_vm_edit_commit`。

## 7. CI 耗时优化（已测量，**未实施**）

### 7.1 run 48319795713 实测 job 耗时

| job | 起止 (UTC) | 耗时 | 结论 |
| --- | --- | --- | --- |
| build contract | 14:06:12 → 14:15:18 | 9m06s | PR/push 关键路径 |
| x86_64 checks | 14:06:13 → 14:13:37 | 7m24s | |
| framework regression | 14:06:12 → 14:13:00 | 6m48s | |
| aarch64 checks | 14:06:13 → 14:11:12 | 4m59s | |
| full CPU/RAM/fault matrix | 14:06:12 → 14:28:07 | 21m55s | 提前失败，完整会更长 |

### 7.2 已识别的耗时点

| 项 | 成本 | 说明 |
| --- | --- | --- |
| `Initialize containers` 拉 `ghcr.io/aagu/os01-ci:latest` | 114–132s / job × 5 job | 各 job 并行，只落在最长 job 上；workflow 侧无法消除 |
| `submodules: recursive` checkout | 23–29s / job | 构建需要，不建议动 |
| full-matrix step 9 `x86 guest nightly suites` | 15.5 min，**串行** | 其中 `driver-model` 单套 6m14s |
| transitional apt 步骤 | 13–17s / job × 2 job | `apt-get update` + `gnu-efi` + aarch64 头 clone |
| ccache key 用 `${{ github.sha }}` | 每次新建缓存 | 精确键永不命中，靠 `restore-keys` 回退，post 阶段再整份上传 |

### 7.3 建议的改动（按「收益 / 风险」排序，均需人工确认后再实施）

1. **把 transitional apt 步骤改成条件执行**（最低风险、确定收益）
   `ci/Dockerfile:128-150` 已经烘入 `gnu-efi` 与 aarch64 EFI 头。
   `.github/workflows/ci.yml:150` 与 `:258` 两步改成
   `if ! dpkg -s gnu-efi >/dev/null 2>&1; then ...; fi`，
   镜像已是最新时直接跳过。预计每 job 省 13–17s。
2. **ccache key 改为稳定的滚动键**
   例如 `${{ runner.os }}-ccache-x86-${{ github.ref_name }}-` 加
   `restore-keys` 前缀匹配，避免每次 run 都上传一份完整缓存。
   需注意并发 run 会争同一 key。
3. **把 full-matrix 的 aarch64 段拆成独立 job**
   `ci.yml:480-533` 的 aarch64 MODE 序列与 x86 段完全独立，
   拆成 `full-matrix-aarch64` 后可与 x86 段并行。
   代价是多一次容器拉取 + checkout（约 3 分钟），
   收益取决于 aarch64 段实际时长（本次因 x86 段提前失败未测到）。
4. **full-matrix step 9 内部并行**
   风险高：各 suite 共享 `build/x86_64-clang/`（同一 `disk.img`），
   并行 `make test-qemu` 会互相踩。除非先做 suite 级输出目录隔离，
   否则不建议。

### 7.4 不要做的「优化」

- **放宽 `qemutests/monitor_test.py` 的 `DEFAULT_TIMEOUT=240`**：
  本 run 的失败是内核把 `test_monitor churn 9` 杀掉了，
  放宽超时只会把真缺陷变成偶发超时。
- **把 `monitor` 套件加入 `tolerant_suite()` 白名单**：
  同一理由。

## 8. 相关文件速查

- `kernel/arch/x86_64/intr/trap.c`（**行号已因 A 臂诊断偏移，见 §5 注意 4**）：
  `kill_user_pf()`（184 起）、`x86_handle_page_fault()`（665 起）、
  image COW（`trap-img-cow` :747）、VMA COW resolve（`trap-vma-cow` :855）、
  `do_page_fault()`（902 起）、`set_trap_gate(14,…)`（1290）
- `kernel/arch/x86_64/sched/fork.c`：`x86_fork_clone_mm()` pass1（334–525）、
  pass2 降级（527–557）、`x86_fork_rollback_mm()`（200–292）
- `kernel/arch/x86_64/memory/uaccess.c`：`prepare_user_write_range_locked()`（273–339）
- `kernel/arch/x86_64/memory/vmm.c`：`vmm_pt_walk()`（330）、
  `x86_vmm_map_4k()`（388，无 flush）、`x86_vmm_prepare_4k_range()`（843）、
  `vmm_free_user_map_impl()`（258）
- `kernel/arch/x86_64/memory/user_stack.c`：`x86_user_stack_install()`
- `kernel/include/arch/mmu.h:31`：`arch_flush_tlb_all()`
- `kernel/include/arch/x86_64/vmm.h:37`：`#define flush_tlb()`
- `kernel/include/arch/x86_64/pte.h`：`PAGE_*` 位定义
- `kernel/memory/tlb.c`：多核 shootdown 协议（1-core 下不参与）
- `user/test_monitor.c`：`churn_mode()`（523–591）
- `qemutests/monitor_test.py`：`DEFAULT_TIMEOUT=240`、`CORE_MATRIX=(1,2,8)`
- CI：`.github/workflows/ci.yml`、`ci/Dockerfile`
- 入口竞态相关：`kernel/arch/x86_64/intr/entry.S:273`（`ENTRY(page_fault)`）、
  `kernel/arch/x86_64/intr/trap.c:920`（`do_page_fault`）、
  `kernel/arch/x86_64/intr/trap.c:1290`（`set_trap_gate(14,0,…)`）、
  `kernel/arch/x86_64/intr/context_return.c:14`
  （`arch_context_reschedule_return`）、
  `kernel/arch/x86_64/intr/apic/lapic_timer.c:272`
- A 臂相关：`kernel/include/sched/task.h`（`task_t.pf_entry_cr2` :281 偏移
  0x648 / `pf_cr2_raced` :282 偏移 0x650；`task_union` 的
  `char stack[STACK_SIZE]` 在 :288）、
  `kernel/include/arch/context.h`（`STACK_SIZE`、`OS01_TASK_PF_ENTRY_CR2`）、
  `kernel/include/arch/x86_64/regs.h`（`pt_regs_t` 18–44，帧布局刚性，
  故快照没有放进帧里）
- QEMU 配对：`qemutests/monitor_test.py:298`（`_qemu_argv()`，需追加
  `-d int -D <file>`）

## 9. 入口竞态（2026-12-09 追加，**2026-12-10 已证实**）

> **已证实（2026-12-10，QEMU 配对，§10）。** 窗口在「CPU 投递 #PF → 入口桩
> 第 2 条指令 `mov %cr2,%rax`」：LAPIC 定时器打在桩首条指令边界，重调度切走，
> 另一个任务缺页改写 CR2，受害者恢复后读到外来地址，处理程序于是在错误 VA
> 上查表 → 误杀。§9.3 A 臂零命中是因为覆盖发生在桩快照**之前**
> （结构性盲视，不是假阴性）。

### 9.1 机制（已核对源码与二进制）

x86 的缺页处理程序可能把**本次异常的 RIP / 错误码**，与**另一次缺页的
CR2** 配在一起：

1. **窗口在 CR2 读取之前。** 原始的 `entry.S:273` `ENTRY(page_fault)`
   只做 `pushq %rax` / `leaq do_page_fault(%rip),%rax` / `xchgq` /
   `jmp error_code`，**不读 CR2**；CR2 由 `do_page_fault`（现 `trap.c:902` 起）
   在 C 函数最前面读取，反汇编 `build/x86_64-clang/kernel/kernel.elf` 确认
   `mov %cr2,%r15` 位于 **`do_page_fault+0x15`**。
   因此原始窗口 = IDT 投递 → `page_fault` 桩 → `error_code` 公共路径建
   `pt_regs` → 间接调用 → 函数序言 → 读 CR2，全程 IF=1。
   **A 臂之后**（§9.3）桩在第 2 条指令就把 CR2 存进 `task_t.pf_entry_cr2`，
   `do_page_fault` 仍读一次用于比对——原始窗口里「处理程序内部」那一段已被
   实测排除，剩下的只有「投递 → 桩第 2 条指令」。
2. **向量 14 是 trap gate，IF 保留。** `trap.c:1290`
   `set_trap_gate(14, 0, page_fault)`。紧随其后的 3 行注释说明这是
   **有意选择**：让 COW handler 能经 `ret_from_intr` 触发重调度，且
   `schedule()` 的 `get_current_task()`（`RSP & ~0x7FFF`）在 IST 栈上会坏。
   四份 `err=0x14` 本地故障帧的 `rflags` 均为 `0x10246`（IF=1）。
3. **单核也可能发生覆盖。** `context_return.c:14-31`
   `arch_context_reschedule_return()` 第一行就是 `(void)frame;`——
   **不区分被打断的是用户帧还是内核帧**，只看 `need_resched` 就
   `schedule()`。若定时器落在上述窗口内（`lapic_timer.c:272`），
   返回路径允许从被打断的内核帧切走；另一个任务在同一 CPU 上缺页就会
   改写 CR2。原任务恢复时仍持有自己的异常帧（RIP / 错误码是硬件压栈的，
   不会被改），却可能读到另一任务的地址。

### 9.2 现有日志：支持 / 不支持 / 中性

**支持**

- **取指缺页时 CR2 应当等于 RIP**，但三份 `err=0x14`（I/D=1, P=0）样本
  全部 `RIP ≠ CR2`：

  | 样本 | `rip` | `rsp` | `cr2` | 关系 |
  | --- | --- | --- | --- | --- |
  | `/tmp/churn7-b54.log` | `00004052E9B87140` | `0000000F569EE8B8` | `0000000F569EECB8` | `cr2 = rsp + 0x120` |
  | `/tmp/churn7-b55.log` | `0000408D300F9DC0` | `00000018417EEB98` | `00000018417EECB8` | `cr2 = rsp + 0x120` |
  | `/tmp/churn7-b58.log` | `000040741FEAE800` | `00000008F8BEECB8` | `00000008F8BEECB8` | `cr2 = rsp` |

  2026-12-10 的 churn9 又复现 3 个 `err=0x14` 样本，关系同型：

  | 样本 | `rip` | `rsp` | `cr2` | 关系 |
  | --- | --- | --- | --- | --- |
  | `/tmp/churn9-b72.log` | `000040D3F5AAB140` | `000000030FFEE8B8` | `000000030FFEECB8` | `cr2 = rsp + 0x120` |
  | `/tmp/churn9-b73.log` | `00004000AA6C2140` | `000000055F3EE8B8` | `000000055F3EECB8` | `cr2 = rsp + 0x120` |
  | `/tmp/churn9-b74.log` | `00004008982268B0` | `00000011547EECB8` | `00000011547EECB8` | `cr2 = rsp` |

  硬件压栈的 `rip/cs/rflags/rsp/ss/errcode` 彼此自洽；**CR2 是唯一稍后从
  寄存器读出的值**，因此它是「异类」。这条推理成立。

**曾被视为反证（2026-12-10，§10 已解释）**

- **A 臂零命中。** 只观测对照跑了 8 个 boot、合计 **2823 轮**（4 次误杀，
  明细见 §9.3），`CR2RACE` 在 8 份日志里**全部为 0**——不只是 `test_monitor`，
  任何任务的任何 #PF 都没有出现入口快照与 `do_page_fault` 读值不同。
  探针有效性已用反汇编确认（`mov %cr2,%r15` → `and $-32768,%rax` →
  `mov 0x648(%rax),%r9` → `cmp %r15,%r9` → `setne` →
  `mov %rcx,0x650(%rax)`；`current` 是 rsp 掩码在任务栈上不可能为 0；
  日志门限 `cmpl $0x3`，同文件其它 `log_err` 行正常输出），
  **因此零命中不是假阴性**。
  ⇒ **但这不是反证**：§10 证明覆盖发生在入口桩快照**之前**，入口快照与
  `do_page_fault` 两次读值必然相同——A 臂对该窗口**结构性盲视**。
  ⇒ 结论仍是：这批误杀**不是**处理程序内部窗口内 CR2 被覆盖造成的。
- 它**不需要任何陈旧翻译**就能解释 CI 失败：外来 CR2 查不到 VMA →
  误杀（SIGSEGV）→ `test_monitor churn 9` 死亡 → harness 等不到 RESULT
  → 超时。
- 它使 §6.2 的判据失效（重试成功与本假设**兼容**，见 §6.2）。

**不支持 / 仍需解释**

- **CR2 不是任意外来地址。** 三份样本的 `cr2` 都落在**故障任务自己的
  栈 VMA** 内，且紧邻 `rsp`。要让外来 CR2 落在这里，覆盖者必须是
  **栈 VA 布局完全相同**的任务——`fork()` 后尚未 `execve` 的子进程正好
  满足（`churn_mode` 就是 `fork()` 后子进程立刻 `execve`）。
  **§10 已确认**：栈页型误杀的覆盖者 pid 一律是**受害 pid + 1**，即刚 fork
  出的子进程；它的缺页 VA 与受害者的栈 VA 相同，所以外来 CR2 正好落在
  受害者自己的栈 VMA 内。
- `b58` / `b74` 的 `cr2 == rsp` 属于同一机制（覆盖者的缺页地址恰好等于
  受害者当时的 `rsp`），**不再需要「控制流跳进栈」的解释**。
- `err=0x7`（写）样本无法用 `RIP ≠ CR2` 判断（写缺页 `RIP ≠ CR2` 属正常）。
  **§10 已确认**：`err=0x7` 的 4 例同样是投递 CR2 ≠ 处理 CR2。
- `/bin/terminal` 的 `no-vma` + 空 PGD 链（§3.3 第 3 点）符合外来 CR2。
  **§10.4**：b85 呈现同型序列，但事件环在 dump 期间被覆盖，配对未严格验证。

**b77（`err=0x7`）dump 补充观察（2026-12-10）**

`/tmp/churn9-b77.log`（pid=2286，`cr2 = rsp + 0x98`，栈页 `l3=494`）：

- 四级链 `l0=0 / l1=47 / l2=428 / l3=494`，叶子 `e3=8000000003079067`
  = **P|W|U|A|D（present 且可写）**，而 CPU 报 `err=0x7`（P=1, W=1 → 写保护）。
  ⇒ 「叶子可写却写保护」在 A 臂零命中下**依然成立**，且**不能**由
  「处理程序内部 CR2 被覆盖」解释。
- 本 mm 的跃迁历史（`root=0000800001215000`）：
  `-12 fork-demote old=800000000306D067 new=800000000306D465` →
  `-9 trap-vma-cow old=800000000306D465 new=8000000003079007`。
  旧叶子 `…D465` = P|U|A|D + `0x400`（COW 标记）+ NX，**没有 W**——
  对这样的陈旧翻译做写访问，硬件给出的错误码**正是 `0x7`**。
  与「CPU 仍在用 fork 降级后的陈旧翻译」完全吻合。
- `root=0` 那一组是 `x86_pte_trace_dump(NULL, …)` 的 **any_root** 标记
  （`vmm.c:59` `want = root ? Virt_To_Phy(root) : 0`，`vmm.c:67` 在
  `want == 0` 时不过滤），**不是另一个 mm 的 pgdir**。它比过滤后的那一组
  多出一条 `-6 trap-vma-cow old=800000000306D465 new=800000000306D007`：
  该条目属于**另一个 root**，且新旧叶子指向**同一个物理页**（`0x306D000`），
  只是把标志从 `0x465` 改成 `0x007`（P|W|U）——**原地把共享 COW 页改回可写、
  没有复制**。这条值得单独追。
- `root` 字段存的是 `Virt_To_Phy(pgdir)`，打印值带高位
  （`0000800001215000` vs `PFDUMP pgdir=0000000001215000`），是换算写法
  差异；两组 dump 用同一套换算，归属判断不受影响。
- resolve 写入的叶子是 `…9007`（无 A|D），故障时已是 `…9067`（A|D 置位）。
  若 A|D 是硬件置的，说明 resolve 之后确实有一次成功写入，随后又写保护缺页；
  若不是，就要找那条会补 A|D 位的写 PTE 路径。**未查证。**
- `PFDUMP userstack@rsp` 的 4 个字仍解码为合法 x86 机器码（§3.3 第 2 点）。

### 9.3 决定性实验（A 臂、B 臂**均已执行**，2026-12-10）

**A 臂 — 判别「处理程序内部 CR2 是否被覆盖」（guest 侧，2026-12-10 已跑完）**

实现（与最初设想有两处偏差，均为有意）：

1. **快照位置**：`entry.S` 的 `ENTRY(page_fault)` 现在是 `push %rax` →
   **`mov %cr2,%rax`（第 2 条指令）** → `push %rdx` / `GET_CURRENT(%rdx)` /
   `mov %rax,0x648(%rdx)` / `pop %rdx` → 原 `leaq` / `xchgq` / `jmp error_code`。
   `pt_regs` 布局**未动**。
2. **快照存放**：写进 `task_t.pf_entry_cr2`（偏移 **0x648**，
   `kernel/include/sched/task.h`），**不是**「本次异常自己的内核栈帧」。
   理由：`regs.h:5-28` 的固定偏移 + `RESTORE_ALL` 的 `addq $0x10`
   （只跳过 `FUNC`/`ERRCODE`）使帧布局刚性，加槽位要改所有向量桩与
   `iretq` 路径；而 `task_t` 与 `char stack[STACK_SIZE]` 同处一个
   `task_union` 分配，**切走再切回快照仍在**——这正是需要的性质。
   唯一差异：同一任务的嵌套 #PF 会覆盖它，而窗口内不可能发生
   （嵌套内核 #PF 走 `x86_fatal_page_fault`，不返回）。
3. **汇编可见常量 + 安全网**：`kernel/include/arch/context.h` 的
   `#define OS01_TASK_PF_ENTRY_CR2 0x648`；`trap.c` 有
   `_Static_assert(__builtin_offsetof(task_t, pf_entry_cr2) == OS01_TASK_PF_ENTRY_CR2)`，
   偏移与 `task_t` 布局脱节时**编译失败**，而不是静默写坏快照。
4. **比对与上报**：`do_page_fault` 在原位置再读 CR2 并比较，不等则
   `log_err("CR2RACE pid/rip/cs/err/entry_cr2/late_cr2")` 并置
   `task_t.pf_cr2_raced`（0x650）；`kill_user_pf` / `cow:img` / `cow:vma` /
   `demand:ok` / `demand:fail` 上报 `CR2RACE-PATH path=…`。
5. **只观测**：flush+重试探针已关闭（§6.2），`g_stale_probe_hits` 已移除，
   避免重试吃掉要观察的误杀。

**结果（8 个 boot，各 400 轮上限；脚本在首次误杀后 `break`）**

| boot | rounds_ok | 误杀 | `CR2RACE` |
| --- | --- | --- | --- |
| 71 | 400/400 | 0 | 0 |
| 72 | 375/400 | 1 | 0 |
| 73 | 265/400 | 1 | 0 |
| 74 | 355/400 | 1 | 0 |
| 75 | 400/400 | 0 | 0 |
| 76 | 400/400 | 0 | 0 |
| 77 | 228/400 | 1 | 0 |
| 78 | 400/400 | 0 | 0 |
| **合计** | **2823 轮** | **4** | **0** |

> `SUMMARY kills=` 计的是**匹配行数**（`PF:` / `unhandled-present` /
> `Killing task`），不是误杀次数；每个有误杀的 boot 只有 1 次误杀。

4 次误杀样本（全部落在栈页 `l3=494`）：

| boot | pid | err | `cr2` 与 `rsp` 的关系 |
| --- | --- | --- | --- |
| 72 | 3756 | `0x14`（exec-nx） | `cr2 = rsp + 0x120` |
| 73 | 2656 | `0x14`（exec-nx） | `cr2 = rsp + 0x120` |
| 74 | 3556 | `0x14`（exec-nx） | `cr2 = rsp` |
| 77 | 2286 | `0x7`（unhandled-present） | `cr2 = rsp + 0x98` |

**探针有效性（反汇编已核对，零命中不是假阴性）**

```
ffff800000105c48 <page_fault>:
  push   %rax
  mov    %cr2,%rax            <- 第 2 条指令，尽早快照
  push   %rdx
  mov    $0xffffffffffff8000,%rdx
  and    %rsp,%rdx
  mov    %rax,0x648(%rdx)
  pop    %rdx
  lea    0x87bca(%rip),%rax   # <do_page_fault>
  xchg   %rax,(%rsp)
  jmp    <error_code>

ffff80000018d830 <do_page_fault>:
  mov    %cr2,%r15                    <- late CR2
  mov    %rsp,%rax
  and    $0xffffffffffff8000,%rax     <- current，任务栈上不可能为 0
  je     +0x7d
  mov    0x648(%rax),%r9              <- entry_cr2
  cmp    %r15,%r9
  setne  %cl
  mov    %rcx,0x650(%rax)             <- pf_cr2_raced
  je     +0x7d
  cmpl   $0x3,(%rcx)                  <- log_err 门限，同文件其它 log_err 行正常输出
```

**结论**

- 处理程序内部窗口（入口桩第 2 条指令 → `do_page_fault+0x15`）在 2823 轮里
  **从未**出现 CR2 不一致 ⇒ **这批误杀不是该窗口内 CR2 被覆盖造成的。**
- 原判据「相等不证明不存在」仍成立，但「不存在」的结论现在**限定在处理程序
  内部窗口**；投递到入口之间的残余窗口见下。

**A 臂结构上看不到的残余窗口**

trap gate 下 IF 保留，挂起中断可以在**第一条指令边界**投递。若在
「CPU 投递 #PF → 入口桩 `mov %cr2,%rax`」这段时间里切走、另一个任务缺页
改写了 CR2，入口快照读到的就已是别人的地址——**两次读值相同，`CR2RACE`
仍为 0**。这个窗口只能靠外部参照判定：**§6.1 的 QEMU 配对**（已实测
`-d int` 会打印每次 #PF 投递时的 `CR2=`）。

**B 臂 — interrupt gate（**已执行，2026-12-10**）**

把向量 14 临时改成 `set_intr_gate_raw(14, 0, page_fault)`（入口清 IF），
跑同样的压力（§4），并**保留与 §10 配对轮完全相同的诊断**（#PF 事件环 +
QEMU `-d int`），使两侧可比。

**结果：8 boot × 400 轮 = 3200 轮，0 次误杀，`CR2RACE` 0 次，8 个 boot 全部
跑满 400/400**（boots 91–98，日志 `/tmp/churn10-b9*.{int,serial,log}`）。
对照：同样带事件环与 `-d int` 的 trap gate 配对轮（boots 81–88）在 **755 轮
内 10 次误杀**（≈ 每 75 轮 1 次）。若误杀率不变，3200 轮应出现约 42 次；
实测 0 次。

⇒ **入口关中断确实消除了这个缺陷**，与 §10 的根因一致；churn 大量走 COW
路径仍全部完成，说明 `ret_from_intr` 重调度路径在 interrupt gate 下可用
（至少在 churn 负载下）。

> 风险：`trap.c:1290` 之后的注释说明 trap gate + IST 0 是为让 COW handler 能经
> `ret_from_intr` 重调度而有意选的。interrupt gate 下 `ret_from_intr` 会从
> 帧恢复 IF，返回路径重调度**理论上**仍可用，但**必须实测，不能假定**。
> **当实验做，不要当修复。**
> **放在 QEMU 配对之后的理由**：interrupt gate 同时改变缺页处理期间的中断
> 与重调度时序，单凭「压力转绿」无法判断是哪一处时序变化起的作用。

### 9.4 修复方向（根因已确认，2026-12-10）

根因是入口竞态（§10），修复必须**让入口读 CR2 时不受打断**：

- **入口关中断读 CR2**：`set_intr_gate_raw(14, 0, page_fault)`（向量 14 改
  interrupt gate，入口 IF=0），或桩内 `cli` → `mov %cr2,%rax` → `sti`。
  两者都能关掉「投递 → 桩读 CR2」这段窗口；interrupt gate 更彻底（整段处理
  期间不受打断），桩内 cli/sti 影响面更小。
- **单独入口快照不够**——A 臂已实测证明：覆盖发生在桩快照**之前**，快照
  救不了。快照应保留为**断言**（`pf_entry_cr2` 与 `do_page_fault` 比对），
  用来在压力/CI 里验证修复后不再出现错配。
- **错址 COW resolve 必须一并复查**（§9.5、§10.4）：竞态期间处理程序可能在
  错误 VA 上装入新私有页，是静默内存破坏，比误杀严重。
- **顺带修一处误导性注释**：`do_page_fault` 开头写「CR2 is read EXACTLY ONCE,
  here at the very front」。这对 C 函数成立，但**对异常入口不成立**——
  窗口在 `do_page_fault` 被调用**之前**（已由 §10 证实）。
- **`ret_from_intr` 重调度路径**：B 臂已实测通过（3200 轮 churn 全程走 COW
  与重调度，无误杀、无挂死）。`trap.c` 原注释说明 trap gate + IST 0 是为
  让 COW handler 能经 `ret_from_intr` 重调度而有意选的；interrupt gate 下
  返回路径从帧恢复 IF，实测可用。**仍建议跑完整套件（monitor / driver-model
  / fault matrix）确认没有其它回归**。
- **当前工作区处于 B 臂实验状态**：向量 14 是 `set_intr_gate_raw(14,0,…)`
  （`trap.c:1348`，带 TEMPORARY 注释）。**按当前决定保持现状，不改代码**；
  清单见 §5。

**落地前必须做的验证清单**（修复尚未落地，勿跳过）：

1. 清理临时诊断（§5 清单），**保留** `pf_entry_cr2` 入口快照断言与
   `_Static_assert`；确认清理后无诊断时代码仍正确。
2. 跑完整套件：`make test-qemu SUITE=monitor`（1/2/8 core）、driver-model、
   fault matrix；内核自测用 `make KERNEL_SELFTEST=1 test-kernel-selftest`
   （**不能**与 `OS01_SYSTEST=1` 同跑）。
3. 复查**错址 COW resolve**（§9.5、§10.4）：竞态窗口内被覆盖 CR2 的缺页
   是否走过 `cow:img` / `cow:vma` / `demand` —— 静默内存破坏比误杀严重。
4. 复核 `ret_from_intr` 在 interrupt gate 下的重调度：churn 3200 轮已通过，
   仍需完整套件确认无其它回归（尤其定时器节拍与抢占）。
5. 修 `do_page_fault` 开头的误导性注释（「CR2 is read EXACTLY ONCE」）。
6. 决定最终修复形式：整段 interrupt gate（更彻底，已实测）或桩内
   `cli` → 读 CR2 → `sti`（影响面更小，尚未实测）。

### 9.5 一个被低估的后果

若 CR2 是外来的，且处理程序走进 COW resolve 分支（`trap-vma-cow`，现
`trap.c:855` 起）会**在故障任务自己的 mm 里、错误的 VA 上**装入一个全新的
私有页。这是**静默内存破坏**，比误杀严重得多，也可能解释 §3.3 第 2 点
「用户栈上出现合法 x86 机器码」（页从错误来源复制）。

排查与修复时请优先确认这条路径是否真的被走到过——误杀只是可见症状，
错址 COW resolve 才是危险的那一半。

**2026-12-10 补充**：A 臂期间 `CR2RACE-PATH` 同样为 0，但这是 `CR2RACE`
为 0 的**推论**而非独立证据——`pf_race_path()`（`trap.c:91-95`）只在
`pf_cr2_raced` 置位时才输出。**§10 已证实入口竞态**，因此错址 COW resolve
在这批误杀中是**可达**的；本轮 9 例都走了 kill 分支，但**不能排除**竞态期间
发生过错址 resolve（静默内存破坏）。要排除它，需要单独查：竞态窗口内被
覆盖 CR2 的那些缺页，最终走的是 `cow:img` / `cow:vma` / `demand` 还是 kill。

## 10. QEMU 配对：根因确认（2026-12-10）

### 10.1 方法

用 QEMU `-d int` 记录**每一次异常投递**（含 #PF 的 `CR2=`）作为独立参照，
同时在 guest 侧记录**最近 64 次 #PF 投递**的事件环（`PFRING`：
seq / pid / cs / rip / rsp / err / entry_cr2 / late_cr2）。配对按
**(cs, rip, rsp, err) 三元组 + 事件顺序**：

- 三元组在日志里唯一时直接配对；
- 重复时用事件环做**向后序列对齐**（允许跳过若干 QEMU 条目），取对齐最长者
  （本轮 61–62/64 条，次优仅 5 条 → 无歧义）；
- **顺序检查**：若某条缺页**投递晚于**误杀、却**先于**误杀进入处理程序，
  即为「投递 → 桩读 CR2」窗口被跨越的直接证据。

> 事件环 dump 的 `k` 有差一、且 dump 非原子（§5 注意 5）：分析必须用记录里
> 存的 `seq`，并丢弃 `maxseq > head` 的那一组。

### 10.2 逐例证据（8 boot，9 次误杀全部同型）

| 误杀 | 受害 pid | err | QEMU 投递 CR2 | 处理所用 CR2 | 覆盖者 pid | 投递后紧跟 |
| --- | --- | --- | --- | --- | --- | --- |
| b81#0 | 5 | 0x7 | `0BF97FFB58` | `07E8913D` | 1376 | `v=38` @ 桩 |
| b81#1 | 1818 | 0x14 | `40E28FFCD8B0`（=RIP） | `145ABEECB8` | **1819** | `v=38` @ 桩 |
| b82 | 66 | 0x7 | `03BB4000`（=start_brk） | `895FEECB8` | **67** | `v=38` @ 桩 |
| b83 | 526 | 0x14 | `4054EE3AF4D0`（=RIP） | `9C05EECB8` | **527** | `v=38` @ 桩 |
| b84#0 | 5 | 0x7 | `052BFFB58` | `0A16813D` | 1016 | `v=38` @ 桩 |
| b84#1 | 1588 | 0x14 | `40AEAEA48140`（=RIP） | `10E39EECB8` | **1589** | `v=38` @ 桩 |
| b86 | 896 | 0x7 | `043B6000` | `1E003EECB8` | **897** | `v=38` @ 桩 |
| b87 | 2256 | 0x14 | `40BF5C678DC0`（=RIP） | `1688FEECB8` | **2257** | `v=38` @ 桩 |
| b88 | 426 | 0x7 | `08226150` | `08FE1EECB8` | **427** | `v=38` @ 桩 |

「`v=38` @ 桩」= 投递后紧跟一条 LAPIC 定时器中断（`LAPIC_TIMER_VECTOR 0x38`，
`lapic_timer.c:44`），`cpl=0`、`IP=FFFF800000105C48` —— 正是 `page_fault` 桩的
**首条指令**（`push %rax`），此时第 2 条 `mov %cr2,%rax` **尚未执行**。
栈页型误杀的覆盖者 pid 一律是**受害 pid + 1**（`churn` 刚 fork 出的子进程）。

**b82 逐步链**（`/tmp/churn10-b82.int` + `/tmp/churn10-b82.serial`）：

1. `qseq=9862` 投递受害者 #PF：`IP=002b:401F5319597D SP=895FEEB20 e=0007`，
   **CR2=`03BB4000`**（该 mm 的 `start_brk`）。
2. `qseq=9863`：`v=38 cpl=0 IP=0008:FFFF800000105C48` —— 定时器打在桩首条
   指令边界（trap gate，IF=1）。
3. `qseq=9864` / `9865`：另一个任务（pid=67）两次 #PF，后一次
   **CR2=`895FEECB8`**；guest 事件环显示它们是 `gseq=3365` / `3366`，
   **早于**受害者的 `gseq=3367`。
4. 受害者恢复后执行 `mov %cr2,%rax`，读到 `895FEECB8`（外来地址），
   `entry_cr2 == late_cr2`（A 臂因此零命中）→ 在栈页上查表 →
   `unhandled-present` → 误杀。

### 10.3 这一次性解释的旧现象

- §9.2「取指缺页 RIP ≠ CR2」：投递时 CR2 **确实等于 RIP**（表内 5 例
  `err=0x14` 全是），处理程序读到的是外来地址。
- §3.1「叶子可写却写保护 / present 却 not-present」：错误 VA 上查表的假象；
  陈旧翻译假设由此推翻。
- §9.2「CR2 总是落在受害者自己的栈 VMA 且紧邻 rsp」：覆盖者是 fork 子进程，
  VA 布局完全相同。
- §9.3 A 臂零命中：覆盖发生在桩快照之前（结构性盲视，不是假阴性）。

### 10.4 存疑与未排除

- **b85（pid=4 `/bin/terminal` 的 `no-vma`）**：序列同型（投递 CR2
  `40EEA8F67000` ≠ 处理 CR2 `40CA4632B1F0`，其间 `v=38` @ 桩），但该组事件环
  `maxseq=2172 > head=2095`（dump 期间被后续缺页覆盖），只能取最后一个三元组
  候选，**配对未严格验证**。不应据此断定它是同一根因，但也不应再当独立缺陷。
- **错址 COW resolve 未排除**（§9.5）：本轮 9 例都走了 kill 分支；
  `CR2RACE-PATH` 因 `entry_cr2 == late_cr2` 而无法发现错址 resolve。
- 事件环两个缺陷（§5 注意 5）若保留诊断需修。
- **B 臂（§9.3）已验证**：入口关中断后 3200 轮 0 误杀，与本节根因一致。

### 10.5 复现

```bash
cd /home/aagu/OS01 && make -j24 disk.img
for b in 81 82 83 84 85 86 87 88; do
  (python3 -u /tmp/churn_stress3.py 1 400 $b > /tmp/churn10-b$b.log 2>&1 &)
done
# 全部结束后
python3 /tmp/pf_verdict.py 81 82 83 84 85 86 87 88
python3 /tmp/pf_fix.py 81 84 85      # 三元组重复的误杀用序列对齐
```

`/tmp/churn_stress3.py` 在 `_qemu_argv()` 结果后追加 `-d int -D <file>`，
并把完整串口文本写到 `/tmp/churn10-b<boot>.serial`；见 §4。

## 11. 独立复核与新发现（2026-12-10，ZCode 会话，append-only）

> 本节为第二会话对 §10 证据链的独立复核结果，不改动上文。产物核验时
> `/tmp/churn10-b{81..88,91..98}.{int,serial,log}` 与 `/tmp/churn_stress{2,3}.py`、
> `/tmp/pf_{verdict,fix,focus}.py` **全部仍在**（§4「脚本随 /tmp 丢失」已过时）。

### 11.1 根因复核结论：**成立**

- **b82 全链逐条复核通过**（`/tmp/churn10-b82.int` 行 211462 起 + `.serial` 行 183 起）：
  qseq 9862 投递受害者（CR2=`03bb4000`=start_brk）→ 9863 `v=38` 打在桩首指令
  （`IP=0008:ffff800000105c48`，此时 **CR2 仍为正确值 `03bb4000`**，CR3 仍为受害者的
  `1216000`）→ 9864/9865 子进程缺页（CR3=`1214000`）改写 CR2 → 受害者环记录
  `gseq 3367` 排在子进程 3365/3366 **之后**，`entry_cr2 == late_cr2 == 895FEECB8`
  （=9865 的 CR2）→ 误杀。「先投递者后进入处理程序」有直接日志顺序证据。
- **b81#0（覆盖者 1376 ≠ pid+1）同样成立**：9862 同型；qseq 2246 投递 pid 5 时
  CR2=`0bf97ffb58`（=rsp−8，向自己 COW 栈页 push——本该正常 resolve），
  qseq 2254 覆盖者缺页 CR2=`07e8913d`（另一 CR3 `1213000`），处理程序用的正是它。
- **b86 / b88 亦复核通过**（投递 CR2 `043b6000`/`08226150` vs 处理所用
  `1e003eecb8`/`08fe1eecb8`，覆盖者缺页行都在 QEMU 日志中原样可见）。
- **覆盖者 VA 落点的机制补全**：栈页型误杀的覆盖者 = fork 子进程（同 VA 布局）；
  b81#0/b84#0 的 brk 型误杀，覆盖者与受害者是**同一非 PIE 镜像的不同实例**
  （b81 双方 rip 均在 `0x7E6xxxxx`，brk 同为 `0x7E88000` 起），所以外来 CR2
  恰落在受害者自己的 brk VMA 内→ present 可写叶子 → unhandled-present。两类落点都有解释。
- 判定依据的硬件不变量成立：5 例 `err=0x14` 投递 CR2 全部等于 RIP。

### 11.2 §9.5 错址处理取证：现有数据内**零正例**

对 9 次误杀的 PFRING dump 全量扫描（判据：`err` 含 I/D 位（0x10）的取指缺页，
投递 CR2 必等于 RIP，`late_cr2 ≠ rip` 即外来 CR2）：

- 共 253 条取指缺页记录，其中 `late_cr2 ≠ rip` 仅 **4 条**，**全部对应误杀本身**
  （b81#1/b83/b84#1/b87 四次 `err=0x14` 误杀），**没有任何一条是「被正常处理」的错址缺页**。
- 覆盖限制（不能据此断言「从未发生」）：事件环只在误杀时 dump、仅保留 64 条；
  写访问缺页（err bit1=1）无 RIP 不变量可查，本方法结构性不可见。
- 修复关闭同一窗口，此类错址处理随之消除；如需历史正例，须在压力轮里对每次
  取指缺页做不变量检查（需改代码，留待修复落地时作为断言一并考虑）。

### 11.3 §3.3 第 2 点：栈上「机器码」身份确认，写入者未识别

- b83 与 b81#1 两次误杀 `userstack@rsp` 的 4 个字**逐字节相同**，且与
  `libc.so` **`vformatter`** 代码完全一致（file offset 0xe5c0 / vaddr 0xf5cc，
  `cmp dword [rsp+0x144],0x4C('L')` / `je` / `cmp …,0x5A('Z')` / `jne` /
  `mov rax,[rsp+0x158]`，'L'/'Z' 正是 vsprintf 的长度修饰符分支）。
- churn7/9 旧日志（`/tmp/churn7-b5*.log`、`/tmp/churn9-b7*.log`）里同一现象
  **早已存在**（同一 4 字 ×2，另有两组不同的代码样字节 + 一组全零样本），
  排除「本轮诊断引入」。
- 受害者 kill 时 rsp 深度（top−rsp≈0x11348）与 `main` 的 0x11178 大帧
  （内联的 pty 64KB drain 缓冲等）吻合；外来 VA 落在 main 帧底缘之下
  `scan_pid_wellformed` 的 `buf[4096]` 与 printf/vformatter 活跃帧一带。
- **已逐一排除的写入路径**：churn_mode 源码（无写码行为）；`x86_user_stack_install`
  （每页 memset 0）；procfs status（`s->len` 界定拷出）；`sys_getdents64`
  （bounce buffer 只拷 `n`）；`read_file`（循环只收有效字节）；COW resolve
  （`user_vm_cow_prepare` 整页 memcpy；refs==1 走 in-place 升级，无拷贝）；
  ldso（mmap 装载段，无栈缓冲读文件）。
- **仍未识别写入者**。候选：churn 调用的其余 syscall 中某条 `copy_to_user`
  携带错误/陈旧源（open/stat/waitpid/nanosleep 未审计）；或某条未审到的
  内核→用户整页拷贝。现象不阻塞根因结论与修复（字节躺在死栈区，无消费者），
  建议作为**独立后续项**单开一条线，在修复落地后取证（例如在 PFDUMP 中
  扩大 dump 范围到整页并比对该页与 libc 文本页的相似度）。

### 11.4 trap gate 的历史原因与 interrupt gate 的吞吐实测（2026-12-10）

**历史**：trap gate 来自 commit `844b8888`（2021-05-26，"interrupt handle
part 2"）——x86_64 中断子系统最初的 bring-up，此后未复审。行尾注释给出
两个理由，实为两个独立选择的合并记录：
1. 「COW handler can trigger a reschedule via ret_from_intr」——fork/exec
   密集负载想让缺页处理**期间**可被定时器抢占（latency 考虑）；
2. 「schedule()'s get_current_task() (RSP & ~0x7FFF) breaks on IST
   stacks」——这是 **IST 0（用任务自己的内核栈）** 的理由，与 gate 类型
   正交，两种 gate 形式下 ist 参数都是 0，B 臂未改变它。
历史盲区：当时入口桩不读 CR2，`do_page_fault` 注释称「EXACTLY ONCE at
the very front」，没人把「投递 → 桩」当作窗口。对照：Linux 对 #PF 正是
`set_intr_gate`（interrupt gate）且在汇编桩里读 CR2。

**吞吐实测**（两组同诊断、同为 8 并发 QEMU，逐轮累计时间在 `.log`）：

| 组 | 数据 | 速率 |
| --- | --- | --- |
| trap gate（b81–88，死于误杀前） | 182/186s、159/163s、226/230s、90/94s（>40 轮的 boot） | ≈ 0.95–0.98 轮/s |
| interrupt gate（b91–98，全部跑满） | 8×「400/403s」 | 0.99 轮/s |

**无可测差异**（计时粒度 1s）。#PF 密度：b91 全程 93,377 次 #PF / 403s
≈ 232 次/s，单次 COW resolve 处理为 µs 级 → 关中断占空比 ≈ 1–2%，
对 10ms tick / 1s 轮粒度不可见。理论：interrupt gate 不丢中断（LAPIC
tick 挂 IRR 待 IF=1 边界投递），只把投递推迟至多一次缺页处理时长；
「IF=0 退出路径调 schedule()」也非新模式——定时器向量 0x38 本就是
interrupt gate（`lapic_timer.c:288`），每次定时器抢占都走这个模式；
schedule() 按任务保存/恢复 IF（`sched_flags`，core.c 入口 irq_save、
resume 处 restore），无泄漏。**真实代价**：缺页处理期间不再可被抢占
（每次最多推迟一个 handler 时长，µs 级），全套件验证仍按 §9.4 清单执行。


