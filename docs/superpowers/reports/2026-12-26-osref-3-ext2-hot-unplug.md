# OSREF-3 ext2 写乱序与挂载中拔盘验收报告

日期：2026-12-26
分支：`feat/osref-3-ext2-hot-unplug`
工作树：`.worktrees/osref-3-ext2-hot-unplug`
基线：`a467ee14`

## 实施摘要

| 任务 | 提交 | 内容 |
| --- | --- | --- |
| Task 1 | `537b7518` | `crash_disk.{h,c}` 新增 M4 脚本化回放（`crash_span_t`、`crash_disk_replay`）、`crash_disk_arm_flush_eio` 与后端回调计数（`write_calls`/`flush_calls`/`flush_eio_hits`）；新增 `test_m4_replay`、`test_m4_failed_io` |
| Task 2 | `d143d617` | `ext2_vfs_rename` 传播目标查找非 `-ENOENT` 错误，并增加同目录、普通文件、等长、同扇区单扇区原位提交；`ext2_write_locked` 对所有增长（含已分配块内扩展与部分写前缀）先 barrier 再写 inode，成功后才更新活动节点大小；新增 `test_rename_sector_commit`、`test_rename_lookup_error`、`test_growth_barrier`、`test_partial_write_publication` |
| Task 3 | `bbf74646` | 新增 `ext2_offline.{h,c}`（独立 POSIX 编译，封装 `mke2fs` 与 `e2fsck -fn`，强制 `LC_ALL=C` 并检测 e2fsprogs 1.47.x `-fn` 退出 0 但打印 `"Fix? no"` 的汇总计数错误）；在 `test_ext2_bcache_suite.c` 增加 `m4_script_at` / `verify_m4_cuts` 与 `test_strict_ext2_fixture` |
| Task 4 | `a96e2a1b` | 新增挂载中拔盘矩阵 `test_m4_mounted_unplug`、`test_m4_growth_unplug`（9 个故障点、同名重挂隔离、原始镜像双检与直读遍历验证）；更新 `config/test-scenarios.json` 与 `config/test-catalog.json` |
| Task 5 | 本提交 | `qemutests/usb_hotplug_e2e.py` 追加 5d/5e RW 改名拔盘恢复、`check_rw_recovery`、`check_lockdep` 与 `--require-lockdep`；`qemutests/test_qemu_platform_runners_suite.py` 新增 2 项单测；更新 `docs/fs/filesystem.md` |

## 验证结果

### 1. 宿主测试 `test_ext2_bcache_suite`（约 10.3s）

- **通用 M4 矩阵**（9 个工作负载，全部 0 Tier-1 错误，满足 60s 默认超时）：
  - `create_and_unlink`: slices=207, non_prefix=52, tier2_slices=189, max_tier2=4
  - `mkdir_and_rmdir`: slices=351, non_prefix=89, tier2_slices=318, max_tier2=7
  - `symlink_fast_and_long`: slices=114, non_prefix=25, tier2_slices=101, max_tier2=4
  - `write_past_direct_and_truncate`: slices=310, non_prefix=157, tier2_slices=141, max_tier2=17
  - `rename_new_and_overwrite_file`: slices=191, non_prefix=13, tier2_slices=180, max_tier2=4
  - `rename_dir_and_overwrite_empty_dir`: slices=200, non_prefix=10, tier2_slices=194, max_tier2=5
  - `dirent_growth_and_cross_sector_split`: slices=1240, non_prefix=276, tier2_slices=1184, max_tier2=5
  - `multigroup_batch_free_and_dirs`: slices=648, non_prefix=326, tier2_slices=621, max_tier2=22
  - `mixed_workload_and_remount`: slices=515, non_prefix=168, tier2_slices=464, max_tier2=9
- **严格挂载中拔盘矩阵**（原始镜像逐片 `EXT2_CHK_CLEAN` + `e2fsck -fn` + 生产 VFS 同名重挂直读遍历）：
  - `m4-strict-rename`: slices=33, dual=33, remount=33, unique=12, non_prefix=10, partial=12
  - `m4-strict-growth`: slices=11, dual=11, remount=11, unique=3, non_prefix=0, partial=0
- **回归测试**：`test_ext2_bmap`、`test_vfs_mount` 均 PASS。
- **目录与场景校验**：`scan_tests: OK (no catalog/fragment drift)`；`Catalog valid: 583 scenarios passed validation.`

### 2. Python Runner 单测

- `python3 qemutests/test_qemu_platform_runners_suite.py`: `Ran 62 tests in 9.014s — OK (skipped=1)`（含新增 `test_usb_hotplug_rw_recovery`、`test_usb_hotplug_lockdep_gate`）。

### 3. 双架构 USBHP-5（`KERNEL_LOCKDEP=1 IMAGE_SET=compat`）

- **aarch64 (`qemu-virt`)**: **PASS**（全部 5a–5e 阶段通过，`IRQ=msix irq_delta=1622 irq_wakes_delta=126 poll_fallbacks=0`，`--require-lockdep` 门禁通过，`boot_violations=0` 且无 `[lockdep] VIOLATION`）。
- **x86_64 (`q35`)**: 全部 5a–5e 阶段与 IRQ 检查均通过（`IRQ=msix irq_delta=1639 irq_wakes_delta=89 poll_fallbacks=0`），`[lockdep] boot_violations=0 classes=64 edges=7 overflow=0x0`；但 `--require-lockdep` 门禁 **FAIL**，命中既有 ACPI 锁检查告警：
  - `[lockdep] VIOLATION SELF_DEADLOCK at acpi/uacpi_osal.c:452 (held=lock[86] new=lock[86])`
  - 该问题位于 `acpi/uacpi_osal.c`，与本次 ext2/VFS/bcache/USB 变更无关，按门禁要求如实记录、未跳过。

### 4. 其他套件状态（新鲜 worktree 环境限制）

- `make test-host`：在 `test_doom_config.c` 处因 `doomgeneric-dev` 尚未物化（`doomtype.h` 缺失）退出 2；其余已编译宿主测试均通过。
- `make test-static`：`header-object-audit`、`stack-frame-audit`、`driver-model-boundary` 均 PASS；`gui-build-audit` 在运行 `make image` 之前退出 1。

## 后续建议

- 单独跟踪修复 `acpi/uacpi_osal.c:452` 的 `SELF_DEADLOCK` lockdep 告警后，重跑 x86_64 `usb_hotplug_e2e.py --require-lockdep` 以闭合全门禁。
