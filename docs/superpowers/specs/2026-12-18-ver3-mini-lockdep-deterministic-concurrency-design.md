# VER-3 设计规范：轻量级锁序检查器（mini-lockdep）与确定性并发测试

> **主线**：主线 A（可验证双架构参考内核）· `VER-3`  
> **基准**：`master` `17d0ecba`（2026-12-18，`VER-2` 已闭环）  
> **目标架构**：架构中立核心，同步覆盖 `x86_64-clang` 与 `aarch64-clang`（调试构建）以及宿主 `hosttests`

---

## 1. 背景与目标

### 1.1 现状问题与并发验证缺口

OS01 当前已具备双架构 SMP 多线程（`VER-1`）、`bcache` + `ext2` 崩溃一致性加固（`VER-2`）、`kqueue`/`kevent`（`WB-1`）、`AF_UNIX` 流式 IPC 与 `futex`，但并发正确性的静态与动态验证仍存在两处结构性空白：

1. **锁序契约缺乏机械检查**：虽然 `ARCH6`（`FS mutex → mount->active_lock / bcache_lock / data_lock`）、调度器（`task_list_lock → rq_lock`、`balance.c` 按地址序双锁 `rq_lock`）、`unix_socket`（`g_unix_bind_lock → u->state_lock`、`connect()` 按地址序双锁 `state_lock`、`d->lock → wq->lock → rq_lock`，且 `state_lock` 与 `d->lock` 严格正交不得互嵌）与 `futex`（`bucket->lock → rq_lock`，且 `del_timer_sync` 必须在 `bucket->lock` 之外）均有书面契约，但全树尚无运行期锁序检查器，任何新代码引入 AB-BA 环路、自死锁或在持有 `spinlock_T` 时调用可睡眠 `mutex_lock()` 都只能在偶发 SMP 卡死时才暴露。
2. **SMP 丢唤醒与竞态难以确定性复现**：目前仅有 `hosttests/cases/test_mutex_handshake.c` 通过手工 `--wrap=wait_queue_arm` + `setjmp`/`longjmp` 覆盖单点握手窗口；`bcache`、`unix_socket`、`futex`、`wait_queue` 与调度器热路径缺乏统一的**可控调度点注入**与**确定性多上下文交错探索器**，无法在单核 hosttest 中 100% 稳定复现跨核竞态与丢唤醒。

### 1.2 设计目标

1. **轻量级锁序检查器（`mini-lockdep`）**：
   - 在 `KERNEL_LOCKDEP=1`（内核调试构建，双架构）与 `OS01_LOCKDEP=1`（hosttest）下，为 `spinlock_T` 与 `mutex_t`（以及可选 `rwlock_t`）建立**锁类依赖有向图（DAG）**。
   - 实时检测五类并发违约：**AB-BA 锁序反转（有向环）**、**非递归锁重入/自死锁**、**持有 `spinlock_T` 时睡眠（`mutex_lock`/`schedule`）**、**未持锁解锁 / 重复解锁**、**IRQ 上下文安全反转（hardirq-unsafe → hardirq-safe）**。
   - **非调试构建零开销、零布局侵入**：`KERNEL_LOCKDEP=0`（默认构建）下不增加任何字段、分支或静态内存；**即使在 `KERNEL_LOCKDEP=1` 下也保持 `sizeof(spinlock_T)`、`sizeof(mutex_t)`、`sizeof(percpu_t) == 216` 与 `sizeof(aarch64_boot_percpu_t)` 零改动**，且兼容全部现有 `{ 1 }` / `{ .lock = 1L }` / `SPINLOCK_INIT` 静态初始化器。
2. **可控调度点注入与确定性并发测试框架（`conc_point` + `det_sched`）**：
   - 在生产内核 TU 关键竞态窗口植入零开销编译期桩 `CONC_SCHED_POINT(tag)`（仅 `OS01_CONC_TEST=1` 时激活）。
   - 在 `hosttests/mock/det_sched.{h,c}` 实现单线程确定性协作调度器（基于 POSIX `ucontext_t`），配合专用 `hosttests/mock/det_conc_runtime.h` 支持 **有界抢占穷举（Bounded-Switch DFS）**、**可复现随机种子（Seeded PRNG）** 与 **定向脚本抢占（Scripted Hook）**，内置**全阻塞活锁 / 丢唤醒检测器**，失败时输出可 100% 重放的调度轨迹与种子。
3. **热路径正向 + 负向回归门禁**：
   - 构造负向单测 100% 确定性捕获 AB-BA 反转、自死锁、持 spinlock 睡眠、解锁不匹配、IRQ 反转与注入式丢唤醒。
   - 构造按子系统隔离的正向确定性并发与锁序回归（`test_conc_mutex_futex`、`test_conc_bcache`、`test_conc_unix_socket`、`test_conc_sched`），覆盖 `bcache`、`unix_socket`、`futex`、`mutex`/`wait_queue` 与 `sched`（含 `balance.c` 同类双 `rq_lock` 嵌套），纳入 `test-host` 与 `check-test-catalog` 门禁。
   - 提供 `KERNEL_LOCKDEP=1` 双架构隔离构建变体与 QEMU 启动冒烟验收。

### 1.3 非目标（明确边界）

- 不复刻 Linux 完整 `lockdep` 的软中断（softirq）/ 多位掩码链缓存（`chain_key` 64-bit hash cache）或 `/proc/lockdep` 统计导出；保持纯 C、固定静态数组、零堆分配、< 800 LOC 核心实现。
- 不在默认生产镜像（`KERNEL_LOCKDEP=0`）中启用任何检查逻辑。
- 不把 `det_sched` 引入真实内核二进制；`det_sched` 仅用于 `hosttests` 确定性并发验证。
- 不在首期改造第三方子模块（lwIP / mbedTLS / BusyBox）内部锁。

---

## 2. 轻量级锁序检查器（`mini-lockdep`）架构

### 2.1 零结构体布局侵入设计（Address-Keyed Registry + Callsite Class Key）

OS01 中 `percpu_t` 嵌入 `spinlock_T rq_lock` 并通过 `_Static_assert(sizeof(percpu_t) == PERCPU_DATA_SIZE)`（`216` 字节）与 `aarch64` 汇编步长强绑定，`aarch64_boot_percpu_t` 同样存在严格尺寸断言，且 `kernel/block/blockdev.c`、`kernel/fs/unix_socket.c`、`kernel/sched/core.c` 等多处采用 `{ 1 }` / `{ .lock = 1L }` 静态初始化。因此 `mini-lockdep` 采用**外置旁路表（Side-Table）**而非侵入锁结构体：

1. **锁类键（`lockdep_class_key_t`）**：
   ```c
   typedef enum {
       LOCKDEP_KIND_SPIN   = 0,
       LOCKDEP_KIND_MUTEX  = 1,
       LOCKDEP_KIND_RWLOCK = 2,
   } lockdep_kind_t;

   typedef struct lockdep_class_key {
       const char    *name;      /* 例如 "&b->data_lock" 或 "rq_lock" */
       const char    *file;      /* __FILE__ */
       uint32_t       line;      /* __LINE__ */
       uint16_t       class_id;  /* 0 = 未注册，1..LOCKDEP_MAX_CLASSES-1 */
       uint8_t        kind;      /* lockdep_kind_t */
       uint8_t        reserved;
   } lockdep_class_key_t;
   ```
2. **自动按初始化调用点归类（零侵入归并同类动态锁）**：
   - 在 `CONFIG_KERNEL_LOCKDEP` 开启时，`spin_init(lock)`、`mutex_init(m)`、`wait_queue_init(wq)` 通过宏包装自动为每个初始化调用点生成一个静态 `lockdep_class_key_t` 并绑定 `(uintptr_t)lock → class_id`：
     - `bcache.c:175` 的 16,384 个 `b->data_lock` 自动归入同一个类 `b->data_lock`；
     - `unix_socket.c:120` 的全部 `u->state_lock` 归入同一个类；
     - `futex.c:37` 的 64 个 `futex_buckets[i].lock` 归入同一个类；
     - `wait_queue_init(wq)` 定义为宏（在调用者处展开），使 `g_bcache_wq.lock`、`unix_socket` 的 `wq->lock`、`mutex->wq.lock` 按调用点自动区分，避免不同子系统的 `wait_queue_t` 产生假阳性环路。
   - 对未调用 `spin_init()` 的静态锁（如 `task_list_lock`、`g_unix_bind_lock`、`g_registry_lock`、`display_state_lock`）：首次加锁时旁路表未命中，自动以 `(uintptr_t)lock` 本身作为静态全局键惰性注册为一个唯一锁类，并记录首次加锁点 `(#lock, __FILE__, __LINE__)`。
3. **旁路实例哈希表规模、地址复用与 Knuth Algorithm R 删除**：
   - 全树现有 81 处 `spin_init()`、16 处 `mutex_init()`、19 处 `wait_queue_init()` 与 59 处静态 `spinlock_T` 声明（总计 ~150+ 潜在锁类），因此设置 **`LOCKDEP_MAX_CLASSES = 256`**（位矩阵 `g_adj[256][4]` 仅占 **8 KiB** `.bss`）。
   - `kernel/include/block/bcache.h:16` 在内核与 hosttest 中均无条件定义 `BCACHE_BUFS = 16384`，因此开放寻址实例表 `g_inst_table[LOCKDEP_INST_BUCKETS]` **默认统一配置 `LOCKDEP_INST_BUCKETS = 32768`**（每项 16 字节，共 512 KiB `.bss`，负载因子 ~52%，无堆分配；单测若不初始化完整 `bcache` 也可通过宏缩容）。同时额外提供 `lockdep_register_range(base, len, &key)` 区间快速路径，供 `bcache` 元数据块按 chunk 登记（每个 chunk 仅占 1 个区间槽，0 哈希表槽占用，进一步避免 16,384 个 `data_lock` 拉高负载）。
   - **删除与地址复用**：动态对象释放后地址复用时，新对象的 `spin_init()` / `mutex_init()` 会直接覆盖 `(uintptr_t)lock` 的绑定；对象销毁前可调用 `lockdep_destroy_lock(const void *lock)` 断言该锁未被任何上下文持有并从哈希表移除。删除采用 **Knuth Algorithm R（后向移位删除 / backward-shift deletion）**——不产生墓碑（tombstone），既保证线性探测链不断裂，又避免 `unix_sock` / `file_t` / `mm_t` 反复分配释放导致墓碑耗尽表空间。若表满则置 `g_lockdep_overflow = 1` 并告警，绝不越界或死循环。

### 2.2 同类嵌套与 Subclass 契约（`spin_lock_nested`）

OS01 中有两处明确的同类地址序双锁场景：
1. `kernel/sched/balance.c`（L201、L375）：按地址升序同时持有两把 `percpu_t.rq_lock`（`lo` 与 `hi`，`lo != hi`）。
2. `kernel/fs/unix_socket.c`（L1479–1480）：`connect()` 按地址升序同时持有两把 `u->state_lock`（`first->state_lock` 与 `second->state_lock`）。

**强制 DAG 建模契约（消除子图漏环）**：
- 新增标准 `subclass`（`0..LOCKDEP_MAX_SUBCLASS - 1`，`LOCKDEP_MAX_SUBCLASS = 4`）：
  - 普通 `spin_lock(l)` / `spin_lock_irqsave(l)` 默认 `subclass = 0`；
  - 新增 `spin_lock_nested(lock, subclass)` 与 `spin_lock_irqsave_nested(lock, subclass)`（`CONFIG_KERNEL_LOCKDEP` 关闭时直接展开为普通加锁，零开销）。
- **单一 `class_id` DAG 节点规则**：所有跨类依赖边（`u != v`）**一律以 `class_id` 为图节点（忽略 `subclass`）**存入 `g_adj[256][4]`；同类嵌套合法性（`u == v`）**严格在当前上下文持锁栈上判定**：必须同时满足 `e.lock_ptr != lock`（非同实例重入）且 `e.subclass < new_subclass`（严格递增）。
  - 这样即使发生非 LIFO 释放（例如持 `rq_lock(0)` → `rq_lock(1)` → 释放 `rq_lock(0)` → 持 `X`，后续另一路径持 `X` → `rq_lock(0)`），由于 `rq_lock(1)` 与 `rq_lock(0)` 在 DAG 中共享同一个 `rq_lock` 节点，环路 `rq_lock → X → rq_lock` **100% 可被捕获**，绝不漏报。
- 生产代码迁移清单（共 3 处）：
  - `kernel/sched/balance.c:213`：`spin_lock_nested(hi, 1)`
  - `kernel/sched/balance.c:384`：`spin_lock_nested(hi, 1)`
  - `kernel/fs/unix_socket.c:1480`：`spin_lock_irqsave_nested(&second->state_lock, 1)`

### 2.3 执行上下文持锁栈、早期启动门控与任务退出生命周期

`spinlock_T` 绑定在当前 CPU（不可抢占），而 `mutex_t` 持有期间任务可能睡眠并在另一 CPU 唤醒解锁。因此持锁栈必须区分**早期启动上下文**、**硬中断上下文**与**任务上下文**：

```c
#define LOCKDEP_MAX_DEPTH   16
#define LOCKDEP_MAX_CLASSES 256
#define LOCKDEP_MAX_CPUS    64
#define LOCKDEP_MAX_TASKS   256

typedef struct lockdep_held_entry {
    const void *lock_ptr;
    const char *file;
    uint32_t    line;
    uint16_t    class_id;
    uint8_t     subclass;
    uint8_t     kind;        /* SPIN / MUTEX / RWLOCK */
    uint8_t     irq_saved;   /* 1 = 加锁时本地 IRQ 已关 */
} lockdep_held_entry_t;

typedef struct lockdep_ctx {
    uint64_t             ctx_key;   /* hosttest: fiber_id; kernel: (uintptr_t)task_t 或 boot/irq slot */
    uint8_t              depth;
    uint8_t              spin_depth;/* 当前持有的 spinlock_T 数量，用于检测持自旋锁睡眠 */
    uint8_t              in_use;
    uint8_t              reentrant_guard; /* 防范违约诊断输出期间二次重入 */
    lockdep_held_entry_t stack[LOCKDEP_MAX_DEPTH];
} lockdep_ctx_t;
```

- **内核 `lockdep_current_ctx()` 精确四级门控**（严格匹配 OS01 启动与 `current` 语义：`current` 通过 `SP & ~(STACK_SIZE - 1)` 计算永不为 `NULL`，且 `x86_64` 在 `percpu_install_gs(0)` 前访问 `this_cpu()` 会触发 `#GP`）：
  1. `if (!num_cpus || !percpu_data[0].online)`：BSP 极早期启动（GS/TPIDR 尚未就绪），返回 `g_boot_ctx[0]`；
  2. 取 `uint32_t cpu = this_cpu()->cpu_id;`（若 `cpu >= LOCKDEP_MAX_CPUS`，安全降级返回 `NULL` 并置溢出标志）；
  3. `if (g_irq_depth[cpu] > 0)`：硬中断上下文，返回 `g_irq_ctx[cpu]`（与被中断任务的持锁栈隔离）；
  4. `if (!this_cpu()->scheduler_ok)`：BSP/AP 启动期（在启动栈上，尚未切入有效 `task_union` 栈，AP 启动并发获取 `slab_lock` / `Pos.lock` 互不竞争），返回 `g_boot_ctx[cpu]`；
  5. 正常进程/内核线程上下文：按 `(uintptr_t)current` 查静态任务上下文表 `g_task_ctx[LOCKDEP_MAX_TASKS]`（支持 `mutex_t` 跨核迁移，且 `task_t` 结构体零改动）。
- **硬中断深度钩子精确接线点**：
  - 严禁放入 `kernel/intr/dispatch.c`（`arch_intr_dispatch` 契约要求无状态、不访问 per-CPU）；
  - 接入架构中断分发外层（均已验证不会在返回前调用 `schedule()`）：
    - `kernel/arch/x86_64/intr/dispatch.c:arch_intr_handle_irq()` 入口/出口调用 `lockdep_irq_enter()` / `lockdep_irq_exit()`；
    - `kernel/arch/aarch64/intr/trap.c:el1_irq()` 与 `aarch64_el0_irq()`（紧邻现有 `aarch64_vm_irq_enter/leave`）调用 `lockdep_irq_enter()` / `lockdep_irq_exit()`。
- **任务退出与槽位回收两阶段生命周期（杜绝 `g_task_ctx` 泄漏）**：
  - **阶段 1（退出断言）**：在 `kernel/sched/exit.c`、`kernel/sched/thread.c`、`kernel/sched/kthread.c` 进入最终 `schedule()` 前调用 `lockdep_assert_no_locks(current)`，断言任务退出时不持有任何残留锁（但**不**立即释放槽位，避免最终 `schedule()` 获取 `rq_lock` 时重新分配槽位造成永久泄漏）；
  - **阶段 2（回收槽位）**：在 `kernel/sched/kthread.c:sched_free_reaped_task()`（`kfree(task)` 之前）调用 `lockdep_task_free(task)` 释放 `g_task_ctx` 中对应槽位。
- **Hosttest 上下文解析**：返回当前 `det_sched` 协程绑定的 `lockdep_ctx_t`（未启用 `det_sched` 时返回默认单线程上下文 `g_default_ctx`）。

### 2.4 锁类依赖有向图（DAG）与五类违约检测

- **图存储**：固定位矩阵 `uint64_t g_adj[LOCKDEP_MAX_CLASSES][LOCKDEP_MAX_CLASSES / 64]`（256 类占 **8 KiB**），另配固定边溯源表 `g_edges[LOCKDEP_MAX_EDGES]`（`LOCKDEP_MAX_EDGES = 1024`，记录首次建立 `u → v` 边时的 `from_file:from_line`、`to_file:to_line`、`held_name`、`new_name`）。
- **内部并发保护**：`lockdep.c` 内部全部图状态由一把**不经 lockdep 包装的原始自旋锁** `raw_spin_lock_irqsave(&g_lockdep_raw_lock)` 保护，彻底避免 lockdep 自身递归死锁；配合 `ctx->reentrant_guard` 防范违约诊断输出（`printk` 内部的 `Pos.lock` / `serial_lock`、`testchan` 的 `g_tc_lock`）二次重入。
- **五类检测规则**：
  1. **`LOCKDEP_ERR_SELF_DEADLOCK`（自死锁 / 非法同类重入）**：遍历当前上下文 `stack[0..depth-1]`，若存在 `e.lock_ptr == lock`（同实例重入）或 `e.class_id == new_cls && e.subclass >= new_subclass`（未声明严格递增 subclass 的同类嵌套），立即报错。
  2. **`LOCKDEP_ERR_ABBA`（AB-BA 锁序反转）**：对 `stack` 中每个已持有的 `u = e.class_id`（`u != v`，其中 `v = new_cls`）：
     - 若边 `(u, v)` 尚未在 `g_adj` 中：从 `v` 出发执行迭代 BFS（256 节点栈上环形队列，无递归），检查 `u` 是否已可从 `v` 到达；
     - 若可达：提取最短环路径 `v → ... → u → v` 及各边首次建立的 `file:line`，立即上报 `LOCKDEP_ERR_ABBA`；
     - 若不可达：写入边 `g_adj[u] |= bit(v)` 并登记溯源。
  3. **`LOCKDEP_ERR_SLEEP_IN_ATOMIC`（持自旋锁睡眠）**：
     - 在 `mutex_lock()` / `mutex_lock_interruptible()` 入口以及 `lockdep_check_may_sleep()`（`wait_queue_sleep()` 入口）检查 `ctx->spin_depth > 0`，为真即上报；
     - `mutex_trylock()` 不睡眠，豁免此项（但仍登记持锁栈与 DAG 边）。
  4. **`LOCKDEP_ERR_UNLOCK_MISMATCH`（未持锁解锁 / 重复解锁）**：
     - 解锁时从栈顶向下查找 `e.lock_ptr == lock`（支持 LIFO 及合法的非 LIFO 交接释放，移除匹配槽并左移上方元素）；未找到则上报 `LOCKDEP_ERR_UNLOCK_MISMATCH`。
  5. **`LOCKDEP_ERR_IRQ_INVERSION`（IRQ 安全反转）**：
     - 在 `kernel/include/arch/irq.h` 为 `__x86_64__`（`pushfq; popq; !(flags & RFLAGS_IF)`）与 `OS01_HOST_TEST`（`OS01_CONC_TEST` 时接入 `det_sched` 每协程 `irq_enabled`）补齐 `arch_irqs_disabled()`（`__aarch64__` 已有实现）；
     - 每次获取 `spinlock_T` 时，若在硬中断上下文置该类 `used_in_irq = 1`；若不在硬中断上下文且 `!irq_saved && !arch_irqs_disabled()` 则置 `used_irq_unsafe = 1`（因此 `slab.c` / `balance.c` 先 `arch_local_irq_save()` 再调用普通 `spin_lock()` 被正确识别为 IRQ-safe，不会误报！）；
     - 同一锁类同时出现 `used_in_irq == 1` 与 `used_irq_unsafe == 1` 时，立即上报 `LOCKDEP_ERR_IRQ_INVERSION`。

### 2.5 单一来源头文件接线、Mutex `-EINTR` 回滚与零开销保证

- **单一来源头文件规则（覆盖直接包含架构头的 3 个文件）**：
  - `kernel/arch/x86_64/platform/boot.c:60`、`kernel/include/arch/aarch64/boot_percpu.h:17`、`kernel/arch/aarch64/smp/test_spinlock.c:6` 直接包含了架构专属 `spinlock.h`。
  - 统一方案：`kernel/include/arch/x86_64/spinlock.h` 与 `kernel/include/arch/aarch64/spinlock.h` **只定义 `spinlock_T`、`SPINLOCK_INIT` 与 `raw_spin_*` 原始内联原语**（其中 `raw_spin_lock_irqsave` 在所有目标含 `OS01_HOST_TEST` 上直接调用 `raw_spin_lock`，避免二次进入 lockdep），并在两份架构头文件末尾统一 `#include <sync/lockdep_spin.h>`。
  - `kernel/include/sync/lockdep_spin.h`：
    - 当 `CONFIG_KERNEL_LOCKDEP` **未定义**时：将 `spin_init` / `spin_lock` / `spin_unlock` / `spin_trylock` / `spin_lock_irqsave` / `spin_unlock_irqrestore` / `spin_lock_nested` / `spin_lock_irqsave_nested` 全部定义为 `always_inline` 直接转发到 `raw_spin_*`（**与改造前生成 100% 等价机器码，零字节增量**）；
    - 当 `CONFIG_KERNEL_LOCKDEP` **已定义**时：将上述接口通过宏转发到带 `__FILE__, __LINE__, #lock` 的 lockdep 包装函数。
- **检查/记账顺序与 `-EINTR` 回滚契约**：
  - **Spinlock**：先执行 `lockdep_pre_acquire()`（在真正自旋前完成 AB-BA / 自死锁 / IRQ 反转检查，防止真死锁卡死无法输出报告）→ `raw_spin_lock()` → `lockdep_post_acquire()`（压入持锁栈）；`spin_trylock()` 仅在成功获取锁后执行 `lockdep_post_acquire()`（失败时不压栈、不记边）；解锁时先 `lockdep_release()` 再 `raw_spin_unlock()`。
  - **Mutex**：拆分 `lockdep_pre_acquire()`（检查 `SLEEP_IN_ATOMIC`、AB-BA、自死锁，**不压栈**）→ `mutex_acquire(m, interruptible)` → 仅当返回值 `== 0` 时调用 `lockdep_post_acquire()` 压入持锁栈；若 `mutex_lock_interruptible()` 返回 `-EINTR`，**绝不压栈**，避免持锁栈残留；解锁时先 `lockdep_release()` 再清 `m->owner` 与 `wait_queue_wake_one()`。

---

## 3. 可控调度点注入与确定性并发测试框架

### 3.1 调度点注入契约（`kernel/include/sync/conc_point.h`）

```c
#ifndef _KERNEL_CONC_POINT_H
#define _KERNEL_CONC_POINT_H

#ifdef OS01_CONC_TEST
void conc_sched_point(const char *tag, const char *file, int line);
#define CONC_SCHED_POINT(tag) conc_sched_point((tag), __FILE__, __LINE__)
#else
#define CONC_SCHED_POINT(tag) ((void)0)
#endif

#endif /* _KERNEL_CONC_POINT_H */
```

- **零开销保证**：所有生产内核构建（含 `KERNEL_LOCKDEP=1`）均不定义 `OS01_CONC_TEST`，`CONC_SCHED_POINT(tag)` 编译期完全消除。
- **植入位置清单（严格限定在真实竞态窗口，不改变主干控制流）**：
  1. `kernel/sync/mutex.c`：
     - `mutex_pre_arm`：首轮 CAS 失败后、`wait_queue_arm` 之前；
     - `mutex_post_arm`：`wait_queue_arm` 之后、二次 CAS 重检之前；
     - `mutex_pre_wake`：`owner = 0` 写入之后、`wait_queue_wake_one` 之前。
  2. `kernel/sync/futex.c`：
     - `futex_pre_bucket_lock`：`arch_user_va_to_phys` 之后、获取 `bucket->lock` 之前；
     - `futex_post_unlock_pre_sched`：入队并释放 `bucket->lock` 之后、`schedule()` 之前（wake/timeout 抢跑窗口）；
     - `futex_pre_wake_task`：`futex_wake` 摘链后、`task_wake` 之前。
  3. `kernel/block/bcache.c`：
     - `bcache_busy_pre_arm`：发现 `BC_BUSY` 释放 `g_bcache_lock` 之后、`wait_queue_arm` 之前；
     - `bcache_busy_post_clear`：清除 `BC_BUSY` 并释放 `g_bcache_lock` 后、`wait_queue_wake_all` 之前；
     - `bcache_pre_data_lock`：释放 `g_bcache_lock` 后、获取 `b->data_lock` 之前。
  4. `kernel/fs/unix_socket.c`：
     - `unix_recv_pre_arm`：释放 `d->lock` 后、等待队列入队/睡眠之前；
     - `unix_close_pre_wake`：清零 `d->send_open` / `d->recv_open` 后、`wait_queue_wake_all` 之前；
     - `unix_bind_between_locks`：持有 `g_unix_bind_lock` 后、获取 `u->state_lock` 之前。
  5. `kernel/sync/wait.c`：
     - `wq_post_arm_pre_sched`：`wait_queue_lock_and_enqueue` 之后、`schedule()` 之前。

### 3.2 确定性协作调度器（`hosttests/mock/det_sched.{h,c}`）与专用 Runtime（`det_conc_runtime.h`）

现有 `hosttests/mock/{mutex_runtime.h,arch6_bcache_runtime.h,fd_install_test_runtime.h}` 各自抢占 `_ARCH_SPINLOCK_H` / `_ARCH_IRQ_H` 并将 `spinlock_T` 桩化为 `{ int held; }`，无法接入真实 `lockdep` 与 `det_sched`，且彼此结构体定义冲突。因此采用**统一并发宿主运行库 + 按子系统分拆二进制**架构：

- **专用运行库 `hosttests/mock/det_conc_runtime.h`**：
  - 不抢占 `<arch/spinlock.h>`，而是提供完整的 `OS01_HOST_TEST` + `CONFIG_KERNEL_LOCKDEP=1` + `OS01_CONC_TEST=1` 集成环境；
  - 将 `raw_spin_lock`（竞争失败时调用 `det_sched_spin_yield(lock)`）、`arch_local_irq_save/restore`、`arch_irqs_disabled`、`current`、`schedule()`、`task_wake()` 与 `lockdep_current_ctx()` 统一路由到 `det_sched`。
- **执行模型（`det_sched.{h,c}`）**：
  - 单宿主线程内维护最多 `DET_MAX_FIBERS = 8` 个协程（每个协程独立 `ucontext_t` + 16 字节对齐 64 KiB 栈 + 关联 `task_t` 与 `lockdep_ctx_t`）。
  - `CONC_SCHED_POINT(tag)` 向调度器报告点位；支持跨核模拟（即使协程本地 `irq_enabled == 0`，另一协程作为“另一物理核”仍可在抢占点交错执行，从而覆盖真实 SMP 跨核竞态）。
  - `raw_spin_lock` 竞争处理：单线程模型下绝不忙等，CAS 失败即标记 `SPINNING_ON(lock)` 并切给其他就绪协程；若所有未结束协程均处于 `TASK_INTERRUPTIBLE` 或 `SPINNING_ON` 状态，立即判定为 **`DET_ERR_DEADLOCK`** 或 **`DET_ERR_LOST_WAKEUP`** 并打印完整持锁栈与调度轨迹。
- **三种探索策略**：
  1. **`DET_POLICY_SCRIPT`（定向脚本抢占）**：精确指定在命中某 `tag` 时切到指定协程，替代脆弱的 `--wrap` + `longjmp`；
  2. **`DET_POLICY_DFS`（有界抢占穷举）**：在抢占预算 $K \in \{1, 2, 3\}$ 下系统枚举所有交错，对每个叶子校验 0 死锁、0 丢唤醒、0 lockdep 违约与业务后置不变量；
  3. **`DET_POLICY_RANDOM`（可复现随机）**：固定 `splitmix64` 种子跑 $N = 200$ 轮，失败时打印 `seed=0x...` 支持单次命令 100% 重放。
- **按子系统分拆宿主测试二进制（解决 mock 冲突）**：
  1. `test_conc_mutex_futex`：编译生产 `kernel/sync/mutex.c` + `kernel/sync/wait.c` + `kernel/sync/futex.c` + `lockdep.c` + `det_sched.c`。为宿主编译 `futex.c` 显式提供最小模拟层（位于 `hosttests/mock/conc_futex_stubs.c`）：`arch_user_va_to_phys`（直映测试页数组）、`Phy_To_Virt`（恒等转换）、`syscall_check_user_range` / `uaccess_addr_is_user`（校验测试页区间）、`OS01_TICK_HZ` 与确定性模拟定时器 `init_timer` / `add_timer` / `del_timer_sync`（由 `det_sched` 在模拟时钟滴答或显式触发点回调 `futex_timeout_cb` 并获取模拟 `timer_lock`，以验证 `timer_lock` vs `bucket->lock` 无 AB-BA 环路！）。
  2. `test_conc_bcache`：编译生产 `kernel/block/bcache.c` + `kernel/sync/wait.c` + `lockdep.c` + `det_sched.c`（复用最小内存块设备桩，验证 `BC_BUSY` 等待/唤醒无丢唤醒、`g_bcache_lock` 与 `b->data_lock` 无反转）。
  3. `test_conc_unix_socket`：编译生产 `kernel/fs/unix_socket.c` + `kernel/sync/wait.c` + `lockdep.c` + `det_sched.c`（验证 `g_unix_bind_lock → u->state_lock`、`connect()` 双 `state_lock` 嵌套、`d->lock` 与 `send_open`/`recv_open` 关闭唤醒无丢唤醒）。
  4. `test_conc_sched`：编译生产 `kernel/sched/balance.c`（或提取核心双 `rq_lock` 路径 + `task_list_lock → rq_lock` 路径）+ `lockdep.c` + `det_sched.c`，验证双核对称 pull 无 AB-BA 且满足 `subclass` 契约。

---

## 4. 内核构建开关与双架构集成

### 4.1 双架构隔离构建开关 `KERNEL_LOCKDEP`

`kernel/Makefile` 仅包含 `$(OS01_PROFILE_FILE)` 而不包含 `mk/project.mk`，因此构建变体隔离必须同步接入三处：

1. **`mk/project.mk`**：
   - 新增 `KERNEL_LOCKDEP ?= 0` 与 `$(eval $(call _require_bool_var,KERNEL_LOCKDEP))`；
   - 加入 `OS01_SUBMAKE_ALLOWED`；
   - 加入 `IMAGE_VARIANT` 组合后缀 `$(if $(filter 1,$(KERNEL_LOCKDEP)),lockdep)` 与 `ACTIVE_ISOLATED_VARIANTS` 检查（允许与 `KERNEL_SELFTEST=1` 组合，与 `KERNEL_UBSAN/KERNEL_KASAN` 保持互斥或独立后缀）。
2. **`mk/profiles/x86_64-clang.mk` 与 `mk/profiles/aarch64-clang.mk`**：
   - 在两份 profile 的 `KERNEL_VARIANT` 推导尾部将 `KERNEL_LOCKDEP=1` 作为**可组合后缀**追加（例如默认 `lockdep`，与 `KERNEL_SELFTEST=1` 组合为 `selftest-lockdep`），从而将 `KERNEL_BUILD_DIR` 严格隔离在 `build/<profile>/kernel-lockdep/`（或 `kernel-selftest-lockdep/`），绝不污染默认构建目录。
3. **`kernel/Makefile`**：
   - `ifeq ($(KERNEL_LOCKDEP),1)`：追加 `-DCONFIG_KERNEL_LOCKDEP=1` 并将 `sync/lockdep.c` 加入通用内核源表；
   - `KERNEL_LOCKDEP=0`（默认）：`sync/lockdep.c` 不参与编译，`llvm-nm` 审计确保最终 `kernel.bin` / `aarch64-uefi-kernel` 中 **0 个 `lockdep_*` 符号**。
4. **内核启动自检探针**：
   - 在 `kernel/sync/lockdep.c` 提供 `lockdep_run_boot_selftest(void)`（仅 `#ifdef CONFIG_KERNEL_LOCKDEP` 编译），在 `KERNEL_LOCKDEP=1` 启动阶段（或 `KERNEL_SELFTEST=1` 组合下）打印 `[lockdep] boot_violations=0 classes=... edges=...`，并可执行一次隔离的本地负向 AB-BA 探针（独立临时上下文，不污染全局图）验证内核态检测路径生效。

### 4.2 热路径锁类契约矩阵

| 子系统 | 关键锁类 | 预期合法锁序 | 特殊处理 |
|---|---|---|---|
| `bcache` | `g_bcache_lock`, `b->data_lock`, `g_bcache_wq.lock` | `ext2->lock` → `g_bcache_lock` / `b->data_lock`；`g_bcache_wq.lock` → `rq_lock` | `bcache_init` 经区间/调用点归入单一 `data_lock` 类 |
| `unix_socket` | `g_unix_bind_lock`, `u->state_lock`, `d->lock`, `wq->lock` | `g_unix_bind_lock` → `u->state_lock(0)` → `u->state_lock(1)`；`d->lock` → `wq->lock` → `rq_lock`（`state_lock` 与 `d->lock` 严格正交） | `unix_socket.c:1480` 改为 `spin_lock_irqsave_nested(&second->state_lock, 1)`；`wait_queue_init` 按调用点分出独立类 |
| `futex` | `futex_buckets[].lock`, `timer_lock` | `futex_buckets[].lock` → `rq_lock`；`timer_lock` → `futex_buckets[].lock`（`futex_timeout_cb`） | 验证 `del_timer_sync` 绝不在持 `bucket->lock` 时调用 |
| `mutex`/`wait` | `mutex_t`, `wq->lock` | `mutex_t` → `wq->lock` → `rq_lock` | 持 `spinlock_T` 时禁止调用 `mutex_lock`；`-EINTR` 不压栈 |
| `sched` | `task_list_lock`, `percpu.rq_lock` | `task_list_lock` → `rq_lock(0)` → `rq_lock(1)` | `balance.c:213,384` 改为 `spin_lock_nested(hi, 1)` |

---

## 5. 测试矩阵、目录布局与性能预算

### 5.1 新增与修改文件布局

- **新增内核文件**：
  - `kernel/include/sync/lockdep.h`：mini-lockdep 公开类型、宏与生命周期 API
  - `kernel/include/sync/lockdep_spin.h`：单一来源 `spin_*` / `spin_lock_nested` 条件包装头
  - `kernel/sync/lockdep.c`：核心 DAG 检查器、Knuth Algorithm R 旁路表、四级上下文门控、违约报告与启动自检（架构中立，纯 C，无堆分配）
  - `kernel/include/sync/conc_point.h`：`CONC_SCHED_POINT(tag)` 零开销编译期桩
- **修改内核文件**：
  - `kernel/include/arch/x86_64/spinlock.h`、`kernel/include/arch/aarch64/spinlock.h`：拆分为 `raw_spin_*` 并在末尾 `#include <sync/lockdep_spin.h>`
  - `kernel/include/arch/irq.h`：为 `__x86_64__` 与 `OS01_HOST_TEST` 补齐 `arch_irqs_disabled()`
  - `kernel/arch/x86_64/intr/dispatch.c`、`kernel/arch/aarch64/intr/trap.c`：接入 `lockdep_irq_enter()` / `lockdep_irq_exit()`
  - `kernel/sched/exit.c`、`kernel/sched/thread.c`、`kernel/sched/kthread.c`：退出断言 `lockdep_assert_no_locks(current)` 与 `sched_free_reaped_task()` 中的 `lockdep_task_free(task)`
  - `kernel/sched/balance.c`（L213、L384）、`kernel/fs/unix_socket.c`（L1480）：接入 `spin_lock_nested` / `spin_lock_irqsave_nested`
  - `kernel/include/sync/mutex.h`、`kernel/sync/mutex.c`：接入 `lockdep_pre_acquire` / `lockdep_post_acquire` / `lockdep_release`（含 `-EINTR` 不压栈）与 3 处 `CONC_SCHED_POINT`
  - `kernel/include/sync/wait.h`、`kernel/sync/wait.c`：`wait_queue_init` 调用点宏包装与 1 处 `CONC_SCHED_POINT`
  - `kernel/block/bcache.c`、`kernel/fs/unix_socket.c`、`kernel/sync/futex.c`：植入最小 `CONC_SCHED_POINT`
  - `mk/project.mk`、`mk/profiles/x86_64-clang.mk`、`mk/profiles/aarch64-clang.mk`、`kernel/Makefile`：接入双架构隔离的 `KERNEL_LOCKDEP` 构建开关
- **新增宿主测试与基础设施**：
  - `hosttests/mock/det_sched.h`、`hosttests/mock/det_sched.c`：单线程 `ucontext_t` 确定性协作调度器（脚本 / 有界 DFS / 随机种子 + 死锁/丢唤醒检测）
  - `hosttests/mock/det_conc_runtime.h`、`hosttests/mock/conc_futex_stubs.c`：统一并发测试运行库与 `futex.c` 宿主模拟桩
  - `hosttests/cases/test_lockdep.c`：mini-lockdep 核心单元测试（正/负向 AB-BA、3-node 传递环、`subclass` 跨类环 `rq_lock(1)→X→rq_lock(0)`、自死锁、持 spinlock 睡眠、`-EINTR` 回滚、解锁不匹配、IRQ 反转、Knuth Algorithm R 删除与地址复用、表满保护）
  - `hosttests/cases/test_conc_mutex_futex.c`、`hosttests/cases/test_conc_bcache.c`、`hosttests/cases/test_conc_unix_socket.c`、`hosttests/cases/test_conc_sched.c`：按子系统分拆的生产 TU 确定性并发回归套件
  - `hosttests/mk/sched.mk`（注册上述 5 个 hosttest 二进制）及 `qemutests/test_catalog.py` 元数据校验

### 5.2 验收测试矩阵

| 用例 / 门禁 | 类型 | 覆盖内容 | 预期结果 |
|---|---|---|---|
| `test_lockdep` | hosttest（负向+正向） | AB-BA、A→B→C→A、`rq_lock(1)→X→rq_lock(0)`、自死锁、subclass、sleep-in-atomic、`-EINTR`、unlock mismatch、IRQ inversion、Knuth R 删除 | 负向用例 100% 捕获对应 `LOCKDEP_ERR_*`，正向用例 0 违约 |
| `test_conc_mutex_futex` | hosttest（生产 TU + `det_sched` + `lockdep`） | `mutex` 丢唤醒窗口、`futex` wait/wake/timeout 交错及 `timer_lock` vs `bucket->lock` 锁序 | DFS + 200 轮随机交错 0 死锁/0 丢唤醒/0 违约；注入跳过 recheck 可 100% 捕获 `DET_ERR_LOST_WAKEUP` |
| `test_conc_bcache` | hosttest（生产 TU + `det_sched` + `lockdep`） | `BC_BUSY` 等待/唤醒与 `g_bcache_lock`/`data_lock` 并发交错 | DFS + 200 轮随机交错全绿且 0 lockdep 违约 |
| `test_conc_unix_socket` | hosttest（生产 TU + `det_sched` + `lockdep`） | `bind`/`connect` 双 `state_lock` 嵌套、`d->lock` 与 `send_open`/`recv_open` 唤醒竞态 | DFS + 200 轮随机交错全绿且 0 lockdep 违约 |
| `test_conc_sched` | hosttest（生产 TU + `det_sched` + `lockdep`） | `task_list_lock → rq_lock` 与双核对称 `balance` 地址序 `rq_lock(0)→rq_lock(1)` | 全绿且 0 lockdep 违约 |
| `test-host` 全量 + `check-test-catalog` | hosttest 门禁 | 全树 340+ 现有测试无回归 + 元数据目录一致 | 100% PASS |
| 双架构默认构建（`KERNEL_LOCKDEP=0`） | 编译 + `llvm-nm` 审计 | `x86_64-clang` 与 `aarch64-clang` 默认内核 0 个 `lockdep_*` 符号且 `sizeof(percpu_t) == 216` | PASS（零开销证明） |
| 双架构调试构建（`KERNEL_LOCKDEP=1`） | 编译 + QEMU 冒烟 | `x86_64-clang` 与 `aarch64-clang` 开启 `KERNEL_LOCKDEP=1` 编出内核并启动至用户态/自检通过 | 0 `[lockdep] VIOLATION` |

### 5.3 性能预算

- `test_lockdep`：< 0.2 s；
- 4 个 `test_conc_*` 套件总计（有界 DFS + 200 轮随机交错）：< 3.0 s；
- `KERNEL_LOCKDEP=0` 生产构建：0 字节 `.text`/`.bss` 增量、0 指令增量。

---

## 6. 风险与缓解

| 风险 | 影响 | 缓解措施 |
|---|---|---|
| `lockdep` 诊断打印（`printk` / `testchan`）内部获取串口锁导致二次重入死锁 | 违约上报时卡死 | 每上下文 `reentrant_guard` 标志 + 原始 `raw_spin_lock_irqsave`；重入时直接跳过记录 |
| 现有内核中存在未预期的合法同类嵌套或隐性锁序反转 | `KERNEL_LOCKDEP=1` 启动时触发告警 | 双架构 QEMU 实测逐条核查：合法同类嵌套补 `subclass`，真实锁序 bug 同步修复并沉淀负向用例 |
| `ucontext_t` 在宿主 glibc/Clang 下的栈对齐或 ASan 兼容问题 | `det_sched` 宿主崩溃 | 协程栈 16 字节对齐（64 KiB），标准 `HOST_CC` 验证；不依赖信号栈或非标准扩展 |
| 动态对象频繁创建销毁导致实例表退化 | 探测变长或溢出 | `bcache` 走区间快速路径 + 动态删除使用 Knuth Algorithm R（无墓碑）+ 表满置位 `g_lockdep_overflow` 优雅降级 |
| `boot_percpu.h` 等直接包含架构 `spinlock.h` 引发尺寸或宏分叉 | 编译失败或漏检 | 架构头统一定义 `raw_spin_*` 并在末尾 `#include <sync/lockdep_spin.h>`，`spinlock_T` 永不增字段 |
