# 设计规格：双架构公平 Ticket 自旋锁与 AArch64 批量页表准入（SPIN-TICKET & VMM-BATCH）

- **日期**：2027-01-01
- **基准提交**：`ba601c437`（`master`）
- **目标架构**：`x86_64`、`aarch64`（覆盖 QEMU virt、RPi5、Orange Pi 6 Plus 12 核异构平台）
- **关联问题**：OPI6P 12/16 线程并发 `fork()`/`exit()` 压测下触发 `[hang] CPU 8/9 recovered (watchdog=59..406 ticks)`

---

## 1. 问题陈述与根因回顾

Orange Pi 6 Plus（`8×Cortex-A720 + 4×Cortex-A520`）实机三层计时埋点定位到两条叠加根因：

1. **AArch64 逐页双全局锁放大器（主要放大器）**
   - `user_vm_clone_fork()` 的 `borrow` 阶段逐页调用 `arch_vmm_map_4k_new()`（busybox 约 648 页），`commit` 阶段逐页调用 `arch_vmm_update_4k()`，`exit()`/`munmap()`/`exec()` 回收路径通过 `leaf_remove_and_release()` → `arch_user_vm_remove()` 逐页调用 `arch_vmm_unmap_4k()`。
   - 每次单页操作都重复进入 `prepare_4k_root()`（`kernel/arch/aarch64/memory/vmm_backend.c:455`），连续获取**两把**全局关中断自旋锁：
     - `aarch64_user_mm_owns_root()` → `user_mm_records_lock` + 线性扫描 `user_mm_records` 链表；
     - `aarch64_user_mm_root_busy()` → `aarch64_pt_root_is_published()` → `published_roots_lock` + 扫描已发布根页表槽位。
   - 单次 `fork() + exit()` 会触发约 2000+ 次全局锁争抢。
2. **双架构非公平自旋锁（底层饥饿根因）**
   - **AArch64**（`kernel/include/arch/aarch64/spinlock.h`）：紧循环 `arch_atomic_cas()`（`ldaxr`/`stlxr`）+ `yield`，既无 FIFO 公平性，也无只读等待或 `wfe` 退避。12 核争抢同一把锁时，所有等待核持续发起独占缓存行写入，导致一致性总线风暴与异构核间长尾锁饥饿（单次 `fork()` 从毫秒级拉长至 200ms–2.8s，触发 500ms `HANG_THRESHOLD`）。
   - **x86_64**（`kernel/include/arch/x86_64/spinlock.h`）：`lock decq` + `pause` + `cmpq` 虽具备 TTAS 只读等待，但同样无 FIFO 公平性，解锁瞬间存在多核惊群竞争；在高核数（8–16+ 核）并发争抢热锁（如 `subpage_lock`、`rq->lock`）时存在同类长尾饥饿风险。

---

## 2. 设计目标与非目标

### 目标
1. **双架构统一公平 Ticket Lock**：`x86_64` 与 `aarch64` 的 `spinlock_T` 统一升级为 8 字节 FIFO Ticket Lock，保证最坏等待时间有界（$O(N_{\text{cpu}})$），消除多核（尤其是异构大/小核）抢锁饥饿；AArch64 等锁路径使用 `ldaxr` + `wfe` 降低一致性总线流量。
2. **保持结构体 ABI 与内存布局零漂移**：`sizeof(spinlock_T) == 8`、`_Alignof(spinlock_T) == 8`，不改变 `percpu_t`、`task_t`、`mm_t` 等任何结构体大小与偏移；且无 strict-aliasing UB。
3. **编译期杜绝遗留 `.lock = 1` 死锁隐患**：移除 `.lock` 成员名并清理全仓库硬编码 `.lock = 1` / `{ 1 }` / `.lock == 0` 访问，统一使用 `SPINLOCK_INIT`、`spin_init()` 与新增的 `spin_is_locked()` / `raw_spin_is_locked()`；同时使 BSS 零初始化默认处于未锁状态。
4. **消除 AArch64 批量页表操作的逐页 `prepare_4k_root()` 放大器**：为 `vmm_backend` 提供受控的用户根页表批量会话接口，将 `user_vm_clone_fork()`（`borrow`、`commit`、`rollback`）与 `user_vm_policy.c` 批量解除映射 / 权限更新路径的全局锁次数从 $O(\text{pages})$ 降至 $O(1)$，且保持全部现有单页公共 API 契约与静态门禁测试不变。

### 非目标
- 本次不修改 `user_mm_records` 链表数据结构（不引入哈希表或 rwlock）；待本次修复上板复验后再按实测数据决定。
- 本次不修改 `x86_64` 的只读页深拷贝策略或 `pmm.c` `subpage_lock` 粒度。
- 本次不改变内核态非抢占模型或调大 `HANG_THRESHOLD`。
- 不引入 ARMv8.1 LSE 指令（保持 ARMv8.0 LL/SC 基线，兼容 QEMU / RPi5 / OPI6P）。

---

## 3. 详细设计

### 3.1 双架构 Ticket Lock（`spinlock_T`）

#### 3.1.1 统一类型布局与辅助接口

在 `kernel/include/arch/aarch64/spinlock.h` 与 `kernel/include/arch/x86_64/spinlock.h` 中统一定义为：

```c
typedef struct {
    _Alignas(8) union {
        uint64_t raw;
        struct {
            uint32_t owner;
            uint32_t next;
        } ticket;
    };
} spinlock_T;

#define SPINLOCK_INIT { .raw = 0ULL }
```

- **无 Strict-Aliasing UB**：64 位原子加载/CAS 统一操作 `&lock->raw`，32 位 `owner`/`next` 操作访问 `lock->ticket.{owner,next}`，合法位于同一 union 内，避免 `(uint64_t *)lock` 强转引发的 UB。
- **布局不变量**：`_Static_assert(sizeof(spinlock_T) == 8 && _Alignof(spinlock_T) == 8, ...)`，与原 `unsigned long lock` 完全一致。
- **未锁条件**：`ticket.owner == ticket.next`（小端序下低 32 位为 `owner`，高 32 位为 `next`）。BSS 全零初始化天然满足 `0 == 0`（未锁），彻底消除历史上的零初始化死锁风险（`kernel/arch/aarch64/boot/main.c:488`）。
- **静态防误用**：移除 `.lock` 成员名后，任何遗留 `.lock = 1UL` / `.lock == 0L` 均会在编译期直接报错；配合全仓审计确保零 `{ 1 }` 位置初始化残留。
- **状态查询原语**：
  - `raw_spin_is_locked(const spinlock_T *lock)`：通过 `__atomic_load_n(&lock->raw, __ATOMIC_ACQUIRE)` 读取 64 位无撕裂快照，返回 `(uint32_t)v != (uint32_t)(v >> 32)`。
  - 在 `kernel/include/sync/lockdep_spin.h` 的 `#ifdef CONFIG_KERNEL_LOCKDEP` 外部统一暴露 `spin_is_locked(const spinlock_T *lock)`，直接委托 `raw_spin_is_locked(lock)`（不修改 lockdep 持锁状态）。
- **32 位回绕安全**：`owner` 与 `next` 均按无符号 32 位模 $2^{32}$ 递增；只要并发等待核数 $< 2^{32}$，回绕完全安全。

#### 3.1.2 AArch64 实现（ARMv8.0 LL/SC + `WFE`）

- **`raw_spin_init(lock)`**：`__atomic_store_n(&lock->raw, 0ULL, __ATOMIC_RELAXED);`
- **`raw_spin_trylock(lock)`**（返回 `1` 成功，`0` 失败）：
  - `#if defined(OS01_HOST_TEST) || defined(OS01_CONC_TEST)`：加载 `uint64_t cur = __atomic_load_n(&lock->raw, __ATOMIC_RELAXED)`，若 `(uint32_t)cur != (uint32_t)(cur >> 32)` 返回 `0`，否则执行 `__atomic_compare_exchange_n(&lock->raw, &cur, cur + (1ULL << 32), false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)`。
  - 生产 AArch64 路径：64 位 `ldaxr` 读取 `val`；若 `(uint32_t)val != (uint32_t)(val >> 32)` 执行 `clrex` 并返回 `0`；否则计算 `new_val = val + (1ULL << 32)` 并以 `stlxr` 写回（仅 `stlxr` 失败且仍未锁时重试），成功返回 `1`。所有临时/状态寄存器使用 `"=&r"` early-clobber，并声明 `"cc", "memory"` clobber。
- **`raw_spin_lock(lock)`**：
  - `#ifdef OS01_CONC_TEST`：保持 `while (!raw_spin_trylock(lock)) { det_sched_spin_yield(lock); }`。
  - `#elif defined(OS01_HOST_TEST)`：使用 `__atomic_fetch_add(&lock->ticket.next, 1u, __ATOMIC_ACQUIRE)` + `__atomic_load_n(&lock->ticket.owner, __ATOMIC_ACQUIRE)` 轮询。
  - 生产 AArch64 路径：
    1. **取号（单次 64 位 `ldaxr`/`stlxr`）**：读取 `val`（同时得到 `old_owner = (uint32_t)val` 与 `my_ticket = (uint32_t)(val >> 32)`），写入 `val + (1ULL << 32)` 直到 `stlxr` 成功；输出/临时操作数全部使用 `"=&r"` + `"cc", "memory"`。
    2. **无争抢快路径**：若 `old_owner == my_ticket`，`ldaxr` 已提供 Acquire 语义，立即返回，**零额外访存**。
    3. **争抢慢路径（`ldaxr` + `wfe`）**：
       ```c
       uint32_t cur;
       __asm__ __volatile__(
           "1: ldaxr  %w0, [%1]\n\t"
           "   cmp    %w0, %w2\n\t"
           "   b.eq   2f\n\t"
           "   wfe\n\t"
           "   b      1b\n\t"
           "2:\n\t"
           : "=&r"(cur)
           : "r"(&lock->ticket.owner), "r"(my_ticket)
           : "cc", "memory");
       ```
       - `ldaxr` 挂接本地 exclusive monitor；锁持有者通过 `stlr` 更新 `owner` 时，硬件一致性协议清除等待核 monitor 并自动唤醒 `wfe`（即使在 `raw_spin_lock_irqsave` 屏蔽 `DAIF.I` 后依然有效）；退出时的 `ldaxr` 提供配对的 Acquire 语义。
- **`raw_spin_unlock(lock)`**：
  - `uint32_t next_owner = __atomic_load_n(&lock->ticket.owner, __ATOMIC_RELAXED) + 1u;`
  - `__atomic_store_n(&lock->ticket.owner, next_owner, __ATOMIC_RELEASE);`（生产 AArch64 编译为 `stlr`；relaxed load 避免宿主机 TSAN/UBSan 与并发 `raw_spin_is_locked()` 报竞态）。

#### 3.1.3 x86_64 实现（`lock xaddl` + `pause`）

- **`raw_spin_init(lock)`**：`__atomic_store_n(&lock->raw, 0ULL, __ATOMIC_RELAXED);`
- **`raw_spin_trylock(lock)`**：
  - `uint64_t cur = __atomic_load_n(&lock->raw, __ATOMIC_RELAXED);`
  - 若 `(uint32_t)cur != (uint32_t)(cur >> 32)` 返回 `0`；
  - 返回 `__atomic_compare_exchange_n(&lock->raw, &cur, cur + (1ULL << 32), false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED) ? 1L : 0L;`（编译为 `lock cmpxchgq`）。
- **`raw_spin_lock(lock)`**：
  - `#ifdef OS01_CONC_TEST`：保持 `while (!raw_spin_trylock(lock)) { det_sched_spin_yield(lock); }`。
  - 生产 / `OS01_HOST_TEST` 路径：
    ```c
    uint32_t my_ticket = __atomic_fetch_add(&lock->ticket.next, 1u, __ATOMIC_ACQUIRE);
    while (__atomic_load_n(&lock->ticket.owner, __ATOMIC_ACQUIRE) != my_ticket) {
        __asm__ __volatile__("pause" ::: "memory");
    }
    ```
- **`raw_spin_unlock(lock)`**：
  - `uint32_t next_owner = __atomic_load_n(&lock->ticket.owner, __ATOMIC_RELAXED) + 1u;`
  - `__atomic_store_n(&lock->ticket.owner, next_owner, __ATOMIC_RELEASE);`
- **保留现有 IRQ 保护分支**：完整保留 `kernel/include/arch/x86_64/spinlock.h:78-117` 中的 `OS01_CONC_TEST`（`det_sched_irq_save/restore`）与 `OS01_HOST_TEST` 宿主机路径。

#### 3.1.4 全仓库硬编码初始化与状态检查迁移清单

- **内核文件（全部替换为 `SPINLOCK_INIT` / `spin_init()` / `spin_is_locked()`）**：
  - AArch64 专属：`bcm2712_mip.c:13`、`bcm2712_mip_msi.c:33`、`gicv2m_msi.c:29`、`gicv3_its.c:137,875`、`rp1_pcie_hw.c:27`、`platform/pl011.c:76-77`（`.tx_lock`/`.rx_lock`）、`memory/page_table.c:159-160`、`memory/user_asid.c:17`、`memory/user_mm.c:40`、`memory/user_mm_quiesce.c:43,72,90`（`72` 改为 `raw_spin_init`，`90` 改为 `!raw_spin_is_locked`）、`memory/vmm_gate.c:49`；同步更新 `boot/main.c:488` 注释。
  - x86_64 专属：`bus/pci.c:24`、`intr/irq_route.c:16`、`intr/msi.c:15`、`intr/apic/ioapic.c:17`。
  - 公共子系统：`pci_cfg_rw.c:7`、`core/printk.c:484`、`device/{class,core,inspect}.c`、`driver/testchan.c:22-31,256`（含局部 host mock 同步）、`driver/serial_core.c:24`、`driver/xhci_msc.c:49`、`block/blockdev.c:61`、`fs/{devfs,file,flock,poll,procfs,unix_socket}.c`、`log/log.c:16`、`memory/{pmm,shared_backing,slab,tlb}.c`、`net/sys_arch.c:627`、`random/random.c:33`、`sched/core.c:38,57`、`include/sched/task.h:348`、`time/timer.c:33`、`selftest/{aarch64_sched_observer,test_aarch64_user_migration,test_exec_retire,test_uaccess}.c`。
- **宿主机测试与 Mock**：
  - `hosttests/cases/`：`test_aarch64_color_printk_abi.c`、`test_boot_failure_log.c`、`test_boot_failure_terminal.c`、`test_boot_services_spawn.c`、`test_boot_services_vfs.c`、`test_boot_spawn_failure.c`、`test_file_lifecycle_suite.c`、`test_gfx_device.c`、`test_mbox_interruptible.c`、`test_procfs_suite.c`、`test_pty_winsize.c`、`test_sched_exec.c`、`test_sched_wait_futex_suite.c`、`test_smp_boot_sync_suite.c`、`test_socket_net_readiness.c`、`test_thread_group.c`、`test_tty_job_control.c`、`test_x86_aslr_exec.c`、`test_x86_backing_residency.c`（以及 `test_user_write_cow.c` 与其局部 mock `hosttests/mock/uwrite_cow/uwrite_cow_runtime.h:40-41` 保持接口一致）。
  - `hosttests/mock/`：`blocker_runtime.h:502`、`sched_notify_test_runtime.h:462`、`poll_clocksource_stub.c:7`、`serial_sink_stub.c:19`、`user_vm_runtime.c:126`、`aarch64_signal_delivery/arch/spinlock.h:19`、`fb_resolution_runtime.h:44`。

---

### 3.2 AArch64 用户根页表批量准入接口（`VMM-BATCH`）

#### 3.2.1 接口设计（`kernel/include/arch/aarch64/vmm_backend.h` & `vmm_backend.c`）

新增轻量级值类型会话句柄与批量原语（仅面向**已通过所有权与未发布校验的用户态根页表**）：

```c
struct aarch64_vmm_user_batch {
    uint64_t *pgdir;
    bool      write;
    bool      valid;
};

int arch_vmm_user_batch_begin(uint64_t *pgdir, bool write,
                              struct aarch64_vmm_user_batch *out);

int arch_vmm_user_batch_map_4k(const struct aarch64_vmm_user_batch *b,
                               uint64_t phys, uint64_t virt,
                               uint32_t vm_flags);

int arch_vmm_user_batch_update_4k(const struct aarch64_vmm_user_batch *b,
                                  uint64_t phys, uint64_t virt,
                                  uint32_t vm_flags,
                                  uint64_t *old_phys_out,
                                  uint32_t *old_vm_out);

int arch_vmm_user_batch_unmap_4k(const struct aarch64_vmm_user_batch *b,
                                 uint64_t virt,
                                 uint64_t *phys_out,
                                 uint32_t *old_vm_out);
```

- **`arch_vmm_user_batch_begin()` 准入语义**：
  - 调用 `prepare_4k_root(pgdir, write, &user)`；
  - 若 `rc != 0` 或 `!user`（拒绝 `kernel_map`），设置 `out->valid = false` 并返回错误（`-EINVAL` / `-EBUSY`）；
  - 通过后设置 `out->pgdir = pgdir`、`out->write = write`、`out->valid = true`。
- **批量操作内检查**：
  - 校验 `b && b->valid && b->pgdir`（写操作还要求 `b->write`），否则返回 `-EINVAL`；
  - 完整保留单页参数检查：`user_map_4k()`（VA/PA/权限/`pmm_4k_page_allocated`）、`user_update_4k()`、`user_check_va()` + `aarch64_pt_unmap_4k_ext()` + `export_4k_result()`；
  - **不再重复调用 `prepare_4k_root()`**（跳过重复的 `user_mm_records_lock` 链表扫描与 `published_roots_lock` 检查）。
- **已验证的安全性前提（Invariant）**：
  - `user_vm_clone_fork`（`kernel/arch/aarch64/sched/fork.c:97,110`）：`parent_mm` 处于 `aarch64_vm_edit_begin`..`end` 事务内；`child_image` 尚未发布直至 Phase 3 `publish(arg)`。
  - `user_vm_mprotect` / `user_vm_munmap` / `user_vm_invalidate_backing`（`kernel/arch/aarch64/memory/user_vm.c:479,499,502,539,541`）：均位于 `aarch64_vm_edit_begin`..`end` 内。
  - `user_vm_destroy`（`kernel/arch/aarch64/memory/user_image.c:643,651`）：已通过 `aarch64_user_mm_quiesce(mm) == 0` 门禁。
  - 批量句柄仅存于函数栈上短生命周期使用，严禁跨 `aarch64_vm_edit_end()` 持久化。
- **向后兼容与门禁对齐**：
  - 既有单页 API（`arch_vmm_map_4k_new`、`arch_vmm_update_4k`、`arch_vmm_unmap_4k`、`arch_vmm_query_4k`、`aarch64_user_vm_replace_cow`）保持 `prepare_4k_root()` + `if (rc) return rc;` 逻辑完全不变；
  - 在 `hosttests/cases/test_vmm_gate_suite.c` 的 `k_vmm_backend_entries` 中注册 `arch_vmm_user_batch_begin`（`via_prepare = 1`），并明确标注内部 `arch_vmm_user_batch_{map,update,unmap}_4k` 经由 `arch_vmm_user_batch_begin` 准入；
  - 在 `hosttests/mock/user_vm_runtime.c` 中补充 `arch_vmm_user_batch_{begin,map_4k,update_4k,unmap_4k}` 桩函数，确保 `test_user_vm` 正常链接并通过。

#### 3.2.2 调用点接入

1. **`kernel/arch/aarch64/memory/user_vm_fork.c`**：
   - `user_vm_clone_fork()` 在 `borrow` 阶段前对 `child_root` 与 `parent_root` 各调用一次 `arch_vmm_user_batch_begin(..., true, ...)`；
   - `borrow`（`clone_borrow_leaf_cb`）、`commit` 与 `fail` 回滚路径全部使用批量接口；
   - 单次 `fork()` 的 `prepare_4k_root()` 调用从 ~648–1300 次降至 **2 次**。
2. **`kernel/arch/aarch64/memory/user_vm_leaf.c` & `user_vm_policy.c`**：
   - 新增 `arch_user_vm_remove_batch(const struct aarch64_vmm_user_batch *b, uint64_t va, struct user_vm_leaf *out)` 供 `remove_leaf_walk_cb()`（覆盖 `munmap`、`exec` 回收、`exit` 销毁）复用，在 walk 前调用一次 `arch_vmm_user_batch_begin(root, true, &batch)`；
   - 将 `mprotect` 的批量页表更新（及可选的 `PT_GNU_RELRO` 循环 `user_vm_policy.c:1216-1240`）接入 `arch_vmm_user_batch_update_4k()`；
   - 单次 `exit()` / `munmap()` / `mprotect()` 的 `prepare_4k_root()` 调用从 $O(\text{pages})$ 降至 **1 次**。

---

## 4. 风险与边界分析

| 风险点 | 缓解措施 |
| :--- | :--- |
| 遗漏某处 `{ 1 }` 位置初始化导致 `owner=1, next=0` 上电即死锁 | 移除 `.lock` 字段名触发编译报错；全仓 `grep` 审计零 `{ 1 }` / `{ .lock = 1 }` 残留（含 `pl011.c` 等平台驱动） |
| 64 位原子访问触发 Strict-Aliasing UB | 使用 `_Alignas(8) union { uint64_t raw; struct { uint32_t owner; uint32_t next; } ticket; }`，所有 64 位原子操作作用在 `&lock->raw` |
| `OS01_CONC_TEST` 确定性并发单测行为变化 | 双架构 `raw_spin_lock` 均保留 `#ifdef OS01_CONC_TEST` 走 `raw_spin_trylock` + `det_sched_spin_yield` |
| `aarch64` `wfe` 唤醒丢失或内联汇编寄存器冲突 | 使用 ARMv8.0 标准 `ldaxr` + `wfe` 与 `stlr` 写 `owner`；所有临时输出寄存器显式标注 `"=&r"` 与 `"cc", "memory"` clobber |
| `test_user_vm` 链接失败或 `test_vmm_gate_suite` 静态审计报错 | 同步补齐 `hosttests/mock/user_vm_runtime.c` 批量桩并在 `test_vmm_gate_suite.c` 注册 `arch_vmm_user_batch_begin` |
| `percpu_t` / `task_t` / `mm_t` 偏移变动 | `_Static_assert(sizeof(spinlock_T) == 8 && _Alignof(spinlock_T) == 8)` + 运行 `test_percpu_dynamic` 与 `test_sched_layout_offsets` |

---

## 5. 验收标准

1. **宿主机单元测试**：
   - 新增 `test_spinlock_ticket`（布局、BSS 零初始化、`trylock`、`spin_is_locked`、32 位回绕、多线程 FIFO 公平性与压测）PASS；
   - 扩展 `test_vmm_gate_suite` 与 `test_user_vm`（验证 `arch_vmm_user_batch_begin` 拒绝 `kernel_map`/未知根/已发布根，以及 648 页 `fork` + `unmap` 仅触发 $O(1)$ 次 `owns_root`/`root_busy` 检查）PASS；
   - `check-test-catalog`、`check-scenarios` 及全部受影响宿主机测试套件 PASS。
2. **双架构生产内核编译**：
   - `PROFILE=x86_64-clang` 内核编译 0 warning / 0 error；
   - `PROFILE=aarch64-clang`（覆盖 `qemu-virt`、`rpi5`、`opi6plus`）内核编译 0 warning / 0 error，M3.1 符号隔离审计 PASS。
3. **QEMU 双架构 SMP E2E**：
   - `PROFILE=aarch64-clang test-aarch64 MODE=smp`（`cpus=1,2,4 × 3`）全部 PASS；
   - `PROFILE=x86_64-clang` QEMU 冒烟测试 PASS。
4. **OPI6P 实机验收（合并后上板）**：
   - 12 线程忙循环 + 15 次连续 `(exit 0)` 及 12/16 线程并发 `fork`/`cat /proc/...` 压测，`/proc/dmesg` 零 `[hang]`；
   - `cpu8`/`cpu9` busy ticks 分布与其他 Cortex-A720 大核基本一致。
