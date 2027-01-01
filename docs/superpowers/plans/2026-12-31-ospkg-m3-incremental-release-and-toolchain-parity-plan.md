# OSPKG M3 实施计划（OSPKG-3 / OSPKG-4）

- **对应设计**：`docs/superpowers/specs/2026-12-31-ospkg-m3-incremental-release-and-toolchain-parity-design.md`
- **实施分支**：`feat/ospkg-m3`（基于 `master` `fc7fece`）
- **提交拆分**：4 个独立可审查、逐提交通过单测的原子提交

---

## Commit 1：`docs(ospkg): add M3 spec and implementation plan for OSPKG-3 and OSPKG-4`

- 新增设计文档 `docs/superpowers/specs/2026-12-31-ospkg-m3-incremental-release-and-toolchain-parity-design.md`。
- 新增实施计划 `docs/superpowers/plans/2026-12-31-ospkg-m3-incremental-release-and-toolchain-parity-plan.md`。

---

## Commit 2：`tools/pkg(ospkg-4): extract _common helpers and unify local/CI preflight parity`

1. 新建纯标准库模块 `tools/pkg/_common.py`，集中实现：
   - `sha256_bytes`、`sha256_file`、`canonical_json_bytes`
   - `atomic_write`（含文件 `fsync`、权限设置与父目录 `fsync`）
   - `parse_rfc3339`
   - `resolve_store_url`（统一环境变量与 `config/ospkg/repo.json` 解析）
   - `load_image_set`（采用 `compose.py` 完整字段校验）
2. 迁移 `tools/pkg/` 中 15 个模块的重复实现，引用 `_common.py`，保持原有 CLI 与模块导出兼容。
3. 增强 `tools/pkg/auto_bump_revision.py preflight`：
   - 增加 `--strict-ci` / `OSPKG_STRICT_CI=1`；
   - 检测 `PACKAGES_DIR`（默认 warning，`--strict-ci` 升级为 error）；
   - `--offline` 显式输出 `skipped_checks`；
   - 支持可选 `--sdk-json` 目标/ABI 一致性检查。
4. 在 `mk/components/packages.mk` 中增加 `PACKAGES_DIR` 非空覆写提示。
5. 补齐 `tools/tests/test_pkg_common.py` 与 `tools/tests/test_pkg_auto_bump_revision.py` 单测。
6. 验收：`python3 -m py_compile tools/pkg/*.py`、`tools/tests/test_pkg_*.py` 全绿、`make pkg-preflight OFFLINE=1` 通过。

---

## Commit 3：`tools/pkg(ospkg-3): add incremental repack, pointer-only fetch, and parallel GCS push`

1. 改造 `scripts/mk_pkg_repo.py`：
   - 新增 `--only-repack <pkg1,pkg2,...>` 参数；
   - 在已有 `INDEX.v2` 与 `objects/` 基础上仅重打指定原生包、复用未变更包归档与元数据、清理被替换的旧对象，并在基线缺失时自动回退全量构建。
2. 改造 `tools/pkg/gcs_store.py`：
   - `fetch_channels` / CLI `fetch-channels` 新增 `--pointer-only`（透传 `include_objects=False`）；
   - `verify_public` / CLI `verify-public` 新增 `--pointer-only`；
   - `push` 对象查重与上传改造为 `ThreadPoolExecutor(max_workers=8)` 并发执行。
3. 补齐 `tools/tests/test_pkg_gcs_store.py` 与 `tools/tests/test_pkg_mk_repo.py` 单元测试，覆盖增量重打包与全量打包一致性、指针模式与并发上传。
4. 验收：`python3 -m py_compile tools/pkg/*.py scripts/mk_pkg_repo.py` 与全部 `tools/tests/test_pkg_*.py` 全绿。

---

## Commit 4：`ci(ospkg-3): enable ccache/pkg-cache, incremental repack, and parallel materialize; close OSPKG-3/4 in roadmap`

1. 更新 `.github/workflows/packages.yml`：
   - `check` 作业：`py_compile` 扩展至 `tools/pkg/*.py scripts/mk_pkg_repo.py`；
   - `build-targets`：接入 `actions/cache@v4`（`ccache` + `pkg-cache`）、启用 `ccache`、并发运行 `materialize.py`、`check-and-bump` 后使用 `--only-repack` 仅重打递增的原生包；
   - `acceptance`：接入 `actions/cache@v4` 复用 `ccache`；
   - `publish-testing` 与 `promote-stable`：获取频道序列改用 `fetch-channels --pointer-only`；`promote-stable` 校验改用 `verify-public --pointer-only`。
2. 更新 `docs/roadmap.md`：将 `OSPKG-3` 与 `OSPKG-4` 标记为 `✅` 闭环，更新顶部专题汇总计数与推进顺序。
3. 最终验收：全部 `tools/tests/test_pkg_*.py`、`py_compile`、`make pkg-preflight OFFLINE=1`、`.github/workflows/packages.yml` YAML 语法校验。
