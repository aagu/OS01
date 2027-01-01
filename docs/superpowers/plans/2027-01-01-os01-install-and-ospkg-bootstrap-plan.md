# OS01 目标盘安装器（`os01-install`）与 `ospkg --root` 自举同步实施计划

> **日期**：2027-01-01 **修订**：v2（吸收架构评审意见）
>
> **关联规范**：`2027-01-01-os01-install-and-ospkg-bootstrap-design.md`

按「单里程碑独立可编译、可验证、可独立提交」拆分为 **3 个递进里程碑**：

## M1：`ospkg --root` 空根自举修复与统一 `ospkg_sync_system_state()`

* **目标**：使 `ospkg --root <empty_dir>` 能从零自举安装 v2 软件包，统一 `system.list` 路径兼容，并在包事务提交/卸载/回滚后以单趟原子操作维护 `/etc/inittab`、BusyBox applet 软链接与 `files/system.list` 校验记录（确保 `ospkg verify` 全绿）。

* **改动文件**：

  1. `user/ospkg/ospkg.h`：

     * `ospkg_ctx_t` 新增 `repo_conf_override[OSPKG_MAX_PATH]`；

     * 声明 `ospkg_sync_system_state(const ospkg_ctx_t *ctx, const ospkg_db_t *db)` 及 `ospkg_system_list_resolve_read_path()`。

  2. `user/ospkg/ospkg_util.c`：

     * `ospkg_read_platform()` 与 `ospkg_read_boot_id()` 在 `#ifndef OS01_HOST_TEST` 且 `ctx->root[0] != '\0'` 时，先用 `stat()` 确认 `<root>/proc/{platform,boot_id}` 不存在，再回退读取宿主 `/proc/platform`、`/proc/boot_id`（`OS01_HOST_TEST` 下严禁回退宿主路径）。

  3. `user/ospkg/ospkg_repo.c`：

     * `ospkg_load_repo_conf()` 优先读取 `ctx->repo_conf_override`；未指定时先用 `stat()` 检查 `<root>/etc/ospkg/repo.conf`，仅在 `#ifndef OS01_HOST_TEST` 且 `ctx->root[0] != '\0'` 且文件不存在时只读回退宿主 `/etc/ospkg/repo.conf`。

  4. `user/ospkg/ospkg_db.c` & `user/ospkg/ospkg_apply.c`：

     * 统一 `system.list` 读取辅助：优先 `<root>/var/lib/pkg/files/system.list`，不存在时只读回退 `<root>/var/lib/pkg/system.list`（兼容 `tools/pkg/compose.py:922` 与 `tools/tests/fixtures/ospkg-v2/`）；

     * 将 3 处 `reboot_pending` 逻辑（`ospkg_apply.c:827-832` 写入、`1122-1129` 预检、`3060-3062` `batch_reboot_required` 提示）全部门控在 `ctx->root[0] == '\0'` 下；

     * 持久化 `<root>/var/lib/pkg/meta/<pkg>.{startup,applets}`（安装/升级写、卸载删、备份恢复同步处理；`startup` 按前两个 `:` 拆分，`applets` 按 `compose.py:630-647` 确定提供者二进制）；

     * 实现单趟 `ospkg_sync_system_state(ctx, db)`：先原子生成 `<root>/etc/inittab`（含无 `tty1` 时兜底 `tty1:respawn:/bin/busybox ash`）并计算其 `sha256`/`size`，再计算非遮蔽 applet 软链接并同步 `<root>/bin/*`，最后**单次原子重写 `<root>/var/lib/pkg/files/system.list`**（同时包含 `/etc/inittab` `file` 记录与所有系统 `symlink` 记录）。

  5. `user/ospkg/main.c`：

     * 新增 `--repo-conf <path>`、`--platform <name>`（在 `ospkg_ctx_init()` 后正确覆盖 `ctx.platform` 并置 `ctx.has_platform = true`）及 `sync-system` 子命令。

  6. `hosttests/cases/test_ospkg_suite.c`（或独立 `test_ospkg_bootstrap.c`）、`config/test-scenarios.json`：

     * 覆盖空 `--root` 自举（验证已有 `installed.db` v2 头填充、3 处 `reboot_pending` 门控、`--platform`/`--repo-conf`）、`startup`（含命令内 `:` 与 `tty1` 兜底）、`applets`（创建与原生遮蔽）、`system.list` 双路径兼容以及同步后 `ospkg_verify_installed()` 返回 0；

     * 运行 `python3 tools/tests/scan_tests.py --root /tmp/OS01 --emit /tmp/OS01`。

* **M1 验收门禁**：

  * `python3 scripts/audit_libc_api.py --audit`、`check-test-catalog`、`check-scenarios` 全过；

  * `ospkg` 全部宿主机单测全绿；

  * 双架构（`x86_64-clang`、`aarch64-clang`）`ospkg.elf` 编译通过。

## M2：专用装机编排工具 `/bin/os01-install`（`--from-repo` + `--from-live`）

* **目标**：实现独立于 `ospkg` 的装机工具 `/bin/os01-install`，串联分区格式化、临时挂载、完整骨架目录、在线/离线安装、双架构 `/boot` 引导部署与异常自动清理。

* **改动文件**：

  1. `scripts/gen_install_profiles.py`：

     * 读取 `config/image-sets/{base,ssh,desktop,compat}.json` 生成 `image_sets_gen.h`，确保预设包集合零手工漂移。

  2. `user/os01_install/app.mk`：

     * 复用 `user/diskfmt/cli_common.c`；

     * 显式声明 `APP_CFLAGS += -I$(OBJ_DIR)/os01_install`、`$(OBJ_DIR)/os01_install/image_sets_gen.h` 生成规则及 `$(OBJ_DIR)/os01_install/main.o: $(OBJ_DIR)/os01_install/image_sets_gen.h` 先决条件。

  3. `user/os01_install/main.c`：

     * CLI 解析与 5 道安全闸门（整盘、非只读、未挂载、容量底线、TTY 确认/`--yes`）；

     * 编排 `/bin/mkpart` → `/bin/mkfs.vfat` → `/bin/mkfs.ext2` → `mount` → 完整骨架目录（含 `/home`、`/opt`、`/opt/test`、`/etc/dropbear`、`/var/lib/pkg/files`、`/var/lib/pkg/meta`）→ `--from-repo` / `--from-live` → `boot_copy` → `ospkg --root verify` → `sync` + `umount` + 异常清理。

  4. `user/os01_install/live_clone.c` & `user/os01_install/boot_copy.c`：

     * `live_clone.c`：按 `installed.db` + `files/*.list` + `system.list`（兼容 `/var/lib/pkg/files/system.list` 与 `/var/lib/pkg/system.list` 并统一落盘到 `<mnt>/var/lib/pkg/files/system.list`）+ `meta/*` 白名单复制，排除 `cache/`、`backup/`、`txn.log`、`reboot_pending`、`lock`、`/var/log/*`、`/etc/dropbear/*_host_key`；

     * `boot_copy.c`：按架构复制 `/boot` 文件（AArch64：`EFI/BOOT/BOOTAA64.EFI` + `kernel.elf` + `config.txt`；x86_64：`EFI/BOOT/BOOTX64.EFI` + `kernel.bin`，源路径大小写兼容探测，目标路径严格匹配 `mk/components/image.mk:199-201`）。

  5. `user/Makefile` & `config/packages/apps/recipe.json`：

     * 追加 `os01_install` 至 `USER_DYNAMIC_PROGRAMS`，并映射 `artifact/os01_install.elf` → `/bin/os01-install`。

  6. `hosttests/cases/test_os01_install.c`、`hosttests/mk/fs.mk`、`config/test-scenarios.json`：

     * 覆盖 `--from-live` 克隆过滤与 `system.list` 双路径兼容、`boot_copy` 双架构文件名、`--dry-run` 零写入与安全防线拒绝用例。

* **M2 验收门禁**：

  * `test_os01_install` 与 `ospkg` 宿主机单测全绿；

  * `check-test-catalog` & `check-scenarios` 无漂移；

  * 双架构（`x86_64-clang`、`aarch64-clang`）`os01_install.elf` 动态 ELF 构建通过。

## M3：双架构 QEMU 二阶段自举 E2E 门禁与 OPI6PLUS 真机清单

* **目标**：验证通过 `os01-install` 装出来的磁盘能**脱离原启动盘独立自举**进入完整 OS01 系统。

* **改动文件**：

  1. `qemutests/os01_install_e2e.py`（`@os01-test`，双架构 `x86_64` / `aarch64`）：

     * **Boot 1（装机）**：启动 OS01 + 空白 256 MiB 副盘（USB MSC），执行 `os01-install --from-live --yes /dev/<usb>`，断言退出码 0 并 `poweroff`；

     * **Boot 2（脱原盘独立启动）**：**仅挂载新装 256 MiB 盘**重新拉起 QEMU（`storage="usb"` 时传 `usb_readonly=False` 或 `snapshot=True`），验证进入 shell、`lsblk`（根盘与 `/boot` 正常挂载）、`/etc/inittab`、`test -L /bin/sh`、`ospkg verify` 返回 0 并干净 `poweroff`。

  2. `mk/components/test-qemu.mk`、`mk/components/test-aarch64.mk`、`config/test-scenarios.json`：

     * 新增 `test-qemu-os01-install` 与 `test-aarch64-os01-install` 目标并同步测试目录。

  3. `docs/superpowers/reports/2027-01-01-opi6p-tf-install-hw-checklist.md` & `docs/roadmap.md`：

     * 编写 OPI6PLUS 真机装机与拔 U 盘独立启动验收清单，更新路线图记录。

* **M3 验收门禁**：

  * 全量 `test-host` 通过；

  * `test-qemu-os01-install`（x86_64）与 `test-aarch64-os01-install`（aarch64）双架构二阶段自举 E2E 全绿；

  * OPI6PLUS 真机按清单完成 U 盘安装到 `/dev/usbb` → 拔 U 盘从 TF 卡独立启动闭环。

## 提交拆分建议

1. `docs(install): add os01-install and ospkg bootstrap design spec and plan`

2. `feat(ospkg): fix --root bootstrap fallbacks and unified system state sync`（M1）

3. `feat(user): add os01-install utility with --from-repo and --from-live modes`（M2）

4. `test(qemu): add dual-arch os01-install reboot E2E gate and OPI6PLUS hw checklist`（M3）