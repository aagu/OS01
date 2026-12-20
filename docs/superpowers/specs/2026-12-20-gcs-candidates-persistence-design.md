# GCS 候选包持久化与过期清理设计方案

- **日期**：2026-12-20
- **涉及仓库**：`aagu/os01-packages`（`main`）、`aagu/OS01`（`master`）
- **目标**：消除 GitHub Actions 14 天制品过期与主仓 `ci.yml` 硬编码 `run-id` 风险，对齐 `sdk_sha256` 语义，并建立不会误删在用 Lock 的自动清理机制。

## 1. GCS 目录与不可变协议

复用现有公开只读桶 `gs://craton-repo`（`config/ospkg/release-policy.json`），在 `candidates/` 前缀下存放不可变候选包：

```text
gs://craton-repo/candidates/<recipes_commit>/<profile>/<sdk_archive_sha256>/
├── candidate-packages.tar.gz   # 确定性打包（PAX, mtime=0, uid/gid=0, 排序遍历）
├── candidate-manifest.json     # candidate_manifest.py 产物，绑定 sdk.json archive_sha256
└── candidate-bundle.json       # 最后上传的提交标记，绑定 manifest_sha256 与 archive_sha256
```

- **路径与 `config/packages.lock` 1:1 绑定**：主仓 `ci.yml` 与 `packages.yml` 直接按 `config/packages.lock` 拼出公网 URL 拉取并校验全部 SHA-256，不再需要 `run-id`、`PACKAGES_ARTIFACT_TOKEN` 和 `packages_artifact_sha256_*`。
- **上传幂等与防篡改**：`os01-packages/gcs_candidates.py` 使用 `ifGenerationMatch=0` 创建对象；遇到 HTTP 412 时回读校验字节级 SHA-256，一致则幂等通过，不一致则 fail-closed。
- **SDK 摘要语义对齐**：`os01-packages/.github/workflows/packages.yml` 将输入拆为 `sdk_bundle_sha256`（校验外层 zip）与可选 `sdk_sha256`（交叉校验 `sdk.json` 的 `archive_sha256`），制品名与 GCS 路径统一使用 `sdk.json` 的 `archive_sha256`。

## 2. WIF / IAM 最小权限隔离

`scripts/setup_gcs_candidates.sh` 为候选上传创建独立 SA `os01-candidates-uploader@weaarmap.iam.gserviceaccount.com`，严禁复用 `os01-packages-publisher`：

| 身份 | 允许仓库与环境 | GCS 权限范围 |
|---|---|---|
| `os01-candidates-uploader` | `aagu/os01-packages` (`package-candidates`) | 仅 `gs://craton-repo/candidates/` 的 `objectCreator` + `objectViewer`（无删除权限，无法触碰 `channels/`、`snapshots/`、`objects/`） |
| `os01-packages-publisher` | `aagu/OS01` (`package-release`, `package-release-stable`, `package-candidates-gc`) | 负责正式发布与每周 Lock 感知 `candidates/` 清理 |

## 3. 两层过期清理策略

1. **主清理：每周 Lock 感知 GC（`.github/workflows/candidates-gc.yml` + `tools/pkg/candidates_store.py gc`）**
   - 保护集合（满足任一条件即保留）：
     1. 当前 `config/packages.lock` 引用的全部 `(recipes_commit, profile, sdk_sha256)`；
     2. 每个 `profile` 按 `timeCreated` 排序最新的 `keep_recent=2` 份候选；
     3. 创建时间在 `grace_days=14` 天内的候选（保护在途 PR 与发布任务）。
   - 其余过期候选由 `OS01` 侧定时任务删除并输出释放字节数；手动触发默认 `dry_run=true`。
2. **兜底清理：GCS Native Lifecycle**
   - 仅对非当前版本（`isLive: false`, `age: 7`）和未完成分片上传（`age: 1`）生效，绝不对活对象 `candidates/` 或 `objects/sha256/` 配裸 TTL。

## 4. 上线与切换顺序

1. 在已登录 `gcloud` 与 `gh` 的终端执行 `bash scripts/setup_gcs_candidates.sh`，并在 `aagu/OS01` 创建 `package-candidates-gc` GitHub Environment。
2. 合并 `os01-packages` 补丁，手动触发一次 `x86_64-clang` 与 `aarch64-clang` 的 `packages` workflow，确认 `gs://craton-repo/candidates/<commit>/<profile>/<sdk_sha256>/` 上传成功。
3. 合并 `OS01` 补丁（如 `recipes_commit` 同步升级则一并更新 `config/packages.lock`），验证 `ci.yml` 拉取通过，随后手动以 `dry_run=true` 跑一次 `candidates-gc.yml`。
