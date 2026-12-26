# OS01 `ospkg` 分阶段实现计划 (Implementation Plan)

- **文档状态**: Approved (已通过新一轮深度工程评审)
- **关联规范**: `ospkg-design-spec.md` (Approved)
- **目标架构**: `x86_64-clang` 与 `aarch64-clang` (`qemu-virt`, `rpi5`, `dragon-q8b`)

---

## 阶段总览

| 阶段 | 核心目标 | 主要涉及目录 / 文件 | 关键门禁 |
| :--- | :--- | :--- | :--- |
| **Phase 0** | 前置内核 VFS/FAT32/Syscall/proc 契约审计与补齐 | `kernel/fs/fat32/`, `kernel/fs/proc/`, `kernel/syscall/`, `libc/`, `config/` | `audit_libc_api.py`, `check-test-catalog`, `test-host`, 双架构 `lib` + 内核编译 |
| **Phase 1** | 核心解析器、数据库、锁、事务日志与 Host 单元测试 | `user/ospkg/ospkg_{index,pkg,db,txn}.c`, `hosttests/` | `check-test-catalog`, `test-host` (解析/安全校验/锁/状态) |
| **Phase 2** | 流式下载/解压、分层替换引擎、CLI 与断点注入测试 | `user/ospkg/ospkg_{fetch,apply}.c`, `main.c`, `hosttests/` | Host 全流程断点注入、幂等回滚、`remove`/配置保护全绿 |
| **Phase 3** | Static-PIE 构建、双 Rootfs 与 `pkg-repo` 打包 | `mk/components/ospkg.mk`, `config/rootfs.mk`, `mk/components/image.mk`, `scripts/mk_pkg_repo.py` | 双架构编译 + `audit_user_pie.py` (`x86_64` & `aarch64`) |
| **Phase 4** | 双架构 QEMU 持久化 E2E、物理机验证与补丁交付 | `qemutests/ospkg_e2e.py`, `APPLY.md` | 双架构 QEMU v1→v2 升级/持久重启/中断恢复 E2E |

---

## Phase 0: 前置内核与用户态契约审计与补齐

在编写 `ospkg` 代码前，必须逐项验证并补齐 Spec §1.2 定义的底层前置契约：

1. **VFS 正在执行/映射二进制的 `rename()` 契约**
   - 核查 OS01 VFS `rename()` 在目标文件正被执行或 `mmap` 映射时是否成功且**不返回 `ETXTBSY`**，并保证旧 inode 在最后一个句柄/VMA 释放前保持存活（支撑 `libc` 与 `ospkg` 自身更新）。缺失则先在 VFS 层补齐并添加 `hosttests/` 回归用例。
2. **FAT32 `/boot` 同目录真原子覆盖 `rename()` 与 LFN 写入**
   - 核查 `kernel/fs/fat32/` 的 `rename(src, dst)`：确认当 `dst` 已存在时，是在单扇区写入内**原地更新 `dst` 目录项的起始簇号与文件大小**，随后再移除 `src` 目录项并回收旧簇（严禁 `unlink(dst)` + `rename` 的非原子窗口）；同时核查长文件名（LFN，如 `BOOTAA64.EFI.bak.tmp`、`kernel.bin.new`）写入与无冲突 8.3 短名生成，以及 `/boot`（ESP 分区）可写挂载状态。
   - 若不满足，先补齐 `kernel/fs/fat32/` 并在 `hosttests/` 增加覆盖与 LFN 回归测试。
3. **`libc` 与系统调用接口核查**
   - 核对 `libc/include/` 与 `kernel/syscall/` 是否暴露：`statvfs()`/`statfs()`、`fsync()`、`sync()`、`lstat()`、`link()`、`flock()`（若内核暂不支持，确认返回 `ENOSYS`/`EOPNOTSUPP` 以触发降级文件锁）、`kill(pid, 0)`（确认进程不存在返回 `ESRCH`，权限不足返回 `EPERM`）。
   - 任何新增或修改的 `libc` 公开符号均注册至 `scripts/audit_libc_api.py`，确认 `python3 scripts/audit_libc_api.py --audit` 输出 `[audit] OK`。
4. **平台与启动唯一标识 (`/proc/platform`, `/proc/boot_id`)**
   - 检查并在 `kernel/fs/proc/` 补齐只读节点 `/proc/platform`（输出 `x86_64-uefi` / `qemu-virt` / `rpi5` / `dragon-q8b`）与 `/proc/boot_id`（内核启动时生成的单次启动唯一非时钟依赖 ID，不受 RTC/NTP 影响）。
5. **BusyBox、`thirdpart/mbedtls` 与 `thirdpart/{zstd,lz4}` 边界确认**
   - 将 `thirdpart/zstd` (`v1.5.7`) 与 `thirdpart/lz4` (`v1.10.0`) 作为标准浅克隆子模块引入并构建至双架构 sysroot（`libzstd.a`、`liblz4.a` 及公开头文件，其中 `lz4` 使用 `-DXXH_NAMESPACE=LZ4_` 避免与 `zstd` 的 `xxhash` 符号冲突）。
   - 确认 `config/busybox.config.in` 已启用 `wget`（支持 `-T 30 -q -O -`）与 `gunzip`（支持 `-c`，仅用于旧版 `.tar.gz` 回退）；明确 `wget`/`gunzip` 仅允许在 `DOWNLOAD`/`VERIFY`/`STAGE` 阶段通过 `fork()` + `execve()` 调用（绝不使用 `system()`/`sh -c`，且在 `BACKUP`/`COMMIT`/`ROLLBACK_APPLY`/`CLEANUP` 阶段零外部进程调用）。
   - 确认 `thirdpart/mbedtls/library/sha256.c`、`libzstd.a`、`liblz4.a` 可按目标架构静态链接进 static-PIE `user/ospkg`。
6. **Phase 0 退出门禁**
   - 运行 `python3 scripts/audit_libc_api.py --audit`、`TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host lib kernel.bin`，以及 `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib aarch64-uefi-kernel`，确保跨架构内核与 `libc` 零回归后再进入 Phase 1。

---

## Phase 1: 核心解析器、数据库、锁与 Host 单元测试 (`user/ospkg/`)

所有路径操作均经由统一路径前缀抽象（优先级 `--root <dir>` > `OSPKG_ROOT` > `/`），并将 `/proc/platform` 与 `/proc/boot_id` 重定向至 `<ROOT>/proc/...`（`OS01_HOST_TEST` 编译时额外支持 `OSPKG_ARCH` 覆盖本机架构），保证 100% 可在宿主机无特权运行测试：

1. **`ospkg_index.c/.h` — 9 列索引解析与拓扑规划**
   - 实现 `INDEX.txt` 严格解析器：单行 `<= 1024 B`、文件 `<= 1 MiB`、`<= 1024` 条、严格 LF `\n`（拒绝 `\r\n` 与嵌入 NUL `\0`）、9 个 `\t` 分隔字段（`name`, `version`, `arch`, `platform`, `type`, `size`, `sha256`, `filename`, `deps`），禁止字段内空白与控制字符。
   - 实现 `arch` 过滤与去重：非本机且非 `any` 的行经语法校验后静默跳过；同一 `name` 同时存在 `<host_arch>` 与 `any` 时优先 `<host_arch>`；同一 `(name, arch)` 重复出现则整体拒绝 `INDEX.txt`。
   - 实现版本号解析与比较：`MAJOR.MINOR.PATCH[-rcN]`，各段无前导零 `uint32_t`（溢出拒绝），`-rcN` 要求 `N >= 1` 无前导零（拒绝 `-rc0`/`-rc01`，`-rc10 > -rc2`，正式版大于同号 `-rcN`）。
   - 实现 `deps` 解析（`<= 16` 项、禁止重复依赖名、`>=` 约束）与 Kahn 拓扑排序（检测环依赖并拒绝；同层级按 `lib -> user -> config -> kernel -> boot` 排序）。
2. **`ospkg_pkg.c/.h` — 原生 `ustar` 校验与 `PKGINFO` 解析**
   - 原生 C 流式解析 512 字节 POSIX `ustar` 头：校验 `magic`、头部 checksum、严格 ASCII 八进制 `size`/`mode`（拒绝溢出与 GNU base-256）、`prefix + "/" + name` 拼接（总长 `<= 255` 字节）、尾部双全零 EOF 块（拒绝截断与尾随垃圾）。
   - 严格路径与类型安全：仅放行 `REGTYPE` (`'0'`/`'\0'`) 与 `DIRTYPE` (`'5'`)，拒绝硬链接/符号链接/设备/FIFO/PAX/GNU 扩展头；允许 `rootfs/` 目录占位项（剥离后跳过）；拒绝 `./`、`..`、`//`、前导 `/`、重复路径、以 `/` 结尾的 `REGTYPE` 以及 `\n`/`\r`/`\t`/控制字符/NUL；权限清洗为目录 `(mode & 0755) | 0700`、文件 `(mode & 0755) | 0600`。
   - 实时解压炸弹拦截：压缩流解压输出总量 `<= 68 MiB`、单包解压载荷总字节 `<= 64 MiB`、单文件 `<= 32 MiB`、条目 `<= 1024`，并强制要求 zstd/lz4 帧完整结束且无尾随垃圾字节。
   - 解析 `PKGINFO`（`<= 8 KiB`、单行 `<= 256 B`、LF-only、禁 NUL、封闭白名单 key、拒绝未知/重复 key、`pkg_format=1`、`kernel`/`boot` 强制 `reboot_required=1`），与 `INDEX.txt` 做 **6 字段交叉核对**（`name`/`version`/`arch`/`platform`/`type`/`deps`），对 `<ROOT>/proc/platform` 做 fail-closed 平台匹配，并按 `type` 强制路径归属（`kernel`/`boot` 仅允许 `rootfs/boot/...`；`user`/`lib`/`config` 严禁触碰 `rootfs/boot/...`）。
3. **`ospkg_db.c/.h` & `ospkg_txn.c/.h` — 数据库、互斥锁与事务日志**
   - `sources.conf` 单源校验（仅允许 1 条 `http://` URL，禁止空白/控制字符/shell 元字符，去尾部 `/` 后拼接 `/<host_arch>/INDEX.txt` 与 `/<host_arch>/<filename>`）。
   - 7 列 `installed.db`（含第 7 列 `deps`）与 `<sha256>\t<abs_path>` 格式 `files/<name>.list` 的 `.new` + `fsync()` + `rename()` + `fsync(dir)` 原子读写；实现跨包文件冲突检测与反向依赖查询。
   - 互斥锁 `/var/lib/pkg/lock`：优先 `flock(LOCK_EX | LOCK_NB)`（`EWOULDBLOCK`/`EAGAIN` -> 退出码 `3`；仅 `ENOSYS`/`EOPNOTSUPP` 降级）；降级锁使用 `lock.<pid>.tmp`（含 `pid` + `/proc/boot_id`）+ `fsync()` + 原子 `link()`，陈旧锁严格校验 `boot_id` 不匹配或 `kill(pid, 0) == -1 && errno == ESRCH`，并以原子 `rename("lock", "lock.stale.<my_pid>")` 防 TOCTOU 接管。
   - `reboot_pending` 管理（记录 `boot_id`，重启后首次写命令检测到 `boot_id` 变化自动清除）与 `txn.log` 原子写入（支持 `install`/`upgrade`/`remove`/`rollback` 四种 `op` 与 `DOWNLOAD`..`CLEANUP` 状态，文件不存在即 `IDLE`，启动先清理孤立 `txn.log.new`）。
4. **Phase 1 Host 测试门禁 (`hosttests/`)**
   - 在 `hosttests/` 新增并以 `-DOS01_HOST_TEST` 编译注册单元测试，覆盖 9 列 `INDEX.txt` 全部边界、版本与环依赖、`ustar` 安全与解压炸弹、`PKGINFO` 6 字段交叉校验、路径归属与跨包冲突、降级锁竞争与 `ESRCH` 判定、`boot_id` 变化自动清 `reboot_pending`、`txn.log` 原子读写。
   - 运行 `make check-test-catalog test-host` 全部通过。

---

## Phase 2: 流式下载/解压、分层替换引擎、CLI 与断点注入 (`user/ospkg/`)

1. **下载前预校验与流式下载/解压驱动 (`ospkg_fetch.c`)**
   - **下载前 fail-closed 拦截**：`install`/`upgrade` 查到 `INDEX.txt` 目标行后，在进入 `DOWNLOAD` 前立即校验：
     - 若 `platform != any`，读取 `<ROOT>/proc/platform` 做 fail-closed 匹配，不匹配或不可读直接拒绝（退出码 `2`，无需下载归档）；
     - 若目标为 `kernel`/`boot`，立即校验 `/boot` 可写挂载以及 `state/reboot_pending`（若记录的 `boot_id == current_boot_id` 且未传 `--force` 则直接拒绝，防止在 `BACKUP` 阶段误覆写已知可启动的 `.bak`）；
     - 依据 `INDEX.txt` `size` 预检缓存分区可用空间。
   - **流式下载**：`ospkg update` 与 `DOWNLOAD` 阶段先 `unlink` 残留 `.part`，再通过 `fork()` + `execve()` 调用 `/bin/busybox wget -T 30 -q -O - <url>`（`OS01_HOST_TEST` 支持本地环回 HTTP/mock），由 C 层边读管道边写 `.part` 并实时强制 `1 MiB`（`INDEX.txt`）或 `INDEX.txt` 声明的 `size`（`.tar.{zst,lz4,gz}`）硬上限；下载后精确比对字节数与 `mbedtls_sha256` 再重命名为带对应压缩扩展名的缓存归档。
   - **校验与暂存**：`VERIFY`/`STAGE` 阶段按魔数自动分发——`.tar.zst` 与 `.tar.lz4` 通过 `libzstd`/`liblz4` 在进程内流式解压（零 `fork`/`exec`），`.tar.gz` 通过 `gunzip -c` 管道向后兼容回退——喂给 `ospkg_pkg` 校验并落盘 `stage/<name>/`，随后执行跨包 `files/*.list` 冲突检测与 `lstat()` 符号链接/文件类型冲突检测；进入 `BACKUP` 前按实际解压大小复核目标与备份分区空间（对于 `kernel`/`boot`，精确校验 `/boot` 可用空间 `>= sum(old_i + new_i + 64 KiB)`）。
2. **分层替换引擎与幂等恢复 (`ospkg_apply.c`)**
   - **`BACKUP` 阶段**：
     - 对 `install`/`upgrade`：计算 `overwritten`、`added.list`、`removed.list`，在 `backup/<name>.prev.tmp/` 暂存旧文件副本与元数据（`PKGINFO.prev`、`files.prev.list`、`added.list`、`removed.list`；`kernel`/`boot` 额外复制各现有 `/boot/<f>` 至 `.bak.tmp -> .bak` 并写 `backup/<name>.prev.tmp/boot_bak.sha256`）；
     - 对 `op=remove`：将 `files/<name>.list` 中所有待删文件、`PKGINFO.prev` 与 `files.prev.list` 备份至 `backup/<name>.prev.tmp/`；
     - 全部 `fsync()` 后先将旧 `.prev` 移至 `.prev.old`，再原子切换 `.prev.tmp -> .prev` 并推进 `txn.log` 至 `COMMIT`。`BACKUP` 阶段失败直接走 `ABORT_CLEANUP`（若 `.prev.old` 存在且 `.prev` 缺失则先恢复 `.prev.old -> .prev`，并清 `.prev.tmp`、`/boot/*.bak.tmp`、保留 `cache/INDEX.txt`）。
   - **`COMMIT` 阶段（纯 C 系统调用，零 `fork`/`exec`）**：
     - `user` / `lib`：同挂载点 `<target>.ospkg.tmp` + `fsync()` + `rename()` + `fsync(parent_dir)`；`libc` 包固定按 `/lib/ld.so` 先于 `/lib/libc.so` 顺序替换并 `sync()`；随后删除 `removed.list` 孤儿文件及逆序 `rmdir` 变空私有目录（跳过系统受保护目录）。
     - `config`：比对磁盘文件 SHA-256 与 `files/<name>.list` 初始摘要，一致或首次安装或 `--force` 则原子替换，用户已改过则保留原文件并写入 `<target>.ospkg.new` 提示合并。
     - `kernel` / `boot`：逐文件写 `/boot/<f>.new` -> `sync()` -> 回读校验 SHA-256 -> 原地原子 `rename()` -> `sync()` -> 清理 `removed.list` -> 更新 `files/<name>.list` 与 `installed.db` -> 写入含当前 `boot_id` 的 `reboot_pending`。
     - `op=remove`：按 `files/<name>.list` 删除普通文件及逆序 `rmdir` 变空私有目录（跳过系统受保护目录）-> 原子更新 `installed.db` -> 删除 `files/<name>.list`。
   - **`ROLLBACK_APPLY` & `CLEANUP`**：严格幂等且跨挂载点安全——清理残留 `*.ospkg.tmp` 与 `/boot/*.new`（绝不误删 `type=config` 的 `*.ospkg.new`），从 `backup/<name>.prev/rootfs/` 或 `/boot/*.bak`（校验 `boot_bak.sha256`）**复制**至同挂载点 `.ospkg.tmp` / `/boot/*.new` 再 `rename()` 还原旧文件，删除 `added.list`，还原 `files/<name>.list` 与 `installed.db`；若撤销了当前 `boot_id` 的引导更新则清除 `reboot_pending`；`CLEANUP` 清理临时文件、`.prev.old`，若 `op=rollback` 则删除已消费的 `/boot/*.bak` 与 `backup/<name>.prev/`，最后 `unlink("txn.log")` + `fsync(state_dir)`。
   - **测试断点注入钩子（仅 `OS01_SYSTEST=1` 或 `OS01_HOST_TEST` 编译启用）**：支持环境变量 `OSPKG_TEST_FAIL_AT`（如 `BACKUP_SWAP`、`COMMIT_MID`、`ROLLBACK_MID`），在 `COMMIT_MID` 时写出 `.ospkg.tmp` 并完成部分文件替换后在更新 `installed.db` 前调用 `_exit(99)`，供 Host 与 QEMU E2E 做确定性崩溃恢复测试（正式发行构建完全编译剔除）。
3. **CLI 入口 (`main.c`) & Phase 2 Host 门禁**
   - 实现全部 7 个子命令：`update`、`list`（严格只读、不加锁不写盘，按 `<ROOT>/proc/platform` 过滤，有 `txn.log` 时仅 stderr 告警）、`install`（读本地 `cache/INDEX.txt`，下载前校验 `platform`，自动安装缺失依赖并升级低于 `>=` 约束的已装依赖，降级校验反向依赖）、`upgrade`（单包事务隔离，指定未安装包报错退出 `1`）、`rollback`（走 `op=rollback` 事务）、`remove`（走 `op=remove` 事务，校验反向依赖并保护 `libc`/`kernel`/`boot`）、`recover`（恢复成功退出 `0`，失败退出 `4`）。
   - 在 `hosttests/` 补充全流程测试：覆盖下载前 `platform` 拒绝、未重启二次升级 `kernel` 拦截、`DOWNLOAD`/`STAGE`/`BACKUP`（含 `.prev -> .prev.old` 中途断电）/`COMMIT`/`ROLLBACK_APPLY`/`CLEANUP` 各点崩溃并验证幂等恢复、`op=remove` 中途崩溃恢复、孤儿文件 `removed.list` 清理、`type=config` 本地修改保留 `.ospkg.new`、反向依赖与降级拦截，运行 `make check-test-catalog test-host` 全绿。

---

## Phase 3: Static-PIE 构建、双 Rootfs 与 `pkg-repo` 打包

1. **构建系统 (`mk/components/ospkg.mk` & `Makefile`)**
   - 编写架构参数化的 `mk/components/ospkg.mk`，由 `$(RUNTIME_TARGET_user)` 派生目标三元组与链接脚本 `libc/arch/<arch>/user-pie.ld`，为 `x86_64-clang` 与 `aarch64-clang` 分别以 `-fPIE` 编译 `user/ospkg/*.c` 及 `thirdpart/mbedtls/library/sha256.c`，显式传递 `-static-pie -Wl,-pie -Wl,-Bstatic` 静态链接 `-lzstd -llz4 -lc`（并在 `OS01_SYSTEST=1` 时传递 `-DOS01_SYSTEST=1`），同时构建宿主机压缩工具 `ospkg-compress` 并引入顶层 `Makefile`。
   - **Phase 3 退出门禁**：双架构编译后分别执行 `python3 tools/tests/audit_user_pie.py --machine x86_64 ...` 与 `python3 tools/tests/audit_user_pie.py --machine aarch64 ...` 验证 `ospkg` 为合法 static-PIE 且无 `DT_NEEDED`。
2. **双架构 Rootfs 清单同步 (`config/rootfs.mk` & `mk/components/image.mk`)**
   - 在 `config/rootfs.mk`（`x86_64`）与 `mk/components/image.mk` 中 `$(AARCH64_UEFI_DISK)` 的 `rootfs.product.manifest`（`aarch64`）**同步**加入 `/usr/bin/ospkg`、`/var/lib/pkg/` 初始目录及默认 `sources.conf`。
3. **仓库打包脚本 (`scripts/mk_pkg_repo.py` & `make pkg-repo`)**
   - 使用 Python `tarfile` 以严格 POSIX `USTAR_FORMAT`（无 PAX/GNU 扩展头、无 `./` 前缀、规范权限）生成 tar 流，并按 `--compression {zstd,lz4,gzip}`（默认 `zstd`，通过 `ospkg-compress` 完成压缩）输出 `.tar.zst` / `.tar.lz4` / `.tar.gz`：
     - `x86_64-clang`：userland、`libc`（合并 `/lib/ld.so` + `/lib/libc.so`）、`kernel-x86_64` 与 `boot-x86_64`（`platform=x86_64-uefi`）；
     - `aarch64-clang`：userland 与 `libc` 标为 `platform=any`；遍历 `AARCH64_PLATFORM`（`qemu-virt`, `rpi5`, `dragon-q8b`）生成带对应 `platform=` 标记的 `kernel-<plat>`（支持多文件如 `kernel.bin` + `.dtb`）与 `boot-<plat>`；
   - 自动生成 9 列 `INDEX.txt`（含 `platform`、`size`、`sha256`、`deps`）及每个包内的 `PKGINFO`。

---

## Phase 4: 双架构 QEMU 持久化 E2E、物理机验证与交付

1. **全量构建、离线固件与静态门禁**
   - 运行 `python3 scripts/audit_libc_api.py --audit`、`TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host lib kernel.bin validate-uefi OS01_SYSTEST=1 user disk.img pkg-repo`；
   - 准备 AArch64 离线固件（复制 `/usr/share/qemu-efi-aarch64/QEMU_EFI.fd` 至 `build/aarch64-clang/firmware/QEMU_EFI.fd` 并 `truncate -s 67108864`），遍历 `AARCH64_PLATFORM` (`qemu-virt`, `rpi5`, `dragon-q8b`) 构建 `aarch64-uefi-kernel` 与 `BOOTAA64.EFI`，构建 `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib OS01_SYSTEST=1 user aarch64-uefi pkg-repo`；
   - 分别执行 `x86_64` 与 `aarch64` 的 `tools/tests/audit_user_pie.py` 审计。
2. **双架构 QEMU 端到端自动化 (`qemutests/ospkg_e2e.py`)**
   - 宿主机启动临时静态 HTTP 服务，同时构造双版本 E2E 夹具仓库（`v1` 与 `v2` 两套 `INDEX.txt` 与包：`monitor` v1 含一个在 v2 移除的额外文件以验证 `removed.list` 孤儿清理；新增测试用 `type=config` 包 v1/v2；以及对应架构的 `kernel-x86_64` / `kernel-qemu-virt`），QEMU 通过 `-netdev user` 联网（AArch64 带 `-global virtio-mmio.force-legacy=false`），并在 guest 内将 `/var/lib/pkg/sources.conf` 指向 SLIRP 宿主机网关 `http://10.0.2.2:<port>/pkg-repo`。
   - **持久化磁盘测试**：每次测试将镜像复制到临时可写副本并**不加 `snapshot=on`** 启动 QEMU，在 `x86_64` 与 `aarch64` 上分别验证：
     1. **安装与只读列表**：服务指向 v1，执行 `ospkg update` -> `ospkg list`（验证按当前 `platform` 过滤）-> `ospkg install monitor` 与 `ospkg install test-cfg`；验证 `ospkg upgrade nonexistent` 报错退出 `1`；
     2. **升级、孤儿清理与配置保护**：在 guest 内修改 `test-cfg` 配置文件，服务端切换至 v2，执行 `ospkg update` -> `ospkg upgrade` -> 验证 `monitor` 升级至 v2 且 v1 孤儿文件已删除、`test-cfg` 保留本地修改并生成 `.ospkg.new`；
     3. **单步回滚**：执行 `ospkg rollback monitor` 验证恢复至 v1 且孤儿文件还原；再次执行 `ospkg rollback monitor` 验证单步快照已消费而拒绝重复回滚；
     4. **内核更新与跨重启 `reboot_pending` 清除**：执行 `ospkg install kernel-x86_64`（x86_64）或 `ospkg install kernel-qemu-virt`（aarch64），验证 `/boot` `.bak` 与 `state/reboot_pending` 存在且未重启二次升级被拦截；退出并重启 QEMU，验证新内核启动成功，执行一次写命令（如 `ospkg update`）后确认 `state/reboot_pending` 自动清除；
     5. **确定性 `COMMIT` 崩溃与恢复**：在 `OS01_SYSTEST=1` 镜像中以 `OSPKG_TEST_FAIL_AT=COMMIT_MID ospkg upgrade monitor` 触发确定性中途退出并硬重启 QEMU，重启后运行 `ospkg recover` 验证残留 `.ospkg.tmp` 被清理、`test-cfg` 的 `.ospkg.new` 被保留且 `monitor` 完整恢复至旧版本。
3. **提交拆分与交付**
   - 按逻辑拆分为可评审的 commit（1. Spec & Plan 文档；2. Phase 0 内核 FAT32/VFS/proc/libc 前置补齐；3. `user/ospkg` 核心模块与 `hosttests`；4. 构建系统、双 Rootfs 清单与 `mk_pkg_repo.py`；5. `qemutests/ospkg_e2e.py`），设置作者 `user.name = aagu` / `user.email = aaguisme@gmail.com`，导出 `git format-patch` 与 `APPLY.md`。

---

## 后续演进 (Phase 2 Backlog)

- 用原生 lwIP TCP/HTTP 客户端替换 BusyBox `wget` 子进程调用，消除下载阶段进程开销。
- 基于 `thirdpart/mbedtls` 为 `INDEX.txt` 增加 Ed25519/ECDSA 离线签名校验及 HTTPS 支持。
