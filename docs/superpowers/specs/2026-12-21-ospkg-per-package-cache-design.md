# ospkg v2 单包内容寻址缓存、免源码 E2E 与抗漂移锁设计（Phase 1 + Phase 2）

- **日期**：2026-12-21
- **涉及仓库**：`aagu/os01-packages`（基线 `e347ffd`）、`aagu/OS01`（基线 `a23c89d`）
- **解决目标**：
  1. 消除整仓批次打包冗余、过多流水线参数以及未变包被全量退役的问题；
  2. 让 `OS01` 主仓本地构建与 E2E 测试（含 `test-ospkg-v2`）直接消费已构建的预编译包，彻底脱离 `os01-packages` 源码树；
  3. 缓解 `config/packages.lock` 漂移：开发态消费预构建包解耦 `SDK_JSON` 字节哈希，并提供单包粒度的 `make pkg-lock-sync`。

## 1. GCS 单包内容寻址布局（替代整仓批次包）

```text
gs://craton-repo/
├── sdk/<profile>/
│   ├── <sdk_archive_sha256>/sdk-bundle.zip   # 不可变最小 SDK 包（sdk.json + sdk.tar）
│   ├── <sdk_archive_sha256>/meta.json        # 不可变元信息
│   └── latest.json                           # 可变指针（供 os01-packages 零参数解析）
└── pkg-cache/
    ├── objects/sha256/<output_digest>        # 不可变 USTAR 输出包（与 ~/.cache/os01/objects/sha256 字节一致）
    ├── by-key/<profile>/<pkg>/<input_key>.json  # 不可变单包构建记录（不含整仓 recipes_commit）
    └── latest/<profile>.json                 # 各包最新摘要指针（供 make pkg-lock-sync 消费）
```

- **`input_key` 定义**：`sha256(canonical_json({format: 1, package, recipe_digest, source_digest, sdk_sha256, target, abi, platform}))`。
- **增量跳过**：`os01-packages` 逐包调用 `pkg_cache.py check-hit`；命中直接 0 秒跳过，仅编译真正发生变化的包。修改 README 或单个包时，其余未变包原地复用、永不退役。
- **极简触发**：`os01-packages/.github/workflows/packages.yml` 自动解析 `sdk/<profile>/latest.json`，`workflow_dispatch` 从 9 个参数缩减为 4 个全可选参数（`profile` 默认 `all`、`packages`、`sdk_sha256`、`force_rebuild`），并在 `push main` 时自动执行双架构增量构建。

## 2. 主仓免源码 E2E 与消费态抗漂移

- **自动按摘要回源（`tools/pkg/materialize.py`）**：
  - 查找顺序升级为：`本地缓存 (~/.cache/os01/objects/sha256/<digest>)` → `--candidate-dir` → **GCS `pkg-cache/objects/sha256/<digest>`（校验 SHA-256 与大小后写入本地缓存）** → 显式 `PACKAGES_DIR` 本地源码构建。
  - `--offline` 仍严格拒绝联网；`PACKAGES_DIR` 退化为纯本地改配方调试开关。
  - `OS01/.github/workflows/ci.yml` 移除 6 处整包 `Fetch candidate package trees` 步骤，改为按 `IMAGE_SET` 按需拉取。
- **解除消费态与 `SDK_JSON` 的强耦合（`mk/components/packages.mk`）**：
  - 仅在设置了 `PACKAGES_DIR`（需要本地重编外部包）时才让 `$(PKG_STAMP_DIR)/%.stamp` 依赖 `$(SDK_JSON)`。
  - 日常修改 `OS01` 的 `libc` 或内核头文件（未破 ABI）时，预构建外部包直接按锁定 `output_digest` 复用，不再因 `sdk.tar` 字节变化触发锁漂移。
- **一键单包锁同步（`tools/pkg/lock_sync.py` + `make pkg-lock-sync`）**：
  - 读取 `pkg-cache/latest/<profile>.json`，仅更新发生变化的外部包字段并重算 `fingerprint`，支持 `PKGS=dte` 单包同步、`SYNC_SDK=1` 同步 SDK 摘要与 `DRY_RUN=1` 预览。

## 3. 引用计数型 GC 与最小权限 IAM

- **`tools/pkg/pkg_cache_gc.py`**：
  - 保护集合：活跃 `config/packages.lock` 引用的全部 `output_digest` + `pkg-cache/latest/<profile>.json` + 每个 `(profile, pkg)` 最新 `keep_recent=2` 份 `by-key` + `grace_days=14` 天宽限期。
  - 仅删除无任何引用且超过宽限期的 `by-key` 与孤儿 `objects/sha256/` 对象；未变包只要仍被引用就永远不会被删。
- **IAM 细化（`scripts/setup_gcs_candidates.sh`）**：
  - `os01-candidates-uploader` 对 `pkg-cache/` 仅具 `objectCreator` + `objectViewer`（防覆盖/防删），仅对 `pkg-cache/latest/` 额外授予 `objectUser` 以更新最新指针。
  - `sdk-publish.yml` 复用 `OS01` 的 `package-release` 环境，在 `libc/**` 或 `kernel/include/**` 变更合入 `master` 时自动发布最小 SDK。

## 4. 补丁清单与上线顺序

### `aagu/os01-packages`（2 笔提交，基于 `e347ffd`）
1. `os01-packages-0001-pkg-cache.patch`：`pkg_cache.py` + `tests/test_pkg_cache.py`
2. `os01-packages-0002-incremental-ci.patch`：增量 `packages.yml` + 新 `README.md`

### `aagu/OS01`（3 笔提交，基于 `a23c89d`）
1. `OS01-0001-materialize-remote-and-ci.patch`：`materialize.py` 按需回源 + `packages.mk` 解耦 `SDK_JSON` + 精简 `ci.yml` + 单测
2. `OS01-0002-lock-sync-sdk-publish-and-gc.patch`：`sdk_publish.py`、`lock_sync.py`、`pkg_cache_gc.py`、`make pkg-lock-sync`、`sdk-publish.yml`、`candidates-gc.yml`、`setup_gcs_candidates.sh` + 单测
3. `OS01-0003-design-spec.patch`：本设计文档

### 上线顺序
1. 合入 `OS01` 补丁并执行一次 `bash scripts/setup_gcs_candidates.sh` 更新 `pkg-cache/` 前缀 IAM；触发一次 `sdk-publish.yml`（双架构）写入 `sdk/<profile>/latest.json`。
2. 合入 `os01-packages` 补丁，自动或手动触发一次 `packages.yml`（不填任何参数即可双架构构建并写入 `pkg-cache/`）。
3. 在 `OS01` 执行 `make pkg-lock-sync`（如 SDK 同步升级则加 `SYNC_SDK=1`），之后所有本地构建与 `test-ospkg-v2` 即可完全脱离 `os01-packages` 源码运行。
