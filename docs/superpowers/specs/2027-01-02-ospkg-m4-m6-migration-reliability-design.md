# OSPKG M4–M6：包迁移语义、双仓 Revision 门禁与下载/E2E 可靠性设计（OSPKG-8..14）

- **日期**：2027-01-02
- **状态**：已审查 APPROVE（基线 `OS01` `master` `36387fa`、`os01-packages` `main` `fcf5694`）
- **覆盖条目**：
  - **M4（P0 + P2）**：`OSPKG-8`（`replaces` 包更名/拆包迁移）、`OSPKG-10`（`--dry-run` 误报根因修复与旧版 `ospkg` 自升级逃生）、`OSPKG-14`（`ospkg_apply.c` 43 处字面量 `\\n` 清理）
  - **M5（P0 + P1）**：`OSPKG-9`（`effective_revision` 收敛单一事实来源 + 发布全链路集成测试）、`OSPKG-11`（`os01-packages` 写入 GCS `pkg-cache` 前置冲突守卫）
  - **M6（P1）**：`OSPKG-12`（`ospkg_fetch.c` 低速超时、有限重试与错误诊断）、`OSPKG-13`（`ospkg_v2_e2e.py` 串口分片/marker 抗干扰与 `DHCP_DEBUG` 收敛）
- **目标架构矩阵**：`x86_64-clang`（`x86_64-uefi` / `x86_64-sysv`）、`aarch64-clang`（`qemu-virt` / `opi6plus` / `aarch64-aapcs`）

---

## 1. 背景与已确认的架构决策

2027-01-01 `ospkg-20270101-366` 发布与 Orange Pi 6 Plus（OPI6P）真机升级复盘暴露了 7 项工程缺口（`OSPKG-8..14`）。在设计阶段已锁定以下核心决策：

1. **保持 `INDEX.v2`（14 列）与 `release.json`（9 键白名单）线缆格式零断代**：
   - `user/ospkg/ospkg_verify.c:448-496` 对 `release.json` 的 target 对象做严格 9 键白名单校验，且硬编码要求 `index == "<arch>/<platform>/<abi>/INDEX.v2"`；`user/ospkg/ospkg_index.c:809-825` 严格要求 14 列并拒绝数据区 `#` 注释行。
   - 因此不引入 `INDEX.v3`，避免存量设备 `ospkg update` 断代。`replaces` 元数据通过 `PKGINFO` 可选字段承载，且**仅在非空时输出**，保证不含 `replaces` 的包（包括 `ospkg` 自身）与旧客户端保持字节级兼容。
2. **三里程碑垂直切片推进（M4 → M5 → M6）**：每个里程碑独立覆盖设计、实现与自动化验收（hosttests / Python 单测 / 双架构构建与 QEMU E2E），不设纯设计或纯测试里程碑。

---

## 2. 安全不变量（严禁破坏）

1. **`INDEX.v2` / `release.json` / `installed.db` 向后兼容**：
   - `INDEX.v2` 维持 14 列、`release.json` 维持 9 键、`installed.db` 维持 `format=2` 格式不变。
   - 不声明 `replaces` 的包生成与此前完全一致的 `PKGINFO`，确保运行 M2/M3 的设备可直接 `ospkg update && ospkg upgrade ospkg`。
2. **受保护包（`protected` / `kernel` / `boot` / `libc`）防误删不变量**：
   - `replaces` 绝不允许在无 `--force` 情况下退役 `protected`、内核、引导器或 `libc` 包；即使传入 `--force`，也不允许破坏依赖闭环。
3. **文件所有权与事务原子性**：
   - 任何时候 `ospkg_apply_plan()` 失败，不得留下半卸载状态或破坏已装文件的备份；中途中止或断电后执行 `ospkg recover` 必须能收敛到一致的 `installed.db` 与 `files/*.list` 状态。
4. **双仓不可变身份约束**：
   - `os01-packages` 侧任何已发布 `(name, version, revision)` 的产物哈希发生变化时，必须在写入 GCS `pkg-cache` 前阻断，不得覆盖污染 `by-version/` 或 `latest/`。
5. **只读预览零副作用**：
   - `ospkg --dry-run` 严禁下载归档、写入 `cache/`、修改 `installed.db` 或创建/清理 `state/txn.log` / `state/retire.pending`。

---

## 3. M4 详细设计：`OSPKG-8` / `OSPKG-10` / `OSPKG-14`

### 3.1 `OSPKG-8`（P0）：`replaces` 包更名与 1→N 拆包迁移

#### 3.1.1 场景与问题根因
`libgui` 拆分为 `libgfx`（`/lib/libgfx.so`）与 `gui-libs`（`/lib/libwm.so`、`/lib/libui.so`）后，OPI6P 真机升级 `apps`/`desktop`/`games`/`tests` 时，依赖求解拉入 `gui-libs` 与 `libgfx`，但在 `ospkg_preflight_plan()`（`user/ospkg/ospkg_apply.c:2780-2795`）触发：
`ospkg: path conflict: /lib/libgfx.so owned by libgui and libgfx`（或 `gui-libs`）。

#### 3.1.2 元数据与打包工具链扩展
1. **Recipe 与外部包配置**：
   - `config/packages/<pkg>/recipe.json` 与 `config/packages/external.json` 新增可选数组字段 `"replaces": []`（元素格式复用 `conflicts` 的依赖 token 语法：`<name>` 或 `<name><op><ver>`，如 `"libgui"` 或 `"libgui<0.3.0"`）。
   - 为 `config/packages/libgfx/recipe.json` 与 `config/packages/gui-libs/recipe.json` 添加 `"replaces": ["libgui"]`（并相应递增各自 `revision`）。
2. **Python 工具链**：
   - `tools/pkg/native.py`、`scripts/mk_pkg_repo.py`、`tools/pkg/v2.py` 读取并校验 `replaces`（复用 `format_dep_token()` / `parse_dep_token()`，禁止包声明替换自身）。
   - `tools/pkg/v2.py` `format_pkginfo()`：**仅当 `replaces` 非空时**写入 `replaces=<comma-separated>` 键；空列表时不输出该键。`parse_pkginfo()` 将 `replaces` 视为可选字段（缺省为 `[]` / `"-"`）。
   - `tools/pkg/v2.py` `PKGINFO_KEYS` 保持向后兼容：`PKGINFO_OPTIONAL_KEYS = ("replaces",)`，不改变 `INDEX_COLUMNS`（维持 14 列）。
   - `tools/pkg/compose.py`：静默兼容 `replaces` 字段（镜像冷构建时不存在旧包，无需额外动作）。

#### 3.1.3 C 客户端数据结构与解析
1. `user/ospkg/ospkg.h`：
   - 在 `ospkg_pkginfo_t` 中新增：
     ```c
     char        replaces_raw[OSPKG_PKGINFO_MAX_LINE];
     ospkg_dep_t replaces[OSPKG_MAX_DEPS];
     size_t      replace_count;
     ```
   - 在 `ospkg_op_t` 中新增 `OSPKG_OP_RETIRE`。
   - 新增状态检测接口：
     - `bool ospkg_retire_pending_exists(const ospkg_ctx_t *ctx);`
     - `bool ospkg_has_incomplete_txn(const ospkg_ctx_t *ctx);`（返回 `ospkg_txn_exists(ctx) || ospkg_retire_pending_exists(ctx)`）
   - 新增文件冲突豁免接口：
     - `int ospkg_check_file_conflicts_ex(const ospkg_ctx_t *ctx, const char *self_name, const ospkg_file_list_t *new_files, const char *const *exempt_owners, size_t exempt_count);`（既有 `ospkg_check_file_conflicts()` 保持兼容，内部转发 `exempt_owners=NULL, exempt_count=0`）。
2. `user/ospkg/ospkg_pkg.c`：
   - `ospkg_parse_pkginfo_buf()`：初始化 `out->replaces_raw = "-"`、`out->replace_count = 0`；在 `fmt == 2` 分支中识别 `replaces`（位 `1u << 23`，不改变 `V2_ALL = (1u << 23) - 1u` 必选键校验），调用 `ospkg_parse_deps_ex(val, true, out->replaces, OSPKG_MAX_DEPS, &out->replace_count)` 解析，并拒绝 `replaces[i].name == out->name`（自替换）。
   - `ospkg_verify_and_scan_pkg()`：`PKGINFO` 与 `INDEX.v2` 的交叉校验不校验 `replaces`（因 `INDEX.v2` 保持 14 列不含该列，但 `PKGINFO` 本身受 `.ospkg` 归档 SHA-256 签名链完整保护）。

#### 3.1.4 1→1 与 1→N 替换的预检、所有权移交与受控退役
1. **聚合待退役集合 `retired_pkgs[]`**：
   - 在 `ospkg_apply_plan()` 完成所有 `plan[i]` 的 `ospkg_verify_and_scan_pkg()` 后（此时 `infos[0..plan_count-1]` 已全部就绪），调用 `collect_retired_packages(db, plan, plan_count, infos, &retired, &retired_count)`：
     - 遍历每个 `infos[i].replaces[r]`，在 `db` 中查找已安装条目 `old_ent`。
     - 若 `old_ent` 存在、版本满足 `replaces[r]` 约束、且 `old_ent->name` 不在 `plan[]` 中，则加入 `retired[]`（去重）。
     - **保护校验**：若 `old_ent` 为 `protected`、`OSPKG_TYPE_KERNEL`、`OSPKG_TYPE_BOOT` 或 `strcmp(old_ent->name, "libc") == 0`，且未传 `ctx->force`，直接报错拒绝并返回 `OSPKG_ERR_VERIFY`。
2. **`ospkg_preflight_plan()` 扩展**：
   - **未完成事务门禁**：若 `ospkg_has_incomplete_txn(ctx)` 为真（无论 `state/txn.log` 还是 `state/retire.pending` 存在），拒绝新写事务并提示先执行 `ospkg recover`。
   - **最终包集合 `final[]` 构造**：从 `db` 拷贝现有包时，跳过 `name ∈ retired[]` 的条目；随后合入 `plan[]`。
   - **逆向依赖校验**：遍历 `final[]` 中所有包（含未在 `plan[]` 中升级的存量包），检查其 `deps[]`——若任何存量包仍依赖 `retired[]` 中的包，因该旧包已不在 `final[]` 中，依赖检查自然拦截并输出清晰错误：`ospkg: cannot retire '<old>' (replaced by '<new>'): still required by '<other>'`。
   - **路径冲突豁免**：扫描 `files/*.list` 收集现有所有权节点时，跳过 `owner ∈ retired[]` 的非配置节点（配置节点仅用于检测本地修改保留语义，不与新包产生路径冲突）。
   - **磁盘现存文件检查**：对 `plan[]` 中声明的新增文件，若磁盘上已存在该路径且它属于某个 `old ∈ retired[]` 的 `files/<old>.list`，判定为合法所有权移交（而非 `unregistered file already exists`）；同时校验该路径在旧包中未被本地非法篡改（常规文件比较 `files/<old>.list` 中记录的基线 SHA-256；配置文件按既有 `.ospkg.new` / 保留逻辑处理）。
3. **两阶段提交与崩溃恢复**：
   - **阶段 A（写入待退役意图）**：若 `retired_count > 0`，在进入 `plan[]` 安装循环前，原子写入 `state/retire.pending`（每行一个 `old_pkg_name`）。
   - **阶段 B（按拓扑序安装/升级 `plan[]`）**：
     - `apply_package_internal()` 新增参数 `const char *const *retired_pkgs, size_t retired_count`（及预加载的 `retired_fls`）：
       - **调用 `ospkg_check_file_conflicts_ex(ctx, entry->name, &new_files, retired_pkgs, retired_count)`**（替代 `ospkg_apply.c:1431` 的无豁免 `ospkg_check_file_conflicts()`），豁免 `owner ∈ retired_pkgs` 的路径冲突，避免 `files/libgui.list` 仍在磁盘时阻断 `libgfx`/`gui-libs` 安装。
       - 目标路径检查（`ospkg_apply.c:1580-1615`）：若目标路径已存在于磁盘且属于 `retired_fls` 之一，将其原文件备份至新包的 `backup/<new>.prev/`（`backup_manifest` 记为已覆盖），使其在当前包 `COMMIT` 失败时可完整回滚，并跳过“未注册文件已存在”拒绝，原子替换落盘。
     - 若 `plan[]` 中某个包在提交前失败退出：若此前尚未提交任何新包，删除 `state/retire.pending` 并退出；若部分新包已提交，`state/retire.pending` 保留不自动删除，由后续 `ospkg recover` 评估处理。
   - **阶段 C（受控退役 `retire_replaced_package()`）**：
     - `plan[]` 全部提交成功后，对 `retired[]` 中每个旧包执行独立事务（`txn.op = OSPKG_OP_RETIRE`）：
       1. 重新加载当前磁盘上所有非 `old_pkg` 的 `files/*.list` 构建**现存接管路径集合 `claimed_paths`**。
       2. 遍历 `files/<old_pkg>.list`：
          - 路径在 `claimed_paths` 中：**跳过不删**（所有权已移交新包）。
          - 路径不在 `claimed_paths` 中：按 `ospkg_apply_remove_ex` 同等规则删除独占文件（本地修改的 `config` 文件保留并留存 residue list）。
       3. 原子更新 `installed.db` 移除 `old_pkg`，删除/更新 `files/<old_pkg>.list`，执行 `ospkg_sync_system_state()`（若旧包曾声明 `applets`/`services`），提交事务并清理 `backup/<old_pkg>.prev`。
     - 全部退役完成后原子删除 `state/retire.pending`。
   - **崩溃恢复门禁与流程（`ospkg_recover()` & `main.c`）**：
     - `user/ospkg/main.c:157, 812, 894` 与 `user/ospkg/ospkg_apply.c:1007, 2455, 3129` 统一将 `ospkg_txn_exists(ctx)` 替换为 `ospkg_has_incomplete_txn(ctx)`，确保当 `state/txn.log` 已清空但 `state/retire.pending` 仍存在时：
       - `ospkg list` 输出未完成事务警告；
       - `ospkg --dry-run` 拒绝运行并提示先 `ospkg recover`；
       - `ospkg recover` **不会**提前返回 `OSPKG_OK`，而是先完成/回滚 `state/txn.log`（若存在），再读取 `state/retire.pending` 逐个复核剩余待退役包（确认已无其他已安装包依赖该旧包后执行 `retire_replaced_package()`；若因中途失败仍有依赖未解除，则安全跳过该包并打印清晰告警、清理 `retire.pending`）。
     - `ospkg_txn.c` 支持 `op=retire` 序列化/反序列化。
4. **已知边界**：
   - 因 `INDEX.v2` 保持 14 列，当且仅当替代包被依赖求解拉入 `plan[]`（如升级 `apps`/`desktop` 或显式 `ospkg install gui-libs`）时触发自动退役；若设备仅装了孤立旧包且无任何包依赖新包，用户执行 `ospkg install <new>` 或 `ospkg remove <old>` 即可。

---

### 3.2 `OSPKG-10`（P0）：`--dry-run` 误报根因修复与旧版 `ospkg` 自升级逃生

#### 3.2.1 `--dry-run` 误报 `SHA-256 mismatch for init` 根因
`user/ospkg/ospkg_apply.c:3066-3077` 在 `dry_run == true` 时仅判断 `stat(pkg_path)` 是否存在，**跳过第 3079-3089 行的 `st.st_size == entry->size && sha256 == entry->sha256` 校验**，直接将旧缓存交给 `ospkg_verify_and_scan_pkg()`（`user/ospkg/ospkg_pkg.c:970`），导致：
1. 若 `/var/lib/pkg/cache/init-<ver>.tar.zst` 残留历史同版本号旧包（例如 `--dev-repo` 测试或旧快照），直接误报 `SHA-256 mismatch for init`；
2. 若新包尚未下载过，直接报 `dry-run requires cached archive ...; download disabled`，真机无法预览在线升级计划。

#### 3.2.2 修复设计（两级 `--dry-run` 预览）
1. 在 `ospkg_apply.c` 新增只读探测 helper `ospkg_probe_cached_archive(ctx, entry, out_path, out_sz, &cache_status)`，返回三种状态：
   - `OSPKG_CACHE_FRESH`：文件存在，且 `v2` 下 `size` 与 `sha256` 均匹配 `entry`（`v1` 下 `sha256` 匹配）；
   - `OSPKG_CACHE_STALE`：文件存在，但 `size` 或 `sha256` 与 `entry` 不一致；
   - `OSPKG_CACHE_MISSING`：文件不存在。
2. `ospkg_apply_plan()` 在 `ctx->dry_run == true` 时：
   - **`--local-repo` 模式**：保持严格语义（`ospkg_apply.c:3039-3056`），本地仓库对象缺失或 SHA-256 不匹配仍返回错误（`OSPKG_ERR_IO` / `OSPKG_ERR_VERIFY`）。
   - **远端仓库 / `--dev-repo` 模式**：
     - 对每个 `plan[i]` 调用探测：
       - 若全部为 `OSPKG_CACHE_FRESH`：继续完整扫描 `PKGINFO`/`MANIFEST` 并运行 `ospkg_preflight_plan()`，输出完整文件级 `dry-run: add/replace/remove/retire` 预览（与原行为一致）。
       - 若存在 `OSPKG_CACHE_MISSING` 或 `OSPKG_CACHE_STALE`：不报错退出，转为**索引级预检与预览**：
         - 基于 `INDEX.v2` 与 `installed.db` 执行包级依赖/冲突/arch/platform/ABI 校验；
         - 按拓扑序逐包打印：
           - `dry-run: upgrade <name> <old_ver> -> <new_ver> [not cached]` 或 `[stale cache; would re-download]`
           - `dry-run: install <name> <new_ver> [not cached]`
         - 对恰好 `OSPKG_CACHE_FRESH` 的单包仍可扫描 `PKGINFO` 并打印 `dry-run: retire <old>` 提示；
         - 末尾输出摘要：`dry-run: <N> package(s); <M> uncached/stale (file-level preflight skipped); no changes written`。
   - 保持零写盘不变量：绝不删除或覆盖陈旧缓存文件。

#### 3.2.3 跨越旧版 `ospkg 0.2.0` 的一次性 Bootstrap 升级方案
M2 之前的设备固化了旧版 `/bin/ospkg`（`protected` 拒绝 `upgrade`），提供文档 + 工具双路径：
1. **文档 `docs/pkg/bootstrap-upgrade.md`**：
   - 说明如何从最新发布归档或局域网 `dev_proxy` 下载新版静态 PIE 到 `/tmp/ospkg.new`，核对 SHA-256 并 `chmod 0755 /tmp/ospkg.new` 后执行：
     ```sh
     /tmp/ospkg.new update
     /tmp/ospkg.new upgrade ospkg
     rm -f /tmp/ospkg.new
     ospkg verify
     ```
   - 强调用 `/tmp/ospkg.new upgrade ospkg` 走受管事务而非直接 `cp` 覆盖 `/bin/ospkg`，确保 `installed.db` 与 `files/ospkg.list` 哈希一致。
2. **局域网工具增强（`tools/pkg/dev_proxy.py`）**：
   - 新增只读端点 `GET /bootstrap/ospkg` 与 `GET /bootstrap/ospkg.sha256`：定位 `build/<profile>/user/ospkg/ospkg.elf`，校验 ELF 头与目标架构（`x86_64` `e_machine=62` / `aarch64` `e_machine=183`）一致后提供下载；未构建时返回 404 并提示 `make dev-pkg PKG=ospkg`。

---

### 3.3 `OSPKG-14`（P2）：批量清理 `user/ospkg/` 43 处字面量 `\\n`

- 实测 `user/ospkg/ospkg_apply.c:2456-3143` 共有 **43 处** `fprintf(stderr, "...\\n")` 笔误（`user/ospkg/` 其他文件为 0 处），导致错误输出尾部打印字面量 `\n` 且不换行。
- 将全部 43 处替换为 `\n`。
- 在 `tools/tests/` 增加静态回归测试，扫描 `user/ospkg/*.c` 中所有 `printf`/`fprintf` 格式串，禁止出现双反斜杠字面量 `\\n`。

---

## 4. M5 详细设计：`OSPKG-9` / `OSPKG-11`

### 4.1 `OSPKG-9`（P0）：`effective_revision` 收敛单一事实来源 + 发布全链路集成测试

#### 4.1.1 现状盘点
`packaging_revision` 偏移当前分散在 4 个文件 6 处：
- `tools/pkg/auto_bump_revision.py`（行 `139, 332, 458, 670`）
- `tools/pkg/release.py`（行 `666`，且第 668 行用 `ext_entry.get("package", out_name)` 建表，多输出外部包若不同 output 有不同 `packaging_revision` 会互相覆盖）
- `scripts/mk_pkg_repo.py`（行 `290`）
- `scripts/prepare_ospkg_v2_e2e.py`（行 `463`）

#### 4.1.2 单一 Helper 设计（`tools/pkg/_common.py`）
新增以下纯标准库 API：
1. `validate_packaging_revision(name: str, raw: Any, *, error_cls: type[Exception] = ValueError) -> int`：
   - 校验非 `bool` 的 `int` 且 `>= 0`，否则抛出 `error_cls`。
2. `load_external_packaging_revisions(external_json: Path, *, error_cls: type[Exception] = ValueError) -> dict[str, int]`：
   - 统一读取 `config/packages/external.json`，拒绝在外部包条目中使用已废弃的 `revision` 键（提示改用 `packaging_revision`），返回以 **`output_name`** 为键的 `{out_name: packaging_revision}` 映射（确保多输出外部包每个 output 独立核算，不互相覆盖）。
   - 同时提供 `load_external_package_output_map(external_json: Path) -> dict[str, list[str]]` 供 `release.py` 校验 `candidate-manifest.json` 时按 `(package, output_name)` 精确还原每个 output 的上游 `revision`。
3. `effective_revision(upstream_rev: int, packaging_rev: int = 0) -> int`：
   - 校验 `upstream_rev >= 1`、`packaging_rev >= 0`，返回 `upstream_rev + packaging_rev`。
4. `upstream_revision_from_effective(effective_rev: int, packaging_rev: int = 0, *, error_cls: type[Exception] = ValueError) -> int`：
   - 计算 `effective_rev - packaging_rev`，校验结果 `>= 1`（否则抛出清晰错误，防止下溢或错误扣减）。

#### 4.1.3 调用点收敛与全链路集成测试
1. `tools/pkg/auto_bump_revision.py`、`tools/pkg/release.py`、`scripts/mk_pkg_repo.py`、`scripts/prepare_ospkg_v2_e2e.py` 全部替换为调用 `_common.py` helper，消除所有内联 `packaging_revision` 算术。
2. 修正 `tools/pkg/release.py:666-668` 的按 `package` 覆盖 bug：按具体 `output_name` 查找 `packaging_revision` 并通过 `upstream_revision_from_effective()` 还原校验。
3. 新增 `tools/tests/test_pkg_revision_pipeline.py`：
   - 构造最小夹具（1 个原生包 + 1 个含不同 `packaging_revision` 的多输出外部包）；
   - 串联运行：`mk_pkg_repo` → `auto_bump_revision`（`check-and-bump` + `apply-lock`）→ `release.py publish_testing`；
   - 显式回归 Run `53098314347`（`apply_bumps_to_lock()`）、Run `53099910275`（`candidate-manifest.json` 偏移扣减）及多输出 `packaging_revision` 隔离；
   - 纳入 CI `check` 作业自动执行。

---

### 4.2 `OSPKG-11`（P1）：`os01-packages` 写入 GCS `pkg-cache` 前置冲突守卫

#### 4.2.1 现状与问题
`os01-packages/pkg_cache.py:405-525` 的 `publish_package()` 在构建完成后直接上传 tar 对象、写 `by-key/<profile>/<pkg>/<input_key>.json` 并覆写 `by-version/<profile>/<pkg>/<version>.json`，不检查该 `(package, version, revision)` 是否已在 OS01 的 `stable`/`testing` 频道发布过不同产物。

#### 4.2.2 前置守卫设计（跨仓 `os01-packages`）
1. **已发布索引拉取（严格对齐 OS01 GCS 布局，纯只读 HTTP）**：
   - 默认检查 `channels = ("stable", "testing")`。
   - 对每个频道按 OS01 真实路径拉取签名指针：
     `https://storage.googleapis.com/<bucket>/channels/<channel>/<arch>/<platform>/<abi>/current`（与 `OS01` 中 `tools/pkg/gcs_store.py:300`、`release.py:10`、`auto_bump_revision.py:75` 严格一致）。
   - 解析 `current` 中的 `snapshot=<snap>` 字段，拉取对应已发布索引：
     `https://storage.googleapis.com/<bucket>/snapshots/<snap>/<arch>/<platform>/<abi>/INDEX.v2`（若某频道尚未发布过该目标，404 视为无已发布条目）。
   - 从 `INDEX.v2` 提取已发布的 `(name, version)` 集合（注意：**不直接拿 `INDEX.v2` 的 `effective_revision` 与上游 `cand["revision"]` 比较**，因为 OS01 侧可能叠加了 `packaging_revision > 0`，例如 `config/packages/external.json:152,231,288`）。
2. **上游基线记录获取（消除 `packaging_revision` 耦合）**：
   - 优先只读拉取 `pkg-cache/by-version/<profile>/<package>/<version>.json`（该记录由 `os01-packages` 自身写入，保存的是**纯上游 `revision`** 与各 output 的 `digest`）。
   - 若 `by-version` 返回 404，回退只读拉取 `pkg-cache/latest/<profile>.json` 中对应 `packages[package]`（若其 `version == cand["version"]`，同样保存纯上游 `revision` 与 `outputs[out_name].digest`）。
3. **冲突判定算法 `check_published_revision_conflict()`**：
   - 对候选构建 `candidate.json` 中的每个 `out_name`（仅限 `domain in ("target", "noarch")`，跳过宿主机/SDK-only 输出）：
     - 若 `(out_name, cand["version"])` **未出现**在任何已发布频道的 `INDEX.v2` 中 → 放行。
     - 若已出现在某已发布频道 `<channel>` 的 `INDEX.v2` 中：
       1. 存在上游基线记录 `prev`（来自 `by-version` 或 `latest`）：
          - 若 `cand["revision"] < prev["revision"]` → **阻断**（禁止上游 revision 回退）。
          - 若 `cand["revision"] == prev["revision"]` 且 `prev["outputs"][out_name]["digest"] != cand["outputs"][out_name]["digest"]` → **阻断**，抛出 `RevisionConflictError`：
            `revision conflict for <package>/<out_name> <version>-r<rev>: output digest changed (<old[:12]> -> <new[:12]>) while published in <channel> INDEX.v2; bump "revision" in packages/<package>/recipe.json`。
          - 若 `cand["revision"] > prev["revision"]` 或所有已发布 output 的 `digest` 均未变化 → 放行。
       2. 若 `by-version` 与 `latest` 均不存在该版本基线记录（例如极端人工删缓存场景），但 `INDEX.v2` 已发布 `(out_name, version)`：不拿 `INDEX.v2` 的 `effective_revision` 做易误报的数值硬比，而是打印显式告警（`warning: <out_name> <version> is published in <channel> INDEX.v2 but no pkg-cache baseline exists; unable to verify digest drift`）并允许通过（由 OS01 侧 `auto_bump_revision preflight` 兜底拦截），避免因 `packaging_revision > 0` 产生误报阻断。
4. **CLI 与 CI 接入**：
   - `pkg_cache.py publish-package` 默认在上传任何对象（`objects/sha256/*`、`by-key/*`、`by-version/*`）**之前**执行 `check_published_revision_conflict()`；新增 `--channels stable,testing`、`--repo-base-url`、`--skip-published-check`（仅供冷启动/离线单测）。
   - 新增独立子命令 `pkg_cache.py check-revision-conflict --candidate-dir ...`，支持在上传/鉴权前提前快速失败。
   - 更新 `os01-packages/.github/workflows/packages.yml`：在 `Publish built packages to GCS pkg-cache` 步骤开启默认检查（传入 `--repo-base-url "https://storage.googleapis.com/${GCS_BUCKET}"`）。
5. **单测（`os01-packages/tests/test_pkg_cache.py`）**：
   - 覆盖 6 类用例：同 version/revision 哈希不变放行、已发布且哈希变化拒写且零上传、bump revision 后放行、revision 回退拒写、未发布新包放行、以及 `by-version` 缺失时回退 `latest` 或在存在 `packaging_revision` 偏移时不误报。

---

## 5. M6 详细设计：`OSPKG-12` / `OSPKG-13`

### 5.1 `OSPKG-12`（P1）：`ospkg_fetch.c` 可配置超时、有限重试与精确错误诊断

#### 5.1.1 现状问题
`user/ospkg/ospkg_fetch.c:107-116` 与 `282-291` 硬编码 `curl -f -s -L --max-time 30 -o -`：
- 大包（如 `fonts`）超过 30 秒必断；
- 无重试机制；
- 子进程 `stderr` 未捕获，失败时仅打印 `ospkg: download failed for <pkg>`，看不到 HTTP 状态码或 `curl` 退出码。

#### 5.1.2 改造设计
1. **配置结构与入口**：
   - 在 `ospkg_ctx_t`（`user/ospkg/ospkg.h`）新增 `uint32_t fetch_timeout_sec`（默认 `0` 表示使用各场景默认值）与 `uint32_t fetch_retries`（默认 `3`）。
   - `user/ospkg/main.c` 新增 CLI 选项 `--timeout <sec>`（范围 `5..3600`）与 `--retries <n>`（范围 `0..10`），并支持环境变量 `OSPKG_FETCH_TIMEOUT` / `OSPKG_FETCH_RETRIES` 兜底（CLI 优先级高于环境变量）。
   - `ospkg_fetch.c` 提供 `ospkg_fetch_set_policy(uint32_t max_time_sec, uint32_t retries)`，保持 `ospkg_fetch_url()` / `ospkg_fetch_url_mem()` 既有签名兼容。
2. **超时策略拆分**：
   - `curl` 参数升级为：
     - `-f -s -S -L`（开启 `-S/--show-error` 输出失败原因）
     - `--connect-timeout 15`
     - `--speed-limit 1024 --speed-time 30`（连续 30 秒低于 1 KiB/s 才判停滞超时，大包只要在持续传输就不会被掐断）
     - `--max-time <sec>`：大包下载 `ospkg_fetch_url` 默认 `300` 秒；元数据 `ospkg_fetch_url_mem` 默认 `60` 秒（若用户显式设置了 `--timeout` / `OSPKG_FETCH_TIMEOUT`，两者统一尊重用户值）。
   - 实施前在 `os01-packages/packages/curl/` 确认所用参数均受当前编译的 `curl` 二进制支持（`-f/-s/-S/-L/--connect-timeout/--speed-limit/--speed-time/--max-time` 均为标准 libcurl/curl 核心参数，无额外协议开关依赖）。
3. **有限重试与退避**：
   - 最多执行 `1 + retries` 次尝试，重试退避 `1s → 2s → 4s`（上限 `8s`；`OS01_HOST_TEST` 下可通过环境变量 `OSPKG_TEST_NO_SLEEP=1` 跳过实际 `sleep` 加速单测）。
   - 每次重试前清理 `.part` 文件并重置下载进度条。
   - **错误分类**：
     - **可重试**：`curl` 退出码 `6`（DNS）、`7`（连接失败）、`18`（部分传输）、`28`（超时）、`52`（空响应）、`55`/`56`（收发网络错），或 `curl` 退出码 `22` 且 `stderr` 含 HTTP `429` / `5xx`（`500/502/503/504`）。
     - **不可重试（立即失败）**：HTTP `400/401/403/404`、`OSPKG_ERR_VERIFY`（超过 `max_bytes`）、`execve` 失败（退出码 `127`）、本地磁盘写满/IO 错。
4. **诊断透传（`poll()` 防管道死锁）**：
   - 新增 `errpipe[2]`（两端配合 `fcntl(..., O_NONBLOCK)` 与 `poll()`，OS01 `libc/include/poll.h` 与 `kernel/fs/poll.c` 已完整支持），父进程在读取循环中同时排空 `stdout` 与 `stderr`，收集前 256 字节错误文本（去尾换行）后继续丢弃多余 stderr 字节，防止子进程写满管道阻塞。
   - 每次失败尝试向 `stderr` 打印：`ospkg: fetch failed for %s (attempt %u/%u, curl exit=%d): %s\n`。

---

### 5.2 `OSPKG-13`（P1）：`ospkg_v2_e2e.py` 串口时序稳定化与 `DHCP_DEBUG` 收敛

#### 5.2.1 已定位双根因
1. **内核侧刷屏源**：`kernel/include/net/lwipopts.h:64` 当前定义为：
   ```c
   #define DHCP_DEBUG (LWIP_DBG_ON | LWIP_DBG_TRACE | LWIP_DBG_STATE)
   ```
   导致 lwIP `dhcp_coarse_tmr()` 等定时器定期向串口输出调试日志，随时打断测试命令回显或粘连 marker。
2. **测试脚本侧时序脆弱点**（`qemutests/ospkg_v2_e2e.py:256-336`）：
   - `_send_line()` 对 `x86_64` 使用 `chunk=64, delay=0.005`，超出 16550 UART 16B RX FIFO 深度，高负载下易丢字；
   - `run_cmd()` 用 `w.find(begin_tok)` / `end_re` 直接在混合串口流中匹配，一旦异步日志在无换行处插入，marker 行被破坏即抛出 `missing command markers`。

#### 5.2.2 根治方案
1. **内核侧收敛（`kernel/include/net/lwipopts.h`）**：
   - 将第 64 行 `DHCP_DEBUG` 改为 `0x00`（与同文件第 65–67 行 numeric 风格一致，等价于 `LWIP_DBG_OFF`，并保留 `#ifdef OS01_LWIP_DHCP_DEBUG` 显式调试开关），彻底消除正常运行与 E2E 期间的周期性 `dhcp_coarse_tmr()` 串口噪声。
2. **E2E 脚本加固（`qemutests/ospkg_v2_e2e.py`）**：
   - `_send_line()`：`x86_64` 调整为 `chunk=16, delay=0.01`（匹配 16B FIFO；`aarch64` 保持 `chunk=8, delay=0.05`）。
   - `run_cmd()`：
     - 将 marker 输出改为前导换行独立行锚定：`printf '\n__OSPKG_V2_B%s__\n' '<marker>'` 与 `printf '\n__OSPKG_V2_E%s__%d\n' '<marker>' "$__v2rc"`；
     - 使用多行行首正则 `(?m)^__OSPKG_V2_B<marker>__\r?$` 与 `(?m)^__OSPKG_V2_E<marker>__(\d+)\r?$` 匹配，并提取两者之间的纯命令输出，避免内核异步日志粘连前缀或误匹配命令回显行。
     - 保留 `FATAL_RE` 立即失败检测，不放宽内核 panic/fault 门禁。

---

## 6. 全量验证矩阵

| 里程碑 | 宿主单测 / 静态门禁 | 双架构编译与 QEMU E2E |
| :--- | :--- | :--- |
| **M4** | `test_ospkg_suite`（1→1 / 1→N `replaces`、逆向依赖阻断、`RETIRE` 崩溃恢复与 `retire.pending` 门禁、两级 `--dry-run`）、`tools/tests/test_pkg_*.py`、`user/ospkg/*.c` 无 `\\n` 静态检查、`audit_libc_api.py` | `x86_64-clang` & `aarch64-clang` `ospkg` 构建与 `ospkg_v2_e2e.py`（含 `libgui` → `libgfx` + `gui-libs` 迁移场景） |
| **M5** | `tools/tests/test_pkg_common.py`、`tools/tests/test_pkg_revision_pipeline.py`、`make pkg-preflight OFFLINE=1`、`os01-packages/tests/test_pkg_cache.py` | `OS01` CI `check` + `os01-packages` CI `check` 绿灯 |
| **M6** | `test_ospkg_suite`（mock `curl` 重试/404 快速失败/超时/stderr 诊断）、`check-test-catalog` | `x86_64-clang` & `aarch64-clang` 内核重编 + 连续多轮 `ospkg_v2_e2e.py`（零 `missing command markers` 抖动） |
