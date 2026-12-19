# ospkg v2 任务 7 故障恢复与启动边界验收记录

日期：2026-12-19（验证跨至 2026-12-20 凌晨）

## 提交与目标

- O（OS01）本提交：父提交 `c8f35968`（`feat(ospkg): add v2 preflight, queries and cleanup`），内容为任务 7 的双盘 v2 E2E、启动前同步恢复与维护 shell、事务提交/回滚边界、损坏备份保护及文件模式传播链。
- P（os01-packages）无改动，保持任务 4 提交 `15276dd4dac801229334278e272ec01581579623`。
- 目标与 ABI：
  - `x86_64-clang`：`x86_64` / `x86_64-sysv` / `x86_64-uefi`。
  - `aarch64-clang`：`aarch64` / `aarch64-aapcs` / `qemu-virt`。
- 兼容保留：`qemutests/ospkg_e2e.py` 默认仍走 v1 手工制盘；v1 legacy 包路径、配置保留、内核 `.BAK`/`reboot_pending` 与测试源保持通过。全量测试入口与 v1 行为未改。

## 实现摘要

- v2 E2E 夹具与入口：新增 `config/packages/ospkg-v2-sentinel/`、`tools/tests/fixtures/ospkg-v2/sentinel.sh`、`config/image-sets/test-ospkg-v2-{preinstalled,uninstalled}.json`、`scripts/prepare_ospkg_v2_e2e.py`、`qemutests/ospkg_v2_e2e.py`；`qemutests/ospkg_e2e.py` 增加 `--mode v2` 分派；`mk/components/test-qemu.mk` 新增顶层 `make OS01_SYSTEST=1 test-ospkg-v2`，拒绝 `KERNEL_SELFTEST=1`，在专用目录生成两块独立可写盘；`mk/components/ospkg.mk` 将 `OS01_SYSTEST` 构建目录隔离到 `/systest`；`mk/components/run.mk` 增加帮助信息。
- v2 runner 用例：`functional_preinstalled`、`functional_uninstalled`、`backup_post_swap`、`commit_mid`、`db_published`、`rollback_mid`、`corrupted_backup`。预装/后装均完成本地快照查询、卸载和重装；中断用例在冷启动后核对恢复早于哨兵、提交前旧代/提交后新代与再次冷启动幂等；损坏必需备份用例核对无哨兵、无 SYSINIT、无 testd，串口维护 shell 可执行 `/bin/busybox echo MAINT_BUSYBOX_OK` 并可关机，离线 `e2fsck -fn` 通过，日志与备份证据保留。
- 事务与恢复（`user/ospkg/ospkg_txn.c`、`ospkg_db.c`、`ospkg_apply.c`、`ospkg.h`）：
  - 新增 `COMMITTED` 状态与 `commit_db_sha256`、`backup_manifest`、`commit_db_changed`、`post_commit_links`、`reboot_required`、`discard_backup` 字段；新增数据库内容摘要与文件摘要函数。
  - 所有新事务在替换载荷前持久化备份快照标记 `txn_id` 与 `backup.sha256`；提交点以 `installed.db` 原子发布为准，提交前先持久化预期数据库摘要，`DB_PUBLISHED` failpoint 位于数据库发布后、后续收尾前。
  - `ospkg_recover`：`COMMIT` 时比较当前数据库文件摘要决定 finish-commit 或 rollback；`COMMITTED`/`CLEANUP` 只执行幂等清理；`ROLLBACK_APPLY` 继续完成回滚；`DOWNLOAD`–`BACKUP` 清理未提交新快照。
  - `do_rollback_apply` 先调用 `prevalidate_rollback` 校验快照目录、事务标记、`PKGINFO.prev`、文件清单、`installed.db`、每个备份文件摘要及 boot `.BAK` 摘要；任何必需证据损坏返回 `OSPKG_ERR_RECOVER` 且不修改事务、数据库、文件清单或备份证据；成功滚回消耗快照（`discard_backup=1`）；成功提交保留 `.prev`。
  - `do_finish_commit` 按 `post_commit_links` 恢复受管系统命令链接，按 `reboot_required` 写入 `reboot_pending`，随后推进 `COMMITTED`→`CLEANUP`；`do_cleanup` 仅在回滚或显式 `discard_backup` 时删除 `.prev`。
  - v2 预检：当前 boot 存在活跃 `reboot_pending` 时拒绝写事务（`OSPKG_ERR_IO`）；kernel/boot 必须单包并要求匹配平台/ABI；v2 包校验域为 `runtime`、架构、平台与 ABI；已安装 v2 protected 包拒绝在线变更与在线回滚。
- 启动边界（`user/init.c`）：PID 1 在 `run_testd_if_present()` 与 `parse_inittab()` 之前同步 fork/exec `/bin/ospkg recover`；失败时打印 `init: ospkg recover failed` 并进入 BusyBox 维护 shell，维护 shell 直接 exec `/bin/busybox ash`（argv 为 `{"ash"}`），处理 SIGUSR1/SIGUSR2/SIGTERM 关机/重启信号，不启动 testd、inittab、SYSINIT 或任何可选服务。
- 文件模式传播链：修复 `open(O_CREAT, mode)` 到内核 `open/openat`、VFS `create` 及 ext2/tmpfs/fat 的 mode 传递，使 v2 首装登记文件按清单权限落盘并通过 `ospkg verify`；同步 `hosttests/include/fs/vfs.h` 与 `test_vfs_mount_tree.c`。
- v1 aarch64 可写盘：`MachineProfile` 增加 `writable` 并由 `MachineSession` 传给 aarch64 QEMU 参数；v1 `qemutests/ospkg_e2e.py` 的 `_boot_profile` 设置 `writable=True`，使其已复制的 scratch 盘可写，不改变其他只读测试场景。
- 宿主测试：`hosttests/cases/test_ospkg_txn.c` 新增 `test_v2_recovery_boundaries()`，覆盖 `DB_PUBLISHED` 完成提交、`CLEANUP_MID` 仅清理、v2 install `COMMIT_MID` 回滚、v2 remove 的 `COMMIT_MID` 后在 `ROLLBACK_MID` 再次中断并幂等恢复、损坏必需备份时保留证据且修复后恢复成功、protected 包拒绝在线 remove/rollback。

## 验证命令与结果

### 宿主与静态检查

- `make test-host-case HOST_TEST_BINARIES="test_ospkg_core test_ospkg_txn"`：`PASS: test_ospkg_core`、`PASS: test_ospkg_txn`。
- `make test-host-case HOST_TEST_BINARIES="test_vfs_mount_tree test_vfs_iops_fops test_vfs_basic"`：3 个全部 PASS。
- `make HOST_TEST_JOBS=8 test-host`：`[run_hosttests] 369 binary(ies) run, overall exit 0`，375 条 `PASS:` 记录；附加 Python 检查（`test_user_build` 8/8、`check_ptls_fixture`、`test_kernel_headers` 2/2、`test_cursor_icon` 12/12）通过。
- `python3 tools/tests/test_pkg_image.py`：12/12 通过。
- `make check-test-catalog && make check-scenarios`：无目录漂移；519 scenarios 通过校验。
- `make PROFILE=x86_64-clang ospkg` 与 `make PROFILE=aarch64-clang ospkg`：均成功；对生成 ELF 执行 `strings` 检查 `local-repo|local_repo|ospkg_load_local_repo_index` 两架构均为 0。
- `git diff --check`：通过。

### v2 双架构 E2E

- `make OS01_SYSTEST=1 PROFILE=x86_64-clang test-ospkg-v2`：`ALL CASES PASSED (x86_64)`，7 个用例全部 PASS；运行目录 `build/x86_64-clang/ospkg-v2-e2e/runs/run-20261219T175458Z-2125000`。
- `make OS01_SYSTEST=1 PROFILE=aarch64-clang test-ospkg-v2`：首次运行 `run-20261219T180004Z-2144586` 的 `corrupted_backup` boot1 因 aarch64 virtio-blk 超时（串口 `virtio-blk: TIMEOUT ...`）导致锁获取返回 IO 而进入维护 shell，未出现完整正常启动；其余 6 个用例 PASS。随后在无并发负载下重跑 `run-20261219T180641Z-2150488`：7 个用例全部 PASS，`ALL CASES PASSED (aarch64)`。该失败为 QEMU 设备超时导致的偶发环境问题，重跑通过。

### v1 双架构回归

- `python3 qemutests/ospkg_e2e.py --arch x86_64`：`ALL CHECKS PASSED (x86_64)`；包括 `update/list/install`、`COMMIT_MID` 恢复、v2 升级孤儿清理与配置 `.ospkg.new` 保护、rollback、内核 FAT32 原子更新与 `reboot_pending`、Boot 1 离线 `e2fsck -fn` 通过、跨 `boot_id` 重启后 `recover` 清理 `reboot_pending`。最终修改 `MachineProfile.writable` 后再次运行仍 `ALL CHECKS PASSED (x86_64)`。
- `python3 qemutests/ospkg_e2e.py --arch aarch64`：最初启动超时，串口显示 init 同步 `ospkg recover` 写锁失败；排查确认 aarch64 QEMU 在 `snapshot=False` 时把 scratch 启动盘设为 `readonly=on`，而 x86 路径未加只读。为 `MachineProfile` 增加 `writable` 并在 v1 profile 设置 `writable=True` 后重跑：`ALL CHECKS PASSED (aarch64)`，配置保留、内核更新与 Boot 2 重启恢复全部通过。

## 已知项与回退

- 全量 `make test-static` 的既有 `assertion-policy` 失败（`qemutests/test_build_incremental.py:924`）与 `tools/tests/test_aarch64_uefi_images.py` 陈旧断言同任务 1/5/6 记录，本次未改动。
- `corrupted_backup` 用例在 aarch64 上曾遇到一次 QEMU virtio-blk 超时；失败时串口明确进入维护 shell 且不启动服务，重跑通过。未修改内核 virtio 超时策略。
- 回退本提交恢复父提交的 ospkg/init/内核文件模式行为与 v1 harness；已部署 v2 数据库的系统回退须使用匹配的旧镜像与备份，旧 v1 客户端指向独立 v1 源，不直接写 v2 `installed.db` 或 v2 文件清单；本提交不提供 v2→v1 数据库原地降级。
