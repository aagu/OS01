# 实施计划：双架构公平 Ticket 自旋锁与 AArch64 批量页表准入

* **对应规格**：`docs/superpowers/specs/2027-01-01-ticket-spinlock-vmm-batch-design.md`

* **目标分支**：`feat/ticket-spinlock-vmm-batch`（基于 `master` `ba601c437`）

* **阶段划分**：3 个独立可验证的 Milestone（每个 Milestone 均可独立编译并通过测试）

## Milestone 1：全仓库 `SPINLOCK_INIT` 与 `spin_is_locked()` 抽象前置清理

**目标**：在不改变锁底层算法的前提下，消除全仓库对 `spinlock_T.lock` 内部字段与 `{ 1 }` 魔数的直接依赖，为 Milestone 2 零风险切换 union 布局铺路。

### 改动范围

1. `kernel/include/arch/aarch64/spinlock.h` & `kernel/include/arch/x86_64/spinlock.h`：

   * 新增 `raw_spin_is_locked(const spinlock_T *lock)`（先按当前 `1=unlocked, 0=locked` 实现）。

2. `kernel/include/sync/lockdep_spin.h`：

   * 在 `#ifdef CONFIG_KERNEL_LOCKDEP` 外部统一新增 `spin_is_locked(const spinlock_T *lock)`，直接委托 `raw_spin_is_locked(lock)`。

3. 清理内核全部直接 `.lock` / `{ 1 }` 点位（含 `platform/pl011.c:76-77`、`driver/testchan.c:22-31,256`、`user_mm_quiesce.c:43,72,90`、`gicv3_its.c:137,875`、`selftest/test_uaccess.c:510` 及其余 30 余处），统一改为 `SPINLOCK_INIT` / `spin_init()` / `raw_spin_init()` / `spin_is_locked()` / `raw_spin_is_locked()`。

4. 清理 `hosttests/cases/` 与 `hosttests/mock/` 全部直接 `.lock` / `{ 1 }` 点位（含 `test_aarch64_color_printk_abi.c`、`test_procfs_suite.c`、`test_pty_winsize.c`、`test_sched_exec.c`、`test_sched_wait_futex_suite.c`、`test_smp_boot_sync_suite.c`、`test_socket_net_readiness.c`、`test_tty_job_control.c`、`test_x86_aslr_exec.c`、`test_x86_backing_residency.c`、`test_boot_*`、`blocker_runtime.h`、`sched_notify_test_runtime.h`、`poll_clocksource_stub.c`、`serial_sink_stub.c`、`user_vm_runtime.c` 等）。

### 验收门禁

* `grep` 审计确认 `kernel/` 与 `hosttests/`（除 `spinlock.h` 自身与独立 mock `uwrite_cow`）零 `.lock = 1` / `.lock == 0` / `spinlock_T.*= { 1 }` 残留；

* `check-test-catalog` + 全部受影响 `test-host-case` PASS；

* `x86_64-clang` 与 `aarch64-clang` 内核编译 0 warning / 0 error。

* **提交**：`refactor(sync): normalize spinlock initializers and add spin_is_locked()`

## Milestone 2：双架构 `spinlock_T` 升级为 8 字节 FIFO Ticket Lock

**目标**：将 `aarch64`（ARMv8.0 LL/SC + `wfe`）与 `x86_64`（`lock xaddl` + `pause`）的 `raw_spin_*` 统一升级为无 strict-aliasing UB 的 8 字节 union Ticket Lock，并补充完整宿主机并发与回绕单测。

### 改动范围

1. `kernel/include/arch/aarch64/spinlock.h`：

   * 定义 `_Alignas(8) union { uint64_t raw; struct { uint32_t owner; uint32_t next; } ticket; }` 与 `SPINLOCK_INIT { .raw = 0ULL }`，加 `_Static_assert(sizeof(spinlock_T) == 8 && _Alignof(spinlock_T) == 8)`；

   * 实现 ARMv8.0 LL/SC 取号 + `ldaxr`/`wfe` 等待（显式 `"=&r"`、`"cc"`、`"memory"` 约束）+ relaxed-load & `stlr` 解锁；

   * 实现 64 位原子 `raw_spin_trylock`（含早退 `clrex`）与 `raw_spin_is_locked`（基于 `&lock->raw`）；

   * 保留 `#ifdef OS01_CONC_TEST` 与 `#ifdef OS01_HOST_TEST` 路径。

2. `kernel/include/arch/x86_64/spinlock.h`：

   * 统一 8 字节 union `spinlock_T` 与 `SPINLOCK_INIT`；

   * 实现 `lock xaddl` 取号 + `pause` 等待 + relaxed-load & release 解锁；

   * 实现 64 位 `lock cmpxchgq` `raw_spin_trylock` 与 `raw_spin_is_locked`（基于 `&lock->raw`）；

   * 保留现有 `OS01_CONC_TEST`（`det_sched_irq_save/restore`）与 `OS01_HOST_TEST` 路径。

3. 同步更新 `kernel/arch/aarch64/boot/main.c:488` 等注释，以及 `hosttests/mock/{aarch64_signal_delivery/arch/spinlock.h,fb_resolution_runtime.h}`。

4. 新增宿主机单测 `hosttests/cases/test_spinlock_ticket.c`，并在 `config/test-catalog.json` / `config/test-scenarios.json` 注册：

   * 布局断言（`sizeof == 8`, `_Alignof == 8`, BSS 零初始化即未锁）；

   * 基本 `lock`/`unlock`/`trylock`/`spin_is_locked` 语义；

   * `owner`/`next` 跨越 `UINT32_MAX -> 0` 回绕测试；

   * 多线程 pthread 并发互斥 + FIFO 公平性/无饿死压测。

### 验收门禁

* `check-test-catalog check-scenarios` PASS；

* `test_spinlock_ticket` + `test_percpu_dynamic` + `test_sched_layout_offsets` + `test_smp_boot_sync_suite` + 全部受影响单测 PASS；

* `x86_64-clang`、`aarch64-clang`（`qemu-virt` / `rpi5` / `opi6plus`）内核编译 PASS；

* QEMU `aarch64` SMP（1/2/4 核 × 3 轮）PASS。

* **提交**：`feat(sync): upgrade x86_64 and aarch64 spinlock_T to fair ticket lock`

## Milestone 3：AArch64 用户根页表批量准入（`VMM-BATCH`）与端到端验收

**目标**：消除 `fork()` / `exit()` / `munmap()` / `mprotect()` 逐页重复进入 `prepare_4k_root()` 的双全局锁放大器，同步补齐 mock 与静态门禁审计，完成双架构与 QEMU 回归。

### 改动范围

1. `kernel/include/arch/aarch64/vmm_backend.h` & `kernel/arch/aarch64/memory/vmm_backend.c`：

   * 实现 `struct aarch64_vmm_user_batch`、`arch_vmm_user_batch_begin()`、`arch_vmm_user_batch_map_4k()`、`arch_vmm_user_batch_update_4k()`、`arch_vmm_user_batch_unmap_4k()`；

   * 保持全部既有 `arch_vmm_*_4k()` 单页接口行为与 `prepare_4k_root()` 模式完全不变。

2. `kernel/arch/aarch64/memory/user_vm_fork.c`：

   * `user_vm_clone_fork()` 在 `borrow` 前对 `child_root`、`parent_root` 各做一次 `arch_vmm_user_batch_begin(..., true, ...)`；

   * `borrow`、`commit` 与 `fail` 回滚全部切换为批量接口。

3. `kernel/arch/aarch64/memory/user_vm_leaf.c` & `kernel/arch/aarch64/memory/user_vm_policy.c`：

   * 增加 `arch_user_vm_remove_batch()`，将 `remove_leaf_walk_cb()`（覆盖 `munmap`/`exec`/`exit`）及 `mprotect` 批量页表更新接入 `arch_vmm_user_batch_*`。

4. Mock 与单测同步：

   * `hosttests/mock/user_vm_runtime.c`：新增 `arch_vmm_user_batch_{begin,map_4k,update_4k,unmap_4k}` 桩函数（保证 `test_user_vm` 链接与运行通过）；

   * `hosttests/cases/test_vmm_gate_suite.c`：在 `k_vmm_backend_entries` 注册 `arch_vmm_user_batch_begin`（`via_prepare = 1`），新增用例验证拒绝 `kernel_map`/未知根/已发布根，以及批量 `fork` + `unmap` 仅触发 $O(1)$ 次 `owns_root`/`root_busy` 检查。

### 验收门禁

* `check-test-catalog check-scenarios` PASS；

* 全量相关宿主机单测（`test_spinlock_ticket`、`test_vmm_gate_suite`、`test_user_vm`、`test_aarch64_pt_suite`、`test_sched_fork`、`test_sched_exec`、`test_sched_layout_offsets`、`test_percpu_dynamic`、`test_smp_boot_unified` 等）PASS；

* `x86_64-clang` 与 `aarch64-clang`（`qemu-virt`、`rpi5`、`opi6plus`）生产内核编译 + M3.1 符号隔离审计 PASS；

* QEMU `aarch64-clang` SMP E2E（`cpus=1,2,4 × 3`）PASS；

* 附带 OPI6P 实机复测清单（12/16 线程并发 `fork`/`exit` 0 `[hang]` 验证）。

* **提交**：`perf(aarch64/mm): batch prepare_4k_root admission across fork and bulk unmap`