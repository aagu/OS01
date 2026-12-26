# 调度器源码导读

对照[调度器](scheduler.md)和[多核启动](../smp/smp.md)阅读。先跟踪一次切换，再看任务如何进入和离开运行队列。

## 从中断返回到任务切换

1. 从 [core.c](../../kernel/sched/core.c) 的 `schedule()` 开始，观察运行队列锁、当前任务状态和下一任务的选择。
2. 在 [fair.c](../../kernel/sched/fair.c) 中跟踪 `update_curr()`、`enqueue_task()`、`dequeue_task()` 和 `pick_eevdf()`，对照虚拟运行时间和截止时间。
3. 回到 `schedule()`，跟踪 `switch_to()` 和 `task_finish_switch()`。比较 x86_64 和 AArch64 的返回路径，注意用户态和内核态的区别。

## 任务生命周期

- [fork.c](../../kernel/sched/fork.c) 的 `sched_fork()` 调用架构后端构造子地址空间，再发布子任务。读[写时复制](../memory/cow-mmap.md)时留意失败回滚。
- [exec.c](../../kernel/sched/exec.c) 的 `sched_exec()` 准备新映像并替换旧地址空间。
- [exit.c](../../kernel/sched/exit.c) 和 [wait.c](../../kernel/sched/wait.c) 分别处理退出和等待。跟踪父进程何时可以回收子进程。
- 在 [balance.c](../../kernel/sched/balance.c) 中查找 `sched_balance()`，结合 `task_wake()` 检查跨核唤醒、任务迁移和 `on_cpu` 的发布顺序。

## 自测问题

1. `pick_eevdf` 如何判断任务是否有资格运行？如何在候选任务中选择截止时间最早的一个？
2. zombie 为什么不能在 `exit()` 里直接 reap，而要等 parent waitpid / 异步 reaper？
3. `sched_balance` 在 `schedule()` 里哪个位置被调用？为什么不能在 pick 之后？
