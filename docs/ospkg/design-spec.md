# OS01 `ospkg` 在线包管理工具设计规范 (Design Spec)

- **文档状态**: Approved (v1 历史设计；生效行为见下方“实施状态”与 [ospkg v2 设计](../superpowers/specs/2026-12-19-ospkg-v2-design.md))
- **适用系统**: Craton (OS01) — `x86_64-clang` 与 `aarch64-clang` (`qemu-virt`, `rpi5`, `dragon-q8b`)
- **前置依赖**: lwIP IPv4 有线网络、BusyBox (`wget`；`gunzip` 仅作为旧版 `.tar.gz` 兼容回退)、外部配方仓提供的 mbedTLS/zstd/lz4（v2 起不再使用 `thirdpart/` 旧输入）、VFS `rename()`/`fsync()`/`sync()`/`lstat()`、`FAT32` 同目录原子覆盖 `rename()` 与 LFN 写入、`/proc/platform` 与 `/proc/boot_id`

> **2026-12-19 实施状态（ospkg v2）**：当前构建、锁与发布已采用 ospkg v2；第 2–8 节的 v1 `INDEX.txt` 静态仓库流程仅作历史参考，生效行为如下：
> - 包格式为 v2（`PKGINFO`/`MANIFEST`、`INDEX.v2`、`release.json`、`objects/sha256`），目标按 `arch`/`platform`/`abi` 显式分离，宿主库与目标库按 `domain` 隔离；客体客户端校验签名、快照序号与摘要，失败仅保留已验证缓存。
> - 构建与制镜由 `config/packages.lock` 解析声明式配方：原生包位于 `config/packages/`，第三方包来自外部配方仓固定提交的候选产物；禁止静默回退 `thirdpart/` 旧输入，发布任务拒绝 `PACKAGES_DIR` 本地覆盖。
> - 镜像按 `config/image-sets/` 组合，默认集合为 `base`（`base-files`、`init`、`libc`、`busybox`、`ospkg`、`fand`），不包含 SSH、桌面、SDK、游戏或测试程序；`desktop`、`ssh`、`dev`、`games`、`compat` 与 `test-*` 通过 `IMAGE_SET=<name>` 显式选择，测试套件自动映射所需集合。默认集合产物位于 `build/<profile>/image/`，非默认集合位于 `build/<profile>/image/sets/<set>/`。
> - `base` 带 `/etc/ospkg/repo.conf` 配置基线；可离线/在线按需 `ospkg update` 与 `ospkg install`，升级后 `ospkg verify` 仅报告预期的本地修改配置项。预算门禁 `make PROFILE=<profile> IMAGE_SET=base check-image-budget` 使用 `config/image-budget.json` 检查已用块、文件数、inode、最大事务预留量与剩余空间。
> - 发布工作流为 `.github/workflows/packages.yml`：公共 PR 只运行无凭据检查；受信任务按 SDK 摘要生成 testing 快照、完成双架构制镜与客体验收后，才由独立频道签名晋级 stable。

---

## 1. 概述与设计目标

`ospkg` 是 OS01 的轻量级在线组件更新与包管理工具，用于在开发与测试阶段（包括物理机 RPi 5、Dragon Q8B、x86_64 测试机及 QEMU 环境）替代通过 SSH/SCP 手动传输 ELF 的工作流，实现用户态程序、核心动态库（`/lib/ld.so`, `/lib/libc.so`）、配置文件、内核镜像及 UEFI 引导文件的在线更新与安全回滚。

### 1.1 设计原则

1. **极简依赖 (Zero Heavy Parsers)**：索引与元数据采用纯文本行格式（`TSV` / `key=value`），C 客户端无需引入 JSON/YAML/SQLite 解析器。
2. **双架构与平台严格隔离**：仓库路径、索引与包元数据显式绑定 `arch`（`x86_64` / `aarch64` / `any`）及 `platform`（`x86_64-uefi` / `qemu-virt` / `rpi5` / `dragon-q8b` / `any`），防止跨架构或跨板卡误刷。
3. **自身静态化、更新不自毁**：`ospkg` 客户端必须编译为 **static-PIE**（`-Wl,-pie -Wl,-Bstatic`，通过 `tools/tests/audit_user_pie.py` 校验），且在 `BACKUP`、`COMMIT`、`ROLLBACK_APPLY`、`CLEANUP` 阶段**严禁** `fork`/`exec` 任何外部程序，确保更新 `libc`（含 `/lib/ld.so` 与 `/lib/libc.so`）或 `ospkg` 自身时不受动态链接器 ABI 变化影响。
4. **分层更新与防变砖**：用户态/共享库/配置采用同挂载点 `.ospkg.tmp` + `rename()` 原子替换（`.ospkg.new` 专用于 `type=config` 本地冲突提示文件）；内核/UEFI 引导层（FAT32 `/boot`）强制先复制 `.bak` 并 `sync()`，再写入 `.new` 回读校验并原地原子 `rename()` 替换，保证磁盘上任意时刻均存在完整可引导镜像。
5. **幂等且可断电恢复的事务状态机**：通过写临时文件 + `fsync()` + `rename()` 原子更新 `txn.log`，`BACKUP` 阶段独立暂存不碰线上文件，`ROLLBACK_APPLY` 采用非破坏性复制恢复以保证任意断电点均可幂等重入。

### 1.2 内核与 VFS 前置契约

实施 `ospkg` 前，OS01 内核与 VFS 必须满足以下契约（在 Phase 0 审计与补齐）：

1. **正在执行/映射二进制的 `rename()` 语义**：VFS `rename()` 覆盖当前正在执行或已 `mmap` 的 ELF/共享库时，必须成功且**不得返回 `ETXTBSY`**，并保持旧 inode 存活直至最后一个句柄与 VMA 释放。
2. **FAT32 同目录真原子覆盖 `rename()` 与 LFN**：针对 `/boot`（FAT32 ESP），`rename(src, dst)` 在 `dst` 已存在时必须在单扇区写入内原地更新 `dst` 目录项的起始簇号与文件大小，随后再移除 `src` 目录项并回收旧簇（**严禁**内部实现为 `unlink(dst)` + `rename`），且需支持长文件名（LFN）写入与无冲突 8.3 短名生成。
3. **平台与启动标识**：内核暴露只读 `/proc/platform`（返回 `x86_64-uefi` / `qemu-virt` / `rpi5` / `dragon-q8b`）与单次启动唯一标识 `/proc/boot_id`（内核启动时生成的随机/单调非时钟依赖 ID，不受 RTC/NTP 校时影响）。

### 1.3 非目标 (Non-Goals)

- Phase 1 不实现 SAT 依赖求解器，仅支持有向无环（DAG）拓扑排序与 `>=` 版本约束检查。
- Phase 1 不支持多仓库优先级仲裁与 Delta 二进制差分补丁，仅支持单仓库源与整包替换。

---

## 2. 仓库布局与 `INDEX.txt` 格式规范

### 2.1 静态 HTTP 仓库目录结构

宿主机直接通过 `python3 -m http.server`、Nginx 或 Caddy 托管 `build/pkg-repo/`：

```text
pkg-repo/
├── x86_64/
│   ├── INDEX.txt
│   ├── INDEX.txt.sig                  # (Phase 2 可选) Ed25519/ECDSA 签名
│   └── packages/
│       ├── monitor-0.2.0-x86_64.tar.zst
│       ├── libc-0.1.4-x86_64.tar.zst
│       └── kernel-x86_64-0.9.1-x86_64.tar.zst
└── aarch64/
    ├── INDEX.txt
    └── packages/
        ├── monitor-0.2.0-aarch64.tar.zst
        ├── libc-0.1.4-aarch64.tar.zst
        ├── boot-rpi5-0.9.1-aarch64.tar.zst
        ├── kernel-rpi5-0.9.1-aarch64.tar.zst
        ├── boot-qemu-virt-0.9.1-aarch64.tar.zst
        └── kernel-qemu-virt-0.9.1-aarch64.tar.zst
```

### 2.2 `INDEX.txt` 语法规范与解析限制

`INDEX.txt` 为 ASCII/UTF-8 纯文本文件，**严格使用 `\n`（LF）换行**（禁止 `\r\n`），**禁止包含嵌入 NUL (`\0`) 字节**。以 `#` 开头的行及空行忽略。

- **硬性解析上限**：单行最大 `1024` 字节，文件最大 `1 MiB`，最多 `1024` 条有效记录；超限直接拒绝解析并返回退出码 `2`。
- **字段分隔**：每条有效记录必须包含由单个 `\t`（制表符）分隔的 **9 个字段**（字段内部禁止出现 `\t`、`\r`、空格、NUL 或控制字符）：

```text
# name	version	arch	platform	type	size	sha256	filename	deps
monitor	0.2.0	aarch64	any	user	48230	e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855	packages/monitor-0.2.0-aarch64.tar.zst	libc>=0.1.0
libc	0.1.4	aarch64	any	lib	196608	8f434346648f6b96df89dda901c5176b10a6d83961dd3c1ac88b59b2dc327aa4	packages/libc-0.1.4-aarch64.tar.zst	-
kernel-rpi5	0.9.1	aarch64	rpi5	kernel	1572864	2c26b46b68ffc68ff99b453c1d30413413422d706483bfa0f98a5e886266e7ae	packages/kernel-rpi5-0.9.1-aarch64.tar.zst	-
```

#### 字段定义与校验规则

| 序号 | 字段名 | 合法值 / 格式 | 说明与校验规则 |
| :--- | :--- | :--- | :--- |
| 1 | `name` | `[a-z0-9][a-z0-9._-]{0,63}` | 组件唯一标识符 |
| 2 | `version` | `MAJOR.MINOR.PATCH[-rcN]` | `MAJOR`/`MINOR`/`PATCH` 为无前导零 `uint32_t`（`0` 合法，`01` 非法，溢出拒绝）；`-rcN` 中 `N >= 1` 无前导零 `uint32_t`（`-rc0`/`-rc01` 非法，`-rc10 > -rc2`），正式版大于同号 `-rcN` |
| 3 | `arch` | `x86_64` \| `aarch64` \| `any` | 必须为三者之一；与本机架构不匹配且非 `any` 的行经格式校验后**静默跳过**；同一 `name` 同时存在 `<host_arch>` 与 `any` 时优先 `<host_arch>`；同一 `(name, arch)` 重复出现则整体拒绝 `INDEX.txt` |
| 4 | `platform` | `any` \| `x86_64-uefi` \| `qemu-virt` \| `rpi5` \| `dragon-q8b` | 供 `ospkg list` 过滤与下载前预拦截；`platform != any` 且与本机 `/proc/platform` 不匹配的包在安装/升级时直接拒绝（无需下载） |
| 5 | `type` | `user` \| `lib` \| `config` \| `kernel` \| `boot` | 决定路径前缀白名单、替换策略、更新顺序与是否需重启 |
| 6 | `size` | 十进制 `uint64_t` (`> 0`) | 压缩归档精确字节数，用于下载前空间预检与流式下载硬上限 |
| 7 | `sha256` | 64 位小写十六进制字符串 | 压缩归档（`.tar.zst` / `.tar.lz4` / `.tar.gz`）SHA-256 摘要 |
| 8 | `filename` | 相对 `<arch>/` 目录的路径 | 仅允许 `[a-zA-Z0-9._/-]`，禁止以 `/` 开头、禁止 `..`、`.` 路径段或 `//` |
| 9 | `deps` | 逗号分隔的 `name` 或 `name>=version`，无依赖写 `-` | 最多 16 项，禁止空格与重复依赖名；Phase 1 仅支持 `>=` 与无版本要求；检测到环依赖直接拒绝 |

---

## 3. 包结构规范 (`.tar.zst` / `.tar.lz4` / `.tar.gz`)

每个组件包是一个经过压缩的 POSIX `ustar` 归档文件：默认使用 **zstd** (`.tar.zst`，高压缩比 + 快速流式解压)，同时支持 **lz4** 帧格式 (`.tar.lz4`，极速解压)，并向后兼容旧版 **gzip** (`.tar.gz`)：

```text
<name>-<version>-<arch>.tar.{zst|lz4|gz}
├── PKGINFO
└── rootfs/
    ├── usr/bin/monitor
    └── ...
```

### 3.1 `PKGINFO` 元数据格式

`PKGINFO` 位于归档根目录（最大 `8 KiB`，单行 `<= 256` 字节，严格 LF-only，禁止嵌入 NUL `\0` 字节），采用 `key=value` 格式。

**封闭合法 key 白名单**（拒绝任何未知 key 或重复 key，返回退出码 `2`）：
- **必需 key**：`pkg_format`（必须为 `1`）、`name`、`version`、`arch`、`platform`、`type`、`reboot_required`（`0` 或 `1`；`kernel` 与 `boot` 强制为 `1`）、`deps`（格式与 `INDEX.txt` 一致，无依赖写 `-`）。
- **可选 key**：`description`（单行可见 ASCII/UTF-8，禁止控制字符）。

```ini
pkg_format=1
name=monitor
version=0.2.0
arch=aarch64
platform=any
type=user
reboot_required=0
deps=libc>=0.1.0
description=OS01 system resource monitor
```

- **交叉校验**：`[VERIFY]` 阶段必须核对 `PKGINFO` 中的 `name`、`version`、`arch`、`platform`、`type`、`deps` 共 **6 项** 与 `INDEX.txt` 选中行完全一致。
- **平台校验 (`platform`)**：当 `platform != any` 时，客户端从 `<ROOT>/proc/platform` 读取当前板卡；**若无法读取、内容非法或两者不匹配，必须 fail-closed 拒绝安装（退出码 `2`）**。

### 3.2 `ustar` 原生校验、解压炸弹防护与路径归属

`ospkg` 在 `[VERIFY]`/`[STAGE]` 阶段通过读取归档头部魔数自动识别压缩格式：**zstd**（`28 B5 2F FD`，调用静态链接的 `libzstd` `ZSTD_DCtx` 进程内流式解压）、**lz4** 帧格式（`04 22 4D 18`，调用静态链接的 `liblz4` `LZ4F_dctx` 进程内流式解压），以及向后兼容的 **gzip**（`1F 8B`，通过 `fork()` + `execve()` 启动 BusyBox `gunzip -c` 管道回退解压），拒绝未压缩原始 `.tar` 与未知魔数，并**在 C 代码中直接流式解析 512 字节 POSIX `ustar` 头**（绝不调用外部 `tar -xf`）：

1. **头部完整性校验**：
   - 验证 `magic` 字段（`"ustar\0"` + `"00"` 或 `"ustar "`）；
   - 验证 512 字节头部校验和（支持标准无符号求和）；
   - 严格按 ASCII 八进制解析 `size` 与 `mode`（拒绝非八进制字符、溢出及 GNU base-256 二进制编码）；
   - 验证归档末尾至少存在连续两个 512 字节全零 EOF 块，拒绝截断流或 EOF 后的多余数据。
2. **`prefix` 与路径安全 (Zip-Slip / 注入防护)**：
   - 若 `ustar` `prefix` 字段（字节 345–499）非空，先独立校验 `prefix` 不含非法段再拼接 `prefix + "/" + name`，总长度上限 `255` 字节；
   - 严禁出现 `\n`、`\r`、`\t`、NUL 或任何 ASCII 控制字符（防止注入污染行分隔的 `files/<name>.list` 与 `added.list`）；
   - 成员路径必须严格为 `PKGINFO`（仅允许出现一次且必须为 `REGTYPE`）、`rootfs/` 目录占位项（剥离后为空路径，直接跳过不写入 `files/<name>.list`）或以 `rootfs/` 开头且不含 `./`、`..`、`//` 与前导 `/` 的规范路径；
   - 拒绝归档内重复的 `rootfs/...` 目标路径，拒绝以 `/` 结尾的 `REGTYPE`。
3. **文件类型与权限清洗**：
   - 仅允许 `'0'`/`'\0'` (`REGTYPE`) 与 `'5'` (`DIRTYPE`)；**严格拒绝** `'1'`（硬链接）、`'2'`（符号链接）、字符/块设备、FIFO 以及 PAX/GNU 扩展头（`'x'`, `'g'`, `'L'`, `'K'`）。
   - 剥离 `setuid`/`setgid`/`sticky` 位；目录权限归一化为 `(mode & 0755) | 0700`（保证 owner 可读写遍历），普通文件归一化为 `(mode & 0755) | 0600`。
4. **解压炸弹硬上限**：
   - 流式解压过程中实时累计：压缩流解压输出总量 `<= 68 MiB`、单包解压载荷总字节数 `<= 64 MiB`、单文件 `<= 32 MiB`、归档总条目数 `<= 1024`；同时强制要求 zstd/lz4 帧完整结束且无尾随垃圾字节（拒绝截断帧、损坏帧及帧后附加数据）。超限或帧校验失败立即中止流式解压（若为 gzip 回退则终止 `gunzip` 子进程）并清理暂存区（退出码 `2`）。
5. **按 `type` 强制路径前缀与跨包/类型冲突检测**：
   - **路径归属**：`kernel` 与 `boot` 包内所有载荷必须严格位于 `rootfs/boot/...`；`user`、`lib`、`config` 包严禁包含 `rootfs/boot/...`（违反直接退出码 `2`）。
   - **跨包文件冲突**：遍历 `<ROOT>/var/lib/pkg/files/*.list`（排除当前包自身），若新包任一目标文件路径已归属于其他已安装包，fail-closed 拒绝（退出码 `2`）。
   - **磁盘类型冲突与符号链接防护**：`lstat()` 检查所有目标路径及其父目录，若磁盘目标为符号链接或文件类型不匹配（如目标已是目录而新包为普通文件，或反之），直接拒绝（退出码 `2`）。

---

## 4. 本地状态数据库 (`/var/lib/pkg/`)

支持通过 CLI 参数 `--root <dir>` 或环境变量 `OSPKG_ROOT` 重定向根目录前缀（优先级：`--root` > `OSPKG_ROOT` > 默认 `/`），同时将 `/proc/platform` 与 `/proc/boot_id` 重定向至 `<ROOT>/proc/...`，以便 `OS01_HOST_TEST` 在宿主机临时目录中完整测试。

```text
<ROOT>/var/lib/pkg/
├── sources.conf                  # 单仓库基地址配置 (Phase 1 仅允许 1 条有效 URL)
├── lock                          # 运行时互斥锁 (flock + 原子 link 降级锁)
├── cache/
│   ├── INDEX.txt                 # 当前已同步索引 (ABORT_CLEANUP 绝不删除)
│   └── <name>-<ver>.tar.{zst|lz4|gz}.part  # 下载中临时文件
├── stage/<name>/                 # 当前事务解包暂存区
├── backup/<name>.prev/           # 已提交的回滚快照目录 (BACKUP 阶段先写 .prev.tmp)
│   ├── PKGINFO.prev              # 上一版本 installed.db 行 (新装为 NONE)
│   ├── files.prev.list           # 上一版本 files/<name>.list (新装为空)
│   ├── added.list                # 本次新增、回滚时需删除的文件路径
│   ├── removed.list              # 本次升级移除的旧文件路径
│   ├── boot_bak.sha256           # (仅 kernel/boot) 各 /boot/*.bak 摘要清单
│   └── rootfs/...                # 被覆盖及被移除旧文件的备份副本 (user/lib/config)
├── state/
│   ├── txn.log                   # 原子更新的当前事务状态 (不存在即为 IDLE)
│   └── reboot_pending            # 记录写入时的 boot_id，重启后自动清除
├── installed.db                  # 已安装组件索引 (7 列 TSV)
└── files/<name>.list             # 每行 <sha256>\t<abs_path> (记录文件归属与初始摘要)
```

- **`sources.conf`**：Phase 1 仅允许 **1 条** 有效仓库基地址（多于 1 条则报错退出 `1`），仅允许 `http://` 协议，禁止空白、控制字符及 shell 元字符。客户端自动去除尾部 `/` 后拼接 `/<host_arch>/INDEX.txt` 与 `/<host_arch>/<filename>`（例如配置 `http://192.168.1.10:8000/pkg-repo`，AArch64 客户端请求 `http://192.168.1.10:8000/pkg-repo/aarch64/INDEX.txt`）。
- **`installed.db`**：7 列 TSV：`<name>\t<version>\t<arch>\t<type>\t<sha256>\t<install_epoch>\t<deps>`。更新时写 `installed.db.new` + `fsync()` + `rename()` + `fsync(pkg_dir)`。
- **`files/<name>.list`**：每行 `<sha256>\t<abs_path>`，记录该包拥有的所有普通文件绝对路径及安装时内容摘要（既用于跨包冲突检测与卸载清理，也用于 `type=config` 检测用户本地修改）。

---

## 5. 事务状态机、锁与崩溃恢复

### 5.1 互斥锁与启动顺序

1. **只读 vs 写命令**：`ospkg list` 为**严格只读命令**，不获取写锁也不修改磁盘状态；若检测到 `txn.log` 存在，仅向 `stderr` 输出存在未完成事务的告警并提示运行 `ospkg recover`。
2. **写命令互斥锁 (`/var/lib/pkg/lock`)**：
   - 优先对 `lock` 执行非阻塞 `flock(fd, LOCK_EX | LOCK_NB)`：若返回 `EWOULDBLOCK`/`EAGAIN`，直接退出码 `3`；仅当返回 `ENOSYS` 或 `EOPNOTSUPP` 时启用降级文件锁。
   - 降级文件锁：先创建 `lock.<pid>.tmp` 写入 `pid=<pid>\nboot_id=<boot_id>\n` 并 `fsync()`，通过原子 `link("lock.<pid>.tmp", "lock")` 获取锁后立即 `unlink("lock.<pid>.tmp")`。若 `link()` 返回 `EEXIST`，读取现有 `lock`：仅当 `boot_id != current_boot_id` 或 `kill(pid, 0) == -1 && errno == ESRCH`（明确区别 `EPERM`）时判定为陈旧锁；通过原子 `rename("lock", "lock.stale.<my_pid>")` 移走陈旧锁并重新竞争 `link()`，竞争失败则返回退出码 `3`。
3. **写命令启动顺序**：**获取锁 -> 清理孤立 `txn.log.new` -> 检查 `reboot_pending`（若存储的 `boot_id != current_boot_id` 则自动清除）-> 检查 `txn.log` 执行崩溃恢复 -> 执行本次 CLI 命令 -> 释放锁**。

### 5.2 `txn.log` 原子写入与完整 Schema

每次状态迁移必须写入 `state/txn.log.new` -> `fsync()` -> `rename("txn.log.new", "txn.log")` -> `fsync(state_dir)`。`txn.log` 文件不存在即表示 **`IDLE`** 状态。格式如下：

```ini
txn_id=1765366393-001
op=upgrade
state=COMMIT
name=monitor
target_version=0.2.0
prev_version=0.1.0
type=user
pkg_sha256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
```

- 合法 `op`：`install`、`upgrade`、`remove`、`rollback`。
- 合法 `state`：`DOWNLOAD`、`VERIFY`、`STAGE`、`BACKUP`、`COMMIT`、`ROLLBACK_APPLY`、`CLEANUP`。

### 5.3 确定性状态机与清理/恢复边界

```text
[IDLE (no txn.log)]
  │  acquire lock + read local INDEX.txt + topological plan + pre-check space
  ▼
[DOWNLOAD] ─────(fail)──► [ABORT_CLEANUP] ──► [IDLE]
  │  unlink stale .part -> execve(wget -T 30 -q -O -) with streaming size cap
  ▼
[VERIFY] ───────(fail)──► [ABORT_CLEANUP] ──► [IDLE]
  │  SHA-256 + ustar header & decompression caps + PKGINFO cross-check + conflict/lstat check
  ▼
[STAGE] ────────(fail)──► [ABORT_CLEANUP] ──► [IDLE]
  │  extract rootfs/ to stage/<name>/ & re-check exact disk space
  ▼
[BACKUP] ───────(fail)──► [ABORT_CLEANUP] ──► [IDLE]
  │  build backup/<name>.prev.tmp/ (overwritten + removed files, added.list, removed.list)
  │  fsync() -> atomically swap .prev.tmp into backup/<name>.prev/
  ▼
[COMMIT] ───────(fail)──► [ROLLBACK_APPLY] ─► [CLEANUP] ──► [IDLE]
  │  atomic rename() new/overwritten files -> unlink removed.list -> update files/<name>.list -> installed.db
  ▼
[CLEANUP] ──────► remove stage/cache pkg/txn.log ──► [IDLE]
```

- **`BACKUP` 阶段隔离**：`BACKUP` 阶段不修改任何线上系统文件，且先构建 `backup/<name>.prev.tmp/`，仅在全部备份落盘 `fsync()` 后才原子切换为 `backup/<name>.prev/`（原 `.prev` 若存在先移至 `.prev.old` 待 `CLEANUP` 删除）并紧接着将 `txn.log` 推进到 `COMMIT`。因此 `BACKUP` 阶段失败或崩溃时只需丢弃 `.prev.tmp` 并执行 `ABORT_CLEANUP`，不会损坏线上文件或上一次有效回滚点。
- **`op=remove` 与 `op=rollback` 事务流程**：
  - `remove`：`BACKUP`（将待删文件与元数据备份到 `.prev.tmp` 并切换为 `.prev`）-> `COMMIT`（按 `files/<name>.list` 删除普通文件、原子更新 `installed.db` 与删除 `files/<name>.list`）-> `CLEANUP`。若在 `COMMIT` 崩溃，恢复时走 `ROLLBACK_APPLY` 完整还原被删文件与数据库。
  - `rollback`：直接写入 `state=ROLLBACK_APPLY` -> 幂等还原目标文件、`files/<name>.list` 与 `installed.db` -> `CLEANUP`。
- **`ABORT_CLEANUP` 边界**：若存在 `backup/<name>.prev.old/` 且 `backup/<name>.prev/` 不存在（`BACKUP` 切换中途断电），先将 `.prev.old` 恢复为 `.prev` 以保留上一次有效回滚点；随后仅删除本次失败的 `.tar.{zst|lz4|gz}.part`、待校验 `.tar.{zst|lz4|gz}`、`stage/<name>/`、`backup/<name>.prev.tmp/`、残留 `/boot/*.bak.tmp` 与 `txn.log`，**绝不删除 `cache/INDEX.txt`**。
- **崩溃恢复 (`txn.log` 存在)**：
  - `DOWNLOAD`、`VERIFY`、`STAGE`、`BACKUP`：线上文件未被修改，执行 `ABORT_CLEANUP` 后回到 `IDLE`。
  - `COMMIT`、`ROLLBACK_APPLY`：推进/保持 `state=ROLLBACK_APPLY`，清理残留 `*.ospkg.tmp` 与 `/boot/*.new`（绝不误删 `type=config` 的 `*.ospkg.new` 合并提示文件），幂等执行恢复：
    1. 删除 `added.list` 中的新增文件（`ENOENT` 忽略）；
    2. 从 `backup/<name>.prev/rootfs/`（或 `/boot/*.bak`）**复制**到同挂载点 `.ospkg.tmp`（`/boot` 下为 `.new`）-> `fsync()`/`sync()` -> `rename()` 还原所有被覆盖与被移除的旧文件（绝不对备份目录直接 `rename()`，确保跨挂载点兼容且任意中断点可重复执行）；
    3. 还原 `files.prev.list` 与 `PKGINFO.prev` 至 `files/<name>.list` 与 `installed.db`（若 `PKGINFO.prev` 为 `NONE` 则从 `installed.db` 删除该包条目并删除 `files/<name>.list`）；
    4. 转入 `CLEANUP` 并删除 `txn.log`。
  - `CLEANUP`：继续清理临时文件、`stage/<name>/`、已替换的 `.prev.old`；若 `op=rollback`，同时删除已消费的 `/boot/*.bak` 与 `backup/<name>.prev/`（严格单步回滚语义，防止重复回滚消费过的快照）；最后 `unlink("txn.log")` + `fsync(state_dir)`。

---

## 6. 分层原子替换与回滚机制

### 6.1 用户态与共享库 (`type = user | lib`)

1. **同挂载点原子替换**：将 `stage/<name>/rootfs/<path>` 复制到目标文件同目录下的 `<target>.ospkg.tmp`（保证与目标在同一挂载点），`fsync()` 后执行 `rename("<target>.ospkg.tmp", "<target>")` 与 `fsync(parent_dir)`。
2. **孤儿文件清理**：所有新文件/覆盖文件提交后，删除 `removed.list` 中的旧文件，并按路径深度逆序尝试 `rmdir()` 移除变空的包私有目录（绝不删除 `/bin`、`/sbin`、`/lib`、`/usr`、`/usr/bin`、`/etc`、`/var`、`/boot` 等系统受保护目录）。
3. **核心动态库 (`libc`) 原子包与更新顺序**：`/lib/ld.so` 与 `/lib/libc.so` 合并打包为单个核心包 **`libc`**。包内存在两者时，固定按 **`/lib/ld.so` 优先于 `/lib/libc.so`** 的顺序执行 `rename()`，完成后立即调用 `sync()`。因 `ospkg` 本身为 static-PIE 且 `COMMIT` 阶段零外部进程调用，更新过程不会自毁。

### 6.2 配置文件 (`type = config`)

- 遵循与 `user` 相同的同挂载点原子替换与路径约束（禁止触碰 `/boot/`）。
- **本地修改保护**：升级已存在的配置文件时，计算当前磁盘文件 SHA-256 并与 `files/<name>.list` 中记录的原始摘要比对：
  - 一致（用户未改动）或首次安装或显式传入 `--force`：直接原子替换 `<target>`；
  - 不一致（用户已本地修改）：保留现有 `<target>`，将新配置写入 `<target>.ospkg.new` 并在输出中提示用户手动合并。

### 6.3 内核与 UEFI 引导层 (`type = kernel | boot`)

针对 `/boot`（FAT32 ESP 分区，支持多文件包如 `kernel.bin` + `.dtb`）：

1. **前置检查**：
   - 确认 `/boot` 可写挂载，且可用空间 `>= sum(old_size_i + new_size_i + 64 KiB)`（按包内每个文件累加 64 KiB FAT 簇对齐余量）。
   - 若 `state/reboot_pending` 存在且其中 `boot_id == current_boot_id`，默认拒绝在未重启前连续二次升级 `kernel`/`boot`（防止覆盖已知可启动的 `.bak`，除非传入 `--force`）。
2. **先备份后替换（任意时刻 `/boot/<f>` 均在位）**：
   - **BACKUP 阶段**：对包内每个已存在的 `/boot/<f>`，复制为 `/boot/<f>.bak.tmp` -> `sync()` -> 原子 `rename("/boot/<f>.bak.tmp", "/boot/<f>.bak")` -> `sync()`，并在 `backup/<name>.prev.tmp/boot_bak.sha256` 记录每个 `.bak` 的 SHA-256（随 `BACKUP -> COMMIT` 的 `.prev.tmp -> .prev` 原子切换一起生效）（首次安装的新文件跳过 `.bak` 复制并记入 `added.list`）。
   - **COMMIT 阶段**：对每个 `/boot/<f>` 写入 `/boot/<f>.new` -> `sync()` -> 回读 `/boot/<f>.new` 校验 SHA-256 -> 原子 `rename("/boot/<f>.new", "/boot/<f>")` -> `sync()`；全部文件提交后清理 `removed.list`、更新 `files/<name>.list` 与 `installed.db`，最后原子写入含当前 `boot_id` 的 `state/reboot_pending`。
3. **回滚 (`ospkg rollback <name>`)**：
   - 经由 `op=rollback` 事务执行：对每个 `/boot/<f>.bak`，校验其与 `boot_bak.sha256` 一致后，**复制**为 `/boot/<f>.new` -> `sync()` -> 原子 `rename("/boot/<f>.new", "/boot/<f>")` -> `sync()`，删除 `added.list` 中新增的 `/boot/` 文件，还原 `files/<name>.list` 与 `installed.db`；若本次回滚撤销了当前 `boot_id` 的未重启引导更新，同时清除 `state/reboot_pending`；最终在 `CLEANUP` 阶段清理已消费的 `.bak` 文件（单步回滚语义，且 `CLEANUP` 前任意断电均可幂等重试）。

### 6.4 批量升级顺序与部分失败语义

执行 `ospkg upgrade`（无参数）时：
1. **拓扑排序**：先按 `deps` 做 Kahn 拓扑排序（`A` 依赖 `B` 则 `B` 先于 `A`），同层级按 `lib -> user -> config -> kernel -> boot` 排序。
2. **单包事务隔离**：每个包独立走完完整事务。若第 $k$ 个包失败，仅对第 $k$ 个包执行清理或 `ROLLBACK_APPLY`，已成功提交的 $1 \dots k-1$ 号包保持已提交状态，命令立即中止并返回非零退出码，明确输出已提交列表与失败/回滚项。

---

## 7. CLI 接口规范

| 命令 | 功能说明 | 关键行为 |
| :--- | :--- | :--- |
| `ospkg update` | 同步远程索引 | 通过 `execve(wget)` 流式拉取 `INDEX.txt`（硬上限 `1 MiB`）至 `cache/INDEX.txt.new`，校验格式合法性后原子替换 `cache/INDEX.txt` |
| `ospkg list` | 查看组件状态（只读） | 不加锁、不触发恢复；对比 `installed.db` 与 `cache/INDEX.txt`，按当前 `platform` 过滤并标注 `[installed]` / `[upgradable]` |
| `ospkg install <name>` | 安装或升级指定组件 | 读取本地 `cache/INDEX.txt`（缺失则报错提示先 `update`）；自动按拓扑顺序安装缺失依赖及升级低于 `>=` 约束的已装依赖；已装同版本幂等退出 `0`；降级需 `--allow-downgrade`（且校验不破坏反向依赖，否则需 `--force`） |
| `ospkg upgrade [name]` | 升级已安装组件 | 无参数时升级全部 `[upgradable]` 组件；指定 `<name>` 时若未安装则报错退出 `1`（提示改用 `install`） |
| `ospkg rollback <name>` | 回滚上一版本 | 通过 `op=rollback` 事务幂等恢复 `backup/<name>.prev/` 或 `/boot/*.bak` 并还原 `installed.db` |
| `ospkg remove <name>` | 卸载用户态组件 | 通过 `op=remove` 事务执行；依据 `installed.db` 第 7 列检查反向依赖；拒绝卸载 `libc` 及 `type=kernel/boot`（除非 `--force`）；仅删除 `files/<name>.list` 中普通文件及变空私有目录 |
| `ospkg recover` | 手动触发恢复 | 获取锁并完成未决 `txn.log` 的恢复或清理；恢复成功退出 `0`，恢复失败退出 `4` |

**全局选项**：`--root <dir>`（优先于 `OSPKG_ROOT`）、`--force`、`--allow-downgrade`。
**标准退出码**：`0` 成功；`1` 参数/网络/超时/IO/依赖错误；`2` SHA-256/ustar/PKGINFO/路径归属/文件冲突/架构或平台校验失败；`3` 锁冲突；`4` 崩溃恢复失败。

---

## 8. 构建系统集成与验证计划

### 8.1 `Makefile` 集成 (`make pkg-repo`)

本节描述 v1 的 `pkg-repo` 静态仓库集成。自 2026-12-19 起，第三方依赖已迁移到外部配方仓与 ospkg v2 本地快照（`scripts/mk_pkg_repo.py --format 2`），`thirdpart/zstd`、`thirdpart/lz4` 旧输入已删除；当前 `PKG_COMPRESSION ?= zstd`（可选 `zstd` / `lz4` / `gzip`）由宿主静态压缩工具处理，本地快照按 `IMAGE_SET` 生成并供 v2 制镜器组合。历史 v1 行为如下：

- `x86_64-clang`：打包 userland、`libc`（含 `/lib/ld.so` + `/lib/libc.so`）、`kernel-x86_64` 与 `boot-x86_64`（后两者 `platform=x86_64-uefi`）。
- `aarch64-clang`：userland 与 `libc` 标为 `platform=any`；遍历 `AARCH64_PLATFORM`（`qemu-virt`, `rpi5`, `dragon-q8b`）生成带对应 `platform=` 标记的 `kernel-<plat>` 与 `boot-<plat>` 包并汇总至 `build/pkg-repo/aarch64/INDEX.txt`。

### 8.2 验证门禁

1. **Host 单元测试 (`OS01_HOST_TEST`)**：利用 `--root /tmp/ospkg_test_xxx`（配合 `<ROOT>/proc/platform`、`<ROOT>/proc/boot_id` 及仅在 `OS01_HOST_TEST` 启用的 `OSPKG_ARCH` 覆盖）在宿主机运行全覆盖测试：
   - `INDEX.txt` 9 列解析边界（超长行、`\r\n`、NUL、重复 `(name, arch)`、`-rc0`/`-rc10 > -rc2`、环依赖、非本机 `arch` 跳过）；
   - `ustar` 校验与安全拦截（`prefix`、checksum、八进制溢出、解压炸弹、Zip-Slip、重复路径、路径归属、跨包冲突、`lstat` 类型冲突）；
   - `type=config` 本地修改保护、升级孤儿文件 `removed.list` 清理、反向依赖卸载与降级拦截；
   - 状态机断点注入（模拟 `DOWNLOAD`、`STAGE`、`BACKUP`、`COMMIT`、`ROLLBACK_APPLY`、`CLEANUP` 任意点崩溃并验证幂等恢复）。
2. **双架构编译与审计**：`x86_64-clang` 与 `aarch64-clang` 均通过 `audit_user_pie.py` 静态 PIE 审计。
3. **QEMU 端到端闭环 (`qemutests/`)**：
   - 宿主机启动静态 HTTP 服务托管 `build/pkg-repo/`，QEMU 使用临时可写磁盘副本（不加 `snapshot=on`）；
   - 验证用户态升级与回滚、`/boot` 内核更新 + 跨 QEMU 重启验证新内核与 `reboot_pending` 自动清除、以及 `COMMIT` 中断后重启 `ospkg recover` 完整恢复。

> 当前生效验证入口与方法见 [`docs/build/build.md`](../build/build.md)、[ospkg v2 设计](../superpowers/specs/2026-12-19-ospkg-v2-design.md) 以及 [`docs/superpowers/reports/`](../superpowers/reports/) 的验收报告；CI 的 `harness`、`x86-checks`、`aarch64-checks` 已包含镜像集合契约测试、双架构显式集合构建与 `base` 预算门禁。
