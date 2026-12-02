# 生命周期 3 · exit 与 waitpid 回收实施计划

> 执行时按任务使用 `superpowers:subagent-driven-development` 或 `superpowers:executing-plans`。每项按复选框核对。

**目标**　让 x86_64 和 aarch64 共用退出、孤儿接管和 waitpid 回收协议，并验证 mm 与任务资源各释放一次。

**架构**　调度公共层编排摘除和僵尸发布。架构后端在锁内切离硬件根，在锁外释放私有载荷。切换尾发布离栈并通知父进程，waitpid 或自回收路径独占最终销毁权。

**技术栈**　OS01 freestanding C、宿主 C 夹具、双架构 UEFI QEMU systest 和内核自测。

**Spec**　[生命周期 3 · exit 与 waitpid 回收统一设计](../specs/2026-12-02-lifecycle-3-exit-waitpid-design.md)

## 全局约束

- 以生命周期 2 的 `task_mm_get_by_pid()`、`mm_put()`、锁内 status 快照和 maps per-open 快照为起点。
- 持锁顺序为 `task_list_lock → rq_lock`。根切离、列表发布和引用移交在锁内，VFS、析构和最终切换在锁外。
- 只有仍匹配的已离栈僵尸可由 wait 摘链。所有通知发生在可以回收之后。BSP idle 的内部等待只使用 `WNOHANG`。
- 保留原生与 x86_64 Linux ABI 的退出状态编码、aarch64 异常和 catalog SVC 的原有值，以及既有内核线程路径。自测和 syscall E2E 分开构建。

## 评审重点

- aarch64 在 owner 尚未释放时被抢占并恢复，下一次切换依然安装内核根且用户 TLS 为零（任务 4）。
- x86_64 boot spawn 原来未置 `PF_PROCESS`，登记与退出路径必须覆盖实际生成的 init（任务 1）。
- 无 init 时，切换尾先认领与父先接管的顺序均只能产生一个释放者（任务 1）。
- 父收到信号与子任务转为可回收重叠时，ready child 优先，失败的晚期用户写回仍归还资源（任务 2）。
- mm 引用比已回收 task 活得更久，独立打开的 status 与旧 maps 文件快照仍各有一致的结果（任务 4）。

## 任务 1 · 公共退出、产品 init 与切换尾

**文件**

- 新增 `kernel/sched/exit.c` 和 `kernel/include/arch/exit.h`。
- 修改 `kernel/sched/core.c`、`kernel/include/sched/{boot,internal,task}.h`、`kernel/init/userspace.c` 与 `kernel/Makefile`。
- 修改 `kernel/arch/x86_64/sched/{exit,exec}.c`、`kernel/arch/x86_64/intr/{trap,syscall_frame}.c`、`kernel/include/arch/x86_64/vma.h`、`kernel/arch/aarch64/cpu/user_task.c`、`kernel/sched/wait.c`。
- 更新 `kernel/selftest/{test_exec_retire,test_x86_fork_lifecycle}.c` 和相关宿主夹具 `hosttests/cases/{test_switch_complete,test_blocker_remote_wake,test_boot_task_init,test_boot_services_spawn,test_x86_aslr_exec,test_fork_user_map,test_process_image_lifecycle}.c`、`hosttests/mock/{switch_complete_test_runtime,blocker_runtime,sched_notify_test_runtime}.h`、`hosttests/mk/sched.mk`。检查 `hosttests/cases/{test_boot_spawn_failure,test_boot_services_vfs}.c` 是否仍需 spawn 替身，根据实际链接去掉孤立的 init 全局替身。

**接口**

- `_Noreturn void sched_process_exit(uint64_t status);` 和 `void task_publish_process_exit(task_t *self, uint64_t status, list_t *reap_head);`。保持 `do_exit` 汇编符号，声明为 `_Noreturn void do_exit(uint64_t status);`。
- `int sched_boot_register_user_init(int64_t pid);`，PID 只有 1，锁内查找任务，成功记下稳定身份。非法 PID 用 `-EINVAL`，缺失用 `-ESRCH`，非进程用 `-EINVAL`，重复登记同一任务幂等成功。
- `mm_t *arch_exit_detach_mm(task_t *tsk, void **arch_retired);` 和 `void arch_exit_finish(task_t *tsk, void *arch_retired, uint64_t status);`。
- x86_64 内核自测入口 `int64_t x86_spawn_waitable_selftest(const char *path, const char *const *argv, int cpu);`，声明于新增的 `kernel/include/selftest/process_exit.h`。与生产 spawn 共享内部构造器。`cpu == -1` 沿用常规选核，定向时只允许已就绪 CPU，选择目标与发布前的 allowed mask 都只含该核。保留进程标志 `PF_KERNEL_WAIT`（当前空闲的 bit 6），供公共发布和 wait 匹配使用，普通 fork 已以 `PF_PROCESS | (parent->flags & PF_LINUX_ABI)` 构造 flags。

- [ ] **先扩充真实 core/switch-tail 宿主用例。** 扩充 `suite_orphan_exit_handoff()`，用锁钩子分别让父先接管、子先发布后尚未离栈、尾先离栈这三种状态进入接管。在无 init 的尾先离栈分支，断言仅局部链含该节点，自回收释放为 0，锁外释放后每个独立资源恰一次且 stack 最后释放。另设登记的 init，分别让三个状态的孤儿留表且 PPid 为 1，清除旧父 wait 权。让旧父处于与所退出子任务无关的 blocker，断言不因 wait 条件被错误清除。为 init 配真实 wait 条件或测试替身，检查只在离栈时、持任务表锁且未持 rq 锁情况下发信号并检查 blocker。为标记与无标记的 idle 直属进程分别断言 waitable、self-reap。
- [ ] **补 boot 和后端契约用例。** 在 `test_boot_task_init.c` 的顺序记录器要求 spawn 返回 1、登记、`sched_boot_start()` 依次发生；注入登记错误检查停在 init 启动失败分支。在真实 core 的宿主夹具断言找到 PID 1 的 `PF_PROCESS` 时登记成功，缺失或非进程时全局保持 NULL/0。把宿主 `test_x86_exit_user_mm_pin_and_detach` 改为在真实后端调用前持测试版任务表锁并屏蔽 IRQ，检查 saved/active CR3 和空 `tsk->mm`；锁外手动归还被移交的引用，reader put 前后分别为 0、1 次析构。将 spawn fixture 的 mm 断言改为通过已发布的任务查找，直接断言 spawn 会置 `PF_PROCESS` 而 `user_init_task` 只由 boot 登记。运行 `make -C hosttests test-switch-complete test-blocker-remote-wake` 和 `make test-host`，记录新增断言或缺失接口的预期失败。
- [ ] **接入 boot 和 spawn 策略。** 在 `userspace.c` 的 PID 校验之后调用登记，错误用既有 `boot_failure_stop()` 处理。x86_64 将两种 spawn 入口委托给同一个内部实现，初始化 flags 为 `PF_PROCESS` 加内核测试位，使用永久的 BSP idle 作 parent，仍从原创建者继承 pgrp/session/文件。测试入口只接受 BSP idle（其他调用者 `-EINVAL`），发布前选定标记，迁移 `test_exec_retire.c` 和 `test_x86_fork_lifecycle.c` 的 spawn 调用，旧夹具传 -1。删除 `er_wait_reap()` 与 `wait_and_reap_probe()` 中将 `-ECHILD` 当成功的分支。BSP idle 无用户 status 缓冲；`er_wait_reap()` 在任务表锁下先确认 PID、idle 父、标记、Z 和 acquire 的 `on_cpu == 0`，复制真实 `exit_code` 标量。解锁后调用 `do_waitpid(pid, NULL, WNOHANG)`，只有返回该 PID 才确认回收成功。其他观察者不消费该测试子任务。aarch64 保持独立 spawn 的 idle 父及 fork 的真实父。
- [ ] **接入公共退出编排。** 公共入口先检查登记 init，调用 `kpanic()` 并保证不会继续。记录旧根值时持有任务的旧所有者引用。使用 IRQ-off 任务列表锁摘根和 files，锁外 IRQ-enabled 依次执行 `files_unpin()`、`mm_put()`、finish、`itimer_task_exit()`，在公开僵尸前关 IRQ。x86_64 保留 IST pivot 与 kthread 委托，aarch64 在调用编排前保留 runtime probe 和 `exec_retire_a64_on_exit_lock()`，保持 catalog 直接出口与异常状态。aarch64 后端在锁内将 owner 与 `thread->user_task` 解绑，恢复 kernel TTBR0、清 VM/TLS；finish 只释放已移交外壳和记录既有统计。x86_64 的 finish 空操作，移除旧的独立 mm 摘除入口。保留生命周期 2 的三个退休事件。将公共 TU 加入 aarch64 源码白名单和 `SCHED_COMMON_COMPILE_TUS`。
- [ ] **在真实 core 接入发布和通知。** 发布按 spec §3 分类，在锁内转移 child 和决定回收者；用 acquire 读离栈条件。采用静态 `notify_wait_parent_locked(task_t *parent)`，用户父 SIGCHLD 与 `blocker_wake_locked()` 在 rq 锁外完成。切换尾在 release `on_cpu = 0` 后仍持任务表锁时通知实际父；保留 migration 探针在实际 release 之后、rq 锁释放之前执行，非自回收任务仍受 rq 锁（可等待僵尸还有任务表锁）保护，探针保留 `on_cpu == 0` 的真实观测。自回收路径跳过该探针。退出者锁外释放局部链，永久 schedule 离开，回落走 halt。去掉无生产调用者的旧三条入口 `task_signal_parent()`、`task_wake_parent()`、`task_exit_zombie()` 后，将宿主旧入口覆盖迁到真实发布与切换尾，并更新预包含夹具声明。wait 在此任务同时排除非标记的 idle 子任务，且拒绝 idle 的阻塞调用。
- [ ] **确认通过并提交。** 重跑上述宿主命令和 `make PROFILE=aarch64-clang test-static CASE=sched-common-compile`。要求 waitable、直接同步释放、尾部自回收及无任务指针越过离栈交接均通过。同步修订匹配旧函数名的源码审计与夹具，按测试规范运行 `make regen-test-catalog`（仅当元数据或链接组改变生成物时需要提交生成物）。提交主题 `sched: unify process exit and orphan adoption`。

## 任务 2 · 共用 wait 就绪谓词与错误顺序

**文件**　`kernel/sched/wait.c`、`hosttests/cases/test_waitpid.c`。保留 `kernel/syscall/sys_native.c` 的 status 地址预检。

**接口**　`int64_t do_waitpid(int64_t pid, int *user_status, int options)` 保持入口。内部 `static bool waitpid_matches(task_t *waiter, task_t *child, int64_t pid)`、`static bool waitpid_is_ready(task_t *child)` 在持任务表锁时使用。

- [ ] **建立回归。** 在 `test_waitpid.c` 加晚期 `copy_to_user_ft()` 返回 `-EFAULT` 的测试，assert 返回 `-EFAULT`、释放一次、再次调用为 `-ECHILD`。保持已有 preflight `-EFAULT/-ENOMEM` 优先和可重试断言。另覆盖 any-child 时第一个匹配任务已是 Z 但在 CPU 上、第二个已离栈，断言先返回第二个 PID。当信号导致 blocker 返回 `-EINTR` 时，让子任务在重扫前离栈，断言返回 PID；无就绪子任务则返回 `-EINTR`。覆盖 NULL 状态、idle 非标记过滤和阻塞 `-EINVAL`。
- [ ] **验证基线。** 运行 `make -C hosttests test-waitpid`。以上兼容性断言允许已在原路径通过；记录基线，并检查当前摘链和存在性为两个独立的 task-list 窗口。
- [ ] **实现一次锁内扫描。** 过滤 parent、正 PID 或 `-1`、idle 标记。记录 `exists`，继续扫描至首个就绪子任务。就绪判定为 `TASK_ZOMBIE` 加 acquire 的 `on_cpu == 0`。阻塞回调复用匹配和就绪谓词。保持处理顺序为已选子任务 → 已中断 → 无匹配 → WNOHANG → blocker。选择时复制 PID/状态并摘链，锁外写回，再直接释放。返回之前不再解引用 child。保留 migration wait status hook 与原有返回优先级。
- [ ] **确认通过并提交。** 运行 `make -C hosttests test-waitpid`，所有用例通过，提交主题 `sched: share waitpid matching and readiness checks`。

## 任务 3 · 双架构产品 QEMU 退出 ABI 和孤儿接管

**文件**　`user/systest/{test_proc.c,systest.c,systest.h}`、`qemutests/aarch64_systest.py`。

**接口**　`void test_exit_waitpid(void);`（ID `exit_waitpid`），保留并增强 `test_orphan_reparent(void)`（ID `orphan_reparent`）。

- [ ] **添加状态与重复等待用例。** 子进程从有期限的 go 管道读取后 `_exit(42)`。父先断言 `waitpid(pid, &status, WNOHANG) == 0`，发送 go 后检查 PID 和 `WIFEXITED/WEXITSTATUS == 42`。再次等待返回 `-1/ECHILD`。第二个孩子在握手后由父发送 `SIGKILL`，检查 `WIFSIGNALED/WTERMSIG == SIGKILL` 和重复等待。可轮询 `WNOHANG` 直到 deadline；阻塞能力由现有 systest 和宿主 blocker 回归覆盖。
- [ ] **确定父先退出的测试顺序。** 原测试父同中间父交换孙 PID；孙保持存活，在另一条 go 管道等待。祖辈先等待中间父的编码状态并核对成功，再打开孙 status 验证 `PPid:\t1`，且对孙调用 `waitpid` 返回 `-1/ECHILD`。写 go 后轮询重新打开该 status，唯有 `ENOENT` 算回收完成。关闭所有进程的未用端点。管道读取用带截止时间的 poll，错误路径关闭 go 端让孙退出并有界回收可等待的直接孩子，必要时发 SIGKILL。
- [ ] **接入 runner。** 在共享 systest 表登记 `exit_waitpid`，使 aarch64 产品 runner 除套件成功和原有 exec 检查外，还要求 `[TEST] PASS exit_waitpid`、`[TEST] PASS orphan_reparent`。x86_64 通过标准 systest 串口结果核对相同两行。
- [ ] **验证并提交。** 从顶层运行 `make OS01_SYSTEST=1 test-syscall`、`make PROFILE=aarch64-clang test-aarch64 MODE=systest SMP=2`，检查两个用例均 PASS。保留 `fork_exec_waitpid` 与 `exec_replace` 回归。使用提交主题 `systest: verify exit status and init adoption on both architectures`。

## 任务 4 · 两核并发快照与最后一次释放

**文件**　`kernel/selftest/test_exec_retire.c`、`kernel/include/selftest/exec.h`、新增 `kernel/selftest/fixtures/aarch64_exit_retire.S`，在 `kernel/Makefile` 复用 waitpid ELF 的链接脚本与二进制嵌入规则、`kernel/sched/{exit,wait,kthread,core}.c`、`qemutests/{aarch64_el0_selftest,test_aarch64_el0_selftest}.py`。

**接口**　复用 `exec_retire_test_record(task_t *, enum exec_retire_event, uintptr_t, uintptr_t)`；新增仅自测有效的 `void exec_retire_test_after_detach(task_t *tsk);`、`void exec_retire_test_before_wait(task_t *waiter, int64_t pid);`、`void exec_retire_test_task_freed(int64_t pid, uint64_t birth_id);`。普通构建为空内联。任务释放事件的身份从摘链后的 wait 销毁路径在 free 之前缓存，实际释放完成后只传值。

- [ ] **在现有 `exec_retire` 用例上安排受控退出。** x86_64 复用 `spin --exec-retire-probe exit` VFS ready/go 并以 BSP idle 为 waiter。保留单核的原退出退休子用例，用默认选核参数 -1。两核或更多时在同一 `exec_retire` 用例中强制执行下述 SMP 断言，通过 `x86_spawn_waitable_selftest(..., 1)` 在发布前绑定 CPU1。现有 exec 子用例在两种配置均运行。aarch64 在专用 catalog 中令 CPU1 上的 EL0 父 fork 目标子任务，子退出 42，父按子 PID 调用原生 waitpid 并检查返回状态。新增独立于现有 exec catalog 的退出观测状态。发布父前以专用且唯一的 comm 武装，退出入口在短暂的任务表锁窗口按当前任务与实父的 comm、父子链接识别真实子任务并捕获 PID/birth_id，解锁后由 `exec_retire_a64_on_exit_lock()` 暂停。父可能先进入 wait，`exec_retire_test_before_wait()` 在锁内通过唯一父 comm 和正 PID 查找其直属子、核对并使用同一个身份槽，随后在锁外等待；观察放行后仍运行真实 wait。保持父自身退出不命中。EL0 父用 `aarch64_user_task_spawn_on_cpu(..., 1)`。fork 不继承父亲和掩码，在 `arch_fork_pick_cpu()` 完成现有可用核选择后调用仅对已武装的目录父进程生效的自测选择器 `int exec_retire_test_fork_cpu(task_t *parent, cpumask_t *allowed, int selected)`。命中时要求原 allowed 包含 CPU1，将掩码缩为 CPU1 并返回 1。其他路径沿用 selected 和原掩码。探针核对退出 CPU 编号。观察者在 CPU0，先记录 PID/出生 ID/名字，持有真实 `task_mm_get_by_pid()` 引用并保存旧根；再 release/acquire 放行退出。
- [ ] **强制 aarch64 中途切换。** `exec_retire_test_after_detach()` 放在摘除窗口结束、开启 IRQ 后、退还所有者及释放 owner 前。为 CPU1 预置固定 CPU 的内核辅助线程；目标先发布当前摘除轮次，再在此钩子有界让出。辅助线程只有在 CPU1 看到该轮次后才确认该轮次，避免将摘除前的一次调度误当作切换证据。收到匹配确认且目标恢复后记录硬件 TTBR0 与 TPIDR_EL0/TPIDRRO_EL0，断言内核根与 0。健康路径和失败清理都允许两端离开同步点。探针等待不持任务表锁、rq 锁或 VM 锁。在 aarch64 wait 探针中保存入口 IRQ 状态、临时开 IRQ 后有界让出，结束时恢复。
- [ ] **读取真实快照并断言销毁顺序。** 对同一目标，用带 `PROCFS_ENCODE` 的测试 node 和堆上 `file_t` 调用真实 `procfs_open_file/read_file/release_file`，使独立的 EL0 镜像无需挂载 VFS，且两架构共用 snapshot producer。留存退出前非空的 maps 快照。等待 `EXIT_SWITCH`、`OWNER_PUT` 和锁内 acquire 观察 `on_cpu == 0`，再打开新 status/maps，要求 `State:\tZ`、原 PID/BirthId/Name、新 maps 长度 0，旧 maps 仍给出原始快照。检查 `task_mm_get_by_pid(pid) == NULL`。放行真实 waiter（x86_64 使用 NULL status，由锁内复制取得真实 `exit_code`），等待与目标身份匹配的实际任务释放事件恰一次，再次打开 status 返回 `-ENOENT`。最终根释放计数在归还观察者 mm 之前为 0，`mm_put()` 返回后为 1。验证根切换事件活动根与旧根不同，x86_64 在切换记录点同时核对 saved CR3。所有同步用独立超时和 release/acquire，失败释放 snapshot、mm 引用和同步门。
- [ ] **验证 runner 失败路径和通过路径。** 将 `aarch64_user_waitpid` 纳入 `qemutests/aarch64_el0_selftest.py` 的 `REQUIRED_CASES`，保留 `exec_retire`；运行 `python3 -m unittest qemutests.test_aarch64_el0_selftest`，覆盖缺失/失败和完整 PASS。分别运行下列命令。

```sh
make KERNEL_SELFTEST=1 KERNEL_SELFTEST_SMP=1 test-kernel-selftest
make KERNEL_SELFTEST=1 KERNEL_SELFTEST_SMP=2 test-kernel-selftest
make PROFILE=aarch64-clang test-aarch64 MODE=el0-selftest
make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=migration
make test-host
make PROFILE=x86_64-clang test-static
make PROFILE=aarch64-clang test-aarch64-audit
make PROFILE=aarch64-clang test-static CASE=sched-common-compile
```

- [ ] **核对证据并提交。** 两架构 `exec_retire`、aarch64 `aarch64_user_waitpid` 与 x86_64 `kthread_self_reap` 都须独立 PASS，宿主和静态检查退出码为 0。任务 3 的产品运行在最终提交上重跑。提交主题 `selftest: verify exit retirement and wait ownership on SMP`。
