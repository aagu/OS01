# OSPKG M1（`OSPKG-1` / `OSPKG-2` / `OSPKG-6`）实施计划

> **日期**：2026-12-31　**基准**：`master`（`5474a2a`）　**关联规范**：[`docs/superpowers/specs/2026-12-31-ospkg-m1-preflight-and-dev-proxy-design.md`](../specs/2026-12-31-ospkg-m1-preflight-and-dev-proxy-design.md)

## 里程碑与垂直切片划分

按「单切片独立可构建、可测试、可提交」拆分为 3 个递进子阶段（M1-A → M1-B → M1-C），并保持 `opi6plus` 收编至 `aarch64-clang` 的双目标约束与宿主机 Local Overlay Proxy（非 `scp`）方案。

---

### M1-A：`OSPKG-1` 外部包 `packaging_revision` 解耦、`startup` 单一真相源与冲突归因

- **目标**：彻底消除 `external.json` 与 `os01-packages` 的 `revision` 双份漂移，收敛 `/etc/inittab` 重复服务项，修正 `auto_bump_revision.py` 外部包冲突报错误导。
- **改动文件**：
  1. `config/packages/external.json`：
     - 移除所有外部包条目中的 `"revision"` 字段；
     - 对已在 GCS 出现 `4` vs `3` 漂移的 `dropbear`（line 200）、`tinycc`（line 268）新增 `"packaging_revision": 1`（保持 `effective_rev = 3 + 1 = 4` 与已发布不可变 identity 一致）；其余外部包默认隐含 `packaging_revision = 0`。
  2. `config/packages/fand/recipe.json`：
     - line 30 将 `"command": "/bin/fand"` 对齐为 `"/bin/fand --wait-sec 5"`（与原 `config/inittab.aarch64:9` 实机行为一致）。
  3. `config/inittab` 与 `config/inittab.aarch64`：
     - 移除重复的 `dropbear_dir`、`sshd`、`fand` 服务行，仅保留 `#` 注释头与供极简 selftest 路径（`mk/components/image.mk:179,285`、`test-aarch64.mk:735`、`test-qemu.mk:945`）使用的 `tty1:respawn:/bin/console`。
  4. `scripts/mk_pkg_repo.py`（`_external_package()`，lines 272–380）：
     - 显式拒绝 `external.json` 出现 `"revision"` 字段（报错提示改用 `"packaging_revision"`）；
     - 解析可选 `"packaging_revision"`（默认 `0`，要求非负整数且非 `bool`）；
     - 按 `materialize.json` → `locked.get("revision")` → `1`（`format: 3` lock 回退）获取 `upstream_rev`，计算 `effective_rev = upstream_rev + packaging_revision`（要求 `>= 1`）；
     - 若 `external.json` 声明了 `"version"`，强制校验其与 `locked.get("version")` 完全相等。
  5. `tools/pkg/auto_bump_revision.py`：
     - 为 `check_and_bump()`（lines 124–134）与 CLI `p_chk`（lines 281–288）新增参数 `--external-config`（默认 `ROOT / "config" / "packages" / "external.json"`）与可选 `--build-dir`（默认 `None`，传入时用于读取 `build/<profile>/pkg/packages/<pkg>/materialize.json` 的 `upstream_rev`，未传入时回退读取 `locked.get("revision")`）；
     - 在 `check_and_bump()`（lines 189–195）中结合 `external.json` 的 `packaging_revision`、`upstream_rev` 及本地/远端 `manifest_sha256`，对外部包冲突按 3 类归因输出精准提示：
       - `cur_rev < max_remote_rev`：报告 `upstream_rev` / `packaging_revision` 落后及目标最小修订值；
       - `cur_rev == max_remote_rev` 且 `manifest_sha256` 相同：提示 `packaging metadata changed in OS01; bump packaging_revision in config/packages/external.json`；
       - `cur_rev == max_remote_rev` 且 `manifest_sha256` 不同：提示 `external payload changed (manifest_sha256 differs); bump revision in os01-packages (or bump packaging_revision in config/packages/external.json if repackaging intentionally)`；
     - 清理 lines 36–40, 148 中过时的 `aarch64-opi6plus` 注释说明。
  6. `.github/workflows/packages.yml`（lines 211–216）：在 `check-and-bump` 调用中传入 `--build-dir "build/$PROFILE"`，确保 CI 冲突诊断能读取 `materialize.json` 的 `upstream_rev`。
  7. `tools/tests/test_pkg_image.py`（line 537）：同步更新 `fand` `startup` 命令断言为 `"/bin/fand --wait-sec 5"`。
  8. `tools/tests/test_pkg_auto_bump_revision.py`：补充外部包 3 类冲突归因单元测试（覆盖 `--external-config` / `--build-dir`），以及 `mk_pkg_repo._external_package()` 禁 `revision` 与 `effective_rev = upstream_rev + packaging_revision` 计算用例。
- **M1-A 验收**：
  ```bash
  python3 -m unittest tools/tests/test_pkg_auto_bump_revision.py tools/tests/test_pkg_image.py tools/tests/test_pkg_version_lock.py
  ```

---

### M1-B：`OSPKG-2` 秒级只读预检 `preflight` 与 CI / Makefile 前移接入

- **目标**：将元数据一致性、`inittab` 防漂移、依赖闭包与外部包远端修订冲突检测前移到编译之前（`< 5s`），并统一本地与 CI 预检入口。
- **改动文件**：
  1. `tools/pkg/auto_bump_revision.py`：
     - 新增只读子命令 `preflight`（`--lock`、`--external-config`、`--recipes-dir`、`--profiles`、`--policy`、`--resolved-lock`、`--offline`、`--base-url`、`--out`）；
     - 实现 4 项校验：
       1. Schema & SSOT：禁止 `external.json` 含 `"revision"`；校验 `"packaging_revision"` 为非负整数；校验外部包存在于 `config/packages.lock`、`publish != false`、对应 `stage` 存在且 **`packages.lock` 的 `outputs.<stage>.domain in ("target", "noarch")`**、`version` 与 lock 一致；对 `x86_64` 与 `aarch64` 运行 `native.available_packages()` + 全量 `config/image-sets/*.json` 的 `native.select_closure()`；
       2. `inittab` 防漂移：收集所有原生 recipe（对象格式，经 `native._recipe_string_entries()`）与 `external.json`（字符串格式 `"id:action:cmd"`）的 `startup` `id`，校验 `config/inittab` 与 `config/inittab.aarch64` 中非注释行不包含除 `tty1` 外的重复 `id`；
       3. 远端修订前移校验（非 `--offline` 且传入 `--resolved-lock` 或目标 lock 含 `revision` 时）：通过 `_fetch_channel_records()` 读取 `testing`/`stable` 通道 `INDEX.v2`（双目标 `x86_64-clang`、`aarch64-clang`），校验 `effective_rev >= max_remote_rev`；
       4. 输出规范 JSON 摘要到 stdout，详细错误到 stderr。
  2. `mk/components/packages.mk`：
     - 新增 `.PHONY: pkg-preflight` 目标（支持 `OFFLINE=1` 与可选 `RESOLVED_LOCK=...`、`PKG_PREFLIGHT_PROFILES=...`）。
  3. `.github/workflows/packages.yml`：
     - `check` job（PR / push / `workflow_dispatch`）：在 `Release pipeline tests (no credentials)`（lines 78–92）后立即运行 `make pkg-preflight OFFLINE=1`；
     - `build-targets` job：在 `Export SDK`（line 131）→ `Resolve version-pinned lock`（line 154，生成 `build/$PROFILE/packages.lock.resolved`）之后、`Materialize external packages`（line 165）之前插入联机步骤：
       ```bash
       python3 tools/pkg/auto_bump_revision.py preflight \
         --lock config/packages.lock \
         --resolved-lock "build/$PROFILE/packages.lock.resolved" \
         --profiles "$LOCK_TARGET"
       ```
  4. `tools/tests/test_pkg_auto_bump_revision.py`：新增 `preflight` 正向与负向测试（`external.json` 含 `revision`、`outputs.<stage>.domain == "host"`、`inittab` 注入重复 `sshd` 行、`--resolved-lock` 触发 `effective_rev < max_remote_rev`、`--offline` 离线通过）。
- **M1-B 验收**：
  ```bash
  time make pkg-preflight OFFLINE=1
  python3 -m unittest tools/tests/test_pkg_auto_bump_revision.py
  ```
  要求 `make pkg-preflight OFFLINE=1` 耗时 `< 5s` 且退出码为 0。

---

### M1-C：`OSPKG-6` 宿主机 Local Overlay Proxy、单包快编与 `user/ospkg --dev-repo`

- **目标**：打通「宿主机单包秒编 → 本地覆盖代理（本地命中 + GCS 回源缓存）→ 板卡/QEMU `ospkg --dev-repo` 原子热更」闭环，不依赖 Dropbear `scp` 且与生产签名通道零耦合。
- **改动文件**：
  1. `tools/pkg/dev_proxy.py`（新建，纯 Python 3 标准库）：
     - 基于 `http.server.ThreadingHTTPServer` + `urllib.request`，复用 `tools/pkg/v2.py` 与 `tools/pkg/signing.py`；
     - 启动参数：`--profile`、`--overlay-dir`、`--policy`、`--upstream`、`--trust`、`--no-verify-upstream`、`--channel`、`--host`、`--port`、`--cache-dir`、`--upstream-ttl`；
     - `GET /dev/<arch>/<platform>/<abi>/INDEX.v2`：校验目标元组（`aarch64-clang` 的 `channel_platform` 为 `qemu-virt`），拉取/缓存上游通道并用 `signing.verify_channel_current()`（`tools/pkg/signing.py:464`）+ `signing.verify_release_signature()`（`tools/pkg/signing.py:342`）校验 `ECDSA P-256 (ecdsa-p256-sha256)` 签名；按 `(path, mtime_ns, size)` 缓存动态扫描 `--overlay-dir/*.ospkg`（忽略 `.*.tmp`），校验 `arch`/`abi` 匹配，替换/追加条目保持 `filename = objects/sha256/<sha256>`，改写头为 `snapshot=local-dev-<8hex> channel=local`；
     - `GET /objects/sha256/<digest>`：正则校验 `^[0-9a-f]{64}$`（非法返回 400）；命中本地映射直出（`[LOCAL HIT]`），否则查磁盘缓存（`[CACHE HIT]`）或回源上游流式下载并验 SHA-256 后原子落盘缓存（`[GCS PROXY]`）；
     - `GET /healthz`：返回当前上游 snapshot、通道与已加载覆盖包 JSON。
  2. `tools/pkg/native.py`（`cmd_prereqs()`，lines 366–399）：
     - 为 `prereqs` 子命令新增 `--package <name>` 参数（与 `--set` 互斥），支持仅解析单个目标包的前置产物/stamp 列表，供 `dev-pkg` 单包构建使用。
  3. `scripts/mk_pkg_repo.py`：
     - 新增 `--only-package <name>` 与 `--out-pkg-dir <dir>`，复用 `_native_package()` / `_external_package()` 打包单个 `.ospkg`，通过 `.<name>.ospkg.<pid>.tmp` + `os.replace()` 原子写入 `<dir>/<name>.ospkg`。
  4. `mk/components/ospkg.mk`（`pkg-repo` 所在文件，lines 105, 117–142）：
     - 新增 `.PHONY: dev-pkg`（`PKG=<name>`）：通过 `tools/pkg/native.py prereqs --package "$(PKG)"` + `pkg_map_prereqs` 仅编译单包前置，并显式依赖 `$(OSPKG_HOST_COMPRESS)`，调用 `scripts/mk_pkg_repo.py --only-package "$(PKG)" --out-pkg-dir "$(BUILD_DIR)/dev-pkgs"` 原子产出 `build/$(PROFILE)/dev-pkgs/$(PKG).ospkg`；
     - 新增 `.PHONY: dev-proxy`：启动 `tools/pkg/dev_proxy.py` 并自动打印本机非回环 IPv4 与板卡可直接执行的 `ospkg --dev-repo http://<ip>:<port> upgrade` 命令。
  5. `user/ospkg/ospkg.h`：
     - `ospkg_ctx_t` 新增 `bool dev_repo_mode;` 与 `char dev_repo_url[OSPKG_MAX_URL];`；
     - 声明 `ospkg_is_valid_repo_url()`、`ospkg_fetch_url_mem()`、`ospkg_fetch_dev_index()`。
  6. `user/ospkg/ospkg_fetch.c`：
     - 新增 `ospkg_fetch_url_mem(const char *url, size_t max_bytes, char **out_buf, size_t *out_len)`，直接从 `curl` stdout 管道或 `OS01_HOST_TEST` `file://` fd 读入内存（零磁盘写入，严格超限拦截）。
  7. `user/ospkg/ospkg_repo.c`：
     - 将 `is_valid_repo_url()`（line 33）导出为 `ospkg_is_valid_repo_url()`；
     - 实现 `ospkg_fetch_dev_index()`：拉取 `<dev_repo_url>/dev/<arch>/<ospkg_channel_platform(ctx)>/<abi>/INDEX.v2` 至内存并调用 `ospkg_parse_index_v2_buf()`，全程不接触 `cache/signed-*.state` 与 `cache/signed-gen-*`。
  8. `user/ospkg/main.c`：
     - `ospkg_main()` 解析 `--dev-repo <url>`（所有构建可用，校验 URL、与 `--local-repo` 互斥、打印 `WARNING` 到 stderr，绝不读写 `/etc/ospkg/repo.conf`）；
     - `cmd_update()`、`cmd_list()`、`load_index_and_repo()` 接入 `ctx->dev_repo_mode`；
     - `cmd_list()`（lines 140–144, 149–156）与 `cmd_upgrade()`（lines 527–530）将平台过滤统一改为 `ospkg_channel_platform(ctx)`，`cmd_list()` 复用 `upgrade_candidate(e, inst, ctx->dev_repo_mode)`；
     - `upgrade_candidate()`、`cmd_install()`（lines 437–448）与 `collect_install_plan()`（lines 196–206）三处统一支持 `dev_repo_mode` 下同版本/同 revision 但 `sha256` 不同即触发升级。
  9. `.github/workflows/packages.yml`（`Release pipeline tests (no credentials)`，lines 78–92）：
     - 将 `tools/pkg/dev_proxy.py` 加入 `py_compile` 列表，并新增 `python3 tools/tests/test_pkg_dev_proxy.py`，确保 PR/push CI 自动覆盖新代理测试。
  10. `tools/tests/test_pkg_dev_proxy.py`（新建）：
      - 使用本地 mock 上游 HTTP 服务（含 `ECDSA P-256` 签名校验）+ 临时 `--overlay-dir`，验证 `INDEX.v2` 合成、本地覆盖命中、未命中回源与二次命中磁盘缓存、覆盖包热替换无需重启代理、非法 digest 返回 400、`/healthz` 输出。
  11. `hosttests/cases/test_ospkg_suite.c`：
      - 沿用现有 `file://` 临时仓库布局（`ospkg_fetch.c:32-38` 与 `ospkg_repo.c:41-43` 在 `OS01_HOST_TEST` 下已原生支持 `file://<tmp_repo>/dev/<arch>/<plat>/<abi>/INDEX.v2`，无需自建 C HTTP server），新增 `--dev-repo` 测试套件：只读 `list` 零落盘、同版本不同 `sha256` 触发根包与传递依赖 `upgrade`/`install`、`opi6plus` 走 `ospkg_channel_platform(ctx)` 过滤、SHA-256 篡改拒绝、`--dev-repo` 执行前后 `signed-*.state` 字节不变、与 `--local-repo` 互斥返回 `OSPKG_ERR_IO`。
- **M1-C 验收**：
  ```bash
  python3 -m unittest tools/tests/test_pkg_dev_proxy.py
  python3 scripts/audit_libc_api.py --audit
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host-case HOST_TEST_BINARIES=test_ospkg_suite
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang user
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang user
  python3 tools/tests/audit_user_pie.py --machine x86_64 build/x86_64-clang/artifacts/user/ospkg.elf
  python3 tools/tests/audit_user_pie.py --machine aarch64 build/aarch64-clang/artifacts/user/ospkg.elf
  ```

---

## 提交拆分建议

1. `docs(ospkg): add M1 spec and plan for metadata SSOT, preflight, and dev overlay proxy`
2. `pkg(ospkg-1): decouple external packaging_revision, converge inittab SSOT, and fix conflict diagnostics`
3. `pkg(ospkg-2): add fast read-only preflight check and wire into PR/build-targets CI`
4. `pkg(ospkg-6): add host local overlay proxy, single-pkg dev build, and ospkg --dev-repo`
5. `docs(roadmap): mark OSPKG-1, OSPKG-2, and OSPKG-6 completed`（全部验收通过后收尾）
