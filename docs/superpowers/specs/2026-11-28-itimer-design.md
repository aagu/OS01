# POSIX 定时器（alarm / setitimer / getitimer）设计

- 日期：2026-11-28
- 状态：v2.3 · 已通过子代理评审
- Roadmap 项：「alarm/setitimer — POSIX 定时器」，范围裁决：三个 itimer 全做 + 每任务
  utime/stime tick 采样，双架构
- 修订记录：v2.2 将 REAL 回调与摘链合并为同一临界区，明确 aarch64 softirq
  消费归属、socket 等待和 EINTR 传播，修正 ABI 边界与测试方案。
  v2.3 补齐 EL1 返回消费、wait 与信号发送的锁内握手，以及网络和阻塞测试。

## 1. 意图与动机

roadmap 的 alarm/setitimer 项今天只剩一个两行空桩（`libc/unistd/alarm.c` 返 0、无 syscall），
`setitimer`/`getitimer` 全链路（uapi 结构、libc 声明、内核实现）不存在。

真实消费者是启用了超时的 BusyBox wget。它为 HTTP 响应头读取设置
`alarm()`，在 `fgets()` 中经 `read` → `fd_read(FD_SOCKET)` → lwIP recv mailbox
阻塞。到期后必须让等待返回用户态，SIGALRM handler 才能输出
`download timed out` 并退出。当前 alarm 是空桩，mailbox 等待也只识别默认致命信号，
这两处都需要接通。内核在 syscall 返回路径交付 handler；wget 的 handler 会退出，
因此 libc stdio 的 EINTR 重试与这条交付链无关。

> 勘误：roadmap 写的「busybox timeout 需要」不准确——`timeout` applet 用
> `sleep1()` + `kill(pid,0)`（`coreutils/timeout.c:54,57`），`sleep()` 已走
> nanosleep 实现，`timeout` 现在就能工作。真正挂在这条链上的是 wget。

## 2. 目标 / 非目标 / 反目标

**目标**

1. `alarm()` / `setitimer(2)` / `getitimer(2)` 三个 libc 接口 + 三个内核
   syscall（native + x86 Linux 兼容表 + aarch64 产品子集）。
2. ITIMER_REAL / ITIMER_VIRTUAL / ITIMER_PROF 三种定时器全部实现，语义对齐
   Linux v6.12（舍入、校验、NULL-new、old 回填次序按 v6.12 原文）。
3. 每任务 `utime` / `stime` tick 采样（ITIMER_VIRTUAL/PROF 的依赖），为
   roadmap「/proc 完善」项的 utime/stime 缺口铺路（本任务不接 /proc）。
4. **wget 超时端到端可用**：stalled server（接受连接后不发响应头）+ `wget -T 2`
   必须退出而非挂死（§5.8.1 必跑验收）。
5. x86_64 与 aarch64 产品镜像双 serve（内核实现架构中立）。
6. systest E2E + aarch64 产品镜像 E2E + 宿主单元测试三面覆盖。

**非目标**

- POSIX timer_create / SIGEV 通知族、timerfd —— 不做。
- utime/stime 的子女累加（wait4 rusage）—— 不做，本任务只计本任务。
- `SYS_times` 接线 —— **延后**（2026-11-28 用户裁决）：本任务产出 utime/stime
  字段但不接 `SYS_times`（现为零化空桩，非回归）；记入 roadmap /proc 项一并处理。
- /proc utime/stime 暴露 —— 留给 /proc 项。
- syscall 自动重启和通用 socket 操作取消留待后续。本次接通 socket 接收和
  accept 的 mailbox 等待及其错误传播。connect/send 仍按现有完成协议等待。
- REAL 到期由 OS01 的 100 Hz tick 驱动，剩余时间来自 ns clocksource。
  VIRTUAL/PROF 使用离散 tick 采样。现代 Linux REAL 使用 hrtimer，精度及
  周期重启时机允许存在平台差异。

**反目标（做错了就算失败）**

- 内核层"静默假成功"：`alarm()`/`setitimer` 必须真实生效并返回语义正确的旧值。
  libc `alarm()` 保持 unsigned 返回约定，旧内核返回 ENOSYS 时映射为 0（§5.7）。
- fork 泄漏定时器（child 继承 parent 的 wheel 节点 → 链表损坏）。
- 任务退出后定时器回调触达已释放的 task_struct（§5.3.3 协议覆盖取消/替换/退出三态）。

## 3. 约束

- `task_struct` 是 assembly 可见的布局（asm 偏移与 percpu_t 布局检查）——新字段
  加在结构尾部并跑对应布局检查（AGENTS.md critical gotchas）。
- 信号只在返回用户态时交付（`regs->cs & 3` / SPSR EL0）——SIGALRM 打断
  `TASK_INTERRUPTIBLE` 的阻塞靠 `task_send_signal` 的唤醒位完成，交付在退出路径。
- 两套 UEFI 引导器与内核共用 `boot_context` ABI——本设计不触碰。
- aarch64 冻结子集契约：aarch64 构建恒定 `OS01_SYSCALL_A64_SUBSET=1`，
  `KERNEL_SELFTEST` 变体固定 `OS01_HAS_USERSPACE=0`（`kernel/Makefile:726-729`）；
  新 syscall 沿用 time 组产品门控（§5.6），selftest 变体的
  冻结 15 项契约不变。aarch64 的 libc→SVC→handler 在产品镜像验收（§5.8.3）。
- tick 频率常量目前无共享定义（PIT/LAPIC 100 Hz、CNTP `TICKS_PER_SECOND`）——
  本任务引入共享常量，避免 itimer 换算硬编码 100。
- aarch64 的 timer wheel 回调消费缺口：CNTP 全局 tick 置 `TIMER_SIRQ`，
  但共享返回路径的 `arch_context_run_deferred_work()` 是空弱符号，只有 x86
  实现调用 `do_softirq()`（`kernel/sched/context_return.c:3` vs
  `kernel/arch/x86_64/intr/context_return.c:8`）——aarch64 侧须补强符号
  （§5.3.4），否则 REAL 回调永不执行。

## 4. 方案对比（已裁决）

| 方案 | 内容 | 取舍 |
|------|------|------|
| A. 仅 ITIMER_REAL | alarm + setitimer/getitimer 只收 REAL，VIRTUAL/PROF 返 `-EINVAL` | 最小改动、覆盖 wget；但 SIGVTALRM/SIGPROF 号已定义却无来源，POSIX 语义残缺 |
| **B. 三个全做（选定）** | REAL wheel + VIRT/PROF tick 计数 + utime/stime 采样 | 交付三种 interval timer；utime/stime 为 /proc 提供计数；改动 tick 采样路径 |
| C. 分两步 | 先 A，VIRT/PROF 记 roadmap | 拆成两次评审成本，tick 采样迟早要做，一次到位 |

架构覆盖：双架构（选定）。内核实现架构中立（timer wheel + `task_send_signal` 均为
共享代码），aarch64 增量只是放开 3 个 dispatch 条目 + 补 softirq 消费强符号 + libc
已共享；x86-only 会让 aarch64 的 libc `alarm()` 依旧静默无效，与"修复静默桩"的目标
自相矛盾。

剩余时间报告：ns clocksource 读出（选定）vs jiffies 差值换算——前者精度一致
（`getitimer` 报告向上取整到 µs），且复用 `arch_clocksource_read_ns()`。

## 5. 裁决后的设计

### 5.1 UAPI

- `kernel/include/uapi/time.h`：新增 `struct itimerval`
  （两个 `struct timeval`：`it_interval`、`it_value`）与
  `ITIMER_REAL=0 / ITIMER_VIRTUAL=1 / ITIMER_PROF=2`。`struct timeval` 已在此头
  （`uint64_t tv_sec/tv_usec`，与 Linux x86_64 的 long/long 同宽，LP64 下 ABI 一致）。
- native syscall 号（下一组空号）：
  - `SYS_alarm 85`、`SYS_setitimer 86`、`SYS_getitimer 87`
  - `kernel/include/uapi/syscall.h` 与 `libc/include/sys/syscall.h` 两处镜像。
- x86 Linux 兼容表 `kernel/syscall/compat/table_x86_64.c` 补三行：
  `[36] = SYS_getitimer`、`[37] = SYS_alarm`、`[38] = SYS_setitimer`。

### 5.2 内核状态（task_struct 尾部新增）

```c
/* POSIX interval timers (spec 2026-11-28-itimer-design) */
timer_t  it_real;                    /* ITIMER_REAL wheel 节点（内嵌，不堆分配） */
uint64_t it_real_deadline_ns;        /* 绝对 clocksource 截止线 */
uint64_t it_real_interval_ns;        /* 0 = one-shot */
uint64_t it_virt_expire_ticks;       /* ITIMER_VIRTUAL 剩余 tick */
uint64_t it_virt_interval_ticks;
uint64_t it_prof_expire_ticks;       /* ITIMER_PROF 剩余 tick */
uint64_t it_prof_interval_ticks;
uint64_t utime_ticks, stime_ticks;   /* tick 采样累计（PF_KTHREAD 也有值） */
```

- fork（`kernel/arch/x86_64/sched/fork.c` 的 `memset(tsk,0,…)` 后的拷贝段）与
  aarch64 对应路径：不拷贝上述字段（memset 已清零）+ 新任务 `list_init(&it_real.list)`
  以及其余 timer 节点字段完成初始化。fork 后子任务的三个定时器均关闭。
- exec 不清定时器（Linux/POSIX：alarm 跨 exec 保留），字段无人触碰即保留。

### 5.3 新模块 `kernel/time/itimer.c` + `kernel/include/time/itimer.h`

架构中立，不注册 subsys（无全局状态，全 per-task）。

#### 5.3.1 生命周期

- `itimer_task_init(task_t *t)`：fork/spawn 调用，初始化内嵌 timer_t。
- `itimer_task_exit(task_t *t)`：§5.3.3 协议的取消路径；在 **两个 ZOMBIE 发布点**
  之前调用——x86 `task_exit_zombie()`（`kernel/sched/core.c:336`，调用方
  `kernel/arch/x86_64/sched/exit.c:153`）与 aarch64
  `task_publish_process_exit()`（`kernel/arch/aarch64/cpu/user_task.c:1025`）。

#### 5.3.2 REAL 状态的锁与所有权

`kernel/time/timer.c` 保持对 `timer_lock` 和队列的封装。为内嵌 REAL 节点提供
专用的锁内执行路径，并复用锁内链表插入和摘除原语。现有通用 timer 回调仍在
锁外执行。REAL 的 `active` 表示排队，deadline、interval 和节点的读写均由
`timer_lock` 串行化，外部读者只观察提交后的整组状态。

#### 5.3.3 取消、替换、退出与触发

- syscall 先在锁外完成输入复制和初步校验，再取得 `timer_lock`，采样时钟，
  核验 deadline 可表示，按 §5.3.5 捕获旧值。锁内摘旧节点，提交剩余状态并按需
  挂新节点。旧值在解锁后回填。输入或 deadline 校验失败保留旧定时器。
- `do_timer()` 识别 REAL 节点后，在同一次持锁区间内完成摘链、deadline 复核、
  置 SIGALRM、重挂或关闭。该分支在解锁前结束对内嵌节点及 owner 的全部访问，
  不经过通用回调的锁外 `running` 路径。一次性定时器发送后保持摘链，清空 deadline
  和 interval。取消或替换先取锁时旧节点不会执行。触发先取锁时已置的 pending
  SIGALRM 保留，其他 CPU 随后可取消或替换后续定时。
- exit 在进入 ZOMBIE 发布的临界区之前持 `timer_lock` 摘链并清空状态。取得锁就
  已与前一个 REAL 回调同步，解锁后无该节点的在途回调。以后 reaper 可回收任务。
- 锁序为 `timer_lock → task_list_lock → rq_lock`。锁内信号发送复用
  `task_send_signal`，包括它调用的 `task_wake` 与远程重调度通知。该路径只发布
  pending 和调度请求，不内联调度。REAL 路径不执行用户复制、分配或通用回调。
  tick 的队列到期检查也走 `timer_lock`，不在持任务列表锁或 runqueue 锁时进入
  timer 层。

#### 5.3.4 softirq 消费

`softirq_status` 是全局位图。aarch64 由 BSP 消费，AP 继续执行各自的调度和
信号交付。EL0 IRQ 沿用 `context_run_return_work(..., CONTEXT_RETURN_FULL)`，
用强符号 `arch_context_run_deferred_work` 在调度和信号交付之前消费。EL1 IRQ
当前没有 FULL 路径，在 `el1_irq()` 的 GIC 分派/EOI 与 `aarch64_vm_irq_leave()`
完成后显式调用同一 deferred hook，覆盖 BSP idle 和内核态 IRQ，保留 EL1 返回的
调度与信号交付约束。目标任务在 AP 时，`task_send_signal` 仍设置 pending 并按需
唤醒。x86 保留 BSP/AP 返回入口。共享 `do_softirq` 用原子 exchange 领取全局
pending 快照，再以 64 位掩码执行对应 action。action 执行期间重新置位的工作保留给
后续领取，不能在 action 返回后清除共享位。快路径读取共享位图也用原子读取。

#### 5.3.5 到期、重挂与报告

- 队列用当前 jiffies 加 `ceil(距 deadline 的 ns / tick 周期)`，最少延后一 tick。
  回调先用 clocksource 复核绝对 deadline。提前被取出时仅按剩余距离重挂。
- 周期重挂选择第一个严格大于 now 的原周期锚点。用余数求距下个锚点的距离，
  进行一次有界加法，避免循环追赶和周期乘法溢出。错过的周期合并为一次 pending
  信号。若未来锚点已超出可表示范围，关闭该周期定时器。
- 未排队时剩余为 0。已排队但 deadline 到达时报告 1 µs，避免把仍活跃的
  定时器报告成已关闭。正余量以 ns 作为内部快照，`getitimer` / `setitimer`
  输出折算到 µs 向上取整。alarm 直接对原始 ns 快照应用 §5.6 的秒级规则。
- 对 timeval 乘加、`now + delay`、上取整和输出转换分别做溢出安全处理。
  jiffies 入队加法必须保留现有队列的有序比较语义，超出可表示范围时拒绝初次
  设置或关闭无法表示的周期重挂，不得回绕成已到期。

### 5.4 tick 采样管线（utime/stime 与 VIRTUAL/PROF）

模式位来源按架构就接线，不在共享层猜测：

- **x86_64**：`tick_handler(bool in_user)`（`kernel/time/tick.c`；`clockevent.h`
  注释同步改）：`pit.c:22` 传 `(regs->cs & 3) == 3`；`lapic_timer.c`
  BSP 分支同源传 `(regs->cs & 3) == 3`，AP 分支直接调 `sched_account_tick(in_user)`。
- **aarch64**：全局 `tick_handler()` 只推进墙钟（`tick.c` #else 分支本就不做
  accounting），其 `in_user` 实参传 false 不参与判定；**真正计入点**是 CNTP
  handler 的本地调度 tick：`aarch64_sched_tick(bool in_user)` 增参，唯一调用点
  `platform/time.c:168` 传 `(regs && (regs->spsr_el1 & 0x1f) == 0)`（EL0 判定模式
  已在 time.c:170 存在）。v1 误写 `cpu/idle.c` 有调用点——实际没有，勘误。
- `sched_account_tick(bool in_user)`（`kernel/sched/accounting.c`）扩展：在原
  busy/idle 采样后，busy 且非 idle 时 `current->utime_ticks/stime_ticks++`
  （in_user 分 utime，否则 stime）+ 调 `itimer_virt_prof_tick(current, in_user)`。
  三处入口（x86 BSP 经 tick_handler、x86 AP 直调、aarch64 本地 tick）一致生效，
  双记账风险与现行 `sched_account_tick` 恰好一次的纪律相同。

#### 5.4.1 `itimer_virt_prof_tick`

`PF_KTHREAD`/idle 跳过；对当前任务递减 `it_virt_expire_ticks`（in_user）/
`it_prof_expire_ticks`（总是），减到 0 → 对 current 直接 `__atomic_fetch_or`
信号位（SIGVTALRM/SIGPROF，current 不处于 blocked 态，无需唤醒）→ interval 重装载。

#### 5.4.2 VIRT/PROF 字段的并发模型

这些字段只被 owner 任务自己写：tick 在 owner 所在 CPU 的 IRQ 上下文，syscall
也在 owner 所在 CPU 的任务上下文——同任务天然串行，唯一交错是 IRQ 打断 syscall，
故 syscall 侧的读改写用**本地 irqsave 窗口**包裹，窗口必须同时覆盖
`*_expire_ticks` 与 `*_interval_ticks` 的整组快照和更新（重装载逻辑在 IRQ 关闭期间完成，
否则半更新的 expire/interval 组合可能被 tick 读到）；tick 侧在 IRQ 上下文天然
安全，不额外加锁。

#### 5.4.3 CPU 计时语义

- 睡眠（TASK_INTERRUPTIBLE 等）不采样，不扣任何计数；
- 用户态 tick 增加 `utime_ticks`，递减已启动的 VIRTUAL 和 PROF；
- 内核态 tick 增加 `stime_ticks`，只递减已启动的 PROF；
- PF_KTHREAD 只累 stime_ticks（永不触发 itimer）。

### 5.5 socket 等待中断与错误传播

- 在共享信号代码复用实际交付的位规则。pending 的 bit `sig` 对应 blocked
  的 bit `sig - 1`，SIGKILL/SIGSTOP 不受 blocked 限制。未屏蔽且安装了
  handler，或默认动作会终止当前任务的信号，可以打断等待。遵守 PID 1、SIG_IGN
  和当前默认忽略及未实现停止动作的规则。判定不清除 pending。
- mailbox 等待的入睡协议与 `task_send_signal` 共用 `task_list_lock`。提交睡眠时
  按 `task_list_lock → mb->lock → mb->wq.lock → 当前 rq_lock` 顺序取锁，复查
  mailbox 和超时条件，入队并发布 `TASK_INTERRUPTIBLE`，在释放
  `task_list_lock` 前复查 pending。命中时持 wait queue 锁撤销节点，在 rq 锁下
  恢复 RUNNING。释放所有锁后才调用 `schedule()`，并保持本地 IRQ 屏蔽直到进入
  调度，以免本地 CPU 定时器在提交窗口设置 pending 后直接切出。远端发送方
  在同一 task_list 锁下置 pending 并检查任务状态。已发布睡眠时，它通过
  `task_wake` 与切出侧的 rq 锁协议完成唤醒；先置 pending 时，由复查发现。
  收包和周期唤醒保持 `mb->lock`、wait queue 和 rq 的现有顺序。所有返回路径
  在 wait queue 锁下检查并摘除仍挂链的 `io_wait_node`，在 rq 锁下恢复状态，
  释放这些锁后才销毁 mailbox 的唤醒 timer。未取消息的信号中断不消费消息。
- mailbox 现有周期唤醒 timer 的重挂在 `timer_lock` 下同时检查 `active` 和
  `running`。活动节点维持原计划。回调正在执行时先解锁等它完成，再重试挂链，
  保证真正入睡前要么已有唤醒节点，要么已观察到唤醒。该路径只能从任务上下文、
  在未持 mailbox、等待队列、任务列表和 rq 锁时等待或重挂。通用 timer 的回调
  仍在锁外执行，保持已有 mailbox 唤醒顺序。
- 对 `signal_can_wake` 的通用 blocker，owner 在 `task_list_lock` 下安装
  blocker 时生成可打断等待的信号位图，按 pending 的位编号保存。该快照使用同一
  可交付规则，放在 task 结构尾部，由 blocker 生命周期管理。owner 在安装睡眠后、
  调度前用该位图复查 pending。释放锁后保持本地 IRQ 屏蔽直至进入
  `schedule()`，避免本地 PROF 到期落在提交睡眠到切出的间隙。远端的 `sched_unblock_blocked` 与
  `blocker_wake_locked` 只在持 `task_list_lock` 且 blocker 已安装时读取该快照，
  与原子读取的 pending 求交集。返回判定使用 owner 的本次等待快照，即使唤醒方
  已清除 blocker。所有分支保留条件已就绪时先返回成功的规则。
- OS01 port 为 netconn recv/accept 提供可中断的 mailbox fetch，明确区分收到消息、
  达到接收超时和被信号打断。普通 `sys_arch_mbox_fetch` 保持 lwIP 的消息/真实超时
  契约。可中断的 port 接口从 lwIP `api_lib.c` 接入，recv 和 accept 的两个
  `LWIP_SO_RCVTIMEO` 分支均检查结果，包括当前超时关闭的配置。在访问 `buf` /
  `accept_ptr` 之前处理退出，复用各自的等待计数和对象清理。为信号中断使用
  专用的 OS01 netconn 结果，真实超时仍为 `ERR_TIMEOUT`，连接关闭仍走既有分支。
- 显式中断结果在 `fd_read(FD_SOCKET)`、`do_recvfrom` 和 `do_accept` 映射
  为 `-EINTR`。移除 `fd_read(FD_SOCKET)` 和 `do_recvfrom` 在进入接收前及
  错误返回后使用的 `arch_signal_pending_fatal()` 检查，由 mailbox 的显式中断
  结果决定 EINTR。已取到、已交付或尚留在 socket 缓存中的数据按原有所有权规则
  处理，EOF 和真实超时沿原错误路径返回。现有 connect/send 的检查、完成与提交
  语义保留，其 lwIP API semaphore 仍等待操作完成。
- 系统调用返回时使用现有信号交付路径。直接测试一个会返回的 handler，并对相同
  socket 验证随后还能正常收包；wget handler 退出另由 HTTP 验收覆盖。

### 5.6 syscall 处理

- `SYS_setitimer` / `SYS_getitimer` 校验 which。用 fault-tolerant uaccess 读取
  new 或写入输出。输入的两个 timeval 均要求 `tv_usec < 1_000_000`，
  拒绝按 Linux ABI 解读为负数的秒字段，也拒绝超出 OS01 可表示范围的值
  （`EINVAL`）。输入错误保留原状态，写输出的坏地址返回 `EFAULT`。
- `setitimer(which, NULL, old)` 按全零处理，仅取消 which 指定的定时器，
  使用并发安全的一次性日志。零 `it_value` 关闭定时器。REAL 清 interval，
  VIRTUAL/PROF 保留本次设置的 interval 供回读但计数保持关闭，与 v6.12 一致。
  CPU 定时按 tick 向上折算，回读反映 tick 粒度。先取得旧值并提交新状态，
  再复制 old。old 写失败仍保留新状态。
- `getitimer(which, cur)` 返回完整的 `itimerval`，cur 为空时返回 `EFAULT`。
  `alarm(unsigned int sec)` 只替换 REAL；旧余量不足一秒且非零时返回 1，
  其余按半秒边界取最近整数秒。返回宽度遵守 unsigned int ABI，兼容入口的
  sec 按该宽度解释。量化与极大输入上限采用 §5.3.5 的 OS01 规则。
- 三项归共享 `sys_time_dispatch`，与已有 time 组使用相同的产品门控
  `!OS01_SYSCALL_A64_SUBSET || OS01_HAS_USERSPACE`。dispatch 表扩大至
  `SYS_getitimer + 1`，aarch64 冻结子集保持 15 项。

### 5.7 libc

- `libc/unistd/alarm.c` 使用现有四参数 helper `syscall(SYS_alarm, s, 0, 0)`。
  内核负值按现有 unsigned 返回接口映射为 0。
- `libc/unistd/itimer.c` 为 setitimer/getitimer 提供薄包装，内核负值转为
  `-1` 和 errno。`libc/include/sys/time.h` 提供结构、常量和两个函数原型。
- stdio 的读写重试语义沿用现状。直接用 `read` 验证 `EINTR`。
  wget 的 handler 在返回用户态时运行并退出。

### 5.8 测试

#### 5.8.1 syscall 与网络 E2E（x86_64）

- 注册 `user/systest/test_itimer.c` 和对应 QEMU scenario。覆盖一次性到期、
  取消、周期、getitimer、SIGALRM 打断 nanosleep、fork 不继承及 exec 保留。
  exec 后由新程序安装 handler，使用足够的首期限避免将安装竞态混入断言。
  默认终止用足够长的 nanosleep 等待，父进程用 waitpid 核对 SIGALRM 终止。
- ABI 边界覆盖非法 which、两个 timeval 的字段校验、超出 OS01 上限、
  无效输入保留旧值、NULL-new 只关闭选中的定时器，以及坏 old 指针报 EFAULT
  后新定时器已生效。alarm 舍入覆盖整秒、非零亚秒和半秒两侧。
- 用会返回的 SIGALRM handler 打断阻塞的 socket `read`，断言 `EINTR`。
  恢复后由同一连接发送数据，断言读取成功。对 socket 和 nanosleep 覆盖屏蔽
  SIGALRM（含默认处置）、忽略 SIGALRM、只屏蔽相邻信号三种情况。屏蔽默认
  SIGALRM 的接收测试先让信号 pending，再用成功收包证明旧致命信号检查已移除。
  accept 测试用该场景专属的 QEMU hostfwd，在相同监听 socket 中断后从宿主
  发起连接并验证可成功接入。
- 网络用例单独注册进启用网卡和用户态 NAT 的 network suite，由 nettest 程序
  或测试用子程序运行。普通 syscall suite 不启动网卡。
- stalled HTTP 服务复用 `qemutests/run_test.py` 的宿主 `NetworkServices`，guest
  访问 `http://10.0.2.2:PORT/`。先确认服务收到 HTTP 请求，保持连接打开且
  不发送响应头，再断言 `wget -T 2` 在有裕量的期限内以非零退出并输出
  `download timed out`。服务全程不主动关闭该连接。

#### 5.8.2 CPU 计时

- 以 `getitimer` 观察 VIRTUAL/PROF 的剩余 tick，在睡眠前后比较并允许
  测量 syscall 和睡眠切换边界的少量样本。睡眠时长超过 armed 的 CPU 时间预算，
  且无信号交付。使用受控 tick 测试确认 off-CPU 任务本身不会被扣减。
- 用户态自旋触发 VIRTUAL 和 PROF 的 handler，分别核对一次性计数与信号号。
- 内核态区分由受控 accounting tick fixture 验收，向运行中的非 idle 用户任务
  注入确定的内核态样本，验证 stime 和 PROF pending 递增、VIRTUAL 余量不变。
  nanosleep 的阻塞时间不作为内核态 CPU 样本。

#### 5.8.3 aarch64 产品镜像

保留 selftest 的冻结 syscall 子集。复用 `qemutests/aarch64_user_runtime.py`
product 路径启动 plain aarch64-UEFI 产品构建，将测试程序加入测试用 rootfs
并由串口 shell 执行。选择 1 核和至少一个 SMP 配置。断言 REAL handler、
子进程默认动作的 waitpid 终止态，以及 VIRTUAL/PROF 用户态到期。分别覆盖
BSP idle 时存在 REAL 到期和 SMP 上向非当前任务产生信号。断言 getitimer
回读以及替换 alarm 的旧余量返回值。

#### 5.8.4 宿主与静态

- 新宿主测试走 `@os01-test` 与 `make regen-test-catalog`。覆盖时间转换、
  deadline 上限、周期超期合并、alarm 舍入。受控交错覆盖取消/替换/退出先取锁和
  到期处理先取锁两种结果，并确认只有一个节点和一次触发。核对布局和 dispatch
  门控与 x86 Linux 兼容表 36/37/38 的映射和有符号返回。使用合法信号位更新手工
  安装 blocker 的 fixture。增加对 softirq 在 action 执行期间重新置位的断言，
  以及信号发送发生于睡眠发布前、发布后和切出后三种 mailbox 握手验证。
- 必跑门禁为 `make test-host`、`make test-static`、
  `make OS01_SYSTEST=1 test-syscall`、`make KERNEL_SELFTEST=1 test-kernel-selftest`、
  双架构 QEMU 冒烟、aarch64 产品定时器场景和 nettest。

### 5.9 文档与台账

- `docs/signal/signal.md`：SIGALRM/SIGVTALRM/SIGPROF 信号来源（itimer）+
  等待中断判定（§5.5）。
- `docs/changelog.md` 闭环记录；`docs/roadmap.md` 该行闭合 +
  「/proc 完善」行 utime/stime 前置状态更新。
- 交叉核对 `kernel/arch/features.h` 能力声明与 roadmap P2 能力表（aarch64
  syscall 计数 +3）。

## 6. 实现时的核对点

1. 布局断言和双架构 task 生命周期路径。
2. `timer_lock → task_list_lock → rq_lock` 与等待队列现有锁序，REAL 清理在
   ZOMBIE 发布以前完成。
3. timer 与 softirq 继续服务现有通用回调，aarch64 全局 tick 与本地 accounting
   各只执行职责内的一次更新。
4. 产品与 selftest 的 syscall 门控，以及 libc 与内核镜像的 syscall 号和 UAPI 布局。

## 7. 实现计划需落定的文件和入口

- 共享 tick 常量所在头文件，以现有 `AARCH64_TIMER_HZ=100` 为 aarch64 事实源。
- syscall、SMP 和产品 QEMU scenario 的登记入口、rootfs 测试程序打包方式。
- aarch64 exit 的锁外清理位置与 softirq 强符号源文件。

已核对的构建与源码入口：

- native 号 85–87 空闲（`SYS_pipe2=84` 收尾），兼容表 36/37/38 空位；
  `sys_time.c` 已在 aarch64 编译清单（`kernel/Makefile:214`），time 组归属成立。
- **`kernel/time/itimer.c` 必须显式加入 aarch64 的 `KERNEL_C_SOURCES`**
  （aarch64 不通配 `time/*.c`，与 x86 不同）。
- 三个 tick 调用点均有 `regs` 可取（`pit.c:22`、`lapic_timer.c:206/216`、
  `time.c:136/168`）。
- 双架构均 100 Hz（PIT/LAPIC 恰一来源；`AARCH64_TIMER_HZ=100`）。
- `task_exit_zombie()` / `task_publish_process_exit()` 两个挂点、双 fork 路径的
  `memset` 清零、`timer_t.active/running` 字段、`blocker_wait` 的 -EINTR 唤醒链
  均与设计假设一致。
- systest 用例 7 的 exec'd 程序须自装 handler（exec 重置 `sighand`，§5.8.1 已注）。
