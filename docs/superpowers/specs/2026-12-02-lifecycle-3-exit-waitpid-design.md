# 生命周期 3 · `exit` 与 `waitpid` 回收统一设计

> 2026-12-02 · [路线图](../../roadmap.md#p2-进程生命周期与用户-vm-统一) · 直接前置为[生命周期 2](2026-12-02-lifecycle-2-exec-replace-design.md)

## 1. 范围与设计选择

x86_64 已在独立退出路径中摘除用户根、向 PID 1 转移孤儿并发布僵尸。aarch64 通过 `task_publish_process_exit()` 原子发布，以 BSP idle 为孤儿归宿。两者共用 `do_waitpid()`、`task_finish_switch()` 和后续回收原语。生命周期 3 扩展已有的公共发布事务，将进程退出编排放到调度公共层。架构代码负责切换根、清除架构状态和保留既有入口观测。PID 1 在产品态接管孤儿，未启动 PID 1 的镜像沿用切换尾或同步回收。将根和任务内存全部移入 waitpid 会推迟资源释放，并把硬件仍使用旧根的判定交给另一 CPU，故沿用生命周期 2 的所有者引用移交。

进程 wait ABI、内核线程退出路径、进程身份格式和 VM 页粒度保持现有契约。aarch64 索引 SVC 与异常退出保留现有编码及统计，x86_64 原生、Linux ABI 和 fatal signal 继续传入已编码状态。

## 2. 地址空间摘除与退出编排

- 在公共调度层提供 `_Noreturn void sched_process_exit(uint64_t status)`，仅供当前 `PF_PROCESS` 使用。x86_64 保留汇编可调用的 `do_exit` 入口和最前面的 `PF_KTHREAD → kthread_exit()` 委托。aarch64 原生 SVC、fatal signal、同步异常和自测 SVC 汇合于同一公共入口，保留各入口现有的 VM 授权退出和测试探针语义。
- 公共入口检查已登记的产品 init；若当前为该任务，调用公共 panic，在任何资源摘除前终止。产品 boot-5 在 `spawn_user_task()` 成功并核验 PID 1 后、调度启动前，通过锁内 PID 查找登记 `user_init_task` / `user_init_pid`。去掉 x86_64 spawn 的首次调用推断。独立镜像即使有数值 PID 1，也只有显式登记后才获得此退出约束。登记保持到关机。
- 提供 `mm_t *arch_exit_detach_mm(task_t *tsk, void **arch_retired)`。由公共入口在 `task_list_lock`、IRQ 屏蔽的窗口内调用。回调切离硬件根和可重新安装的保存状态，清除 `tsk->mm`，返回旧用户 mm 的所有者引用，NULL / 静态 `init_mm` 返回 NULL。x86_64 在该窗口切换硬件及保存的 CR3。aarch64 恢复内核 TTBR0、撤销本地根发布、清空 owner 的 image、VM 授权和 TLS 状态并清除硬件 TLS。同一窗口清除 `tsk->thread->user_task`，使切换代码立即按内核任务处理，避免重装用户根或恢复用户 TLS。通过 `*arch_retired` 移交 owner 外壳，由 `void arch_exit_finish(task_t *tsk, void *arch_retired, uint64_t status)` 在锁外释放并记录退出统计。x86_64 返回空的 `arch_retired`，finish 无架构清理。
- 公共入口在同一锁窗口摘除 `files`。释放锁后在可开 IRQ 的进程上下文释放 FD 表所有者引用、调用 `mm_put()`、执行架构 finish，再执行 `itimer_task_exit()`。按现有架构入口要求保存 IRQ 状态，显式开启 IRQ 完成可阻塞清理，再关 IRQ 直到最终切换。锁内阶段无分配、阻塞或析构。保留 `EXIT_SWITCH`、`OWNER_PUT` 和真实析构的 `FINAL_RELEASE` 探针。旧 mm 的最后读者可以在退出后继续读取，也可以在 task 回收后才归还。析构回调只使用自己的 mm/后端载荷。
- 以上清理完成才发布退出。退出中的任务可短暂呈现原状态和空 mm。仍在任务表上、对外可见的 `Z` 一定已摘除 mm 和 files，且 `Pid`、`BirthId`、`Name` 仍可从新打开的 status 读取。新开的 maps 返回空快照，已打开的 snapshot FD 继续提供原内容。

## 3. 发布、孤儿接管与回收

1. 在 `task_list_lock → rq_lock` 顺序下扩展 `task_publish_process_exit()`。同一事务选择接管者、转移当前任务的子进程、决定自身最终回收归属，并发布已编码的 `exit_code` 与 `TASK_ZOMBIE`。自身的 `on_cpu` 在发布时仍为 1。只在锁内解析和访问 parent。等待者的锁内扫描观察到完整事务。释放锁前完成所有会访问已转移子任务的工作。
2. 活动的普通用户父进程保有 wait 权。产品态失去父进程的用户子任务，无论仍运行、已是离栈僵尸、还是正在最后切换，均在锁内接到已登记的 PID 1，保留在任务表。已经离栈的可回收孤儿在该事务内通过 SIGCHLD 通知 init 并检查 blocker，其他孤儿由自己的切换完成路径通知新父。父先退出后，原父的 wait 权和子任务的 PPid 一起变化。直接以 BSP idle 为父的独立 spawn 继续自回收。x86_64 现有需要 kernel wait 的两个自测驱动可显式 opt in，由永久驻留的 BSP idle 创建。发布与 wait 匹配均要求父为 BSP idle 且孩子有此标记。BSP idle 只轮询 `WNOHANG`，对该内部路径的阻塞调用返回 `-EINVAL`。fork 子进程清除标记。x86_64 普通内核 spawn 以 BSP idle 为父，避免任意内核创建者退出后留下悬空 parent，并沿用创建者的 pgrp/session 和 FD 继承。
3. 无已登记 init 时，孤儿统一接到 BSP idle。活子任务保留在任务表，退出时摘链并置 `PF_SELF_REAP`。已离栈的僵尸在发布事务中摘链并交给退出父的局部释放链，锁外调用 `sched_free_reaped_task()`。尚在切换的僵尸在同一事务中摘链和置 `PF_SELF_REAP`。此决定与 switch tail 在同一 `task_list_lock` 上互斥，后者读取标记并负责释放。没有 acquire 确认 `on_cpu == 0` 的任务只能由其切换尾释放。
4. 出栈后的公共 `task_finish_switch()` 发布 `on_cpu = 0`（release）。对仍可等待的僵尸，在仍持有任务表锁、已释放 rq 锁的窗口解析父进程，向用户父置 SIGCHLD 并检查 blocker。BSP idle 的轮询路径无需通知。等待条件与通知均由已可回收状态驱动，signal wake 保留现有 blocker 协议。对直接自回收者只使用切换前摘出的资源，发布之后不得通过旧 task 取值。僵尸发布后仅允许有界的局部释放链处理与最终 `schedule()`，无返回路径。PID 1 接管离栈僵尸时可能再次产生合并的 SIGCHLD。
5. `do_waitpid()` 在任务表锁下用同一次扫描确定匹配性与可回收性，阻塞回调使用同一就绪谓词。支持正 PID 和 `-1`。无匹配返回 `-ECHILD`，尚未就绪时 `WNOHANG` 返回 0，阻塞遇信号后最后检查一次可回收子任务，再按既有优先级返回 `-EINTR`。扫描只有在 `state == TASK_ZOMBIE` 且 acquire 观察 `on_cpu == 0` 时才可摘链并独占销毁权。先存 PID 和状态，锁外处理用户写回并调用 `sched_free_reaped_task()`，其中 task/stack 最后释放。入口指针预检失败时保留僵尸；已摘链后的实际写回失败仍完成释放并返回写回错误。重复 wait 返回 `-ECHILD`。wait 与 switch-tail 两个销毁路径各自保留既有资源观察器与内核线程统计含义。

## 4. 验收

- 宿主测试复用真实 wait、发布及切换尾，覆盖正常/信号编码透传、init 登记、接管有/无 PID 1、三种孤儿阶段、已就绪后通知、跨 CPU 竞态两种锁顺序、`WNOHANG`、`-EINTR`、状态预检及写回失败和重复回收。分别检查只摘链一次，以及线程、FPU、CPU mask、task/stack 的单次释放。
- 双架构产品 QEMU 使用同步管道确保祖辈先等待中间父退出，再允许仍存活的孙任务退出。分别检查父 wait 状态、孙任务 PPid 变为 1、祖辈对孙任务 wait 得 `ECHILD`、init 完成回收后重新打开 status 得 `ENOENT`。另覆盖父仍存活时的 `_exit(42)`、`SIGKILL`、`WNOHANG` 及重复 wait。检查新增用例实际运行且通过，使用有界握手。
- 双架构两核使用内核自测强制跨 CPU 的退出与读者交错。观察者先 pin 旧 mm，退出 CPU 记录已切离的活动根（x86_64 另查保存 CR3），等 owner put 和真实离栈后重新读取真实 procfs status 与 maps，并验证原身份、`Z`、空 maps。继续持有 mm 直到任务被真正 wait 回收，按 PID 与 birth_id 或预先捕获的分配标识观察一次任务释放，重新开 status 得 `ENOENT`。此时旧根析构仍为零，最后一次 mm put 后真实析构恰为一次。aarch64 目录夹具 fork 出待观察的子任务，实际用户父任务在锁外的有界自测同步点等待观察者确认 status/maps 后，再调用真实 waitpid。x86_64 由显式 kernel wait 的 BSP idle 观察者直接等待。aarch64 另外在摘除锁释放后、架构 finish 前强制退出任务切出并恢复，验证重新进入时活动根仍为内核根、用户 TLS 仍清零。保留无 PID 1 的 aarch64 EL0 waitpid 与 x86_64 kernel wait 自测。
- 使用 `make test-host` 和两架构静态门禁。x86_64 syscall E2E 用顶层 `make OS01_SYSTEST=1 test-syscall`，另建 `make KERNEL_SELFTEST=1 KERNEL_SELFTEST_SMP=2 test-kernel-selftest`。aarch64 产品用 `make PROFILE=aarch64-clang test-aarch64 MODE=systest SMP=2`，EL0 自测使用现有 `MODE=el0-selftest` runner。自测与 systest 分开构建，核对独立 PASS。
