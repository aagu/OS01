# OS01 目标盘安装器（`os01-install`）与 `ospkg --root` 自举同步设计规范

> **日期**：2027-01-01　**修订**：v2（吸收架构评审 2 项 BLOCKER + 4 项 MAJOR + 4 项 MINOR 意见）  
> **基准**：`master`（含 TF 卡 `mkpart`/`mkfs.vfat`/`mkfs.ext2` 合入后）  
> **目标平台**：Orange Pi 6 Plus（`aarch64-opi6plus`）及 `x86_64` / `aarch64` 全平台通用  
> **关联前序**：`docs/superpowers/specs/2027-01-01-tf-storage-partition-mkfs-design.md`

---

## 1. 背景与目标

OS01 已具备在运行态对次级磁盘（如 OPI6PLUS 板载 USB TF 卡 `/dev/usbb`）进行 GPT 分区（`/bin/mkpart`）、FAT32/EXT2 格式化（`/bin/mkfs.vfat`、`/bin/mkfs.ext2`）以及 `BLKRRPART` 免重启热重扫的能力。下一步目标是从 U 盘启动 OS01 后，将完整的 OS01 软件包与引导文件安装到 TF 卡，使 TF 卡能够**拔掉 U 盘独立启动**，且启动后的系统包库与官方构建镜像 100% 等价（可直接通过 `ospkg verify`、`ospkg upgrade`、`ospkg install`）。

本设计采用**薄编排器 + 单一包管理后端**架构：
- **专用装机工具 `/bin/os01-install`**（独立于 `ospkg`）：负责整盘安全校验、分区格式化、临时挂载、根文件系统骨架目录、两种安装源编排（`--from-repo` 在线装包 / `--from-live` 纯离线克隆）、`/boot` 引导部署与异常自动回滚清理。
- **`ospkg` 通用自举增强**（保持 `ospkg` 纯包管理职责，不混入分区/挂载逻辑）：修复 `--root <dir>` 对空目标根的自举缺陷，统一 `system.list` 路径并实现单一原子的 `ospkg_sync_system_state()`，同步维护 `/etc/inittab`、BusyBox applet 软链接与 `files/system.list` 校验记录。

### 非目标（本阶段不做）
- 不实现内核 `SYS_chroot` / `os01-chroot`（装机流程不需要 `chroot`，后续可作为独立救援特性演进）。
- 不在本阶段将 `kernel-*` / `boot-*`（含 `/boot/config.txt`）接入 `ospkg` v2 在线签名仓库（本阶段统一从运行系统的 `/boot` 部署同平台同版本引导文件）。
- 不修改 `installed.db` v2 线缆格式或破坏现有已部署镜像与 `tools/tests/fixtures/ospkg-v2/` 兼容性。

---

## 2. `ospkg --root` 自举修复与系统元数据同步

### 2.1 空目标根（`--root <dir>`）下的 4 项修复

| 缺陷 | 当前代码位置与问题 | 修复方案 |
|------|--------------------|----------|
| 1. `/proc/platform` 与 `/proc/boot_id` 错拼 `--root` | `user/ospkg/ospkg_util.c:140-180` 中 `ospkg_read_platform()`、`ospkg_read_boot_id()` 调用 `ospkg_join_root(ctx, "/proc/...")`，空目标盘不存在 `<root>/proc/*`，导致 `ctx->has_platform == false`，`ospkg update` 失败 | 新增 CLI 标志 `--platform <name>`（在 `ospkg_ctx_init()` 后显式写入 `ctx.platform` 并置 `ctx.has_platform = true`，或直接作为参数传入 `ospkg_ctx_init()`）；目标机（`#ifndef OS01_HOST_TEST`）下当 `ctx->root[0] != '\0'` 且先用 `stat()` 确认 `<root>/proc/{platform,boot_id}` 不存在时，回退读取宿主 `/proc/platform` 与 `/proc/boot_id`。**`OS01_HOST_TEST` 下禁止隐式回退宿主路径**，防止宿主机环境污染负向单测 |
| 2. `/etc/ospkg/repo.conf` 鸡生蛋死锁 | `user/ospkg/ospkg_repo.c:114-128` 中 `ospkg_load_repo_conf()` 只读 `<root>/etc/ospkg/repo.conf`，空目标盘装 `base-files` 前不存在该文件 | 新增 `--repo-conf <path>` 选项；未显式指定时，先用 `stat()` 检查 `<root>/etc/ospkg/repo.conf`，目标机（`#ifndef OS01_HOST_TEST`）下若 `ctx->root[0] != '\0'` 且该文件不存在，则只读回退到宿主 `/etc/ospkg/repo.conf`（不写入 `<root>`，`base-files` 安装后会写入目标盘自己的 `/etc/ospkg/repo.conf`） |
| 3. 空库初始化为 v2 元数据（复核已有实现） | `user/ospkg/ospkg_apply.c:1796-1809` 与 `user/ospkg/ospkg_db.c:319-328` **已实现**空库首次写入 v2 `installed.db` 时回填 `target`/`arch`/`platform`/`abi`/`snapshot` | 无需重复实现，在 M1 宿主机单测中补充空库从零安装 v2 包的契约断言，确认 `installed.db` 头部与 `ospkg verify` 均正常 |
| 4. `--root` 下 `reboot_pending` 与提示误伤宿主 | 涉及 3 处：`ospkg_apply.c:827-832`（`do_finish_commit()` 写 `reboot_pending`）、`ospkg_apply.c:1122-1129`（安装前 `reboot_pending` 守卫）、`ospkg_apply.c:3060-3062`（`batch_reboot_required` 提示重启当前系统） | 上述 **3 处均以 `ctx->root[0] == '\0'` 为门控**，离线装盘（`--root` 非空）既不触发/写入 `reboot_pending`，也不输出误导性的宿主重启提示 |

> 说明：`user/ospkg/ospkg_fetch.c` 直接调用运行系统的 `/bin/curl`，HTTPS 校验天然使用当前 U 盘的 `/etc/ssl/certs/ca-certificates.crt`，无需额外修改。

### 2.2 统一 `system.list` 路径与单趟 `ospkg_sync_system_state()`

代码审计发现两项必须一并解决的契约事实：
1. **`system.list` 路径双轨现状**：`tools/pkg/compose.py:922` 将 `system.list` 落盘在 `/var/lib/pkg/system.list`，而 `user/ospkg/ospkg_db.c:891,936,1208` 读取 `/var/lib/pkg/files/system.list`（若不存在则 `ospkg_verify_installed()` 静默跳过）。
2. **`/etc/inittab` 属于 `system.list` 的受校验 `file` 条目**：`compose.py:884-889` 将 `/etc/inittab` 以 `file` 记录（含 `sha256`、`size`、`baseline`）写入 `system.list`，且 `ospkg_db.c:1221-1228` 会用 `db_verify_node()` 校验 `system.list` 中每一条非软链接记录。若拆分更新 `/etc/inittab` 与 `system.list`，会导致 `ospkg verify` 报校验和失配。

#### 统一设计方案（零破坏、向后兼容既有镜像与 fixtures）
1. **规范路径与兼容读取**：
   - `ospkg` 写入的规范路径固定为 `<root>/var/lib/pkg/files/system.list`；
   - `ospkg_db.c` 中所有读取 `system.list` 的入口（`ospkg_system_link_lookup`、`ospkg_restore_system_links`、`ospkg_verify_installed`、`ospkg_sync_system_state` 保留旧条目）优先读 `files/system.list`，若 `stat()` 不存在则只读回退到 `<root>/var/lib/pkg/system.list`（不破坏 `tools/tests/fixtures/ospkg-v2/` 既有黄金契约）。
2. **单包元数据持久化（`<root>/var/lib/pkg/meta/`）**：
   - 安装/升级时原子写入，卸载时删除（并在 `backup/prev` 中同步备份以便回滚恢复）：
     - `<root>/var/lib/pkg/meta/<pkg>.startup`：解析 `PKGINFO` 中逗号分隔的 `startup=` 字段（按前两个 `:` 拆分为 `id`、`action`、`command`，保留 `command` 中可能出现的冒号），每行一条 `id:action:command`；
     - `<root>/var/lib/pkg/meta/<pkg>.applets`：解析 `applets=` 字段，按与 `tools/pkg/compose.py:630-647` 一致的规则确定提供者二进制（优先包内 `/bin/<pkg>`，否则包内唯一的 `/bin/*` 文件），每行一条 `<applet>\t<provider_bin>`（如 `sh\t/bin/busybox`）。
3. **单一原子同步入口 `ospkg_sync_system_state(ctx, db)`**（在安装/升级/卸载/回滚提交后调用）：
   - **步骤 1（计算并写入 `/etc/inittab`）**：
     - 按 `installed.db` 包名排序读取 `<root>/var/lib/pkg/meta/<pkg>.startup`，去重 `id` 并校验命令首词对应可执行文件在 `<root>` 内存在；
     - 若已安装 `init` 且无包声明 `tty1` 启动项，且 `<root>/bin/busybox` 存在，自动追加 `tty1:respawn:/bin/busybox ash`（与 `compose.py:775-779` 一致）；
     - 使用标准注释头原子写入 `<root>/etc/inittab`（`0644`），并计算其最新 `sha256` 与字节数 `size`。
   - **步骤 2（计算并同步 applet 软链接）**：
     - 收集所有已安装包 `meta/*.applets`（对升级旧镜像时若存在旧 `system.list` 且某包尚无 `meta/*.applets`，保留该包对应的旧 `symlink` 条目）；
     - **原生命令优先遮蔽规则**：若任意已安装包的 `files/<pkg>.list` 已拥有 `/bin/<applet>`（如 `init` 拥有 `/bin/mount`、`apps` 拥有 `/bin/lsblk`），跳过该 applet 软链接；
     - 在 `<root>/bin/` 创建缺失软链接、清理已不再声明的旧系统软链接。
   - **步骤 3（单次原子重写 `<root>/var/lib/pkg/files/system.list`）**：
     - 同时写入步骤 1 生成的 `/etc/inittab` `file` 记录（含最新 `sha256`、`size`、`baseline=sha256`、`config`）与步骤 2 的全部非遮蔽 `symlink` 记录；
     - 确保紧接着执行 `ospkg --root <root> verify` 时 `/etc/inittab` 与全部系统软链接 100% 通过校验。
4. **手动同步子命令**：新增 `ospkg [--root <dir>] sync-system`，幂等执行一次 `ospkg_sync_system_state()`。

---

## 3. 专用装机工具 `/bin/os01-install` 设计

### 3.1 CLI 接口与参数契约

```text
Usage:
  os01-install --from-repo [--profile <base|ssh|desktop|compat|none>] [--pkg <name>...]
               [--esp-mb <N>] [--repo-conf <path>] [--dev-repo <url>]
               [--no-time-sync] [--ntp-server <host[:port]>]
               [--skip-boot] [--yes] [--dry-run] <block-device>

  os01-install --from-live [--esp-mb <N>] [--skip-boot] [--yes] [--dry-run] <block-device>
```

- `<block-device>`：目标整盘块设备路径（如 `/dev/usbb`）。
- `--from-repo`：在线源装机模式（默认 `--profile base`，默认 `--esp-mb 128`，最小 34 MiB）。
- `--from-live`：离线克隆模式，不访问网络，从当前运行的系统（`/`）按包库清单干净复制到目标盘。
- `--profile <name>`：内置与 `config/image-sets/{base,ssh,desktop,compat}.json` 对齐的预设根包集合（由 `scripts/gen_install_profiles.py` 在编译期生成 `$(OBJ_DIR)/os01_install/image_sets_gen.h`，**零手工漂移**）。
- `--pkg <name>`：可重复指定，在 `--profile` 基础上追加额外包（或配合 `--profile none` 仅装指定包）。
- `--skip-boot` / `--yes` / `--dry-run`：分别用于跳过 `/boot` 复制、非交互确认、仅校验并打印计划不写盘。

### 3.2 安全防线（防误刷启动盘）

复用 `user/diskfmt/cli_common.{h,c}`，装机前强制执行 5 道闸门：
1. **整盘校验**：解析 `/proc/block`，拒绝分区（`kind != disk`）、只读（`ro != 0` / `BLKROGET != 0`）与不存在设备。
2. **根盘与挂载保护**：解析 `/proc/mounts`，若目标盘或其任意子分区已挂载（特别是 `/` 或 `/boot`），无条件拒绝。
3. **容量底线校验**：`total_bytes >= (esp_mb + 128) MiB`。
4. **二次确认**：交互式 TTY 打印目标设备、容量、源模式与包集合并要求输入 `yes`；非 TTY 无 `--yes` 直接拒绝。
5. **异常自动回滚清理**：任一步失败时 `cleanup()` 按逆序执行 `umount <mnt>/boot` → `umount <mnt>` → `rmdir <mnt>`。

### 3.3 执行流水线

#### 阶段 A：磁盘准备与骨架目录（两种模式共享）
1. 顺序调用 `/bin/mkpart --gpt-esp-ext2 --esp-mb <N> --yes <dev>` → 校验 `<dev>1`/`<dev>2` 出现在 `/proc/block` → `/bin/mkfs.vfat -n OS01_ESP --yes <dev>1` → `/bin/mkfs.ext2 -L OS01_ROOT --yes <dev>2`。
2. 创建临时挂载点 `/tmp/os01-install.<pid>` 并依次挂载：
   - `mount -t ext2 <dev>2 /tmp/os01-install.<pid>`
   - `mkdir -p /tmp/os01-install.<pid>/boot`
   - `mount -t vfat <dev>1 /tmp/os01-install.<pid>/boot`
3. 创建完整根文件系统骨架目录（对齐 `compose.py:709`，常规 `0755`，`/tmp` 为 `1777`）：
   - `/dev`、`/proc`、`/tmp`、`/mnt`、`/boot`、`/home`、`/opt`、`/opt/test`、`/etc`、`/etc/dropbear`、`/var`、`/var/lib`、`/var/lib/pkg`、`/var/lib/pkg/files`、`/var/lib/pkg/meta`、`/var/log`、`/bin`、`/lib`、`/usr`。

#### 阶段 B1：`--from-repo` 在线装包模式
1. 调用 `/bin/ospkg --root <mnt> [透传 --repo-conf/--dev-repo/--no-time-sync/--ntp-server] update`；
2. 调用 `/bin/ospkg --root <mnt> [...] install <roots...>`（自动求解依赖、验签、解包、写 `installed.db` v2 并经 `ospkg_sync_system_state()` 原子同步 `/etc/inittab`、`files/system.list` 与 applet 软链接）；
3. 调用 `/bin/ospkg --root <mnt> verify` 确认目标盘完整性为 0 错误。

#### 阶段 B2：`--from-live` 纯离线克隆模式
1. 读取宿主 `/var/lib/pkg/installed.db`、`/var/lib/pkg/files/*.list`、`system.list`（优先 `/var/lib/pkg/files/system.list`，不存在时回退 `/var/lib/pkg/system.list`）及 `/var/lib/pkg/meta/*`（若存在）；
2. **白名单精确复制**（保留权限位与符号链接，目录按需创建）：
   - 复制全部 `files/<pkg>.list` 与 `system.list` 声明的常规文件与符号链接；
   - 幂等确保 `/etc/inittab`、`/etc/passwd`、`/etc/profile`、`/etc/ospkg/repo.conf` 已复制；
   - 复制 `/var/lib/pkg/installed.db`、`/var/lib/pkg/files/*.list`、`/var/lib/pkg/meta/*`，并将 `system.list` 统一落盘到 `<mnt>/var/lib/pkg/files/system.list`（若宿主来自 `compose.py` 的 `/var/lib/pkg/system.list`，一并镜像至规范路径）；
3. **显式排除运行态/实例文件**：
   - 不复制 `/var/lib/pkg/cache/*`、`/var/lib/pkg/backup/*`、`txn.log`、`reboot_pending`、`lock`、`/tmp/*`、`/proc/*`、`/dev/*`、`/mnt/*`、`/var/log/*`、`/etc/dropbear/*_host_key`（让新盘首次启动时重新生成独立 SSH 主机密钥）。
4. 复制完成后执行 `/bin/ospkg --root <mnt> verify` 校验目标盘完整性。

#### 阶段 C：部署 `/boot` 引导与内核文件（两种模式共享，除非 `--skip-boot`）
按当前架构从运行系统的 `/boot` 复制引导文件至 `<mnt>/boot/`（全部文件名均满足 FAT32 8.3 规范，源路径支持大小写兼容探测，目标路径与 `mk/components/image.mk:199-201` 严格一致）：
- **AArch64（含 OPI6PLUS）**：
  - `/boot/EFI/BOOT/BOOTAA64.EFI` → `<mnt>/boot/EFI/BOOT/BOOTAA64.EFI`（必需）
  - `/boot/kernel.elf`（或 `/boot/KERNEL.ELF`）→ `<mnt>/boot/kernel.elf`（必需）
  - `/boot/config.txt`（或 `/boot/CONFIG.TXT`）→ `<mnt>/boot/config.txt`（存在时必需复制，OPI6PLUS 为 `platform opi6plus` / `console acpi`）
- **x86_64**：
  - `/boot/EFI/BOOT/BOOTX64.EFI` → `<mnt>/boot/EFI/BOOT/BOOTX64.EFI`（必需）
  - `/boot/kernel.bin`（或 `/boot/KERNEL.BIN`）→ `<mnt>/boot/kernel.bin`（必需）

> 引导盘识别原理：OS01 UEFI 引导器向内核传递当前 UEFI 启动设备对应的 GPT GUID，内核 `fs_boot_mounts()` 据此自动挂载 TF 卡上的 `EFI System`（`/boot`）与 `Linux Filesystem`（`/`），无需硬编码设备名。

#### 阶段 D：落盘与清理
`sync()` → `umount <mnt>/boot` → `umount <mnt>` → `rmdir <mnt>` → 打印装机摘要与拔盘重启提示。

---

## 4. 构建集成与打包

- **编译期预设头生成（显式 Make 依赖）**：
  - 新增 `scripts/gen_install_profiles.py`，输入 `config/image-sets/{base,ssh,desktop,compat}.json`，输出 `$(OBJ_DIR)/os01_install/image_sets_gen.h`；
  - 在 `user/os01_install/app.mk` 中显式声明：
    - `APP_CFLAGS += -I$(OBJ_DIR)/os01_install`
    - `$(OBJ_DIR)/os01_install/image_sets_gen.h: $(OS01_ROOT)/scripts/gen_install_profiles.py $(OS01_ROOT)/config/image-sets/base.json ...`
    - `$(OBJ_DIR)/os01_install/main.o: $(OBJ_DIR)/os01_install/image_sets_gen.h`
    （避免干净构建时 `-MD -MP` 无法追踪尚未生成的头文件，同时不影响 `APP_SHARED_SOURCES`）。
- **用户态目录型应用**：`user/os01_install/{main.c,live_clone.c,boot_copy.c,app.mk}`，在 `user/Makefile` 的 `USER_DYNAMIC_PROGRAMS` 追加 `os01_install`，在 `config/packages/apps/recipe.json` 映射 `artifact/os01_install.elf` → `/bin/os01-install`。

---

## 5. 验证策略

1. **宿主机单测（`test_ospkg_suite` 扩展 + 新增 `test_os01_install`）**：
   - `ospkg --root <empty_dir>`：验证 `--platform` / `--repo-conf` 覆盖、`#ifndef OS01_HOST_TEST` 隔离、空库初始化 v2 `installed.db`、3 处 `reboot_pending` 门控；
   - `ospkg_sync_system_state()`：验证 `startup`（含命令内含 `:`、多包合并、无 `tty1` 自动兜底 `/bin/busybox ash`、卸载移除）、`applets`（创建软链接与原生包遮蔽）、以及 `files/system.list` 同时包含 `/etc/inittab` 校验记录与软链接且 `ospkg verify` 返回 0；
   - `system.list` 双路径兼容：验证仅存在 `/var/lib/pkg/system.list` 时 `ospkg verify` 与 `live_clone` 均能正确读取；
   - `os01-install`：验证 `--from-live` 克隆过滤（排除 `cache/`、`backup/`、`reboot_pending`、`/etc/dropbear/*_host_key`）、`boot_copy` 双架构文件名、`--dry-run` 零写入与安全防线拒绝用例。
2. **双架构 QEMU 二阶段自举 E2E（`qemutests/os01_install_e2e.py`）**：
   - **Boot 1（装机）**：启动 OS01 + 空白 256 MiB 副盘（USB MSC），执行 `os01-install --from-live --yes /dev/<usb>`，断言退出码 0 并 `poweroff`；
   - **Boot 2（独立自举）**：**丢弃原启动盘，仅用新装 256 MiB 副盘启动 QEMU**（`storage="usb"` 传 `usb_readonly=False` 或 `snapshot=True`），验证成功进入 shell、`lsblk`、`/etc/inittab`、`test -L /bin/sh`、`ospkg verify` 返回 0，干净 `poweroff`。
3. **OPI6PLUS 真机实测清单**：
   - U 盘启动 → `os01-install --from-live --yes /dev/usbb`（及 `--from-repo --profile desktop --yes /dev/usbb`）→ `poweroff` → 拔掉 U 盘上电 → 验证从 TF 卡独立启动与 `ospkg verify` 全绿。
