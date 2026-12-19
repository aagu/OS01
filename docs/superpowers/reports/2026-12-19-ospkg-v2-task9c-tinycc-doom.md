# 任务 9C 验收报告：迁移 tinycc 与 doomgeneric

日期：2026-12-19（本地时区 2026-12-20）

## 提交与锁

- P（os01-packages，分支 `ospkg-v2`）：
  - `0ffa82e8bc305cf29d6d22b35d70729113e771fb`：新增 `packages/tinycc`（114 个输出文件，含完整 SDK 头/crt 与 `/usr/share/licenses/tinycc/COPYING`）与 `packages/doomgeneric`（`doomgeneric-dev` 输出，含 80 单元引擎归档、diag 归档、补丁后源码与 LICENSE/SOURCE/PATCHES 清单）。
  - `a8f9712d8bc167a4ca14b120788f443572d73d49`：补齐 doomgeneric 配方遗漏的 `Makefile`、`hu_stuff.c`、`m_fixed.h`（203 个源码文件与配方逐一对应，修复 host test 找不到 `m_fixed.h` 的问题）。
  - `8ad5e8c5e1f0111eb23f9e6c35398a7b1603fdca`：为 doomgeneric 增加 `-ffile-prefix-map`/`-fdebug-prefix-map`，消除 `r_data.c`/`w_wad.c` 的 `__FILE__` 临时路径，使引擎归档可复现（连续两次冷构建摘要一致）。
- O（OS01，worktree `/home/aagu/OS01/.worktrees/ospkg-v2`，分支 `ospkg-v2`）：
  - `4d88d62a` `feat(ospkg): consume external tinycc and doomgeneric outputs`。
  - 锁：`recipes_commit=8ad5e8c5e1f0111eb23f9e6c35398a7b1603fdca`；x86_64 `tinycc=d6ed83e4666c`、`doomgeneric-dev=ca32b2b8a6d6`；aarch64 `tinycc=1d8620d42c48`、`doomgeneric-dev=f9d537ee51fb`。
  - `config/packages/external.json` 新增 publishable 运行时包 `tinycc`（LGPL-2.1-or-later）；`dev` 包删除，`config/image-sets/{dev,compat}.json` 根由 `dev` 改为 `tinycc`；`doomgeneric` 保持 `publish:false` 构建输入，`games` build_edges 增加 `doomgeneric-dev`。
  - `user/doom/engine.mk`、`mk/components/{image,user}.mk`、`hosttests/mk/doom.mk` 改为消费 materialized `doomgeneric-dev` 阶段（源码、正常/diag 归档、notice），未物化时显式报错，无 legacy 回退。
  - `tools/pkg/{plan,materialize}.py` 修复共享缓存中的 host 域上下文隔离：host 输出使用独立 host 上下文，避免双架构共享默认缓存时同一宿主内容摘要触发 target 上下文冲突。

## 实际命令与结果

- P 候选冷构建（两架构，每个包）：`python3 build.py --sdk build/<profile>/pkg/sdk/sdk.json --package <pkg> --sources-dir build/sources --output-dir build/candidates/<profile>/<pkg>`，7 个包全部成功。
- P 候选清单：`python3 candidate_manifest.py --sdk ... --out /tmp/p-9c-manifest-<profile>.json`，两架构均输出 7 个包（`doomgeneric dte lz4 mbedtls sqlite3 tinycc zstd`），`recipes_commit`、`sdk_sha256`、摘要与 O 锁一致；`tinycc` 许可证 `LGPL-2.1-or-later` 在发布策略白名单内，`doomgeneric` 为 `publish:false`。
- P 单元测试：`python3 -m unittest discover -s tests` → `Ran 15 tests ... FAILED (errors=2)`，仅缺尚未迁移的 `packages/dropbear/recipe.json` 与 `packages/busybox/recipe.json`（符合预期）。
- O 单元测试：`test_pkg_plan.py` 11 OK，`test_pkg_release.py` 22 OK，`test_pkg_image.py` 12 OK，`test_scope.py` 4 OK，`test_select.py --validate` OK；`qemutests/test_doom_engine_notice.py` 4 OK。
- 双架构 compat 镜像：`make -j8 PROFILE=<profile> IMAGE_SET=compat image` → 均 EXIT=0；manifest 含 `/bin/tcc`、`/usr/lib/tcc/libtcc1.a`、`/usr/include/arpa/inet.h`、`/bin/doom`、`/usr/share/doc/doom/{SOURCE,PATCHES}.txt`、`/usr/share/doc/doom/patches/0001..0005`、`/usr/share/licenses/doom/LICENSE`（x86 与 aarch64 均核对）。
- 真实 QEMU 串口验证（两架构，使用最终镜像）：在 guest 内 `/bin/tcc -o /tmp/hello /tmp/hello.c && /tmp/hello`，输出 `HELLO_TCC` / `HELLO_TCC_A64`，返回码 7；并确认 `/usr/lib/tcc/libtcc1.a`、`/usr/include/arpa/inet.h` 存在。
- 宿主测试（x86_64）：`make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_doom_engine_exit test_doom_config test_doom_video test_doom_input test_doom_input_engine test_doom_runtime test_doom_diag'` → 7/7 PASS（使用 materialized `doomgeneric-dev` 源码与归档）。
- 本地 v2 快照生成（两架构）：`make -j8 PROFILE=<profile> IMAGE_SET=compat PKG_FORMAT=2 REPO_OUT=/tmp/9c-local-v2-{x86,a64} pkg-repo` → 各生成 15 个 v2 包，`INDEX.v2` 含 `tinycc 0.9.28 rev 1`。

## 发现并修复的问题

1. P doomgeneric 配方文件清单漏列 `m_fixed.h`、`hu_stuff.c`、`Makefile`，导致宿主测试编译 `i_input.c` 失败；已补齐并核对 203/203 源文件一致。
2. `test_doom_engine_exit` 只需用 `nm` 检查生产 `i_system.o`，直接作为普通链接依赖会与宿主编译的 `i_system.o` 重复定义；已改为 order-only 提取并用显式对象列表链接。
3. P doomgeneric 构建将临时工作路径写入 `__FILE__`，导致归档不可复现；已加入 prefix-map 并确认连续两次构建摘要一致。
4. 双架构共享默认缓存时，host 域输出在 x86 与 aarch64 之间复用相同内容摘要却携带不同 target 上下文，触发 `cache context mismatch`；已为 host 域输出使用独立 host 上下文。
5. 旧 `qemutests/test_doom_build_contract.py` 仍有 4 项针对旧 `user/obj/doom-engine/.doom-source.stamp`/旧私有源码路径的断言，当前因 9C 移除旧引擎规则而失败；该测试的旧断言适配属于任务 9E 旧输入移除范围，尚未在 9C 提交中修改。

## 尚未完成

- 任务 9D（dropbear/busybox）、9E（移除旧输入与全量回归）、任务 10（默认集合切换与发布验收）。
- 正式对象存储与 GitHub Actions 远端发布仍未实跑（既有阻塞，沿用任务 8 说明）。
