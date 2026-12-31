# OSPKG M1（`OSPKG-1` / `OSPKG-2` / `OSPKG-6`）元数据收敛、秒级预检与本地覆盖代理设计规范

> **日期**：2026-12-31　**基准**：`master`（`5474a2a`）　**对应路线图**：[`docs/roadmap.md`](../../roadmap.md) `OSPKG-1`、`OSPKG-2`、`OSPKG-6`

## 1. 背景、约束与锁定决策

`docs/roadmap.md` 中 `ospkg` 专题记录了 7 项构建与发布体系改进。本规范覆盖投入产出比最高、解决日常实机迭代与 CI 晚爆痛点的 **M1 垂直切片**（`OSPKG-1`、`OSPKG-2`、`OSPKG-6`）。

经源码审计（`tools/pkg/auto_bump_revision.py`、`scripts/mk_pkg_repo.py`、`tools/pkg/compose.py`、`tools/pkg/signing.py`、`config/packages/external.json`、`config/inittab*`、`.github/workflows/packages.yml`、`user/ospkg/`），确认 4 个关键现状：

1. **外部包 `revision` 双份漂移与报错误导**：`config/packages/external.json` 硬编码了 `"revision"`（如 `dropbear:200` 与 `tinycc:268` 为 `4`，而 `os01-packages` 配方为 `3`），`scripts/mk_pkg_repo.py:284-312` 优先读取 `external.json` 覆盖了 `materialize.json` 的上游修订；`tools/pkg/auto_bump_revision.py:189-194` 遇到外部包冲突时一律硬编码提示 `"bump revision in os01-packages"`，即便变更源于 OS01 侧打包元数据。
2. **`startup` 行三处重复**：`tools/pkg/compose.py:407-426, 768-805` 在组合镜像时已仅读取 `--inittab-template` 的前导 `#` 注释头，并从各包 `startup` 字段动态合成 `/etc/inittab`；但 `config/inittab` 与 `config/inittab.aarch64` 仍残留重复的 `dropbear_dir`、`sshd`、`fand` 行（且 `config/inittab.aarch64:9` 为 `/bin/fand --wait-sec 5`，已与 `config/packages/fand/recipe.json:30` 的 `/bin/fand` 漂移）。
3. **冲突校验滞后**：`.github/workflows/packages.yml` 在 PR/push 的 `check` job 不跑修订/元数据一致校验，`workflow_dispatch` 的 `build-targets` 先编译全部原生 ELF 后才在末尾调用 `auto_bump_revision.py check-and-bump`。
4. **实机单包迭代路径缺失**：`user/ospkg` 仅有生产签名模式（`/etc/ospkg/repo.conf`，基于 `ECDSA P-256` / `ecdsa-p256-sha256`）与测试专用 `--local-repo`（受 `OSPKG_TEST_LOCAL_REPO` 宏限制），无局域网开发覆盖路径；且 `user/ospkg/main.c:140-144, 527-530` 仍将 `e->platform` 与 `ctx->platform` 直接比较而非 `ospkg_channel_platform(ctx)`。

### 锁定决策

- **双目标矩阵**：`opi6plus` 已收编至 `aarch64-clang`（`user/ospkg/ospkg_util.c:99-104` 中 `ospkg_channel_platform()` 将所有 `aarch64` 统一映射到 `qemu-virt`），不再维护独立 `aarch64-opi6plus` 平台或发布目标。预检与发布矩阵仅覆盖 `x86_64-clang` 与 `aarch64-clang`。
- **开发期热推采用宿主机 Local Overlay Proxy（非 `scp`）**：Dropbear 不提供 `scp`；宿主机运行纯 Python 标准库覆盖代理（本地有覆盖包则返回本地 `.ospkg`，未命中则回源 GCS），客户端通过显式非持久化 `--dev-repo <url>` 接入。
- **不破坏生产仓库格式与签名边界**：本期不改动 `INDEX.v2`、`release.json`、`channel current` 协议格式与 `ECDSA P-256 (ecdsa-p256-sha256)` 验签逻辑；`--dev-repo` 严格与生产 `repo.conf` 和 `signed-*.state` 序列号水位物理隔离。
- **不新增碎片化脚本膨胀**：预检能力集成进 `tools/pkg/auto_bump_revision.py preflight`（而非再堆新模块）；宿主机代理独立为一个精简无依赖入口 `tools/pkg/dev_proxy.py`。

---

## 2. `OSPKG-1`：外部包版本解耦与 `startup` 单一真相源

### 2.1 拆分上游 `upstream_revision` 与 OS01 `packaging_revision`

- **`config/packages/external.json` 契约变更**：
  - **禁止**在外部包条目中声明 `"revision"` 字段（由 `scripts/mk_pkg_repo.py` 与 `preflight` 强校验拦截）。经核查，`tools/pkg/plan.py`、`tools/pkg/native.py`、`tools/pkg/release.py`、`mk/components/packages.mk` 与现有 `tools/tests/test_pkg_*.py` 均不依赖 `external.json["revision"]`（`format: 3` 的 `config/packages.lock` 亦不含外部包 `revision`，由 `tools/pkg/version_index.py:424` 在 `packages.lock.resolved` 中填充）。
  - 新增可选非负整数 `"packaging_revision"`（默认 `0`），仅表示 OS01 侧打包集成元数据（`depends`、`startup`、`applets`、`config_files`、`protected`、`license_files` 等）的修订叠加量。
  - **存量平滑迁移**：对已在 GCS 出现 `4` vs `3` 漂移的 `dropbear`、`tinycc`，移除 `"revision": 4` 并设为 `"packaging_revision": 1`；其余未漂移包移除 `"revision"`（隐含 `packaging_revision = 0`）。
- **有效修订计算规则（`scripts/mk_pkg_repo.py:_external_package()`）**：
  1. `version`：以 `config/packages.lock` 为唯一真相源；若 `external.json` 仍保留 `"version"` 字段，必须与 `packages.lock` 严格相等，否则报错（不允许漂移）。
  2. `upstream_rev`：优先读取 `build/<profile>/pkg/packages/<pkg>/materialize.json` 的 `revision`（来自 `os01-packages` 配方）；若无（如 v2 fixture lock 测试或 `packages.lock.resolved`），读取 `locked.get("revision")`；若仍无且 lock 为 `format: 3`，回退为 `1`。
  3. 最终包修订：`effective_rev = upstream_rev + packaging_revision`（要求 `effective_rev >= 1`）。
  - 当 `os01-packages` 未来升级 `upstream_rev`（如 `3 -> 4`）时，`effective_rev` 自然单调递增（`4 -> 5`），无需跨仓同步修改 `external.json` 也不会撞上旧不可变 identity。

### 2.2 `auto_bump_revision.py` 外部包冲突归因修正

在 `tools/pkg/auto_bump_revision.py:check_and_bump()` 中，针对 `locked.get("source") != "native"` 的外部包冲突，按以下规则输出精确诊断（不再一律提示 `bump revision in os01-packages`）：

1. 读取本地 `external.json` 的 `packaging_revision`（默认 `0`）与 `materialize.json`（或 resolved lock）的 `upstream_rev`，计算 `effective_rev`。
2. 对比远端 `same_ver` 记录：
   - **情况 A（`cur_rev < max_remote_rev`）**：提示本地有效修订落后于已发布通道（打印 `upstream_rev`、`packaging_revision`、`max_remote_rev`），建议将 `os01-packages` 修订或 `config/packages/external.json` 的 `packaging_revision` 提升至使 `effective_rev >= max_remote_rev + 1`。
   - **情况 B（`cur_rev == max_remote_rev` 且 `remote.manifest_sha256 == local.manifest_sha256`）**：说明二进制/文件树内容完全一致，冲突必源于 OS01 侧 `PKGINFO` 元数据改动（如 `startup`/`depends`/`description`）。明确提示：**`packaging metadata changed in OS01; bump packaging_revision in config/packages/external.json`**。
   - **情况 C（`cur_rev == max_remote_rev` 且 `remote.manifest_sha256 != local.manifest_sha256`）**：说明文件树或二进制产物本身已变化。明确提示：**`external payload changed (manifest_sha256 differs); bump revision in os01-packages (or bump packaging_revision in config/packages/external.json if repackaging intentionally)`**。

### 2.3 `startup` 与 `/etc/inittab` 单一真相源收敛

- **SSOT 规则**：所有系统服务与终端的运行时 `startup` 行唯一由包声明维护（原生包 `config/packages/<pkg>/recipe.json`，外部包 `config/packages/external.json`），由 `tools/pkg/compose.py` 统一合成 `/etc/inittab`。
- **对齐漂移**：先将 `config/packages/fand/recipe.json:30` 的 `startup` 命令对齐为 `"/bin/fand --wait-sec 5"`（与 `config/inittab.aarch64:9` 当前实机验证行为一致；`compose.py:787` 通过 `command.split()[0]` 校验可执行路径，原生支持带参数命令），并同步更新 `tools/tests/test_pkg_image.py:537` 的命令断言。
- **清理冗余模板体**：
  - `config/inittab` 与 `config/inittab.aarch64` 移除 `dropbear_dir`、`sshd`、`fand` 三条重复服务行，仅保留 `#` 注释头与供极简非组合 selftest 镜像（`AARCH64_SELFTEST_INITTAB`、`test-aarch64.mk:735`、`test-qemu.mk:945`）使用的 `tty1:respawn:/bin/console`。
  - `compose.py:_inittab_header()` 行为保持不变（仍只提取前导注释头，正文由已选包闭包的 `startup` 生成）。
- **防回潮守卫**：在 `preflight` 中解析 `config/inittab` 与 `config/inittab.aarch64` 的非注释行，若其 `id`（冒号前第一段）与任何包 recipe / `external.json` 声明的 `startup` `id` 冲突（`tty1` 豁免，因极简 selftest 不含 `desktop` 包），直接报错退出。解析包 `startup` 时需同时兼容两种现有编码形式：外部包字符串格式（`external.json:211-214` 的 `"id:action:cmd"`）与原生包对象格式（`fand/recipe.json:24-33` 的 `{"id", "action", "command", "arches"}`，可复用 `tools/pkg/native._recipe_string_entries()`）。

---

## 3. `OSPKG-2`：秒级只读预检前移（`auto_bump_revision.py preflight`）

### 3.1 子命令接口与校验清单

在 `tools/pkg/auto_bump_revision.py` 新增只读子命令 `preflight`（不修改任何文件，不依赖 user ELF 编译产物）：

```bash
python3 tools/pkg/auto_bump_revision.py preflight \
  --lock config/packages.lock \
  --external-config config/packages/external.json \
  --recipes-dir config/packages \
  --profiles x86_64-clang,aarch64-clang \
  --policy config/ospkg/release-policy.json \
  [--resolved-lock <build/$PROFILE/packages.lock.resolved>] \
  [--offline] [--base-url <url>] [--out <report.json>]
```

执行 4 项纯元数据检查（单次运行目标 `< 5s`）：

1. **Schema 与 SSOT 检查**：
   - `external.json` 不得包含 `"revision"` 字段；`"packaging_revision"` 若存在必须为非负整数；
   - 每个 `external.json` 包在 `config/packages.lock` 中存在、`publish != false`、对应 `stage` 存在于 `packages.lock` 的 `outputs` 中且 **`packages.lock` 中 `outputs.<stage>.domain in ("target", "noarch")`**（与 `scripts/mk_pkg_repo.py:332-336` 一致；`external.json` 自身的 `"domain"` 字段保持 `"runtime"`），且若声明了 `"version"` 则必须与 `packages.lock` 完全一致；
   - 对 `x86_64` 与 `aarch64` 两个架构分别执行 `native.available_packages()` + 全量 `config/image-sets/*.json` 的 `native.select_closure()`，拦截缺失依赖、循环依赖或重名冲突。
2. **`inittab` 防漂移检查**：校验 `config/inittab` 与 `config/inittab.aarch64` 中不存在与包 `startup` 重叠的非 `tty1` 服务 `id`。
3. **远端修订前移预检（非 `--offline` 时）**：
   - 通过现有 O(1) `_fetch_channel_records()` 读取目标（`x86_64-clang` → `x86_64/x86_64-uefi`，`aarch64-clang` → `aarch64/qemu-virt`）的 `testing`/`stable` 通道 `INDEX.v2`（每目标最多 4 次轻 GET）；
   - 当传入 `--resolved-lock`（由 `tools/pkg/version_index.py:419-436` 在 `Resolve version-pinned lock` 步骤生成的 `build/$PROFILE/packages.lock.resolved`，已包含每个外部包的 `upstream_rev`）时，直接计算 `effective_rev = upstream_rev + packaging_revision` 并与远端 `max_remote_rev` 对比；若 `effective_rev < max_remote_rev`，立即以非零状态退出并给出精确归因（无需等到 `Materialize` 或编译全部原生 ELF）。
   - **网络容错边界**：PR/push 的 `check` job 固定使用 `--offline` 保证 PR 不受外部网络抖动误红；`build-targets` 联机运行 `preflight` 在编译任何 user ELF 之前秒级阻断远端冲突。
4. **结构化输出**：stdout 输出规范 JSON 摘要（`status`、`checks`、`errors`），错误详情输出到 stderr。

### 3.2 Makefile 与 CI 接入

- `mk/components/packages.mk` 新增 `.PHONY: pkg-preflight`（支持 `OFFLINE=1` 与可选 `RESOLVED_LOCK=...`），统一本地与 CI 入口。
- `.github/workflows/packages.yml`：
  - `check` job（PR / push / `workflow_dispatch`）：在 `Release pipeline tests` 后立即执行 `make pkg-preflight OFFLINE=1`（秒级静态门禁）；
  - `build-targets` job：遵循实际依赖链 `Export SDK`（生成 `sdk.json`）→ `Resolve version-pinned lock`（生成 `build/$PROFILE/packages.lock.resolved`）→ **新增联机 `preflight` 步骤（传入 `--resolved-lock build/$PROFILE/packages.lock.resolved` 与 `--profiles $LOCK_TARGET`）** → `Materialize external packages` → `Build native package outputs`（`make ... pkg-repo`）。由此在 materialize 下载和 3 分钟原生 ELF 编译之前即秒级阻断外部包修订落后或元数据漂移。
  - 清理 `tools/pkg/auto_bump_revision.py:36-40, 148` 中过时的 `aarch64-opi6plus` 注释说明，与双目标矩阵保持一致。

---

## 4. `OSPKG-6`：宿主机 Local Overlay Proxy 与 `ospkg --dev-repo`

### 4.1 整体架构与数据流

```
[宿主机]                                         [OS01 板卡 / QEMU]
  make dev-pkg PKG=console                         ospkg --dev-repo http://<host>:8080 upgrade
       │                                                     │
       ▼ (原子写入)                                           │ 1. GET /dev/<arch>/<plat>/<abi>/INDEX.v2
  build/<profile>/dev-pkgs/*.ospkg                           ▼
       │                                        ┌──────────────────────────────┐
       └─────── 动态扫描 + 合成 INDEX.v2 ──────▶│ tools/pkg/dev_proxy.py       │
                                                │  - 校验上游 GCS ECDSA P-256  │
  GCS (craton-repo) ◀── 未命中回源 + 磁盘缓存 ──│  - 替换覆盖包行 (sha256)     │
                                                └──────────────────────────────┘
                                                             │ 2. GET /objects/sha256/<digest>
                                                             ▼    (本地命中返回 dev-pkgs，未命中回源 GCS)
                                                ospkg 校验 sha256/manifest_sha256/PKGINFO → 事务提交
```

### 4.2 宿主机覆盖代理（`tools/pkg/dev_proxy.py`）

纯 Python 3 标准库（`http.server.ThreadingHTTPServer` + `urllib.request`），复用 `tools/pkg/v2.py` 与 `tools/pkg/signing.py`：

- **CLI 参数**：
  - `--profile`（`x86_64-clang` 或 `aarch64-clang`，必填）
  - `--overlay-dir`（默认 `build/<profile>/dev-pkgs`）
  - `--policy`（默认 `config/ospkg/release-policy.json`，解析上游 GCS `store.url`）
  - `--upstream`（可选覆盖上游 URL，便于 hosttests 用本地 HTTP/mock 仓库测试）
  - `--trust`（默认 `config/ospkg/trust.json`，用于宿主机校验上游 GCS 的 `ECDSA P-256 (ecdsa-p256-sha256)` 签名；支持 `--no-verify-upstream` 仅用于纯离线/自建无签名 mock 上游）
  - `--channel`（`testing` 或 `stable`，默认 `testing`）
  - `--host`（默认 `0.0.0.0`）、`--port`（默认 `8080`）
  - `--cache-dir`（默认 `build/<profile>/dev-proxy-cache`）
  - `--upstream-ttl`（上游通道刷新间隔，默认 `60` 秒）
- **核心路由**：
  1. `GET /dev/<arch>/<platform>/<abi>/INDEX.v2`：
     - 校验路径参数匹配当前 `--profile` 对应的 `(arch, channel_platform, abi)`（其中 `aarch64-clang` 的 `channel_platform` 为 `qemu-virt`），不匹配返回 `404`。
     - 拉取或复用 TTL 内的上游通道 `current` → `release.json` + `release.sig` → `INDEX.v2`；默认调用 `signing.verify_channel_current()`（`tools/pkg/signing.py:464`）与 `signing.verify_release_signature()`（`tools/pkg/signing.py:342`）在宿主机端完成上游 `ECDSA P-256` 签名与摘要校验。
     - 扫描 `--overlay-dir/*.ospkg`（忽略 `.*.tmp` 临时文件；按 `(path, mtime_ns, size)` 缓存解析结果）：
       - 解析包内 `PKGINFO`（复用 `v2.py`）并计算文件 `sha256`、`size`、`manifest_sha256`；
       - 校验 `arch` 匹配当前目标（或 `any`）、`abi` 匹配当前目标（或 `any`）；不匹配的 `.ospkg` 打印告警并忽略，不污染索引；
       - 若包名已在上游索引中，替换该行；若为新增本地包，追加该行。所有行 `filename` 统一保持 `objects/sha256/<sha256>`（与 `user/ospkg/ospkg_index.c:854-858` 强约束完全一致）；
       - 更新内存映射 `local_objects[sha256] = ospkg_path`；
       - 改写首行元数据为 `# format=2 snapshot=local-dev-<8hex> channel=local target=<profile> arch=<arch> platform=<platform> abi=<abi>`，返回完整 `INDEX.v2`。
  2. `GET /objects/sha256/<digest>`：
     - 严格正则校验 `^[0-9a-f]{64}$`（非法返回 `400`）。
     - 若命中 `local_objects[digest]`：流式返回本地文件，打印 `[LOCAL HIT] <name> <digest[:12]>`。
     - 否则查 `--cache-dir/objects/sha256/<digest>`：命中则直接返回（打印 `[CACHE HIT]`）；未命中则回源 `<upstream>/objects/sha256/<digest>`，流式下载到 `.tmp` 并校验 SHA-256 一致后原子落盘缓存再返回（打印 `[GCS PROXY]`）。
  3. `GET /healthz`：返回 JSON（`profile`、`channel`、`upstream_snapshot`、`overlay_packages`、`listen`），供健康检查与测试断言。

### 4.3 宿主机单包快编与 Make 目标

- `scripts/mk_pkg_repo.py` 新增 `--only-package <name>`（与现有全量构建共用 `_native_package()` / `_external_package()`）与 `--out-pkg-dir <dir>`：仅打包指定单个原生或外部包，校验通过后通过 `.<name>.ospkg.<pid>.tmp` + `os.replace()` 原子写入 `<dir>/<name>.ospkg`。
- `mk/components/ospkg.mk` 新增两个目标：
  - `make PROFILE=<p> dev-pkg PKG=<name>`：仅触发该包对应的前置编译目标并原子产出 `build/<p>/dev-pkgs/<name>.ospkg`。
  - `make PROFILE=<p> dev-proxy [CHANNEL=testing] [PORT=8080]`：启动 `tools/pkg/dev_proxy.py`，启动时自动探测本机非回环 IPv4 并打印可直接粘贴到板卡的示例命令（`ospkg --dev-repo http://<ip>:<port> upgrade`）。

### 4.4 客户端 `user/ospkg` `--dev-repo <url>` 设计

- **CLI 与上下文（`user/ospkg/ospkg.h`、`user/ospkg/main.c`、`user/ospkg/ospkg_repo.c`）**：
  - `ospkg_ctx_t` 新增 `bool dev_repo_mode;` 与 `char dev_repo_url[OSPKG_MAX_URL];`。
  - 将 `user/ospkg/ospkg_repo.c:33` 现有的 `static bool is_valid_repo_url(const char *u)` 提升并导出为 `bool ospkg_is_valid_repo_url(const char *u)`（声明于 `user/ospkg/ospkg.h`），供 `main.c` 与 `ospkg_repo.c` 共用。
  - `ospkg_main()` 新增 `--dev-repo <url>`（**所有构建可用**，不受 `OSPKG_TEST_LOCAL_REPO` 限制）：
    - 校验 URL 合法性（`ospkg_is_valid_repo_url()`，允许 `http://`、`https://`，`OS01_HOST_TEST` 允许 `file://`，裁掉末尾 `/`）；
    - 与 `--local-repo` 互斥，同时传入返回 `OSPKG_ERR_IO`；
    - 立即向 `stderr` 打印：`ospkg: WARNING: using unsigned --dev-repo <url> (development mode only)`；
    - **严禁**从 `/etc/ospkg/repo.conf` 读取或向其写入 dev URL。
- **纯内存拉取与生产状态隔离（`user/ospkg/ospkg_fetch.c`、`user/ospkg/ospkg_repo.c`）**：
  - 在 `user/ospkg/ospkg_fetch.c` 新增 `int ospkg_fetch_url_mem(const char *url, size_t max_bytes, char **out_buf, size_t *out_len)`：直接从 `curl` stdout 管道（或 `OS01_HOST_TEST` 下的 `file://` fd）读入内存缓冲，**全程零落盘写文件**，从而严格保持 `cmd_list`（`main.c:109`）与 `--root <dir>` 隔离下的“无磁盘写入”只读契约。
  - 在 `user/ospkg/ospkg_repo.c` 新增 `int ospkg_fetch_dev_index(const ospkg_ctx_t *ctx, ospkg_index_t *out)`：
    1. 构造 `<dev_repo_url>/dev/<arch>/<ospkg_channel_platform(ctx)>/<abi>/INDEX.v2`；
    2. 调用 `ospkg_fetch_url_mem(..., OSPKG_INDEX_MAX_BYTES, &buf, &len)` 拉入内存；
    3. 调用现有 `ospkg_parse_index_v2_buf(buf, len, ctx->arch, ospkg_channel_platform(ctx), ctx->abi, ctx->target, out)` 严格校验 `format=2`、`channel=local`、`target`/`arch`/`platform`/`abi` 及 `filename == objects/sha256/<sha256>`。
  - **零污染生产水位**：`--dev-repo` 路径完全不接触 `cache/signed-<ch>-*.state` 与 `cache/signed-gen-*`，因此不会推进或破坏生产 `testing`/`stable` 的单调 `sequence`。
  - **平台过滤与列表对齐（`user/ospkg/main.c`）**：
    - 修复 `cmd_list()`（`main.c:140-144`）与 `cmd_upgrade()`（`main.c:527-530`），将平台过滤从 `ctx->platform` 改为 `ospkg_channel_platform(ctx)`，确保 `opi6plus` 收编至 `aarch64-clang`（`qemu-virt` 通道）后不漏筛任何平台包；
    - `cmd_list()`（`main.c:149-156`）统一复用 `upgrade_candidate(e, inst, ctx->dev_repo_mode)`，确保同版本新 revision 或 `--dev-repo` 同版本不同 `sha256` 在 `list` 中正确显示 `[upgradable]`。
  - **命令行为**：
    - `ospkg --dev-repo <url> update`：在线拉取并校验一次 dev `INDEX.v2`，打印可用包数量与 `snapshot` 标识（验证连通性，不写生产 state）。
    - `ospkg --dev-repo <url> list` / `install` / `upgrade`：在 `load_index_and_repo()` 中实时调用 `ospkg_fetch_dev_index()` 并置 `repo_url = ctx->dev_repo_url`，省去手工先跑 `update` 且杜绝陈旧缓存。
- **同版本本地重编自动升级（`user/ospkg/main.c`）**：
  - 将 `upgrade_candidate()`、`cmd_install()`（`main.c:437-448`）与 **`collect_install_plan()`（`main.c:196-206`，覆盖传递依赖升级路径）** 三处全部接入 `bool dev_repo_mode` 判定：当 `dev_repo_mode == true`、`e->format == 2 && inst->format == 2`、版本与 `revision` 均相等、但 `strcmp(e->sha256, inst->sha256) != 0` 时，视为需要升级。
  - 包下载与落盘完全复用 `ospkg_apply_plan()`（URL 为 `<dev_repo_url>/objects/sha256/<sha256>`）。`user/ospkg/ospkg_apply.c:2874-2884` 在复用本地包缓存前会重新核验 `size` 与 `ospkg_sha256_file()`，因此同版本本地重编不会误命中旧缓存，且完整保留 `size`、`sha256`、`manifest_sha256`、`PKGINFO` 校验与事务崩溃恢复。
  - 切回官方源：因 `installed.db` 中的 `revision` 未被虚高篡改（且 `snapshot=local-dev-<8hex>` 与 `ospkg_db.c:325-328` 完全兼容），后续官方发布新版（或带 `--force`）可无缝覆盖。

---

## 5. 测试与验收矩阵

| 维度 | 测试内容 | 验收标准 |
|------|----------|----------|
| `OSPKG-1` 单元测试与既有回归 | `tools/tests/test_pkg_auto_bump_revision.py` 新增外部包 3 类冲突归因用例、`external.json` 禁 `revision` + `packaging_revision` 合成计算用例；同步更新 `tools/tests/test_pkg_image.py:537` 的 `fand` 命令断言 | 全部通过，报错文案精准区分 `external.json` vs `os01-packages` |
| `OSPKG-2` 预检测试 | 新增 `preflight` 单元测试（含 `inittab` 重复 ID 拦截、`external.json` 漂移拦截、`packages.lock` `outputs.<stage>.domain` 校验、`--offline` 与 `--resolved-lock` 模式）；验证 `make pkg-preflight OFFLINE=1` | 负向用例精准返回非 0；全仓 `make pkg-preflight OFFLINE=1` `< 5s` 返回 0 |
| `OSPKG-6` 代理测试 | 新增 `tools/tests/test_pkg_dev_proxy.py`：本地模拟上游 HTTP 仓库（含 `ECDSA P-256` 签名校验）+ 覆盖目录，验证 `INDEX.v2` 合成、本地命中、`objects/sha256/` 回源与磁盘缓存、热更新无需重启代理、非法 digest 返回 400 | 全部通过，且不依赖外部公网 |
| `OSPKG-6` 客户端 hosttests | 扩展 `hosttests/cases/test_ospkg_suite.c`：覆盖 `--dev-repo` 拉取 `INDEX.v2`（含只读 `list` 零落盘）、同版本不同 `sha256` 触发根包与传递依赖 `upgrade`/`install`、`opi6plus` 走 `ospkg_channel_platform(ctx)` 过滤、SHA-256 篡改拒绝、`--dev-repo` 不修改 `signed-*.state` 生产水位、与 `--local-repo` 互斥 | `make test-host` 与 `check-test-catalog` 全绿 |
| 双架构构建与审计 | `x86_64-clang` 与 `aarch64-clang` 编译 `user/ospkg`、`audit_libc_api.py --audit`、`audit_user_pie.py` | 双架构零告警编译通过，静态 PIE 审计通过 |
| QEMU E2E（可选联调） | 启动本机 `dev_proxy.py`（指向本地测试仓库 + 单个覆盖包），QEMU guest 内执行 `ospkg --dev-repo http://10.0.2.2:<port> upgrade` 并验证覆盖包生效且原有 `signed-*.state` 未被改写 | 端到端升级成功且 `ospkg verify` 通过 |
