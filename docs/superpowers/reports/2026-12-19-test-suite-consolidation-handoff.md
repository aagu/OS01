# TEST-2 测试套件合并：交接文档（Handoff）

- **日期**：2026-12-19
- **Worktree**：`/home/aagu/OS01/.worktrees/test-2-consolidation`
- **分支**：`feat/test-2-consolidation`（距 `master` 共 **104** 个提交，`HEAD` = `08e576b7`，工作区干净）
- **Plan**：`docs/superpowers/plans/2026-12-19-test-suite-consolidation-implementation-plan.md`
- **进度报告**：`docs/superpowers/reports/2026-12-19-test-suite-consolidation-progress.md`（数据截至 `ac1522c3`，之后新增的 3 个套件见 §2）
- **状态**：**目标未全部达成，不得标记 GOAL_COMPLETE。**

## 1. 当前指标 vs. Plan 终态目标

| 指标 | 基线 | 当前 | Plan 终态目标 | 状态 |
| --- | ---: | ---: | --- | --- |
| `TEST_MANIFEST` 套件数 | 47 | **25** | 20–25 | 已达成 |
| 退役编译期故障宏（Denylist） | 0 | **36** | 全部单故障宏清零 | 部分（见 §3.1） |
| `console-scrape-legacy` 豁免 | 3 | **0** | 0 | 已达成 |
| `config/test-bridge.json` | 226 条 | 已删除 | 删除 | 已达成 |
| `config/test-catalog.json` 总条目 | 824 | **737** | — | — |
| `host` 目录条目 | 374 | **306**（302 个 `hosttests/cases/test_*.c`，含 41 个 `*_suite.c`） | 80–120 个二进制 | **未达成** |
| `hosttests/mk/*.mk` 行数 | 11,650 | **10,763** | `< 1,500` | **未达成（差距最大）** |
| 场景数 `config/test-scenarios.json` | 515 | **495** | `distinct_risk` 缺失 0 | 达成（缺失 0） |

## 2. 本阶段已完成（均已提交、`--shuffle=42` 通过）

Phase 1、Phase 2（除 §3.1）、Phase 3.2、Phase 4.1/4.4、Phase 5.1/5.2 已完成，细节见进度报告。本会话最后一段新增的聚合套件（进度报告尚未收录后 3 项）：

| Commit | 套件 | 合并 |
| --- | --- | --- |
| `1118edd2` … `1d038f05` | `sched_wait_futex` / `aarch64_pt` / `xhci` / `vfs_devfs` / `gui_widget` / `gui_integration` / `intr_standalone` / `vmm_standalone` | 26 → 8（已写入进度报告） |
| `7783f1d1` | `test_gfx_libgfx_suite`（72 例） | `gfx_client` + `gfx_primitives` |
| `c103db27` | `test_fb_state_suite`（33 例） | `fb_state` + `display_owner`（`fb_writers` **未并入**，原因见 §4） |
| `08e576b7` | `test_net_lwip_suite`（16 例） | `net_device` + `net_lwip` |

**最近一次全量验证**（`1d038f05` 时）：`make PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host` 306/306 PASS；`make test-harness` 90 模块中 3 个因陈旧引用失败，已在 `ac1522c3` 修复并单独复验通过。
**之后新增的 3 个套件（`7783f1d1`、`c103db27`、`08e576b7`）已在 `08e576b7` 上重跑全量 `make PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host`：303 个二进制全部 PASS、退出码 0（输出中的 `ERROR: kernel selftest ...` 是 `test_kernel_selftest_result.py` 的负向用例，属预期）。`make test-harness` 在这 3 个套件之后尚未重跑。**

## 3. 未实施完毕的内容

### 3.1 Phase 2.3：剩余 3 个跨层构建开关（未去宏化）

均仍存在于 `mk/project.mk`、`mk/components/test-qemu.mk`、`qemutests/suites.py`、`config/test-catalog.json`、`config/rootfs.mk` 等处：

| 开关 | 现状 | 难点 / 建议 |
| --- | --- | --- |
| `ARCH6_FSSTRESS_TEST` | 纯 rootfs/inittab 选择器（`config/rootfs.mk:5` 过滤用户程序），0 内核代码；被 `qemutests/test_arch6_fsstress.py` 锁定 | 可并入 `OS01_USERSPACE_TEST=1` + `inittab.testd` 的子选择；需同步改 `test_arch6_fsstress.py`、`test_boot_lifecycle.py:503-505`、`suites.py` |
| `CAPACITY_TEST` | 切换编译期 `-DOS01_NOFILE_CAPACITY=64`（`kernel/include/config/limits.h`、`hosttests/mk/fs.mk`），并含 `test_arch10_capacity` 夹具 | 需改为运行期/`KTEST_FAILPOINT` 可调上限或保留为文档化例外；改动同时波及 `test_arch10_capacity_runner.py`、`test_doom_build_contract.py:446` |
| `FB_RESOLUTION_TEST` | 决定 `/dev/fbtest` UAPI 头发布与 `mk/components/sysroot.mk:75-79` 缓存键 | 头文件发布需改为无条件或运行期开关；波及 `fb_resolution_profile_test.py`、`test_resolution_switcher.py:2112`、`hosttests/mk/display.mk` 的 `-DFB_RESOLUTION_TEST` |

**用户硬性约束**：迁移到 `KTEST_FAILPOINT()` 时，**同时删除宏定义与 `#ifdef` 回退，不得保留双轨**；并把退役宏加入 `qemutests/test_retired_build_flags.py`。若某开关决定保留，需在 plan/文档中显式记录例外理由，不能沉默跳过。

### 3.2 Phase 3 Task 3.1：E2E Runner 迁移至 `MachineSession` + `OS01EV v2` + `testd`

- Plan 的 Batch A/B/C（`systest*`、`network`、`phase-0`、`monitor`、`gfx`/`gui`/`resolution`/`terminal-present`、`aarch64_uefi_smp`/`aarch64_user_runtime`/`usb_*`/`doom_test`/`test_dynlibc_product` 等）**未做系统性迁移核对**。`console-scrape-legacy` 豁免虽为 0，但这只说明 AST 门禁不再报旧抓取，**不等于**所有 runner 已走 `MachineSession`。需逐个 runner 核对并在报告里列出证据。
- 注意 `make test-harness` 日志显示部分 runner 测试仍打印 `PASS:/FAIL: ... marker observed` 这类自由文本，需确认它们是被 mock 的测试输出还是真实 runner 路径。

### 3.3 Phase 3 Task 3.3：退役旧 runner 绑定的 `harness` 单测

- Plan 要求删除约 35–41 个与旧解析函数绑定的单测（`test_resolution_switcher.py`、`test_run_test_harness.py`、`test_aarch64_harness.py`、`test_gui_runner.py`、`test_terminal_present_runner.py` 等），并把有效参数拼装断言迁入 `test_machine_session.py`。
- **完全未做**：`make test-harness` 仍为 90 模块（本会话没有减少）。前提是 §3.2 先把旧解析函数删掉。

### 3.4 Phase 4 Task 4.5：宿主二进制聚合（306 → 80–120）+ `.mk` 瘦身（10,763 → `< 1,500`）

当前每个聚合只减少 1–5 个二进制，按此速度远不足。建议：

1. **批量化**：写脚本，对 `hosttests/mk/*.mk` 里「相同依赖对象列表」的目标自动聚类（本会话用的聚类脚本思路：展开 `\` 续行后按 `$(TEST_BLD)/test_X.elf: .o + deps` 分组）。
2. **瘦身核心**：`.mk` 体积的主因是每个测试手写 `.o`/`.elf`/`.PHONY` 三段样板。`mk/generated/test-link-rules.mk` 已有 `link:` 元数据驱动机制（见 `docs/testing/testing-policy.md`），应让更多测试用 `@os01-test` 的 `link:` 字段声明，删掉手写规则，这是达到 `< 1,500` 行的唯一现实路径。
3. 各 `.mk` 当前行数（建议优先级）：`sched.mk` 1869、`memory.mk` ~1500、`intr.mk` ~1100、`drivers.mk` ~1100、`libc.mk` 1077、`gui.mk` ~840、`fs.mk` ~800、`display.mk` ~500。
4. 已识别、尚未聚合的相同依赖簇：
   - `fs.mk`：`test_poll_requested` / `test_poll_waitqueue_handshake` / `test_poll_capacity` / `test_devfs_input_dispatch`（4 个；已确认符号冲突较多：`kmalloc`、`schedule`、`wait_queue_*`、`netconn_*` 等需 `static` 化/重命名）
   - `framework.mk`：`test_ldso_units` / `test_page_table_runner` / `test_bootinfo_abi`
   - `drivers.mk`：`test_block_device_ops` + `test_bcache`（需 `-Wl,--wrap=wait_queue_arm/sleep` 的取舍，链接选项不同，需小心）
   - `intr.mk`：`test_trace_symbols_empty` / `test_trace_symbols_missing`（`-D` 不同，保持分开）
   - 其余：`doom.mk`（`doom_input` + `doom_input_engine`，`__wrap_open/read/close` 重名）、`display.mk`（`gfx_file_lifecycle` + `gfx_device`，有 70 余个重名桩，成本高）、`terminal.mk`、`wm.mk`、`net.mk` 其余。
5. 聚合模板与坑（本会话反复遇到）：
   - 每个套件：新建 `hosttests/cases/test_<x>_suite.c`（头注释含 `@os01-test id/layer/subsystem/timing/tier/scenarios`），`TEST_FUNC` → `static void f(void)`，末尾 `HOST_CASE(HOSTTEST_SUITE_ID, name, setup, fn, NULL);` + `HOST_CASE_MAIN(HOSTTEST_SUITE_ID)`；删除旧 `.c` 与旧 `.mk` 规则；在 `config/test-scenarios.json` 用旧场景作模板合并为新场景（需 `component`、`behavior`、`assertions`、`failure_modes`、`primary`、`overlap_decision.distinct_risk` 等完整字段）；`make regen-test-catalog`。
   - 合并后必须用 `--shuffle=42` 跑一遍：**全局状态泄漏**是主要失败原因（需要在 setup 里重置，如 `fb_resolution_runtime_reset()`、`dev0_xmit_return_code = 0`、`s_check_active_register_lock` 之类）。
   - 同名静态函数/类型（如 `guard_probe_t`、`click_at`、`capture_region`）要加前缀。
   - 有的测试必须保持独立编译（例：`test_vmm_semantic_header` 不能带 `-include test_platform.h`；`test_fb_writers` 需要 `-I libc/include` 且依赖 `pthread_barrier`，用 `FB_STATE_HOST_CFLAGS` 编译会因缺 libc 头失败，所以没和 `fb_state` 合并）。
   - 改名/合并会连带影响 harness 测试里的硬编码引用（本会话已踩：`test_aarch64_harness.py` include 了 `test_aarch64_scratch_probe_logic.c`，`test_gfx_runner.py`、`test_os01_test_cli.py` 引用旧 suite 名）。**每次合并后 `grep -rn <旧名> qemutests tools mk config docs`**。

### 3.5 Phase 5 Task 5.3：终态文档同步与全量回归

- 同步 `docs/testing/testing-policy.md`、`docs/build/build.md`、`docs/roadmap.md`（`docs/` 只写现行内容，不写历史；`docs/archive/` 只读；`docs/superpowers/` 在文档清理时只读）。
- 更新进度报告（含 §2 的 3 个新套件与最终指标），并写 `docs/changelog.md`。
- 终态回归清单（全部需要新鲜输出作为证据）：
  ```
  make regen-test-catalog && make check-test-catalog && make check-scenarios
  make audit-test-overlap && make test-framework-contract
  python3 qemutests/assertion_policy_audit.py
  python3 qemutests/boot_boundary_audit.py
  make PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host
  make test-harness
  make test-qemu SUITE=phase-0          # x86_64 引导冒烟
  make OS01_SYSTEST=1 test-syscall      # 不得同时设 KERNEL_SELFTEST=1
  make KERNEL_SELFTEST=1 test-kernel-selftest
  双架构生产内核构建（x86_64-clang / aarch64-clang），确认 ktest_fault_active 调用点 0/0
  ```
- **本机无 `qemu-system-*`**：`make test-harness` 日志出现 `no-such-qemu`/`ProcessSession unavailable` 属于被 mock 的负面用例；但上面的 `test-qemu` / `test-syscall` / `test-kernel-selftest` 需要真实 QEMU，本会话**没有**在真机 QEMU 上复验这轮的 `TEST_MANIFEST` 合并（25 套件）在 CI/Nightly 中的实际行为，接手时需确认环境并补跑，或在报告里明确标注"未验证"。

## 4. 已知风险 / 未验证项

1. 新增的 3 个套件（`gfx_libgfx`、`fb_state`、`net_lwip`）已通过全量 `test-host`（303/303），但 `test-harness` 尚未复跑（需确认没有 harness 测试硬编码了 `test_gfx_client` / `test_gfx_primitives` / `test_fb_state` / `test_display_owner` / `test_net_device` / `test_net_lwip` 等旧名）。
2. `TEST_MANIFEST` 收敛（47→25）在真实 QEMU 下的整套回归**未跑**；只通过了解析期与 harness 单测。
3. `.github/workflows/ci.yml` 与 `config/test-ci-schedule.json` 当前 `check_ci_schedule` 通过，但没有核对合并后的套件在 PR/Nightly 的耗时预算。
4. 进度报告中 `host` 条目口径（306 ELF / 309 目录项）在后续合并后已变，最终需以 `config/test-catalog.json` 重算。
5. 各套件合并时有少量测试被改写以消除全局状态耦合（见 3.4 第 5 点）；这些改动只是 setup 重置，没有删除任何断言，但 review 时请重点看 `test_vfs_devfs_suite.c`、`test_net_lwip_suite.c`、`test_fb_state_suite.c`。

## 5. 建议的接手顺序

1. `git status` 确认干净 → 跑 `make test-harness`（`test-host` 已通过），重点 grep 旧测试名在 `qemutests/`、`tools/` 中的残留引用。
2. 决定 §3.1 三个开关的去留（建议先做 `ARCH6_FSSTRESS_TEST`，最简单），按用户约束一步删除宏。
3. 做 §3.4 的 `link:` 元数据化（最大收益），目标把 `.mk` 压到 `< 1,500` 行，同时继续聚合到 80–120 个二进制。
4. 做 §3.2 / §3.3（需先逐个 runner 核实）。
5. 做 §3.5：文档同步、changelog、终态全量回归，并只在所有指标有证据时才宣布完成。
