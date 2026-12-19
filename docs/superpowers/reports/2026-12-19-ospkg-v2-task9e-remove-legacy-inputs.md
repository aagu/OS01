# 任务 9E 验收报告：移除旧输入与无 P 新工作树回归

日期：2026-12-19（本地时区 2026-12-20）

## 提交与锁

- P（os01-packages，分支 `ospkg-v2`）：本任务无修改，HEAD `2c3949ffb587b43e27558cf462811754b700c611`。
- O（OS01，worktree `/home/aagu/OS01/.worktrees/ospkg-v2`，分支 `ospkg-v2`）：
  - `ba1bf1bd` `chore(ospkg): remove legacy third-party inputs`：94 files changed, 517 insertions, 6656 deletions。
  - `2df7476d` `fix(ospkg): scope materialize planning to package outputs`：3 files changed, 209 insertions, 9 deletions。
- 锁：`config/packages.lock` 中 `recipes_commit=2c3949ffb587b43e27558cf462811754b700c611`；SDK 摘要 x86_64 `20c806af3b4c21d588647401cd4152bfa35b2082439223fbb74bd114a8a0015a`、aarch64 `0c533bd92ffcbe6d32aebea4218a4a51bf11ebc204b7618bc21d924b35e689cd`，均与源码重建产物一致。9 个外部包（sqlite3、dte、mbedtls、zstd、lz4、tinycc、doomgeneric、busybox、dropbear）保持锁与候选清单匹配。

## 清理清单与保留项

- 删除 8 个旧应用 gitlink：`thirdpart/{busybox-1.36.1,doomgeneric,dropbear,dte,lz4,mbedtls,tinycc,zstd}`。
- 删除旧源树与清单：`thirdpart/{busybox-1.36.1,doomgeneric,dropbear,dte,lz4,mbedtls,tinycc,zstd,sqlite3,patches}`、`thirdpart/{busybox,doomgeneric-sources.mk,doomgeneric,dropbear,dte,lz4,sqlite3,tinycc,zstd}.manifest`。
- 删除旧配置与适配文件：`config/{busybox.overlay,dropbear,dte,sqlite3,tinycc}`、`config/{busybox.config.in,lz4-sources.mk,mbedtls-sources.mk,mbedtls_config.h,zstd-sources.mk}`、`mk/components/tinycc.mk`、`scripts/fetch_sqlite3.py`、`scripts/prepare_doom_engine_notice.py`。
- 保留：`thirdpart/lwip`、`thirdpart/posix-uefi`、`thirdpart/posix-uefi.manifest`、`thirdpart/musl-libc-algorithms` 及 manifest、`config/posix-uefi/0001-clang-int8.patch`；`.gitmodules` 仅保留 lwip 与 posix-uefi。
- 适配：`mk/components/{dropbear,dte,sqlite3,sysroot,user,test-qemu,run}.mk`、`Makefile`、`tools/wm-viewer/Makefile`、`tools/ospkg_compress.c`、`scripts/user_canary_audit.sh`、`user/apps.mk`、`user/systest/test_libc.c`、`AGENTS.md`、`README.md`、`.gitignore`、`.clangd`、`tools/tests/{scan_tests,test_scope,test_user_build}.py`、`qemutests/{build_contract.sh,test_build_incremental.py,test_doom_build_contract.py,test_doom_engine_notice.py}`、`config/test-catalog.json`、`mk/generated/test-scope.mk`。
- 适配规则：`dte`/`sqlite3` 仅接受 `external`；`dropbear`/`busybox` 从 materialized 阶段复制 `dropbear.elf`/`busybox.elf`，缺件显式失败；`sysroot.mk` 仅从外部阶段导入 sqlite3/mbedtls/zstd/lz4；无隐式 legacy 回退。

## 实际下载量、初始化仓库、编译节点与命中原因

- 源码重建工作树 `/home/aagu/OS01/.worktrees/ospkg-v2-9e-src`（detached `ba1bf1bd`）：
  - 初始化仓库 2 个（仅 `thirdpart/lwip`、`thirdpart/posix-uefi`，未初始化任何旧应用子模块）；实际网络下载 pack 合计 13,935,665 B（lwip 1,964,181 + 11,296,488 = 13,260,669 B；posix-uefi 391,528 + 283,468 = 674,996 B）。
  - 源码重建使用新 `PKG_CACHE=/tmp/9e-src-cache-{x86,a64}`、无 `p-candidates`、`PACKAGES_DIR=/home/aagu/os01-packages`、`PKG_SOURCES_DIR=/home/aagu/os01-packages/build/sources`；源树均复用 P 既有 `build/sources`，固件复用本地 O 工作树缓存，实际下载 0 B。
  - x86_64 base 阶段（6 个外部包 materialize 节点均为 `built:<digest>`）：doomgeneric `built:ca32b2b8a6d6`；mbedtls-dev `built:de7f6529ff6c`/mbedtls-host `built:283d88f9bbc3`；lz4-dev `built:8954f7e4b0f0`/lz4-host `built:577939bfe5b2`；busybox `built:b85169431022`；zstd-dev `built:a445aed67b86`/zstd-host `built:4da64f7ed536`；sqlite3 `built:de20dcc74b36`/sqlite3-dev `built:d636d1b9fa7c`；compose `base: 6 package(s), 22 file(s), 108 link(s), 15 dir(s)`。
  - x86_64 compat 阶段新增 3 个外部包节点（0 编译命令，仅物化/合成）：dte `built:eca33746f338`、tinycc `built:d6ed83e4666c`、dropbear `built:1343212c8c7b`；compose `compat: 15 package(s), 202 file(s), 108 link(s), 37 dir(s)`。
  - aarch64 base 阶段（6 个节点均为 `built:<digest>`）：doomgeneric `built:f9d537ee51fb`；mbedtls-dev `built:a1c77abb9942`/mbedtls-host `built:283d88f9bbc3`；lz4-dev `built:7f03a13914c8`/lz4-host `built:577939bfe5b2`；busybox `built:8c48ea3efed4`；zstd-dev `built:01cad6157dd6`/zstd-host `built:4da64f7ed536`；sqlite3 `built:cb00df4988cf`/sqlite3-dev `built:b70e56002631`；compose `base: 6 package(s), 22 file(s), 108 link(s), 15 dir(s)`。
  - aarch64 compat 阶段新增 3 个外部包节点（0 编译命令）：dte `built:a2ddc52ab751`、tinycc `built:1d8620d42c48`、dropbear `built:9570042ba241`；compose `compat: 15 package(s), 201 file(s), 108 link(s), 37 dir(s)`。
  - 结论：双架构 9 个外部包均至少一次出现 `built:` 节点，全部输出摘要与锁一致；双架构 base/compat 镜像均 EXIT=0。
- 无 P 工作树 `/home/aagu/OS01/.worktrees/ospkg-v2-9e-clean`（最终更新至 `2df7476d`）：
  - 初始化仓库 2 个（`thirdpart/lwip`、`thirdpart/posix-uefi`，从本地源码工作树克隆），实际下载 0 B；无旧应用子模块。
  - 显式 `unset PACKAGES_DIR PKG_CACHE PKG_SOURCES_DIR PKG_SOURCE_DIR`，无 `p-candidates`，使用默认共享缓存 `/home/aagu/.cache/os01/objects/sha256`；固件复用本地 O 工作树，实际下载 0 B。
  - 阶段 1：`python3 tools/tests/test_scope.py -v` → 4 tests OK；`make -j8 test-host SCOPE=core OFFLINE=1` → 299 binary(ies) run, exit 0；`make -j8 test-host-case HOST_TEST_BINARIES=test_bootinfo_abi OFFLINE=1` → 1 PASS；`make -j8 test-static CASE=syscall-boundary` → PASS；`make check-test-catalog` → `scan_tests: OK`；`make check-scenarios` → 519 scenarios valid。初始化仓库仅上述 2 个，外部包编译节点 0（未进入包构建），下载 0 B。
  - base 制镜（最终提交 `2df7476d`，`IMAGE_SET=base OFFLINE=1`，双架构均 EXIT=0）：两架构外部包全部 `cache:<digest>` 命中——x86 busybox `b85169431022`、lz4-dev/host `8954f7e4b0f0`/`577939bfe5b2`、zstd-dev/host `a445aed67b86`/`4da64f7ed536`、sqlite3/dev `de20dcc74b36`/`d636d1b9fa7c`、doomgeneric `ca32b2b8a6d6`、mbedtls-dev/host `de7f6529ff6c`/`283d88f9bbc3`；a64 busybox `8c48ea3efed4`、lz4-dev/host `7f03a13914c8`/`577939bfe5b2`、zstd-dev/host `01cad6157dd6`/`4da64f7ed536`、sqlite3/dev `cb00df4988cf`/`b70e56002631`、doomgeneric `f9d537ee51fb`、mbedtls-dev/host `a1c77abb9942`/`283d88f9bbc3`；compose 均为 `base: 6 package(s), 22 file(s), 108 link(s), 15 dir(s)`。两架构 `rootfs.manifest` 摘要分别保持 `c5452e6ee0155b6792e1161a42136fa91781acbf2cb4c3d1a6579c91ff9de484` 与 `f8dcb317db627cee71da3467b331311863a098632bea17c834a503239739d5fb`；`disk.img` 因 GPT/ESP 生成标识每次构建变化，不作为内容一致性依据。

## 实际命令与结果

- 当前 worktree（`ba1bf1bd` 后及最终 `2df7476d`）：
  - 最终提交单元测试：`test_pkg_plan.py` 12 OK、`test_pkg_release.py` 22 OK、`test_pkg_image.py` 12 OK、`test_pkg_sdk.py` 2 OK、`test_scope.py` 4 OK、`test_user_build.py` 8 OK、`test_select.py --validate` OK。
  - 合约测试：`PYTHONPATH=. python3 -m unittest qemutests.test_doom_runner qemutests.test_doom_build_contract` → 31 OK；`MbedTLSContractTests` 3 OK；`test_doom_engine_notice.py` 4 OK。
  - 双架构：`make -j8 PROFILE=<p> user`、`IMAGE_SET=compat image`、`IMAGE_SET=base image` 均 EXIT=0；`artifacts/user/{busybox,dropbear,sqlite3,dte}.elf` 与 materialized binary `cmp` 一致；强制 compat manifest 后 `make PROFILE=x86_64-clang IMAGE_SET=compat test-user-canary` PASS（compose 15 package(s), 202 file(s), 108 link(s), 37 dir(s)）。
  - `make -j8 test-host`（不显式传 `PROFILE`）→ EXIT=0：369 binary(ies) run、375 PASS 记录，附加 Python 检查通过。注：命令行传 `PROFILE=` 会经 `MAKEFLAGS` 泄漏到 `test_user_build.py` 夹具，非 9E 回归。
  - `make -j8 test-static` → 仅既有 `assertion-policy` 失败，其余 static audits（含 user-canary、gui-build-audit、archive-audit、kernel-layout 等）全部 PASS。
- 无 P 工作树全量源码回归（`2df7476d`）：
  - `make -j8 PROFILE=x86_64-clang lib` 与 `PROFILE=aarch64-clang lib` 均 rc=0。
  - `TMPDIR=/var/tmp make -j8 test-host` → rc=0：369 binary(ies) run, overall exit 0；375 条 PASS 记录；附加 Python 测试 `Ran 46 tests OK`、`Ran 8 tests OK`、`Ran 2 tests OK`、`Ran 12 tests OK`。默认 `/tmp` 下 `test_kernel_headers.py` 曾因当前终端环境的 `mavis-trash` 在 tmpfs 上同一秒多次回收同名 `headers` 目录发生目标名冲突而失败；改用支持 `gio trash` 唯一命名的 `/var/tmp` 后完整重复运行通过，属环境垫片行为而非代码回归。
  - `make -j8 test-static` → rc=2：日志显示 compat 镜像先成功合成（`compat: 15 package(s), 202 file(s), 108 link(s), 37 dir(s)`，tinycc/dropbear/dte/doomgeneric 均 `cache:` 命中），其余 18 项静态审计全部 PASS，仅 `assertion-policy` 失败。失败报告为 `qemutests/test_build_incremental.py:913` 与 `tools/pkg/v2.py:972` 的未豁免 `read_text()` 检查，属既有失败，本任务未修改。

## 发现并修复的问题

- 无 P 工作树中物化 `tinycc` 时，`materialize.py` 将包输出的运行边（`tinycc -> libc`）一并纳入计划；默认共享缓存没有 native `libc` 对象，导致已缓存的 `tinycc` 被误判为“需要构建”并因未设置 `PACKAGES_DIR` 拒绝。修复：
  - `tools/pkg/plan.py` 的 `resolve()` 增加 `follow_runtime` 覆盖项（默认仍为 true，不改变镜像解析语义）；
  - `tools/pkg/materialize.py` 以 `follow_runtime=False` 解析，并将 `override_changed`/`needs_build` 限定到该包自身输出；
  - `tools/tests/test_pkg_plan.py` 新增 `test_materialize_hit_ignores_missing_runtime_dependency`，覆盖缓存命中时运行依赖缺失仍可物化、以及默认解析会报告缺失对象的对照断言。
  - 修复提交：`2df7476d`。

## 已知既有失败与未完成项

- 既有失败：`make test-static` 的 `assertion-policy`（上述两处 `read_text()`）；`tools/tests/test_aarch64_uefi_images.py` 第 88 行陈旧断言；`make test-user-pie` 对动态用户 ELF（lspci/lsusb/monitor/wm 等）的静态审计拒绝。均非 9E 引入。
- 正式对象存储与 GitHub Actions 远端发布仍未实跑（`store.url=https://packages.os01.invalid/os01`，沿用任务 8 的既有阻塞）。
- 临时工作树 `/home/aagu/OS01/.worktrees/ospkg-v2-9e-src` 与 `/home/aagu/OS01/.worktrees/ospkg-v2-9e-clean` 保留供复核；任务 10（默认集合切换与发布验收）尚未开始。
