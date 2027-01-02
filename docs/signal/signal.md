# OS01 Signal System

## Signal numbers

Defined in `kernel/include/uapi/time.h` (kernel) and `libc/include/signal.h` (userspace):

| Signal | Number | Default Action |
|--------|--------|---------------|
| SIGHUP  | 1 | terminate |
| SIGINT  | 2 | terminate |
| SIGQUIT | 3 | terminate (core) |
| SIGILL  | 4 | terminate (core) |
| SIGTRAP | 5 | terminate (core) |
| SIGABRT | 6 | terminate (core) |
| SIGBUS  | 7 | terminate (core) |
| SIGFPE  | 8 | terminate (core) |
| SIGKILL | 9 | terminate (cannot catch/block) |
| SIGUSR1 | 10 | terminate |
| SIGSEGV | 11 | terminate (core) |
| SIGALRM | 14 | terminate |
| SIGTERM | 15 | terminate |
| SIGCHLD | 17 | ignore |
| SIGCONT | 18 | continue (ignore if stopped) |
| SIGSTOP | 19 | stop (cannot catch/block) |
| SIGTSTP/SIGTTIN/SIGTTOU | 20–22 | stop |
| SIGURG  | 23 | ignore |
| SIGVTALRM | 26 | terminate |
| SIGPROF | 27 | terminate |
| SIGWINCH | 28 | ignore |

`NSIG` = 65 (standard signals 1–31, real-time signals `SIGRTMIN`=34 .. `SIGRTMAX`=64). Signal 0 is never used. Both `task_t.signal` and `task_t.blocked` use unified 0-indexed bit positions `SIG_BIT(sig) = (1ULL << ((unsigned)((sig) - 1)))`.

## Kernel data structures

```c
// kernel/include/sched/task.h (simplified)
typedef struct task_struct {
    uint64_t signal;                   // pending mask: SIG_BIT(sig) = 1ULL << (sig - 1)
    uint64_t blocked;                  // blocked mask: SIG_BIT(sig) = 1ULL << (sig - 1)
    struct sigaction sighand[NSIG];    // one action per signal (1..64)
    spinlock_t sigq_lock;              // leaf lock protecting RT/siginfo FIFO queue
    siginfo_t sigq[OS01_SIGQUEUE_MAX]; // 32-slot inline FIFO queue
    uint32_t sigq_count;
} task_t;

// kernel/include/uapi/time.h
struct sigaction {
    union {
        void (*sa_handler)(int);                         // SIG_DFL(0), SIG_IGN(1), or handler
        void (*sa_sigaction)(int, siginfo_t *, void *);  // used when SA_SIGINFO is set
    };
    uint64_t   sa_flags;               // SA_RESTART, SA_SIGINFO, SA_NODEFER, SA_RESETHAND, SA_RESTORER
    void     (*sa_restorer)(void);     // sigreturn trampoline address
    uint64_t   sa_mask;                // additional signals to block during handler
};
```

Special handler values: `SIG_DFL` (NULL) applies the default action; `SIG_IGN` ((`void*)1`) ignores the signal.

## Signal syscalls

All dispatched from `do_system_call` in `kernel/arch/x86_64/intr/trap.c`:

- **SYS_sigaction (104)** — `rdi=signum, rsi=act, rdx=oldact, r10=sigsetsize` (`sigsetsize == 8`). Native full-featured signal disposition syscall supporting `SA_RESTART`, `SA_SIGINFO`, `SA_NODEFER`, `SA_RESETHAND`, `SA_RESTORER`, and signals `1..64` (rejects `SIGKILL`/`SIGSTOP` handler installs with `-EINVAL`). Linux compat `rt_sigaction` (nr 13) routes directly here.
- **SYS_sigqueue (105)** — `rdi=pid, rsi=sig, rdx=info` (`const siginfo_t *`). Queues a signal with `si_value` payload (`SI_QUEUE=-1`); standard signals coalesce while real-time signals (`34..64`) enqueue FIFO up to `OS01_SIGQUEUE_MAX` (32) and return `-EAGAIN` when full. Linux compat `rt_sigqueueinfo` (nr 129) routes directly here.
- **SYS_signal (39)** — `rdi=signum, rsi=act, rdx=oldact`. Legacy backward-compatible entry point delegating to the same action handler as `SYS_sigaction`.
- **SYS_sigprocmask (42)** — `rdi=how, rsi=set, rdx=oldset`. `SIG_BLOCK=0`, `SIG_UNBLOCK=1`, `SIG_SETMASK=2`. Modifies `task_t.blocked` (64-bit mask covering signals 1..64).
- **SYS_sigreturn (43)** — Pops a `struct sigframe` (x86_64 720 B / aarch64 816 B) from the user stack, restoring all registers, FPU state, and the old blocked mask, then returns to the original execution point.
- **SYS_kill (38)** — `rdi=pid, rsi=sig`. Sends signal `sig` (`SI_USER=0`) to target task/group via `task_send_signal_info()`, sets `SIG_BIT(sig)`, and wakes the target if `TASK_INTERRUPTIBLE`.

## Signal delivery

Both architectures implement the unified strong contract `int arch_do_signal_delivery(pt_regs_t *regs)` declared in `kernel/include/arch/thread.h` (`kernel/arch/x86_64/intr/trap.c` on x86_64, `kernel/arch/aarch64/intr/signal.c` on aarch64), backed by the shared neutral state machine `signal_dequeue_action()` / `signal_clear_ignored()` in `kernel/sched/signal.c`:

1. **On return to userspace** (ring 3 on x86_64, `EL0t` on aarch64) via `context_run_return_work()` → `arch_context_deliver_return_signals()` → `arch_do_signal_delivery(frame)` — returns `1` if a user handler frame was installed, `0` otherwise; fatal signals terminate without returning.
2. **With `regs == NULL` or a kernel-mode frame** (e.g. `kernel/tty/tty.c` calling `arch_do_signal_delivery(NULL)`) — clears default-ignored, `SIG_IGN`, and PID 1 `SIG_DFL` pending signals via `signal_clear_ignored(cur)` without delivering handlers or terminating, and returns `0`.

For each pending signal (iterating 1..NSIG-1):

- **SIG_IGN** — clear the pending bit, do nothing.
- **SIG_DFL (fatal: SIGKILL, SIGSEGV, SIGTERM, etc.)** — call `do_exit()`, never returns.
- **SIG_DFL (ignore-by-default: SIGCHLD, SIGURG, SIGWINCH, SIGCONT)** — clear the bit, continue (note: `SIGCONT` also resumes a `TASK_STOPPED` thread group and records a `WCONTINUED` event).
- **SIG_DFL (stop: SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU)** — transition the thread group to `TASK_STOPPED`, notify the parent with `SIGCHLD`, and record a `WUNTRACED` stop event (`SIGTSTP`/`SIGTTIN`/`SIGTTOU` are ignored if the process group is orphaned).
- **Registered handler** — build a `struct sigframe` on the user stack (preserving the 720 B x86_64 / 816 B aarch64 layout) and, when `SA_SIGINFO` is set, place the 128-byte Linux LP64 `siginfo_t` immediately above it (`new_rsp + 728` on x86_64, `new_sp + 816` on aarch64) and pass `(sig, &siginfo, NULL)` in `(rdi, rsi, rdx)` / `(x0, x1, x2)`. If the task was interrupted in a restartable syscall (`-EINTR` with `SA_RESTART` or after stop/continue, excluding `nanosleep`/`poll`/`ppoll`/`select`/`pselect6`/`kevent`/timed `futex`), rewind `rip -= 2` & restore `rax = orig_rax` (x86_64) or `elr_el1 -= 4` & restore `x0 = orig_x0` (aarch64) before capturing the sigframe so `sigreturn` re-executes the syscall.

Blocked signals are skipped (unless SIGKILL or SIGSTOP), and lowest signal number is delivered first (FIFO within the same real-time signal number). During handler execution, `sa_mask` and (unless `SA_NODEFER` is set) the delivered signal itself are added to `task_t.blocked`; `SA_RESETHAND` resets the disposition to `SIG_DFL` upon delivery.

## Interval Timers (`alarm` / `setitimer` / `getitimer`)

POSIX 间隔定时器（`SYS_alarm`=85、`SYS_setitimer`=86、`SYS_getitimer`=87）在 x86_64 与 aarch64 双架构可用，产生三类定时信号：

1. **`ITIMER_REAL` → `SIGALRM` (14)**：基于 `arch_clocksource_read_ns()` 单调时钟与内核 `timer_list_head` 队列，在 `TIMER_SOFTIRQ`（`do_timer`）中到期投递 `SIGALRM`，并按周期锚点（`itimer_next_anchor`）自动重装。`alarm(s)` 复用 `ITIMER_REAL`，返回值是**旧定时器的剩余时间按整秒四舍五入**（`itimer_alarm_round_sec`）：剩余非零且不足 1 s 一律记 **1 s**；≥ 1 s 时余数 ≥ 0.5 s 进位，否则舍去（如 1.4 s → 1，1.5 s → 2）。
2. **`ITIMER_VIRTUAL` → `SIGVTALRM` (26)**：仅在用户态时钟 tick（`itimer_virt_prof_tick(cur, in_user=true)`）递减，睡眠不消耗预算，到期置位 `SIGVTALRM` 并按周期重装。
3. **`ITIMER_PROF` → `SIGPROF` (27)**：在用户态与内核态时钟 tick（`itimer_virt_prof_tick`）均递减，睡眠不消耗预算，到期置位 `SIGPROF` 并按周期重装。

`fork()` 清空子进程全部三类定时器；`execve()` **保留全部三类定时器**（`ITIMER_REAL` / `ITIMER_VIRTUAL` / `ITIMER_PROF`——`exec` 复用同一 `task_struct` 只换 `mm`，不动 `it_real` / `it_virt_*` / `it_prof_*` 字段；两架构一致，见 `kernel/arch/x86_64/sched/exec.c` 与 `kernel/arch/aarch64/sched/exec.c`），但按 POSIX 把**已捕获**信号的处置重置为 `SIG_DFL`；进程退出（`itimer_task_exit`）卸载定时器节点。

### 可中断等待判定与锁序

- **可中断等待判定**：全树只有**一套**分类——`signal_abort_mask()` / `signal_wait_should_abort()`（`kernel/sched/signal.c`）。一条待决信号**能**打断可中断等待，当且仅当：未被 `sigprocmask` 屏蔽（`SIGKILL` / `SIGSTOP` 例外），且不是 `SIG_IGN`，且不是「默认动作即忽略」的信号（`SIGCHLD` / `SIGCONT` / `SIGURG` / `SIGWINCH`；`SIGSTOP` / `SIGTSTP` / `SIGTTIN` / `SIGTTOU` 会触发作业控制停滞，显式 `SIG_IGN` 的后三者不打断等待；孤儿进程组判定不在 abort 掩码内（掩码计算持锁无法查进程组树），孤儿组成员的 stop 信号在停滞执行点被丢弃（`sched_do_stop` 直接返回、不置 `TASK_STOPPED`），等待随后照常继续），且不是 PID 1 上的 `SIG_DFL` 信号。使用这套判定的等待点：`blocker_wait()`（`nanosleep`、`waitpid`、TTY、HID 等，`kernel/sched/core.c`）、lwIP 阻塞原语（`sys_arch_mbox_fetch` / `sys_arch_sem_wait`，`kernel/net/sys_arch.c`）、以及 `poll` / `select`（`kernel/fs/poll.c` / `kernel/fs/select.c`）。因此**默认忽略信号与 `SIG_IGN` 信号不会打断等待**，只会让等待继续。
- **锁序**：`ITIMER_REAL` 队列操作与 `do_timer` 持 `timer_lock`（`spin_lock_irqsave`）；投递 `SIGALRM` 时在 `timer_lock` 内调用 `task_send_signal()`（持 `task_list_lock` / 目标 `owner_rq->rq_lock`）。严禁在持有 `task_list_lock` 或 `rq_lock` 时反向获取 `timer_lock`。`ITIMER_ACCEPTANCE_TRACE=1` 的诊断观察点先在 `timer_lock` 内取快照——`task_cpu_state_snapshot()` 在目标 `rq_lock` 下带**迁移重检**读出属主 CPU 与 `state`（两者必须来自同一 runqueue）——**释放 `timer_lock` 之后**才打印：`log_info` 会取 `log_lock`，不得嵌套在 `timer_lock` 内。

### SIGWINCH：显式派发到前台进程组

上表的 SIGWINCH「ignore-by-default」只描述**没有显式派发时**的默认动作。内核有一条
显式派发路径：PTY master 上的 `TIOCSWINSZ` 改变窗口尺寸时，
`kernel/tty/pty.c` 的 ioctl 分支比较 `ws_row`/`ws_col`/`ws_xpixel`/`ws_ypixel`，
确认尺寸确实变化且前台进程组有效（`pgrp > 0`）后调用
`signal_pgrp(pgrp, SIGWINCH)`，把信号送到**前台进程组**。

- 这条路径自 2026-10-06 的 PTY master 窗口尺寸通知起可用（`6942a005`）。
- 运行期证据：`user/test_resolution.c` 的 `pty-watch` 观察者安装 `SIGWINCH` handler，
  `qemutests/test_resolution_switcher.py` 的 `pty-watch` 场景断言前台进程确实收到信号，
  并核对了四个 winsize 字段。
- 尚未覆盖：控制台 TTY 自身的尺寸变化不派发 SIGWINCH（`kernel/tty/tty.c` 的
  `TIOCGWINSZ` 只返回固定的 25×80）。POSIX 作业控制（`SIGSTOP`/`SIGTSTP`/`SIGTTIN`/`SIGTTOU`/`SIGCONT`、PTY 控制终端 `VSUSP`、`WUNTRACED`/`WCONTINUED` 与 `/bin/os01-sh` `jobs`/`fg`/`bg`/`&`）已于 2026-12-27 在双架构闭环，验收见 [2026-12-27-job-control-report.md](../superpowers/reports/2026-12-27-job-control-report.md)。其余信号规划项见 [roadmap.md](../roadmap.md) P5，底账见
  [syscall/syscall.md](../syscall/syscall.md#信号语义缺口)。

### Signal frame layout on user stack

```
new_rsp:     [trampoline address (8 bytes)]       ← handler's return address (RSP % 16 == 8)
new_rsp+8:   [struct sigframe GPR+blocked (200 B)] ← saved pt_regs + blocked@0xc0 (16B aligned)
new_rsp+208: [reserved (8 bytes)]                  ← 16-byte alignment pad
new_rsp+216: [FXSAVE64 x87/SSE area (512 bytes)]   ← fp@0xd0 (16B aligned, total frame 720 B)
```

The trampoline is `sa_restorer` (set by libc's `sigaction()` to `sigreturn_trampoline`).

**双架构 FPU 保存/恢复均已闭环。** x86_64 `struct sigframe`（720 B，见 `kernel/include/uapi/time.h`）在原有 200 B 通用寄存器与 `blocked@0xc0` 之后追加 `reserved[8]` 与 16 字节对齐的 `fp[512]@208`（`FXSAVE64`/`FXRSTOR64` 区域），对齐 aarch64 的 816 B 帧（`fp[528]@288`，2026-11-21）。交付（`arch_do_signal_delivery`）在堆上暂存帧（满足 `-Wframe-larger-than=512`）并调用 `x86_fpu_save()` 保存存活 x87/SSE 状态；`arch_syscall_sigreturn` 两段复制（先 200 B GPR 段过 ring-3 CS 守卫，再复制 512 B FP 区）、用硬件 `MXCSR_MASK` 清洗用户态 `MXCSR` 保留位防 `#GP` 后统一恢复寄存器与 FPU 状态。

## 信号侧缺口汇总（roadmap P5）

> roadmap 只保留状态指针；缺口的现状、证据与剩余范围统一记在
> [`syscall/syscall.md` 的「信号语义缺口」](../syscall/syscall.md#信号语义缺口)。

| 项 | 现状 | 剩余范围 |
|----|------|----------|
| `rt_sigaction` | **已闭环（2027-01-02）**：原生 `SYS_sigaction`(104)/`SYS_sigqueue`(105) 与 Linux 兼容 `rt_sigaction`(13)/`rt_sigqueueinfo`(129)；统一 0-indexed `SIG_BIT`（`NSIG=65`，`SIGRTMIN=34`..`SIGRTMAX=64`，每任务 `sigq[32]` FIFO 队列与 `-EAGAIN`）；双架构 `SA_RESTART` 自动重启（`x86_64` `rip -= 2`/`orig_rax`，`aarch64` `elr_el1 -= 4`/`orig_x0`）、`SA_SIGINFO` 128B `siginfo_t`（`si_value`）、`SA_NODEFER`/`SA_RESETHAND` 及双架构 QEMU/`KERNEL_LOCKDEP=1`/260 hosttests 闭环 | — |
| SIGTSTP / SIGCONT 作业控制 | **已闭环（2026-12-27）**：内核实现 `TASK_STOPPED` 进程组停滞/恢复状态机、孤儿进程组 `SIGHUP+SIGCONT`、`waitpid(WUNTRACED\|WCONTINUED)`、PTY 控制终端 `VSUSP` 与后台 `SIGTTIN`/`SIGTTOU` 拦截（含 `tcsetpgrp`/`tcsetattr` 参数设置类调用的 `SIGTTOU`；后台拦截经由控制终端关系生效，当前仅 PTY 路径会建立该关系，物理控制台检查点为预留）、以及 `/bin/os01-sh` 的 `&`/`jobs`/`fg`/`bg`（双架构 QEMU + `KERNEL_LOCKDEP=1` E2E 通过） | — |
| SIGWINCH 默认动作 | **已显式派发**到前台进程组（`kernel/tty/pty.c` 的 `TIOCSWINSZ` 分支 → `signal_pgrp`），但**未收到时的默认动作仍是忽略**（`SIG_DFL` ignore，见上文 Signal numbers 表） | — |

## Signal handler return

The assembler trampoline in `libc/arch/<arch>/sigreturn_trampoline.S` (a libc.a member, pulled by `sigaction()`/`signal()`):

```asm
sigreturn_trampoline:
    movq $43, %rax     # SYS_sigreturn
    int  0x80
    hlt                # unreachable
```

The handler `ret`s to this trampoline, which invokes `SYS_sigreturn`. The kernel copies the `struct sigframe` from user stack back into `pt_regs`, restores `task_t.blocked`, and returns to the original instruction stream.

## Ctrl-C → SIGINT

In `kernel/tty/tty.c:152`, the cooked-mode input handler checks:

```c
if (c == 0x03 && (tty->lflag & TTY_L_ISIG)) {
    current->signal |= SIG_BIT(SIGINT);
```

This sets SIGINT pending on the foreground task. On the next return-to-userspace, `do_signal_delivery` processes it — by default, terminating the process.

## Signal safety

- Signal delivery only occurs at well-defined kernel→userspace transition points (syscall return, interrupt return), so there are no re-entrant kernel issues.
- Handlers execute on the user stack with userspace CS/SS, not on the kernel stack.
- Signal handlers cannot invoke most kernel services safely if interrupted by another signal (async-signal-safe subset). This is the same restriction as Linux.

## Key files

| File | Purpose |
|------|---------|
| `kernel/include/uapi/time.h` | `struct sigaction`, `struct sigframe`, signal number definitions |
| `kernel/include/sched/task.h` | `task_t` signal/blocked fields, `sighand[]` array |
| `kernel/arch/x86_64/intr/trap.c` | `arch_do_signal_delivery`, `kill_current_user_task`, syscall dispatch |
| `kernel/arch/x86_64/intr/syscall_frame.c` | `arch_syscall_sigreturn` (two-stage copy, MXCSR sanitization, FXRSTOR64) |
| `kernel/include/arch/x86_64/fpu.h` | x86_64 `FXSAVE64`/`FXRSTOR64` and `MXCSR_MASK` sanitization helpers |
| `libc/include/signal.h` | Userspace signal API, `sigset_t` macros |
| `libc/signal/signal.c` | `signal()` — BSD-style wrapper |
| `libc/signal/sigaction.c` | `sigaction()` wrapper, sets `sa_restorer` |
| `libc/signal/kill.c` | `kill()` — sends signal |
| `libc/signal/sigprocmask.c` | `sigprocmask()` wrapper |
| `libc/signal/raise.c` | `raise()` — kill(self, sig) |
| `libc/arch/<arch>/sigreturn_trampoline.S` | sigreturn trampoline (libc.a member) |
| `user/sigtest.c` | Signal handler self-test |
