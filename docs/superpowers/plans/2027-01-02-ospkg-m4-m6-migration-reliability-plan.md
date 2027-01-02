# OSPKG M4–M6 分阶段实施计划（OSPKG-8..14）

- **对应设计**：`docs/superpowers/specs/2027-01-02-ospkg-m4-m6-migration-reliability-design.md`（已审查 `APPROVE`）
- **基线版本**：`OS01` `master` `36387fa`、`os01-packages` `main` `fcf5694`
- **推进策略**：按 **M4 → M5 → M6** 三个独立垂直切片里程碑依次交付；每个里程碑均包含代码实现、单元测试、双架构编译/验收与 `docs/roadmap.md` 闭环更新，可独立合入 `master`。
- **提交身份**：`aagu <aaguisme@gmail.com>`

---

## 阶段一：M4 — 包更名/拆包迁移、`--dry-run` 根治与输出细节清理（`OSPKG-8` / `OSPKG-10` / `OSPKG-14`）

- **实施分支**：`feat/ospkg-m4`（`OS01`）
- **提交拆分**：5 个独立可审查、逐提交通过单测的原子提交

### M4-Commit 1：`docs(ospkg): add M4-M6 design spec and implementation plan for OSPKG-8..14`
1. 新增 `docs/superpowers/specs/2027-01-02-ospkg-m4-m6-migration-reliability-design.md`。
2. 新增 `docs/superpowers/plans/2027-01-02-ospkg-m4-m6-migration-reliability-plan.md`。

### M4-Commit 2：`ospkg(ospkg-14): fix 43 literal \\n typos in ospkg_apply.c and add static guard`
1. 批量修复 `user/ospkg/ospkg_apply.c:2456-3143` 中全部 43 处 `fprintf(stderr, "...\\n")` 笔误为 `\n`。
2. 在已被 CI 硬编码清单覆盖的 `tools/tests/test_pkg_mk_repo.py` 中新增静态回归测试，扫描 `user/ospkg/*.c` 中所有 `printf`/`fprintf` 格式串，禁止出现双反斜杠字面量 `\\n`（确保零遗漏接入 `.github/workflows/packages.yml:84-94`）。
3. **验收**：`grep -rn '\\\\n' user/ospkg/` 输出为空；`python3 -m unittest tools/tests/test_pkg_mk_repo.py` 通过；`TMPDIR=/tmp make -j4 PROFILE=x86_64-clang ospkg` 与 `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang ospkg` 编译无新增告警。

### M4-Commit 3：`ospkg(ospkg-10): add two-tier --dry-run preview and bootstrap upgrade path`
1. 修改 `user/ospkg/ospkg_apply.c`：
   - 新增只读探测 helper `ospkg_probe_cached_archive()`，区分 `OSPKG_CACHE_FRESH` / `OSPKG_CACHE_STALE` / `OSPKG_CACHE_MISSING`。
   - `ospkg_apply_plan()` 在 `ctx->dry_run` 下：
     - `--local-repo` 模式保持严格对象哈希校验；
     - 远端/`--dev-repo` 模式若全部命中 `OSPKG_CACHE_FRESH`，走完整扫描 + `ospkg_preflight_plan()` 文件级预览；
     - 若存在 `OSPKG_CACHE_MISSING` 或 `OSPKG_CACHE_STALE`，降级为索引级包预览（包级依赖/冲突/arch/platform/ABI 校验 + 拓扑序输出 `[not cached]` / `[stale cache; would re-download]` + 摘要标注 `file-level preflight skipped`），严禁删改旧缓存或写盘。
2. 修改 `tools/pkg/dev_proxy.py`：
   - 新增 `GET /bootstrap/ospkg` 与 `GET /bootstrap/ospkg.sha256` 只读端点，返回本地 `build/<profile>/user/ospkg/ospkg.elf`（校验 ELF 头与目标 `e_machine` 一致；缺失时返回 404 并提示 `make dev-pkg PKG=ospkg`）。
3. 新增文档 `docs/pkg/bootstrap-upgrade.md`，记录旧版 `ospkg 0.2.0` 设备通过 `/tmp/ospkg.new upgrade ospkg` 完成受管自升级的标准步骤与 SHA-256 校验流程。
4. 补齐测试：
   - `hosttests/cases/test_ospkg_suite.c`：新增 `--dry-run` 缓存缺失、陈旧缓存（不报 `SHA-256 mismatch` 且不修改陈旧缓存文件）、新鲜缓存文件级预览、`--local-repo` 损坏仍失败 4 组用例；
   - `tools/tests/test_pkg_dev_proxy.py`：新增 `/bootstrap/ospkg` 与 `/bootstrap/ospkg.sha256` 200/404 与架构校验单测。
5. **验收**：`TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_ospkg_suite`、`python3 -m unittest tools/tests/test_pkg_dev_proxy.py` 全绿。

### M4-Commit 4：`ospkg(ospkg-8): add replaces metadata in recipes, tools/pkg, and ospkg client`
1. **Python 工具链与配方**：
   - `tools/pkg/v2.py`：新增 `PKGINFO_OPTIONAL_KEYS = ("replaces",)`；`format_pkginfo()` 仅当 `replaces` 非空时输出 `replaces=...`（空列表不输出，维持零断代兼容）；`parse_pkginfo()` 解析可选 `replaces`（禁止自替换）；`INDEX_COLUMNS` 维持 14 列不变。
   - `tools/pkg/native.py`、`scripts/mk_pkg_repo.py`、`tools/pkg/compose.py`：透传并校验 `replaces` 字段（复用 `format_dep_token()` / `parse_dep_token()`）。
   - `config/packages/libgfx/recipe.json`（`revision: 1 -> 2`）与 `config/packages/gui-libs/recipe.json`（`revision: 2 -> 3`）新增 `"replaces": ["libgui"]`。
2. **C 客户端数据结构、预检、所有权移交与受控退役**：
   - `user/ospkg/ospkg.h`：`ospkg_pkginfo_t` 新增 `replaces_raw`/`replaces`/`replace_count`；`ospkg_op_t` 新增 `OSPKG_OP_RETIRE`；声明 `ospkg_retire_pending_exists()`、`ospkg_has_incomplete_txn()`、`ospkg_check_file_conflicts_ex()`。
   - `user/ospkg/ospkg_pkg.c`：`ospkg_parse_pkginfo_buf()` 在 `fmt == 2` 分支支持可选 `replaces`（位 `1u << 23`，不改动 `V2_ALL`），拒绝自替换。
   - `user/ospkg/ospkg_txn.c`：支持 `op=retire` 序列化/反序列化，实现 `ospkg_retire_pending_exists()` 与 `ospkg_has_incomplete_txn()`。
   - `user/ospkg/ospkg_db.c`：实现 `ospkg_check_file_conflicts_ex()`（豁免 `exempt_owners`），原有 `ospkg_check_file_conflicts()` 转发调用保持兼容。
   - `user/ospkg/ospkg_apply.c` & `user/ospkg/main.c`：
     - `main.c:157, 812, 894` 与 `ospkg_apply.c:1007, 2455, 3129` 统一切换为 `ospkg_has_incomplete_txn(ctx)`；
     - `ospkg_apply_plan()` 聚合 `retired_pkgs[]`（校验 `protected`/`kernel`/`boot`/`libc` 防护）；
     - `ospkg_preflight_plan()` 将 `retired_pkgs[]` 移出 `final[]`（触发存量逆向依赖拦截）、豁免路径冲突、识别合法所有权移交并校验旧文件基线哈希；
     - 阶段 A 原子写入 `state/retire.pending`；阶段 B 在 `apply_package_internal()` 中调用 `ospkg_check_file_conflicts_ex()` 豁免 `retired_pkgs[]` 并备份被覆盖旧文件支持回滚；阶段 C 执行 `retire_replaced_package()`（`OSPKG_OP_RETIRE` 事务，仅删除未被剩余/新包接管的独占文件、保留本地修改的 `config`、更新 `installed.db` 与 `files/<old>.list`、同步 `ospkg_sync_system_state()`）并清理 `state/retire.pending`；
     - `ospkg_recover()` 先完成/回滚 `state/txn.log`，再排空 `state/retire.pending`（复核无逆向依赖后完成退役，否则跳过并告警）。
3. 补齐测试：
   - `tools/tests/test_pkg_mk_repo.py`：验证无 `replaces` 包的 `PKGINFO` 零新增键、有 `replaces` 包正确写入且 `INDEX.v2` 维持 14 列、自替换报错；
   - `hosttests/cases/test_ospkg_suite.c`：新增 1→1 更名、1→N 拆包（`libgui` → `libgfx` + `gui-libs`）、存量逆向依赖阻断、`protected` 旧包拒绝替换、旧包独占文件清理 + 本地修改 config 保留、以及 `state/retire.pending` / `RETIRE` 崩溃恢复 6 组用例。
4. **验收**：`TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_ospkg_suite`、`tools/tests/test_pkg_*.py` 全绿、`python3 scripts/audit_libc_api.py --audit` 通过。

### M4-Commit 5：`test(ospkg-m4): add dual-arch QEMU replaces migration E2E and close OSPKG-8/10/14`
1. 在 `qemutests/ospkg_v2_e2e.py` 与 `scripts/prepare_ospkg_v2_e2e.py` 增加 `replaces` 迁移 E2E 场景（模拟旧包拆分为双新包在线升级 + `ospkg verify` 零异常）与 `--dry-run` 缓存缺失/陈旧场景验证。
2. 更新 `docs/roadmap.md`：将 `OSPKG-8`、`OSPKG-10`、`OSPKG-14` 标记为 `✅` 闭环并更新未完成计数。
3. **M4 最终验收**：
   ```bash
   python3 scripts/audit_libc_api.py --audit
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
   python3 -m unittest discover -s tools/tests -p 'test_pkg_*.py'
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib user
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib user
   # 双架构 QEMU ospkg_v2_e2e 验收（x86_64-clang & aarch64-clang）
   ```

---

## 阶段二：M5 — 双仓 Revision 单一事实来源与防漂移门禁（`OSPKG-9` / `OSPKG-11`）

- **实施分支**：`feat/ospkg-m5`（`OS01`）与 `feat/ospkg-11-revision-guard`（`os01-packages`，跨仓独立 PR）
- **提交拆分**：`OS01` 2 个原子提交 + `os01-packages` 2 个原子提交

### M5-OS01-Commit 1：`tools/pkg(ospkg-9): centralize effective_revision helpers in _common.py`
1. 修改 `tools/pkg/_common.py`，新增纯标准库 helper：
   - `validate_packaging_revision()`
   - `load_external_packaging_revisions()`（以 `output_name` 为键，拒绝废弃 `revision` 键）
   - `load_external_package_output_map()`（按 `package` → `list[output_name]` 映射）
   - `effective_revision()`
   - `upstream_revision_from_effective()`
2. 收敛全部 4 个调用点：
   - `tools/pkg/auto_bump_revision.py`（行 `139, 332, 458, 670`）
   - `tools/pkg/release.py`（行 `666-668`，顺手修复多输出外部包按 `package` 键互相覆盖的 bug）
   - `scripts/mk_pkg_repo.py`（行 `290`）
   - `scripts/prepare_ospkg_v2_e2e.py`（行 `463`）
3. 在 `tools/tests/test_pkg_common.py` 补齐全部 helper 的边界与异常单测。
4. **验收**：`python3 -m py_compile tools/pkg/*.py scripts/mk_pkg_repo.py scripts/prepare_ospkg_v2_e2e.py`、`tools/tests/test_pkg_*.py` 全绿；`grep -rn 'packaging_revision' tools/pkg/ scripts/` 确认所有算术收敛至 `_common.py`。

### M5-OS01-Commit 2：`test(ospkg-9): add end-to-end revision pipeline integration test and close OSPKG-9`
1. 新增 `tools/tests/test_pkg_revision_pipeline.py`：
   - 构造原生包 + 多输出外部包（不同 output 设不同 `packaging_revision`）夹具；
   - 串联 `mk_pkg_repo → auto_bump_revision (check-and-bump + apply-lock) → release.py publish_testing`；
   - 显式回归 Run `53098314347`（`apply_bumps_to_lock`）与 Run `53099910275`（`candidate-manifest.json` 偏移扣减）。
2. 修改 `.github/workflows/packages.yml:84-94`：将 `tools/tests/test_pkg_revision_pipeline.py` 显式追加到 `check` 作业的硬编码单元测试清单中。
3. 更新 `docs/roadmap.md`：将 `OSPKG-9` 标记为 `✅` 闭环。
4. **验收**：`python3 -m unittest tools/tests/test_pkg_revision_pipeline.py`、`make pkg-preflight OFFLINE=1` 全绿。

### M5-Pkg-Commit 1（`os01-packages`）：`pkg_cache(ospkg-11): guard GCS publish against published INDEX.v2 revision drift`
1. 修改 `os01-packages/pkg_cache.py`：
   - 新增 `RevisionConflictError(PkgCacheError)` 与只读校验函数 `check_published_revision_conflict()`：
     - 拉取 `channels/<ch>/<arch>/<platform>/<abi>/current`（默认 `stable,testing`）→ 解析 `snapshot=` → 拉取 `snapshots/<snap>/<arch>/<platform>/<abi>/INDEX.v2` 构建已发布 `(name, version)` 集合；
     - 拉取纯上游基线 `pkg-cache/by-version/<profile>/<package>/<version>.json`（404 时回退 `pkg-cache/latest/<profile>.json`）；
     - 已发布且同上游 `revision` 下任意 `target`/`noarch` output `digest` 变化或 `revision` 回退时，在上传任何 GCS 对象前直接抛出 `RevisionConflictError`；无基线记录时仅告警放行（避免误杀 `packaging_revision > 0` 包）。
   - `publish_package()` 默认前置调用该校验（新增 `--channels`、`--repo-base-url`、`--skip-published-check`）。
   - 新增独立 CLI 子命令 `pkg_cache.py check-revision-conflict`。
2. 在 `os01-packages/tests/test_pkg_cache.py` 新增 6 组 mock HTTP 单测（含零上传断言与 `latest` 回退验证；`os01-packages/.github/workflows/packages.yml:50` 使用 `unittest discover -s tests -v` 自动覆盖）。
3. **验收**：`python3 -m unittest discover -s tests -v` 在 `os01-packages` 全绿。

### M5-Pkg-Commit 2（`os01-packages` + `OS01`）：`ci(ospkg-11): wire published revision guard in packages.yml and close OSPKG-11`
1. 更新 `os01-packages/.github/workflows/packages.yml:267-281`：在 `Publish built packages to GCS pkg-cache` 步骤传入 `--repo-base-url "https://storage.googleapis.com/${GCS_BUCKET}"` 启用前置校验。
2. `os01-packages` 合入 `main` 后，在 `OS01` 更新 `docs/roadmap.md` 将 `OSPKG-11` 标记为 `✅` 闭环。

---

## 阶段三：M6 — 大包下载韧性与 QEMU E2E 串口稳定性（`OSPKG-12` / `OSPKG-13`）

- **实施分支**：`feat/ospkg-m6`（`OS01`）
- **提交拆分**：3 个独立可审查的原子提交

### M6-Commit 1：`ospkg(ospkg-12): add stall timeout, bounded retries, and stderr diagnostics to ospkg_fetch.c`
1. 核对 `os01-packages/packages/curl/` 构建选项，确认 `-f -s -S -L --connect-timeout --speed-limit --speed-time --max-time` 全部可用。
2. 修改 `user/ospkg/ospkg.h`、`user/ospkg/main.c`、`user/ospkg/ospkg_fetch.c`：
   - `ospkg_ctx_t` 新增 `fetch_timeout_sec` / `fetch_retries`；`ospkg.h` 声明并在 `ospkg_fetch.c` 实现 `ospkg_fetch_set_policy(uint32_t max_time_sec, uint32_t retries)`（保持 `ospkg_fetch_url()` / `ospkg_fetch_url_mem()` 既有签名兼容）；
   - `main.c` 解析 `--timeout <5..3600>`、`--retries <0..10>` 与环境变量 `OSPKG_FETCH_TIMEOUT` / `OSPKG_FETCH_RETRIES`（CLI 优先）并调用 `ospkg_fetch_set_policy()` 注入策略；
   - `ospkg_fetch.c` 升级 `curl` 参数（`--connect-timeout 15 --speed-limit 1024 --speed-time 30 --max-time 300/60`）；
   - 实现最多 `1 + retries` 次尝试与 `1s/2s/4s` 指数退避（`OS01_HOST_TEST` 支持 `OSPKG_TEST_NO_SLEEP=1`），仅对临时网络错（exit `6/7/18/28/52/55/56` 及 HTTP `429`/`5xx`）重试，HTTP `400/401/403/404` / `max_bytes` 越界 / `127` 立即失败；
   - 新增非阻塞 `errpipe[2]` + `poll()` 同时排空 `stdout`/`stderr`，收集前 256 B 错误文本输出精确诊断日志。
3. 在 `hosttests/cases/test_ospkg_suite.c` 补齐 mock `curl` 单测（瞬断重试成功、404 快速失败、超时覆盖、stderr 诊断输出、大包不误杀）。
4. **验收**：`TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_ospkg_suite`、双架构 `TMPDIR=/tmp make -j4 PROFILE={x86_64-clang,aarch64-clang} ospkg` 编译通过。

### M6-Commit 2：`net+e2e(ospkg-13): silence DHCP_DEBUG trace spam and harden ospkg_v2_e2e serial markers`
1. 修改 `kernel/include/net/lwipopts.h:64`：将 `DHCP_DEBUG` 改为默认 `0x00`（并保留 `#ifdef OS01_LWIP_DHCP_DEBUG` 显式调试开关）。
2. 修改 `qemutests/ospkg_v2_e2e.py`：
   - `_send_line()` 将 `x86_64` 调整为 `chunk=16, delay=0.01`（匹配 16550 16B RX FIFO）；
   - `run_cmd()` 改为前导换行独立行锚定 marker（`printf '\n__OSPKG_V2_B%s__\n'` 与 `printf '\n__OSPKG_V2_E%s__%d\n'`）并用多行行首正则 `(?m)^...$` 解析，防止内核异步日志粘连或误匹配回显。
3. **验收**：
   - 双架构内核与 UEFI 编译验证：
     - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel.bin validate-uefi`
     - `for p in qemu-virt rpi5 dragon-q8b opi6plus; do TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p kernel; done`
   - `x86_64-clang` 与 `aarch64-clang` 连续跑通多轮 `ospkg_v2_e2e.py`（零 `missing command markers` 抖动）。

### M6-Commit 3：`docs(roadmap): close OSPKG-12 and OSPKG-13; complete OSPKG-8..14 series`
1. 更新 `docs/roadmap.md`：将 `OSPKG-12`、`OSPKG-13` 标记为 `✅` 闭环，`OSPKG` 专题未完成项清零（0），并同步更新推进顺序与近期闭环索引。
2. **M6 最终验收**：全量 `check-test-catalog`、`test-host`、`tools/tests/test_pkg_*.py`、`audit_libc_api.py` 与双架构 QEMU E2E 全绿。

---

## 跨里程碑依赖与交付顺序

```text
M4 (feat/ospkg-m4: OSPKG-14 → OSPKG-10 → OSPKG-8)
  └─> M5 (feat/ospkg-m5: OSPKG-9 [OS01]  ||  feat/ospkg-11-revision-guard [os01-packages])
        └─> M6 (feat/ospkg-m6: OSPKG-12 → OSPKG-13)
```

- 每个里程碑完成后均可单独导出 `git format-patch` + `APPLY.md`（或提交 PR），互不阻塞。
- 仅 `M5` 涉及双仓协同：`os01-packages` 的 `OSPKG-11` 可与 `OS01` 的 `OSPKG-9` 并行开发，待两仓各自 CI 绿灯后再统一在 `OS01/docs/roadmap.md` 关闭 `OSPKG-11`。
