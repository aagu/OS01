# VER-3 轻量级锁序检查器（mini-lockdep）与确定性并发测试 Implementation Plan

> **关联规范**：`docs/superpowers/specs/2026-12-18-ver3-mini-lockdep-deterministic-concurrency-design.md`（已通过独立评审 `APPROVE`）
>
> **基准**：`master` `17d0ecba`（2026-12-18）
>
> **提交策略**：按 7 个逻辑原子 Task 分步实现并分 commit 提交，每步均有独立可运行的编译/测试门禁。

## Global Constraints

1. **零结构体布局侵入**：`sizeof(spinlock_T)`、`sizeof(mutex_t)`、`sizeof(percpu_t) == 216`（`PERCPU_DATA_SIZE`）、`sizeof(aarch64_boot_percpu_t)` 与 `task_t` 在 `KERNEL_LOCKDEP=0` 和 `KERNEL_LOCKDEP=1` 下均保持**零改动**。

2. **非调试构建零开销**：`KERNEL_LOCKDEP=0`（默认）时 `kernel/sync/lockdep.c` 不参与编译，`CONC_SCHED_POINT()` 编译期消除，双架构默认 `kernel` 产物（`build/<profile>/kernel/kernel.elf`）经 `llvm-nm` 审计必须含 **0 个 `lockdep_*` 符号**。

3. **无堆分配、无递归死锁**：`lockdep.c` 全部状态使用静态 `.bss` 表，内部仅使用 `raw_spin_lock_irqsave` + 每上下文 `reentrant_guard`，绝不调用 `kmalloc` 或经 lockdep 包装的锁。

4. **双架构与目录隔离**：`KERNEL_LOCKDEP=1` 同时支持 `x86_64-clang` 与 `aarch64-clang`，遵循现有 profile 约定将内核构建产物隔离在 `build/<profile>/kernel/lockdep/`（或 `kernel/selftest-lockdep/`），镜像隔离在 `build/<profile>/image/lockdep/disk.img`，绝不覆盖默认的 `build/aarch64-clang/artifacts/kernel.elf` 或 `build/<profile>/image/disk.img`。

5. **测试目录与场景一致性**：所有新增 hosttest 必须带 `@os01-test` 元数据头、在 `config/test-scenarios.json` 登记 `owner: "host"` 场景，并执行 `make regen-test-catalog` 后通过 `make check-test-catalog check-scenarios`。

## Review Focus

* `lockdep_irq_enter()` / `lockdep_irq_exit()` 是否与 `lockdep_current_ctx()` 共用同一早期启动门控（`!num_cpus || !percpu_data[0].online` 且 `cpu < LOCKDEP_MAX_CPUS`），且不触碰 `kernel/intr/dispatch.c`。

* `g_inst_table` 删除是否严格使用 Knuth Algorithm R（无墓碑），`g_adj` 是否对跨类边统一忽略 `subclass` 以杜绝 `rq_lock(1) → X → rq_lock(0)` 漏环。

* `mutex_lock_interruptible()` 返回 `-EINTR` 时是否绝不向持锁栈压入条目；任务退出是否在 `exit.c`/`thread.c`/`kthread.c` 断言无残留锁，且同时覆盖 `sched_free_reaped_task()` 与 `task_switch_complete()`（`PF_SELF_REAP`）两处 `lockdep_task_free()` 槽位回收。

* 4 个子系统确定性并发测试是否真正编译生产内核 TU（而非模型重实现），同时开启 `CONFIG_KERNEL_LOCKDEP=1` + `OS01_CONC_TEST=1`，并在 `raw_spin_lock` 竞争路径通过 `det_sched_spin_yield()` 避免单线程忙等死锁。

## 文件与执行约定

* 工作分支：`feat/ver3-mini-lockdep-conc`（基于 `master` `17d0ecba`）。

* Make 调用统一显式指定 `TMPDIR=/tmp` 与 `PROFILE=x86_64-clang` / `PROFILE=aarch64-clang`；内核目标统一用 `kernel`，变体镜像目标统一用 `image`，定向宿主测试统一用 `test-host-case HOST_TEST_BINARIES="..."`。

* 禁止在未初始化 `thirdpart/` 子模块的工作区做 `git add -A`；所有 `git add` 仅列显式路径。

### Task 1: 拆分 `raw_spin_*`、单一来源 `lockdep_spin.h` 与补齐 `arch_irqs_disabled()`

**目标**：建立零开销锁包装层和跨架构 IRQ 状态查询接口，在不开启 `CONFIG_KERNEL_LOCKDEP` 时保持双架构与现有 hosttests 100% 等价。

**涉及文件**：

* 新增：`kernel/include/sync/lockdep.h`（接口声明 + `CONFIG_KERNEL_LOCKDEP` 关闭时的全空桩宏）

* 新增：`kernel/include/sync/lockdep_spin.h`（单一来源 `spin_*` / `spin_lock_nested` / `spin_lock_irqsave_nested` 包装）

* 修改：`kernel/include/arch/x86_64/spinlock.h`（重命名底层原语为 `raw_spin_*`，`raw_spin_lock_irqsave` 在 `OS01_HOST_TEST` 下直接调 `raw_spin_lock`；在 `#ifdef OS01_CONC_TEST` 下令 `raw_spin_lock()` 以 `while (!raw_spin_trylock(lock)) det_sched_spin_yield(lock);` 替代内联 `pause` 忙等循环；文件末尾 `#include <sync/lockdep_spin.h>`）

* 修改：`kernel/include/arch/aarch64/spinlock.h`（同上，末尾 `#include <sync/lockdep_spin.h>`）

* 修改：`kernel/include/arch/irq.h`（为 `__x86_64__` 新增 `arch_irqs_disabled()` 读取 `RFLAGS_IF`；为 `OS01_HOST_TEST` 新增条件钩子 `arch_irqs_disabled()`，未开启 `OS01_CONC_TEST` 时返回 0）

**验证命令**：

```
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt kernel
llvm-nm build/x86_64-clang/kernel/kernel.elf | grep lockdep && exit 1 || true
llvm-nm build/aarch64-clang/kernel/kernel.elf | grep lockdep && exit 1 || true

```

### Task 2: 实现 `kernel/sync/lockdep.c` 核心与 `test_lockdep` 负向/正向单测

**目标**：落地架构中立、零堆分配的 mini-lockdep 引擎，并在 hosttest 中 100% 确定性验证全部 5 类违约检测与边界条件。

**涉及文件**：

* 新增：`kernel/sync/lockdep.c`

  * 锁类表（`LOCKDEP_MAX_CLASSES = 256`）、位矩阵 `g_adj[256][4]`、边溯源表 `g_edges[1024]`；

  * 旁路实例表 `g_inst_table[LOCKDEP_INST_BUCKETS]`（默认 32768）+ Knuth Algorithm R 后向移位删除 `lockdep_destroy_lock()` + 区间快速路径 `lockdep_register_range()`；

  * 四级 `lockdep_current_ctx()` 门控（`!num_cpus || !percpu_data[0].online` → `g_boot_ctx[0]`；`g_irq_depth[cpu] > 0` → `g_irq_ctx[cpu]`；`!this_cpu()->scheduler_ok` → `g_boot_ctx[cpu]`；else `g_task_ctx[]`）及同门控的 `lockdep_irq_enter()` / `lockdep_irq_exit()`；

  * `lockdep_pre_acquire()` / `lockdep_post_acquire()` / `lockdep_release()` / `lockdep_check_may_sleep()` / `lockdep_assert_no_locks()` / `lockdep_task_free()`；

  * 单一 `class_id` 跨类 DAG 边 + 迭代 BFS 环检测 + 持锁栈 `subclass` 严格递增检查；

  * 可注册违约回调（hosttest 结构化断言）与内核 `[lockdep] VIOLATION` 输出（带 `reentrant_guard`）+ `lockdep_run_boot_selftest()`。

* 新增：`hosttests/cases/test_lockdep.c`（含 `@os01-test` 头，**省略 `link:` 字段**，由 `hosttests/mk/sched.mk` 手工维护 `.o`/`.elf` 规则以避免与 `mk/generated/test-link-rules.mk` 冲突；覆盖：2-node AB-BA、3-node A→B→C→A、`rq_lock(1)→X→rq_lock(0)` 跨类环、自死锁、合法与非法 subclass、持 spinlock 调 `mutex_lock` / `lockdep_check_may_sleep`、`-EINTR` 不压栈、未持锁解锁 / 重复解锁、非 LIFO 合法解锁、IRQ-unsafe vs IRQ-context 反转、Knuth Algorithm R 删除与地址复用、表满保护）

* 修改：`hosttests/mk/sched.mk`（新增 `test_lockdep` 手工编译与链接规则）

* 修改：`config/test-scenarios.json`（登记 `sync.lockdep.core` host-owned 场景）

* 重新生成目录：`make regen-test-catalog`（同步更新 `config/test-catalog.json`、`mk/generated/test-registry.mk`、`mk/generated/test-link-rules.mk`、`config/test-ci-schedule.json`）

**验证命令**：

```
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang regen-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_lockdep

```

### Task 3: 接入内核锁生命周期、IRQ 钩子、Nested 标注与 `KERNEL_LOCKDEP` 构建开关

**目标**：将 `mutex`、`wait_queue`、架构 IRQ 入口、任务退出/回收（含 `PF_SELF_REAP`）、`bcache` 区间登记、以及 3 处地址序双锁接入 mini-lockdep，并打通双架构 `KERNEL_LOCKDEP=1` 隔离构建与镜像打包。

**涉及文件**：

* 修改：`kernel/include/sync/mutex.h`、`kernel/sync/mutex.c`（`mutex_init` 宏登记类；`mutex_lock`/`mutex_lock_interruptible` 拆分 `lockdep_pre_acquire` + 成功时 `lockdep_post_acquire`，`-EINTR` 不压栈；`mutex_trylock` 仅成功时压栈；`mutex_unlock` 先 `lockdep_release`）

* 修改：`kernel/include/sync/wait.h`、`kernel/sync/wait.c`（`wait_queue_init` 改为调用点宏以区分各子系统 `wq->lock` 锁类；`wait_queue_sleep` 入口调 `lockdep_check_may_sleep()`）

* 修改：`kernel/block/bcache.c`（`bcache_init` 用 `lockdep_register_range()` 为各元数据 chunk 绑定统一 `b->data_lock` 锁类，避免占满哈希表）

* 修改：`kernel/sched/balance.c`（L213、L384 改为 `spin_lock_nested(hi, 1)`）

* 修改：`kernel/fs/unix_socket.c`（L1480 改为 `spin_lock_irqsave_nested(&second->state_lock, 1)`）

* 修改：`kernel/arch/x86_64/intr/dispatch.c`（`arch_intr_handle_irq()` 入口/出口 `lockdep_irq_enter/exit`）

* 修改：`kernel/arch/aarch64/intr/trap.c`（`el1_irq()` 与 `aarch64_el0_irq()` 入口/出口 `lockdep_irq_enter/exit`）

* 修改：`kernel/sched/exit.c`、`kernel/sched/thread.c`、`kernel/sched/kthread.c`（退出路径 `lockdep_assert_no_locks(current)`；两处槽位回收：`sched_free_reaped_task()` 中 `kfree(task)` 前调用 `lockdep_task_free(task)`，**以及** `task_switch_complete()` 中 `if (self_reap)` 分支 `kfree(stk)` 前调用 `lockdep_task_free(actual_prev)` 以杜绝 `PF_SELF_REAP` kthread 泄漏）

* 修改：`mk/project.mk`、`mk/profiles/x86_64-clang.mk`、`mk/profiles/aarch64-clang.mk`、`kernel/Makefile`（接入 `KERNEL_LOCKDEP ?= 0`、`OS01_SUBMAKE_ALLOWED`、可组合 `KERNEL_VARIANT` 后缀 `lockdep` / `selftest-lockdep`、产物隔离到 `build/<profile>/kernel/lockdep/`）

* 修改：`mk/components/kernel.mk`、`mk/components/image.mk`（使 `aarch64-clang` 下 `KERNEL_LOCKDEP=1` / `selftest-lockdep` 变体直接打包 `$(KERNEL_BUILD_DIR)/kernel.elf`，且不覆盖默认 `build/aarch64-clang/artifacts/kernel.elf`）

**验证命令**：

```
# 默认构建（KERNEL_LOCKDEP=0）零符号回归
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt kernel
llvm-nm build/x86_64-clang/kernel/kernel.elf | grep lockdep && exit 1 || true
llvm-nm build/aarch64-clang/kernel/kernel.elf | grep lockdep && exit 1 || true

# 调试构建（KERNEL_LOCKDEP=1）双架构编译通过且目录隔离
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 kernel
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt KERNEL_LOCKDEP=1 kernel
ls build/x86_64-clang/kernel/lockdep/kernel.elf build/aarch64-clang/kernel/lockdep/kernel.elf

```

### Task 4: 实现 `conc_point.h`、确定性协作调度器 `det_sched` 与 `det_conc_runtime.h`

**目标**：建立单线程 `ucontext_t` 确定性并发执行引擎（支持脚本抢占、有界抢占 DFS、可复现随机种子与死锁/丢唤醒检测），并与 `lockdep.c` 无缝集成。

**涉及文件**：

* 新增：`kernel/include/sync/conc_point.h`（`CONC_SCHED_POINT(tag)` 编译期桩）

* 新增：`hosttests/mock/det_sched.h`、`hosttests/mock/det_sched.c`

  * 最多 8 个 16 字节对齐 64 KiB 栈的 `ucontext_t` 协程；

  * `det_sched_run_script()` / `det_sched_run_dfs(max_switches)` / `det_sched_run_random(seed, iters)`；

  * `det_sched_spin_yield(lock)`、`det_sched_sleep()`、`det_sched_wake(task)`、`det_sched_tick_timers()`；

  * 自动检测 `DET_ERR_DEADLOCK`、`DET_ERR_LOST_WAKEUP`、`DET_ERR_LOCKDEP_VIOLATION` 并打印可重放轨迹与种子。

* 新增：`hosttests/mock/det_conc_runtime.h`（统一 `OS01_HOST_TEST` + `CONFIG_KERNEL_LOCKDEP=1` + `OS01_CONC_TEST=1` 运行时，不抢占 `<arch/spinlock.h>`，提供 `det_sched_spin_yield()` 声明并路由 `arch_local_irq_*`、`arch_irqs_disabled`、`current`、`schedule`、`task_wake`、`lockdep_current_ctx`）

* 修改：`kernel/sync/mutex.c`、`kernel/sync/wait.c`、`kernel/sync/futex.c`、`kernel/block/bcache.c`、`kernel/fs/unix_socket.c`（按设计规范 §3.1 植入最小 `CONC_SCHED_POINT(...)`）

**验证命令**：

```
# 验证生产内核编译不受 conc_point.h 影响（OS01_CONC_TEST 未定义）
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt kernel

```

### Task 5: 编写生产 TU 确定性并发回归套件（`mutex`/`futex`、`bcache`、`unix_socket`、`sched`）

**目标**：按子系统分拆 4 个独立宿主二进制，把真实生产内核 TU 与 `det_sched` + `lockdep` 联动，覆盖正向交错回归与负向丢唤醒验证。

**涉及文件**：

* 新增：`hosttests/mock/conc_futex_stubs.c`（`arch_user_va_to_phys`、`Phy_To_Virt`、`syscall_check_user_range`、`uaccess_addr_is_user`、带模拟 `timer_lock` 的 `init_timer`/`add_timer`/`del_timer_sync`）

* 新增（均含 `@os01-test` 头，**省略 `link:` 字段**，由 `hosttests/mk/sched.mk` 手工维护 `.o`/`.elf` 规则）：

  * `hosttests/cases/test_conc_mutex_futex.c`（生产 `mutex.c` + `wait.c` + `futex.c`；覆盖 `mutex` 丢唤醒窗口 DFS + 随机、`-EINTR` 取消不吞唤醒、`futex` wait/wake/timeout 交错与 `timer_lock` vs `bucket->lock` 锁序；含 1 个负向探针证明若跳过 recheck 会 100% 触发 `DET_ERR_LOST_WAKEUP`）

  * `hosttests/cases/test_conc_bcache.c`（生产 `bcache.c` + `wait.c`；覆盖双协程争用同一 LBA 的 `BC_BUSY` fill/wait/wake 交错与 `g_bcache_lock`/`data_lock` 锁序）

  * `hosttests/cases/test_conc_unix_socket.c`（生产 `unix_socket.c` + `wait.c`；覆盖 `bind`/`connect` 双 `state_lock` 嵌套、收发与关闭 `send_open`/`recv_open` 唤醒交错、验证 `state_lock` 与 `d->lock` 无非法嵌套）

  * `hosttests/cases/test_conc_sched.c`（双核对称地址序 `rq_lock(0)→rq_lock(1)` 竞争与 `task_list_lock → rq_lock` 锁序）

* 修改：`hosttests/mk/sched.mk`（注册上述 4 个子系统并发测试目标，独立编译各自生产 TU + `lockdep.o` + `det_sched.o`）

* 修改：`config/test-scenarios.json`（为 4 个二进制分别登记 `owner: "host"` 场景 ID：`sync.conc.mutex_futex`、`fs.conc.bcache`、`ipc.conc.unix_socket`、`sched.conc.rq_balance`）

* 重新生成目录：`make regen-test-catalog`

**验证命令**：

```
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang regen-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
  HOST_TEST_BINARIES="test_lockdep test_conc_mutex_futex test_conc_bcache test_conc_unix_socket test_conc_sched"
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4

```

### Task 6: 双架构 `KERNEL_LOCKDEP=1` QEMU 启动冒烟验收与隐性违约清零

**目标**：在真实 QEMU（`x86_64` 与 `aarch64` SMP=2）上运行 `KERNEL_LOCKDEP=1` 变体镜像，验证冷启动及内核自检 0 `[lockdep] VIOLATION`；若暴露任何真实内核锁序问题或遗漏的合法 `subclass` 标注，在此步闭环修复并补齐对应单测。

**涉及文件**：

* 修改：`kernel/arch/x86_64/smp/boot.c`（在 `arch_post_smp_selftest()` 中调用 `lockdep_run_boot_selftest()`，仅 `#ifdef CONFIG_KERNEL_LOCKDEP`）

* 修改：`kernel/arch/aarch64/boot/main.c`（在 post-SMP 自测入口对应位置调用 `lockdep_run_boot_selftest()`，仅 `#ifdef CONFIG_KERNEL_LOCKDEP`）

* 按实测结果修订可能暴露的内核锁序/标注点（如有）。

**验证命令**：

```
# x86_64 KERNEL_LOCKDEP=1 变体镜像与 QEMU 冒烟（SMP=2）
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 image
# 使用 build/x86_64-clang/image/lockdep/disk.img 启动 headless QEMU (SMP=2)，断言串口含 [lockdep] boot_violations=0 且无 VIOLATION

# aarch64 KERNEL_LOCKDEP=1 变体镜像与 QEMU 冒烟（SMP=2）
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt KERNEL_LOCKDEP=1 image
# 使用 build/aarch64-clang/image/lockdep/disk.img 启动 headless QEMU aarch64 (SMP=2)，断言串口含 [lockdep] boot_violations=0 且无 VIOLATION

```

### Task 7: 文档收口与路线图闭环

**目标**：按 OS01 文档治理规范更新路线图、变更日志与测试文档。

**涉及文件**：

* 修改：`docs/roadmap.md`（将 `VER-3` 从主线 A 待办表移入「近期闭环索引」，更新阶段二状态）

* 修改：`docs/changelog.md`（追加 `VER-3` 闭环记录：做了什么 / 关键结论 / 验证证据）

* 修改：`docs/testing/testing-policy.md` 与 `docs/build/build.md`（登记 `KERNEL_LOCKDEP=1` 构建开关与 5 个新增并发 hosttest 套件）

## 验收矩阵

| 门禁项 | 命令 / 证据 | 通过标准 | 
| ----- | ----- | ----- | 
| 锁序检查器单测 | `test-host-case HOST_TEST_BINARIES=test_lockdep` | 全部正/负向用例 PASS（< 0.2 s） | 
| 生产 TU 确定性并发回归 | `test-host-case HOST_TEST_BINARIES="test_conc_mutex_futex test_conc_bcache test_conc_unix_socket test_conc_sched"` | DFS + 200 轮随机全绿、负向丢唤醒探针 100% 捕获（总计 < 3.0 s） | 
| 全量宿主回归 + 目录与场景审计 | `make PROFILE=x86_64-clang check-test-catalog check-scenarios test-host HOST_TEST_JOBS=4` | 0 回归，目录与场景元数据一致 | 
| 非调试构建零开销审计 | `KERNEL_LOCKDEP=0` 双架构 `llvm-nm` + `_Static_assert` | 0 个 `lockdep_*` 符号，`sizeof(percpu_t) == 216` | 
| 双架构调试构建与 QEMU 冒烟 | `KERNEL_LOCKDEP=1 image`（`x86_64` + `aarch64` SMP=2） | 启动完成，`[lockdep] boot_violations=0`，0 违约 | 
