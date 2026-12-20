# 任务 10 验收报告：默认集合切换与发布验收

日期：2026-12-19（本地时区 2026-12-20）

## 提交与锁

- P（os01-packages，分支 `ospkg-v2`）：本任务无修改，HEAD `2c3949ffb587b43e27558cf462811754b700c611`。
- O（OS01，worktree `/home/aagu/OS01/.worktrees/ospkg-v2`，分支 `ospkg-v2`）：
  - 准备提交 `e5aa7393` `feat(ospkg): add image sets, set-scoped paths, budgets and CI coverage`：集合配置、inittab 模板、路径隔离、套件映射、预算门禁、CI 接入与契约测试；迁移期默认集合仍为 `compat`。
  - 切换提交：本报告所在提交，单独将默认集合切换为 `base`，加入默认集合断言，并更新 `docs/build/build.md`、`docs/ospkg/design-spec.md` 与本报告。
- 锁：`config/packages.lock` 中 `recipes_commit` 保持 `2c3949ffb587b43e27558cf462811754b700c611`，与 P HEAD 及候选清单一致。`base-files` 配方 revision 1→2，增加 `/etc/ospkg/repo.conf` 配置基线与文件条目；锁内两目标摘要已同步更新：
  - x86_64：digest `1af30e4d93195ed7ac4c8a9a07d8bc480ead73874ee002e637ccf942e3311dfa`，size `864`，fingerprint `fc0a092706970621da752e8bfa86cc62f42888b41153623924ada04ac0a37932`。
  - aarch64：digest `a011dbdf947abf08ee0eea1f7098c1a03d1209104f9ddbd2d1150364356c2c9f`，size `864`，fingerprint `1b633bf42ad9ac70ad77824b69f0432d8e9d0646e3df6971a61d8396f59d3f18`。

## 变更摘要

- 新增 `config/image-sets/test-{gui,monitor,driver}.json`（`allow_test_payload: true`）及 `config/inittab.{base,compat,desktop,dev,games,ssh,test-gui,test-monitor,test-driver,test-suite,test-no-init,test-ospkg-v2-preinstalled,test-ospkg-v2-uninstalled}`；每个集合选择 `config/inittab.<set>` 模板，v2 制镜器仅读取头部注释，实际 `/etc/inittab` 由选中包的 `startup` 声明生成。
- 路径隔离：默认集合（`base`）保持 `build/<profile>/image`；非默认集合位于 `build/<profile>/image/sets/<set>/`；variant 位于所属集合根下 `<variant>/`；项目根 `disk.img` 仅默认 profile + 默认集合为实体兼容副本，显式非默认集合的 `disk.img` 为 phony 别名，不覆盖默认集合产物。
- 套件映射：`gfx/gui/resolution/gui-desktop/terminal-wm/wm` → `test-gui`；`monitor` → `test-monitor`；`driver-model` → `test-driver`；`dynamic-smp-product` 及 aarch64 `MODE=user-runtime USER_RUNTIME_CASE=fp|map-shared|dynamic-smp-product` → `test-suite`；显式 `IMAGE_SET` 优先。子 make 传递 `IMAGE_SET_DEFAULT`，`qemutests/driver_model_matrix.py` 缺省回退同步为 `base`。
- 预算：新增 `config/image-budget.json` 与 `tools/pkg/image_budget.py`；`check-image-budget` 校验已用块、已用字节、文件数、inode、最大事务预留量不超过上限且相对 `compat` 下降，并校验剩余空间满足最大事务预留。
- CI：`.github/workflows/ci.yml` 的 harness job 运行 `python3 tools/tests/test_pkg_image.py`；x86_64 与 aarch64 checks 显式构建 10 个集合（`base compat desktop ssh dev games test-suite test-gui test-monitor test-driver`），并运行 `IMAGE_SET=base check-image-budget`。
- 工具缺省值：`tools/pkg/native.py` 与 `tools/pkg/compose.py` 的 `--set` 缺省值同步为 `base`；`.github/workflows/packages.yml` 保留显式的 `image_set` 输入（缺省 `compat`）以便受信发布任务生成覆盖兼容集合的完整快照。

## 默认集合断言与切换证据

- 旧默认 `compat` 下的红测命令：
  ```bash
  python3 tools/tests/test_pkg_image.py ImageSetContractTests.test_default_image_set_is_base_without_optional_payloads
  ```
  结果：`RC=1`，两个架构子测试均报 `AssertionError: 'compat' != 'base'`（日志 `/var/tmp/t10d-default-red.log`）。该断言同时检查默认闭包不含 SSH、桌面、SDK、游戏、测试可选载荷，并保留 `base-files/init/libc/busybox/ospkg/fand`。
- 切换后：
  ```bash
  python3 tools/tests/test_pkg_image.py
  ```
  结果：`Ran 21 tests ... OK`。
  `make PROFILE=x86_64-clang print-image-set` 与 `PROFILE=aarch64-clang` 均返回 `image_set=base`、`image_set_default=base`、`image_set_root=build/<profile>/image`、`disk_img=build/<profile>/image/disk.img`。
- 套件路径抽检：`SUITE=gfx` → `image/sets/test-gui/disk.img`；`SUITE=monitor` → `image/sets/test-monitor/disk.img`；`SUITE=driver-model` → `image/sets/test-driver/disk.img`；aarch64 `MODE=user-runtime USER_RUNTIME_CASE=fp` → `image/sets/test-suite/disk.img`；`IMAGE_SET=compat` → `image/sets/compat/disk.img`。
- 根兼容副本：`make PROFILE=x86_64-clang disk.img` 生成根 `disk.img`，与 `build/x86_64-clang/image/disk.img` 相同（sha256 `26e7f30f9fb8ecf2fa3e2f4307738b130209b70fbbf313be66bf38456599e994`）；随后执行 `make PROFILE=x86_64-clang IMAGE_SET=desktop disk.img`，根 `disk.img` 哈希不变（`ROOT_DISK_BASE_DEFAULT_OK`）。
- 路径隔离与 staging 失效测试：`ImageSetContractTests` 验证不同集合不共享 `disk_img`/可写测试盘路径、variant 留在集合根下，以及清单变化时旧 staging 被拒绝（`stale`）而不被篡改；`ImageBudgetCheckTests` 验证预算门禁拒绝超限、非下降与事务空间不足。

## 双架构真实 QEMU 验收（任务 10B，已在准备提交前完成）

验收脚本：`/tmp/t10_qemu_check.py`，日志与运行目录保存在 `/var/tmp/t10-*`，生产产物在安装验收后已恢复。

| 阶段 | x86_64 结果 | aarch64 结果 | 证据要点 |
| --- | --- | --- | --- |
| base | PASS（`/var/tmp/t10-base-x86.log`） | PASS（`/var/tmp/t10-base-a64.log`） | PID 1（串口 `init: running as PID 1` 与 `/proc/1/status` `Name:\tinit`/`Pid:\t1`）；`/bin/busybox ash` 与 busybox 链接；最小包集合 `{base-files,init,libc,busybox,ospkg,fand}`；可选载荷二进制不存在；aarch64 的 inittab 含 `fand:once:/bin/fand`、串口 `init: untracked child pid ... exited, status=0` 且 `/bin/fand --dry-run --oneshot` 通过；x86 inittab 无 fand 启动项 |
| desktop | PASS（`/var/tmp/t10-desktop-x86.log`） | PASS（`/var/tmp/t10-desktop-a64.log`） | inittab 含 `tty1:respawn:/bin/terminal`，串口 `init: started pid ... '/bin/terminal' (respawn)`；desktop/libgui 载荷与壁纸存在；无 dropbear/tinycc/games/tests；`-display none` 下 terminal 回退到串口 ash，PID 1 与 `busybox ash` 正常 |
| ssh | PASS（`/var/tmp/t10-ssh-x86.log`） | PASS（`/var/tmp/t10-ssh-a64.log`） | 离线镜像含 dropbear 与 `sshd:once:/bin/dropbear -R -F`，镜像内无凭据；mkdisk 生成临时实例盘注入 `/root/.ssh/authorized_keys`；QEMU hostfwd SSH（ed25519）登录成功，验证远程 shell、PID 1 与运行时 `/etc/dropbear/dropbear_ed25519_host_key` |
| install | PASS（`/var/tmp/t10-install-x86.log`） | PASS（`/var/tmp/t10-install-a64.log`） | 备份生产 base 目录、`ospkg.elf` 与 `user/ospkg` 后删除 `ospkg` 构建产物，以 `OSPKG_TRUST_JSON=config/ospkg/trust-test.json` 重建 test-trust base 镜像；启动后注入本地 HTTP `repo.conf`（`url=http://10.0.2.2:<port>`、`channel=stable`），在 DHCP 就绪后重试 `ospkg update` 成功（签名索引 7 packages，snapshot `e2e-2026-12-19-a`），`ospkg install sqlite3`（3.55.0）完成查询、`owner`/`files` 查询，`ospkg verify` 仅报告 `modified-config\tbase-files\t/etc/ospkg/repo.conf`，无 `txn.log`，ext2 fsck 通过；`finally` 恢复生产 base/ospkg 产物并校验哈希 |

关键串口证据位于 `/var/tmp/t10-run/<arch>/<phase>-*/<phase>-boot/stdout.log`，例如安装验收中两架构均出现 `ospkg: updated signed index (7 packages for <arch>, snapshot e2e-2026-12-19-a)`、`ospkg: installed sqlite3 (3.55.0)` 与 `modified-config\tbase-files\t/etc/ospkg/repo.conf`；base 验收中两架构均有 `init: started pid ...: '/bin/busybox ash' (respawn)`，aarch64 另有 `fand:once:/bin/fand`。

## 实测存储预算（同平台/ext2 4K 块、32768 块与 32768 inode）

测量值与上限均写入 `config/image-budget.json`；两架构均执行：

```bash
make --no-print-directory PROFILE=x86_64-clang IMAGE_SET=base check-image-budget
make --no-print-directory PROFILE=aarch64-clang IMAGE_SET=base check-image-budget
```

结果：两架构均输出 `[image-budget] <profile> IMAGE_SET=base within budget`。

| Profile | 指标 | compat | base | 变化 |
| --- | --- | ---: | ---: | --- |
| x86_64-clang | used_blocks | 3185 | 1481 | -1704 |
| x86_64-clang | used_bytes | 13,045,760 | 6,066,176 | -6,979,584 |
| x86_64-clang | files | 203 | 23 | -180 |
| x86_64-clang | inodes_used | 360 | 158 | -202 |
| x86_64-clang | max_txn_reserve_bytes | 1,834,912 | 755,128 | -1,079,784 |
| x86_64-clang | free_bytes | 121,171,968 | 128,151,552 | +6,979,584 |
| x86_64-clang | largest_package | sqlite3 (1,769,376 B) | ospkg (689,592 B) | — |
| aarch64-clang | used_blocks | 3202 | 1486 | -1716 |
| aarch64-clang | used_bytes | 13,115,392 | 6,086,656 | -7,028,736 |
| aarch64-clang | files | 202 | 23 | -179 |
| aarch64-clang | inodes_used | 359 | 158 | -201 |
| aarch64-clang | max_txn_reserve_bytes | 1,812,168 | 667,232 | -1,144,936 |
| aarch64-clang | free_bytes | 121,102,336 | 128,131,072 | +7,028,736 |
| aarch64-clang | largest_package | sqlite3 (1,746,632 B) | ospkg (601,696 B) | — |

预算上限取 `base` 实测值，`require_reduction_vs: compat`，`min_free_bytes_for_txn` 取对应架构 `base` 的最大事务预留量；安装验收已证明 `base` 可完成 `sqlite3` 按需安装事务。

## 切换前完整回归与双架构 CI 等价验证

- 切换前回归（O 工作树，日志 `/var/tmp/t10c-reg-*.log`、状态 `/var/tmp/t10c-reg-status.log`）：
  - `make -j8 lib` → `LIB_EXIT=0`。
  - `TMPDIR=/var/tmp make -j8 test-host` → `HOST_EXIT=0`，`[run_hosttests] 369 binary(ies) run, overall exit 0`。
  - `make -j8 test-static` → `STATIC_EXIT=2`，仅既有 `assertion-policy` 失败（`qemutests/test_build_incremental.py:913` 与 `tools/pkg/v2.py:972` 的未豁免 `read_text()`；基线任务 1/9E 已记录）；其余 static audits（`runtime-audit`、`stack-canary-audit`、`validate-kernel`、`syscall-boundary`、`kernel-layout`、`user-canary`、`gui-build-audit`、`archive-audit` 等）全部 PASS。
  - `make test-qemu SUITE=phase-0` → `PHASE0_EXIT=0`，`PASS: Kernel booted, boot markers verified, shell prompt appeared`。
  - `make OS01_SYSTEST=1 test-syscall` → `SYSCALL_EXIT=0`，`PASS: all 183 syscall tests passed`（本命令未与 `KERNEL_SELFTEST=1` 同时设置）。
  - `make KERNEL_SELFTEST=1 test-kernel-selftest` → `SELFTEST_EXIT=0`，`PASS: kernel selftest completed (MachineSession + @OS01EV v=2)`。
- 任务 7 E2E（切换前，日志 `/var/tmp/t10c-e2e.log`）：
  - `make OS01_SYSTEST=1 PROFILE=x86_64-clang OFFLINE=1 test-ospkg-v2` → `ALL CASES PASSED (x86_64)`，9 个用例（functional_preinstalled、functional_uninstalled、backup_post_swap、commit_mid、db_published、rollback_mid、corrupted_backup、signed_channel_update_install、signed_testing_rollback），`X86_E2E_EXIT=0`。
  - `make OS01_SYSTEST=1 PROFILE=aarch64-clang OFFLINE=1 test-ospkg-v2` → `ALL CASES PASSED (aarch64)`，同样 9 个用例，`A64_E2E_EXIT=0`。
- 切换后双架构 10 集合构建与预算（日志 `/var/tmp/t10d-postswitch.log`）：x86_64-clang 与 aarch64-clang 各 10 个集合均 `BUILD_EXIT=0`；两架构 `BUDGET_EXIT=0`；默认 `make test-qemu SUITE=phase-0` 在 `base` 默认镜像上 `PHASE0_BASE_EXIT=0`，串口显示 PID 1 启动 `/bin/busybox ash` 并出现 shell 提示符。
- 契约与目录检查（切换前后均通过）：`python3 tools/tests/test_pkg_image.py`（21 tests）、`python3 tools/tests/test_pkg_plan.py`（12 tests）、`make check-test-catalog`、`make check-scenarios`、`python3 tools/tests/check_ci_schedule.py`、`python3 qemutests/test_ci_schedule_check.py`、`python3 qemutests/test_gfx_runner.py`、`python3 qemutests/test_make_qemu_failure.py`、`python3 qemutests/test_driver_model_matrix.py`（26 tests）。

## 本批实际下载量、初始化仓库、编译节点与命中原因

- 实际下载量：0 B。全部镜像/快照构建使用 `OFFLINE=1`，源码、P 候选产物、固件与既有共享缓存复用本地文件；安装验收使用本机临时 HTTP 服务与本地签名快照，无外网对象存储访问。
- 初始化仓库：0 个。O worktree 与 P 检出均已存在，P 未修改（HEAD 仍为 `2c3949ffb587b43e27558cf462811754b700c611`），无新增子模块或克隆。
- 编译节点：
  - P 外部包源码/包构建 0 个；所有外部输出均命中缓存（`[pkg-materialize] ...=cache:<digest>`，如 busybox `cache:b85169431022`、sqlite3 `cache:de20dcc74b36`、dropbear `cache:1343212c8c7b`、tinycc `cache:d6ed83e4666c`、dte `cache:eca33746f338`、mbedtls `cache:de7f6529ff6c`、lz4 `cache:8954f7e4b0f0`、zstd `cache:a445aed67b86`、doomgeneric `cache:ca32b2b8a6d6` 等），原因：锁内配方/输入/SDK 摘要未变。
  - O 原生包 `base-files` revision 2（新增 `/etc/ospkg/repo.conf`）更新输出摘要并重制；`[mk_pkg_repo]` 为两架构各 10 集合生成 v2 快照元数据（每架构 6/15/8/7/7/8/8/10/10/8 个包，base 与 compat 等集合的 `[compose]` 合成使用对应集合根）；P 外部包物化阶段均为 `cache:` 命中。
  - O 侧用户态在首次 post-switch base 构建中重编 `doom_os01.c`、`doom_video.c`、`doom_input.c`、`doom_runtime.c` 各 4 个对象并链接 `doom.elf`（x86_64 1 次、aarch64 1 次，另有既有 user 构建链接步骤）；其余 kernel/user/sysroot staging 输出显示 `content unchanged` 并跳过。
  - 按需安装验收中，为隔离 `OSPKG_TRUST_JSON=config/ospkg/trust-test.json` 对两架构分别删除并重建 `build/<profile>/user/ospkg` 与 `ospkg.elf`，验收结束后备份的生产产物已恢复并校验哈希（日志确认 `production base image and ospkg artifacts restored`）。

## 失败与未验证项

- 既有基线失败（与任务 10 改动无关，本任务未修改）：
  - `make test-static` 的 `assertion-policy`（`qemutests/test_build_incremental.py:913` 与 `tools/pkg/v2.py:972` 的 `read_text()` 未豁免）。
  - 历史记录中的 `tools/tests/test_aarch64_uefi_images.py:88` 陈旧断言与 `make test-user-pie` 对动态用户 ELF 的静态审计拒绝本任务未重跑或修改。
- 未实跑项：
  - 真实对象存储发布/下载与 GitHub Actions 未执行（当前 `store.url=https://packages.os01.invalid/os01`，无凭据与真实 runner）；本地签名快照、test-trust 安装与双架构 CI 等价构建/预算均已完成。
  - 安装验收中首次网络访问在 DHCP 就绪前可能返回 `failed to fetch signed channel pointer`，脚本按最多 20 次、每次 1 秒重试直到 `ospkg update` 成功；报告不将首次失败记为数据面成功，也不将其当作镜像缺陷。

## 回退

- 首先将默认集合恢复为 `compat`（`mk/project.mk`、`mk/components/image.mk`、`mk/components/packages.mk` 及 `qemutests/driver_model_matrix.py`/工具 CLI 缺省值同步恢复，或直接 `git revert` 本切换提交），并保留已验证的 `config/image-sets/compat.json`、`config/inittab.compat` 与对应签名快照/锁；回退不删除用户数据、既有镜像与测试盘。
- 若需保留 `base` 默认但隔离问题集合，可显式 `IMAGE_SET=compat` 或对应 `desktop`/`ssh`/`dev`/`games`/`test-*` 构建，集合路径互不覆盖。
