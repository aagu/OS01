# ospkg v2 任务 6 客体预检、查询、清理与本地测试源验收记录

日期：2026-12-19（验证跨至 2026-12-20 凌晨）

## 提交与目标

- O（OS01）本提交：父提交 `71a80481`（`build: compose images from local v2 package repo`），内容为任务 6 的 v2 索引/包校验、统一预检、查询与清理、只读 dry-run、测试专用本地仓及宿主用例扩展。
- P（os01-packages）无改动，保持任务 4 提交 `15276dd4dac801229334278e272ec01581579623`。
- 目标与 ABI：
  - `x86_64-clang`：`x86_64` / `x86_64-sysv` / `x86_64-uefi`。
  - `aarch64-clang`：`aarch64` / `aarch64-aapcs`。
- 兼容保留：v1 legacy 路径、旧测试源与 `qemutests/ospkg_e2e.py` v1 制盘未改动；宿主测试场景仍为 `user.ospkg.core` 与 `user.ospkg.txn`。

## 实现摘要

- `user/ospkg/ospkg.h`、`ospkg_util.c`、`ospkg_index.c`：新增 v2 常量/节点模型与 ABI/目标推导；严格解析 `INDEX.v2`、`release.json` 与本地快照索引；v2 依赖支持精确/最低版本与冲突表达；v1 索引解析保持兼容。
- `user/ospkg/ospkg_pkg.c`：PKGINFO v1/v2 与 MANIFEST 解析；v2 包做索引/PKGINFO/MANIFEST/载荷交叉校验、摘要与大小校验、父子路径冲突、symlink 逃逸、license/config 声明存在性、平台/ABI 与非 runtime 域拒绝；只读验包与落盘扫描复用同一套规则。
- `user/ospkg/ospkg_db.c`：v2 `installed.db` 与逐包 v2 `files/<owner>.list` 读写；`owner`、`files`、`verify` 查询；system.list 命令链接被原生包 shadow 的识别与恢复；`verify` 对 v2 数据库校验清单格式、归属与 node 摘要/类型/权限。
- `user/ospkg/ospkg_apply.c`：按最终包集统一预检（身份、依赖/冲突、重复路径、父子路径、保留区、链接逃逸/循环、磁盘父路径/目标类型、未登记文件、类型变化、本地修改、候选 `.ospkg.new` 冲突与空间）；既有清单只接受可信 v2 格式与归属，remove 后无数据库记录的残留清单仅接受 config 项；v2 原子替换普通文件与 symlink；备份/提交/回滚支持 config baseline、package/value 校验与 crash failpoint；实现 `remove`、`purge`、`autoremove`（保留 protected/explicit 根，反向依赖链拒绝，config 残留与 `.ospkg.new` 保护，共享目录/实例数据不递归删除）；dry-run 零写入，遇待恢复事务或持有锁直接报告。
- `user/ospkg/main.c`：新增 `--dry-run`、`owner`/`files`/`verify`/`remove`/`purge`/`autoremove`、多根 `install`；测试专用 `--local-repo <目录>` 仅接受显式本地 v2 快照，不网络回退；普通构建完全排除本地仓分支与符号（`OSPKG_TEST_LOCAL_REPO` 只由 `OS01_HOST_TEST` 或 `OS01_SYSTEST` 启用）。
- 测试与夹具：`hosttests/cases/test_ospkg_core.c` 与 `test_ospkg_txn.c` 覆盖 owner/files/verify、dry-run 零写入与锁/事务拒绝、批内重复路径、反向依赖、未登记文件与伪造残留清单、本地修改配置与 `.ospkg.new`、共享目录、system 链接 shadow/恢复、crash 恢复及 autoremove 保留显式根；`tools/tests/fixtures/ospkg-v2/` 增加未选入默认镜像的 `sqlite3` 包，用于预装/后装查询、卸载、重装一致性比较（文件表字节与数据库身份/归属一致）。

## 验证命令与结果

- `make test-host-case HOST_TEST_BINARIES="test_ospkg_core test_ospkg_txn"`：`PASS: test_ospkg_core`、`PASS: test_ospkg_txn`。
- `make HOST_TEST_JOBS=8 test-host`：369 个宿主二进制全部通过（overall exit 0），附加 Python 检查通过（`check_ptls_fixture --selftest`、`test_kernel_headers` 2/2、`test_cursor_icon` 12/12 等）。首次复跑时 `test_kernel_headers` 曾因本环境 shell 的 `rm -rf` 被替换为 `mavis-trash` 且瞬时失败；清理后完整复跑退出码 0。
- `python3 tools/tests/test_pkg_image.py`：12/12 通过（夹具重新生成后 `valid` 增加 sqlite3，原 `expected` 文件表未变化）。
- `python3 tools/tests/test_pkg_plan.py`：11/11；`test_pkg_sdk.py`：2/2；`test_scope.py`：4/4；`test_user_build.py`：8/8。
- `make check-test-catalog && make check-scenarios`：无目录漂移；519 scenarios 校验通过。
- 正式双架构构建：`make PROFILE=x86_64-clang ospkg` 与 `make PROFILE=aarch64-clang ospkg` 均成功生成 `build/<profile>/artifacts/user/ospkg.elf`；对 ELF 与对象执行 `strings` 检查 `local-repo`/`local_repo`/`ospkg_load_local_repo_index` 结果均为 0。
- 正式入口拒绝验证：不定义 `OS01_HOST_TEST`/`OS01_SYSTEST` 编译全部 `user/ospkg` 源为宿主可执行，执行 `ospkg --root <tmp> --local-repo /tmp/nonexistent install sqlite3` 输出 `ospkg: unknown option '--local-repo'` 且 exit 1；同一可执行 `strings` 本地仓相关符号为 0。
- 样本交接：C 测试从 `tools/tests/fixtures/ospkg-v2` 读取 valid 索引/对象/期望文件表，逐字节比较安装后的 `files/{init,busybox,libfoo,app}.list` 与 `expected/files/*.list`，并从临时根目录拒绝 identity-mismatch、manifest-mismatch、cross-platform、duplicate-path、host-package 五类损坏样本；宿主 `test_pkg_image.py` 对同一批损坏样本拒绝结论一致。
- SQLite 一致性与清理：`test_ospkg_txn` 在同一 `sqlite3` 包上覆盖预装批次与后装场景的查询（owner/files/verify）、卸载、重装，比较 `files/sqlite3.list` 字节、数据库身份字段与路径/归属一致；同时覆盖反向依赖、修改配置保留与 `.ospkg.new` 阻止、purge 需确认、autoremove 保留显式根及 COMMIT_MID 恢复。

## 已知项与回退

- v1 旧测试与旧镜像制盘保持原路径；任务 6 未运行客体 QEMU E2E，v2 客体双盘与启动恢复留待任务 7。
- 任务 1/5 已记录的 `test_aarch64_uefi_images.py` 陈旧断言与 `make test-static` 既有 `assertion-policy` 失败与本次无关，未改动。
- 回退本提交即恢复父提交的客体 ospkg 与夹具（sqlite3 夹具包随本提交移除），不影响任务 1–5 的制镜与锁基础。
