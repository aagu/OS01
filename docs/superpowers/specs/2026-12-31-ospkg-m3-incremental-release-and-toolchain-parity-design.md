# OSPKG M3：增量发布链路优化与工具链治理设计（OSPKG-3 / OSPKG-4）

- **日期**：2026-12-31
- **状态**：实施中（分支 `feat/ospkg-m3`，基线 `master` `fc7fece`）
- **覆盖条目**：`OSPKG-3`（发布链路重、反馈慢）、`OSPKG-4`（工具链脚本去重与本地/CI 预检一致化）
- **目标架构矩阵**：`x86_64-clang`（`x86_64-uefi` / `x86_64-sysv`）、`aarch64-clang`（`qemu-virt` / `aarch64-aapcs`）

---

## 1. 背景与问题定位

OSPKG M1（`OSPKG-1/2/6`）与 M2（`OSPKG-5/7`）已全部合入 `master`。当前 `ospkg` 专题仅余两项工程效能与工具链治理债务：

1. **`OSPKG-4`（工具链重复逻辑与本地/CI 预检不一致）**：
   - `tools/pkg/` 现有 22 个 Python 模块（约 11.8K 行），经调用关系审计无死文件，但底层基础函数在多个模块间高度重复：`sha256_bytes`（11 份拷贝）、`sha256_file`（3 份）、`resolve_store_url`（5 份，且部分忽略 `OS01_PKG_NO_REMOTE` / `OS01_PKG_STORE_URL`）、`parse_rfc3339`（2 份）、`canonical_json_bytes`（2 份）、`atomic_write`（2 份行为分叉：`release.py` 执行 `fsync` + 目录 `fsync` + 权限设置，而 `version_index.py` 未做 `fsync`）、`load_image_set`（2 份校验分叉：`compose.py` 校验完整约束而 `plan.py` 仅检查 `roots`）。
   - 本地开发通过 `PACKAGES_DIR` 直接源码构建外部包并绕过 GCS `pkg-cache`，而 CI 发布链路（`release.py` 与 `.github/workflows/packages.yml`）严禁 `PACKAGES_DIR`。此外，PR `check` 中的 `py_compile` 仅覆盖 11/21 个模块，`make pkg-preflight OFFLINE=1` 跳过远端版本检查时缺少显式 `skipped_checks` 报告，容易出现“本地通过、CI 失败”的盲区。
2. **`OSPKG-3`（`packages.yml` 发布链路冗余编译与串行 I/O）**：
   - **重复零缓存编译**：`build-targets` 未启用 `ccache`，`acceptance` 虽设置 `CCACHE_DIR` 但未接 `actions/cache`，导致每个架构的内核/libc/用户态在单次发布中被完整从零编译两次。
   - **单包 revision 递增触发全量重打包**：`build-targets` 在 `make pkg-repo` 后运行 `auto_bump_revision.py check-and-bump`；一旦任意原生包发生 bump，工作流会再次执行整套 `make pkg-repo`（`scripts/mk_pkg_repo.py` 清空输出目录并重新 tar + zstd 压缩全部包）。
   - **全量 GCS 对象拉取与串行上传**：`gcs_store.py fetch-channels` 无条件下载全部对象（即便 `publish-testing` / `promote-stable` 仅需读取 `sequence` 与 channel 指针元数据）；`gcs_store.py push` 串行逐个检查并上传对象；`promote-stable` 重复执行全量 `verify-public` 重新下载已在 `publish-testing` 校验过的同一不可变 `release_sha256` 对象；`build-targets` 中的 `materialize.py` 以串行 `for` 循环逐包拉取外部包。

---

## 2. 安全不变量（严禁破坏）

1. **双架构发布一致性**：`release.py` 要求 `target_repos` 与 `lock["targets"]` 精确匹配，双架构共享同一个 `release_sha256` 与严格单调递增的 `sequence`。
2. **身份不可变约束**：`identities/` 对 `(sha256, manifest_sha256, size)` 的不可变绑定保持不变；压缩器（`host-tools/ospkg-compress` vs 系统 `zstd`）决定归档字节，增量重打包必须沿用同一压缩器且仅替换显式指定的包。
3. **CI `PACKAGES_DIR` 硬门禁**：`release.py` 与 `.github/workflows/packages.yml` 在发布路径中对非空 `PACKAGES_DIR` 仍无条件报错拒绝。
4. **CLI 向后兼容**：`tools/pkg/*.py` 与 `scripts/mk_pkg_repo.py` 所有现有子命令、参数与输出 JSON 字段保持完全兼容，只做增量扩展。
5. **双架构 Acceptance 完整性**：`x86_64-clang` 与 `aarch64-clang` 的 QEMU 验收测试继续全量执行，不削弱发布前验证覆盖。

---

## 3. 详细设计

### 3.1 `OSPKG-4`：提取 `tools/pkg/_common.py` 与本地/CI 预检统一

1. **纯标准库共享模块 `tools/pkg/_common.py`**：
   - `sha256_bytes(data: bytes) -> str`
   - `sha256_file(path: Path) -> str`
   - `canonical_json_bytes(obj: object) -> bytes`
   - `atomic_write(path: Path, data: bytes, *, mode: int = 0o644) -> None`（采用 `release.py` 严格实现：临时文件写入、`flush` + `os.fsync`、`os.chmod`、`os.replace` + 父目录 `fsync`）
   - `parse_rfc3339(raw: str) -> datetime`
   - `resolve_store_url(repo_root: Path, explicit: str | None = None, *, honor_env: bool = True) -> str | None`（统一读取 `OS01_PKG_NO_REMOTE` / `OS01_PKG_STORE_URL` / `config/ospkg/repo.json`）
   - `load_image_set(repo_root: Path, name: str) -> dict[str, Any]`（采用 `compose.py` 完整校验逻辑）
   - 将上述 7 类重复实现收敛至 `_common.py`，并在原模块保留必要的私有别名（如 `_sha256_bytes = sha256_bytes`）以防任何测试或外部引用断裂。
2. **统一本地/CI 预检诊断（`tools/pkg/auto_bump_revision.py preflight`）**：
   - 新增 `--strict-ci` 标志（同时支持环境变量 `OSPKG_STRICT_CI=1`）。
   - 检测当前环境中的 `PACKAGES_DIR`：非严格模式下输出结构化 `warnings`（提示本地源码覆写会绕过 GCS `pkg-cache`，与 CI 路径不同）；`--strict-ci` 模式下作为阻断性 `errors` 报错。
   - 在 `--offline` 模式下，于结果中显式记录 `skipped_checks`（例如 `remote_revision_monotonicity`）并在文本摘要中打印，避免静默跳过造成误判。
   - 支持可选 `--sdk-json <path>` 参数，存在时校验其 `target` / `abi` 字段与目标架构配置一致。
3. **Make 与 CI 护栏对齐**：
   - `mk/components/packages.mk`：当 `PACKAGES_DIR` 非空时在构建日志打印明确提示，说明正在使用本地外部包覆写路径（CI 禁止）。
   - `.github/workflows/packages.yml` `check` 作业：将 `py_compile` 扩展至 `tools/pkg/*.py scripts/mk_pkg_repo.py`，覆盖全部 22+ 模块。

### 3.2 `OSPKG-3`：增量重打包、指针级拉取与并发传输

1. **`scripts/mk_pkg_repo.py --only-repack <pkg1,pkg2,...>`**：
   - 保持默认全量行为不变；仅当传入 `--only-repack` 且输出目录已存在有效 `INDEX.v2` 与对应 `objects/` 时启用增量模式（若基线缺失则自动回退到全量打包，保证幂等安全）。
   - 解析目标包集合，仅对集合内的包重新收集文件、构建 `PKGINFO`、压缩为 `.ospkg` 并写入 `objects/`，同时复用其余未变更包的既有 `INDEX.v2` 条目与 `.ospkg` 文件，最后重新生成 `INDEX.v2` 并清理孤立旧对象。
   - 若指定包在配置中不存在，立即报错退出，避免拼写错误被静默吞掉。
2. **`tools/pkg/gcs_store.py` 指针模式与并发上传**：
   - `fetch_channels(..., pointer_only: bool = False)` 与 CLI `fetch-channels --pointer-only`：仅拉取 channel 指针、`INDEX.v2`、`MANIFEST.v2`、`identities/` 等元数据，将 `include_objects=not pointer_only` 透传给 `_hydrate_public_snapshot`，跳过动辄数百 MB 的 `.ospkg` 二进制对象下载。
   - `verify_public(..., pointer_only: bool = False)` 与 CLI `verify-public --pointer-only`：支持对已验证过的不可变发布执行指针/签名/元数据一致性校验，不重复下载全部 `.ospkg` 对象（`publish-testing` 仍保持全量 `verify-public`，仅 `promote-stable` 在同 `release_sha256` 晋级时使用 `--pointer-only`）。
   - `push` 并发化：使用 `ThreadPoolExecutor(max_workers=8)` 并发执行对象存在性检查与上传（复用 `_hydrate_public_snapshot` 既有的并发模式），保持确定性统计与错误汇聚。
3. **`.github/workflows/packages.yml` 发布链路加速**：
   - `build-targets` 与 `acceptance` 接入 `actions/cache@v4` 缓存 `ccache` 目录（按 `profile` 与源码树哈希分键）及 `pkg-cache` 目录（按 `config/packages.lock` 哈希分键），同时在 `build-targets` 启用 `ccache`。
   - `build-targets` 中多外部包 `materialize.py` 改为受控并发执行（保留失败即停语义）。
   - `build-targets` 在 `auto_bump_revision.py check-and-bump` 产出变更原生包列表后，仅调用 `scripts/mk_pkg_repo.py --only-repack <bumped_pkgs>`，避免整库二次压缩。
   - `publish-testing` 与 `promote-stable` 拉取当前频道序列号时改用 `fetch-channels --pointer-only`；`promote-stable` 晋级后校验改用 `verify-public --pointer-only`。

---

## 4. 验证计划

1. **字节码与语法校验**：`python3 -m py_compile tools/pkg/*.py scripts/mk_pkg_repo.py`，以及 `.github/workflows/packages.yml` YAML 解析校验。
2. **宿主单元测试**：运行全部 `tools/tests/test_pkg_*.py` 套件，新增覆盖：
   - `_common.py` 原子写、hash、store URL 解析与 image-set 校验；
   - `auto_bump_revision.py preflight` 的 `--strict-ci`、`PACKAGES_DIR` 警告/报错、`--offline` `skipped_checks` 及 `--sdk-json` 校验；
   - `scripts/mk_pkg_repo.py --only-repack` 增量重打包结果与全量打包 `INDEX.v2` / `objects/` 字节一致、未变更对象 mtime/内容保留、旧对象清理；
   - `gcs_store.py` `--pointer-only` 不触发对象下载、并发 `push` 幂等性与错误传播。
3. **本地预检冒烟**：`make pkg-preflight OFFLINE=1`。
