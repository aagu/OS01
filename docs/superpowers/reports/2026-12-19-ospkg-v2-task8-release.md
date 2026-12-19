# ospkg v2 任务 8 从本地快照到正式频道验收记录

日期：2026-12-19

## 提交与目标

- O（OS01）发布管线提交：`3c78c27616a257c70e28a03db58ada1affd2bf19`（`feat(ospkg): add signed release pipeline and channel pointers`），新增 `tools/pkg/signing.py`、`tools/pkg/release.py`、`tools/tests/test_pkg_release.py`。
- O（OS01）消费端与工作流提交：本提交，父提交 `3c78c27616a257c70e28a03db58ada1affd2bf19`，内容为信任根/策略配置、客体验签与签名仓消费、`trust_header.py`、`make pkg-lock`、发布工作流及签名源双架构 E2E 扩展。
- P（os01-packages）提交：`0b24148dc66b47cd315ac45cb21a68e96a9bbced`（`ci(packages): add recipe checks, isolated build smoke and candidate manifests`）；补充提交 `af9db561dc97bb75376df615d2a6c11a70d04cd2`（`ci(packages): publish candidate package trees for release merge`），使受信候选任务同时上传候选清单与候选包树供 O 合并。配方与锁引用仍为任务 4 提交 `15276dd4dac801229334278e272ec01581579623`。
- 目标与 ABI：
  - `x86_64-clang`：`x86_64-unknown-none` / `x86_64` / `x86_64-sysv` / `x86_64-uefi`。
  - `aarch64-clang`：`aarch64-none-elf` / `aarch64` / `aarch64-aapcs` / `qemu-virt`。
- 兼容保留：`qemutests/ospkg_e2e.py` 默认仍为 v1 手工制盘路径；无 `/etc/ospkg/repo.conf` 时客体保留 v1 `sources.conf`/`INDEX.txt` 行为；全量测试入口未改。

## 发布前配置记录

- 存储地址与策略（`config/ospkg/release-policy.json`）：`store.kind=filesystem-static`，`store.url=https://packages.os01.invalid/os01`（占位地址；正式部署前需替换为选定静态对象存储域名，工作流目前输出 store artifact，未绑定具体云厂商同步凭据）。
- 允许再分发许可证：`MIT`、`Public-Domain`、`OS01`、`GPL-2.0-only`、`GPL-2.0-or-later`、`LGPL-2.1-or-later`。
- 支持期：`support_days=30`。
- 回收策略：`retention.mode=reference-protected`，保留 `snapshots/<id>/retain` 标记、在用锁、活跃租约、频道当前指针及支持期内快照；只删除无引用快照和无引用对象（`tools/pkg/release.py gc`）。
- 信任根来源：生产信任根 `config/ospkg/trust.json`，含 `os01-testing-2026-12`（testing）与 `os01-stable-2026-12`（stable）公钥；生产私钥未生成在仓库或工作区，必须通过 CI secrets `OSPKG_TESTING_KEY` / `OSPKG_STABLE_KEY` 注入且公钥需与信任根一致。测试信任根 `config/ospkg/trust-test.json` 的 `testing-1`/`stable-1` 仅由测试脚本以固定种子确定性推导，不落盘、不提交。
- 客体仓库配置：`config/ospkg/repo.conf`（`url=https://packages.os01.invalid/os01`、`channel=stable`），发布前需替换为正式地址；E2E 使用临时写入的 `/etc/ospkg/repo.conf` 指向本机 HTTP 仓。

## 实现摘要

- 发布管线（`tools/pkg/release.py`、`tools/pkg/signing.py`）：
  - ECDSA P-256 + SHA-256 strict LF 签名信封；`release.sig` 对 `b"ospkg-release-v2\n" + release.json` 签名；`current` 对 13 行文本前缀签名，绑定频道、arch、platform、abi、递增序号、snapshot 与 release.json 摘要。
  - `publish` 在临时静态对象树中校验锁、本地 v2 快照、目标/ABI/平台、外部候选清单、许可证与 `test_only` 内容，拒绝 `PACKAGES_DIR` 环境变量、`local_override`、未列入锁的包、缺件、路径冲突、依赖冲突/环；先写不可变对象、再原子写签名快照与身份绑定、最后条件写频道指针；同身份异内容永久拒绝；同序号仅接受相同载荷。
  - `promote` 复用快照对象与 `release.json`，用独立 stable 键签发新的 `current`；`verify_channel` 独立校验频道授权、目标几何、快照签名、索引摘要和对象摘要；`update_lock` 仅显式更新频道跟踪字段并拒绝序号回退/同序号异载荷；`gc` 保护活跃锁、租约、频道指针、保留标记与支持期快照。
- 客体验签与签名仓消费：
  - `config/ospkg/{trust.json,trust-test.json,release-policy.json,repo.conf}`、`tools/pkg/trust_header.py` 将信任根编译为客体头文件；`user/ospkg/ospkg_mbedtls_config.h` 提供最小 ECDSA P-256/SHA-256 的 mbedTLS 配置。
  - `user/ospkg/ospkg_verify.c` 验签 `current`、`release.sig` 与严格 canonical `release.json`，检查频道与密钥授权、目标、序号、snapshot、index/对象摘要；`user/ospkg/ospkg_repo.c` 消费 `/etc/ospkg/repo.conf`，下载并验证频道当前指针、快照和索引，以原子 generation 目录与状态文件提交，失败保留旧缓存；`user/ospkg/ospkg_index.c`、`main.c`、`ospkg_apply.c` 接入 v2 索引、URL 布局与 update/list/install 流程。
  - `mk/components/ospkg.mk`、`hosttests/mk/ospkg.mk` 接入信任头生成、mbedTLS 最小源集和宿主测试；新增 `make pkg-lock SNAPSHOT=<id>`（默认 channel stable、可覆盖 store/policy/trust/lock/channel/targets），不隐式更新锁；链接 `$(USER_RUNTIME_ARCHIVE)` 解决 128 位除法符号。
  - 生产构建不包含 `--local-repo`/`local_repo` 代码或字符串；本地仓入口仅限 `OS01_HOST_TEST`/`OS01_SYSTEST`。
  - 验证期间发现并修复 `ospkg_verify_ecdsa_sha256` 对未压缩 P-256 公钥十六进制长度误写为 131（实际 `^04[0-9a-f]{128}$` 为 130）的缺陷；修复前客体所有 current 验签失败，修复后双架构签名 E2E 通过。
- 工作流：
  - P `.github/workflows/packages.yml`：普通 PR/push 仅运行 `check.py` 与 unittest（无发布凭据）；受信 `workflow_dispatch` 校验 SDK 摘要、获取锁定源码、隔离构建并生成候选清单与候选包树 artifact。
  - O `.github/workflows/packages.yml`：普通 PR/push 仅运行发布/镜像单元测试（无 secrets）；受信 `workflow_dispatch` 按锁构建双架构本地快照并合并 P 候选清单/包树，拒绝 `PACKAGES_DIR` 覆盖与缺件；`publish-testing` 在 `package-release` 环境用 testing 密钥发布并独立复核；`acceptance` 双架构构建镜像并运行签名仓客体 E2E；`promote-stable` 仅在两架构验收通过后于 `package-release-stable` 环境用 stable 密钥晋升，并复核 release sha 相同、频道签名不同、序号匹配；任一前序失败不会运行 stable 晋升 job。
- 签名源 E2E 扩展（`scripts/prepare_ospkg_v2_e2e.py`、`qemutests/ospkg_v2_e2e.py`）：
  - prepare 构建 7 个可发布包的签名源本地快照（`base-files init libc busybox ospkg fand sqlite3`），排除 `test_only` 及未纳入镜像根的非发布包；生成 testing seq1 snapshot A、stable seq1 A、testing seq2 snapshot B，保存频道指针证据并导出外部候选清单。
  - 新增 `signed_channel_update_install` 与 `signed_testing_rollback`：验证宿主拒绝历史锁降级用快照、错误频道密钥晋升及未授权 stable 指针；客体用 `/bin/wget -T 5` 验证正式布局可达并核对字节；`ospkg update` 验签后切换 generation/state；以 testing 指针冒充 stable 指针和 testing 密钥签名的 stable 载荷替换 stable 指针均被宿主和客体拒绝且缓存/状态哈希不变，旧缓存仍可用；stable 提升 seq3 引用旧对象后客体接受，回退到旧 seq 指针被拒绝且缓存不变；停止 HTTP 服务后利用已验证缓存离线安装 sqlite3 并执行查询/校验；关机离线 `e2fsck -fn` 通过，无残留 `txn.log`。

## 验证命令与结果

### 发布、宿主与静态检查

- `python3 tools/tests/test_pkg_release.py`：`Ran 21 tests ... OK`。覆盖发布/验签、同身份异内容、并发推进、上传中断、错误签名、testing 冒充 stable、替换 stable 快照、同序号异内容、序号回退、高序号引用旧对象回退、跨平台、缓存损坏、历史锁禁网重放、本地覆盖/缺件/未授权内容拒绝、原生+外部候选合并、稳定晋升签名、发布失败不推进 stable、显式锁更新、GC 保护。
- `python3 tools/tests/test_pkg_image.py`：`Ran 12 tests ... OK`。
- `make HOST_TEST_JOBS=8 test-host-case HOST_TEST_BINARIES='test_ospkg_core test_ospkg_txn'`：`PASS: test_ospkg_core`、`PASS: test_ospkg_txn`，`overall exit 0`。
- `make check-test-catalog && make check-scenarios`：无目录漂移；`519 scenarios passed validation`。
- `make PROFILE=x86_64-clang ospkg`、`make PROFILE=aarch64-clang ospkg`：均成功；对两架构 `build/<profile>/artifacts/user/ospkg.elf` 执行字节检查（Python `read_bytes`），`local-repo`、`local_repo`、`local repo`、`--local-repo`、`ospkg_load_local_repo_index` 命中均为空（大小分别为 611856、509328 字节）。
- P：`cd /home/aagu/os01-packages && python3 -m unittest discover -s tests`：`Ran 12 tests ... OK`。
- `python3 -m py_compile scripts/prepare_ospkg_v2_e2e.py qemutests/ospkg_v2_e2e.py`（及 release/signing/trust_header）：exit 0。
- `.github/workflows/packages.yml` 经 PyYAML 解析通过，jobs 为 `check / build-targets / publish-testing / acceptance / promote-stable`。
- `git diff --check`：通过。

### v2 双架构签名 E2E

- `make OS01_SYSTEST=1 PROFILE=x86_64-clang test-ospkg-v2`：`ALL CASES PASSED (x86_64)`，9 个用例全部 PASS：`functional_preinstalled`、`functional_uninstalled`、`backup_post_swap`、`commit_mid`、`db_published`、`rollback_mid`、`corrupted_backup`、`signed_channel_update_install`、`signed_testing_rollback`。运行目录 `build/x86_64-clang/ospkg-v2-e2e/runs/run-20261219T190826Z-2209040`。
  - 签名源 7 包；snapshot A `e2e-2026-12-19-a`，snapshot B `e2e-2026-12-19-b`；`release_sha_a=stable_release_sha=b40008e25c1fd45e6475b0ebe9a26b0df2af42b587b86c6c277710f411a6cbe7`，`release_sha_b=ab62ea9cfeffdec00bc9cbf2f53590688f16287d99560de46b19d8a8b1e76151`；`index_sha_a=77d79fb5e0c6a488df739c51ca6f2534c1a47ce9a0f7e078d739f56a2c77aee9`，`index_sha_b=e3d17810f055db3393d510a55da11af1744fa26fb5543200d1831822f0c6193d`；sqlite3 `3.55.0` rev 1，对象摘要 `89debdc3a7085af54fdbc55e64bd53b5fb3ff298560c0e892f6bca58ad9d8586`，大小 905362。
- `make OS01_SYSTEST=1 PROFILE=aarch64-clang test-ospkg-v2`：`ALL CASES PASSED (aarch64)`，同样 9 个用例全部 PASS。运行目录 `build/aarch64-clang/ospkg-v2-e2e/runs/run-20261219T191121Z-2214436`。
  - `release_sha_a=stable_release_sha=5f55d83f9e53261945e509d6a31d0c883cd1e0bdd94505715a6103e9611752e8`，`release_sha_b=0c65bfc2088ad173867d6480fd435936e03706b33a989bce8d89acaeb678c81f`；`index_sha_a=14276445c561d0b006d79e90cbdd38f907f2bacf4065167c68f4a355933c6b2a`，`index_sha_b=07ff7fd5e8eda79b6a2ef7681ba5c0c4a5737b483aeed696171d476270c5fae9`；sqlite3 `3.55.0` rev 1，对象摘要 `76e9d3b2497a8a8cb63caaeec85792cfb2dcbe936d491a5aab8bf776c6eb53e6`，大小 880519。
- E2E 对 `signed-testing_rollback` 与 `signed_channel_update_install` 的验收点均已覆盖：未获 stable 晋级授权的 testing 内容被宿主 `verify_channel` 和客体 `ospkg update` 拒绝（rc=2），原锁、索引、state 与 generation 哈希不变；同一 snapshot A 对象提升 stable 与 testing 的 `release.json` 和包摘要相同、频道签名不同；宿主用 testing 密钥晋升 stable 被拒绝且 stable 指针字节不变；高序号 snapshot A 引用旧对象演练回退成功；恢复旧锁后离线重放与缓存校验通过；发布失败不推进 stable。

### v1 双架构回归

- `python3 qemutests/ospkg_e2e.py --arch x86_64`：`ALL CHECKS PASSED (x86_64)`（v1 update/list/install、`COMMIT_MID` 恢复、升级、配置保护、rollback、内核 FAT 更新与重启确认清理）。
- `python3 qemutests/ospkg_e2e.py --arch aarch64`：`ALL CHECKS PASSED (aarch64)`。
- `python3 qemutests/test_ci_schedule_check.py`：`Ran 15 tests ... OK`（输出中的一次 DRIFT 为负向用例断言，最终 ci.yml 校验通过）。

## 失败原因、限制与未验证项

- 本地发布管线直接对当前开发用 `config/packages.lock` 执行 `publish` 会因锁包含构建输入 `libc-dev` 但本地 v2 快照不产出该运行包而报 `missing package libc-dev`；当前 E2E 按预装镜像根生成 7 包临时锁 `e2e-packages.lock` 验证发布/消费闭环。正式发布前需在任务 9/10 的锁与包集迁移中使锁内目标包与可发布包集一致；工作流按“本地快照必须覆盖锁内所有包”严格拒绝缺件，不做静默过滤。
- 生产 `config/ospkg/release-policy.json` 的 `store.url` 仍为占位地址 `https://packages.os01.invalid/os01`；生产私钥未生成/未提交，需在受保护 CI environment 中注入 `OSPKG_TESTING_KEY`/`OSPKG_STABLE_KEY`，并替换为选定静态对象存储的部署配置。工作流步骤与 YAML 已在本地静态校验，但未在 GitHub Actions 远端实际运行；真实对象存储的 testing 上传与公网域名访问尚未执行，留待部署凭据配置后验收。
- 签名源 E2E 使用本机临时 HTTP 服务和测试信任根，覆盖签名、频道授权、序号、回退与离线重放语义；它不等于公网对象存储的连通性验收。客体已用 `/bin/wget` 实际连接本地正式布局端点并核对返回字节。
- 已知既有失败（与本任务无关）：`make test-static` 的 `assertion-policy`（`qemutests/test_build_incremental.py:924`）与 `tools/tests/test_aarch64_uefi_images.py` 陈旧断言，本次未改动。

## 回退

- 回退 O 消费端与工作流提交可恢复父提交 `3c78c276` 的发布管线状态（保留签名快照与频道指针）；回退 P 候选包树上传不影响已有配方与锁引用 `15276dd`。上述回退不删除已发布的历史快照或已部署的旧 stable 指针；客体使用已缓存的旧快照仍可离线查询/安装，已安装系统的数据库与旧验证缓存由本地 generation/state 管理。
