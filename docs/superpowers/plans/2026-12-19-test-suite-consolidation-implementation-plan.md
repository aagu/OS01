# OS01 测试体系终态收敛实施计划（TEST-2）

**日期**：2026-12-19

**对应设计规范**：`2026-12-19-test-suite-consolidation-end-state-design.md`

**基线提交**：`591764f`

## 0. 实施原则与前置基线冻结

1. **零断言损失不变量**：任何 `hosttests` 合并或 `qemutests` 收敛前，先记录当前断言总数与覆盖场景清单；合并后断言总数不得低于基线，所有变更必须同步通过 `make check-scenarios`。

2. **小步可回滚提交与中间态绿灯**：每个 Task 独立成一个可验证、可单独回滚的提交或 PR；禁止在一个提交内同时做“底层基础设施改造 + 大规模用例迁移”，且每个中间态提交必须保证 `make test-harness`、`make check-scenarios` 与 `make check-test-catalog` 全绿。

3. **双架构与生产零副作用门禁**：每个涉及内核或构建系统的 Phase 结束后，必须同时验证 `PROFILE=x86_64-clang` 与 `PROFILE=aarch64-clang` 生产镜像构建，且通过 `llvm-nm` 确认生产内核正式产物（`build/<profile>/artifacts/kernel.elf`）对 `ktest_fault_active` / `ktest_config_init` 零业务引用、通过 `boot_boundary_audit.py` 确认 `boot/uefi/` 零 `kernel/` 头文件依赖。

4. **前置基线快照（启动 Phase 1 前执行并归档）**：

   ```
   make print-host-test-inventory | wc -l          # 预期 371
   wc -l hosttests/mk/*.mk | tail -n 1             # 预期 11599
   make check-scenarios                            # 预期 exit 0
   make check-test-catalog                         # 预期 exit 0（--check-drift）
   python3 qemutests/assertion_policy_audit.py     # 记录当前基线
   make test-harness                               # 预期全绿
   make test-framework-contract                    # 预期负向契约全绿
   
   ```

## Phase 1：基础设施解锁与门禁修补（零破坏性前置）

> **目标**：补齐 `TEST-1` 落地后的 4 个基础设施缺口，暂不删除任何现有用例或宏，保证现有全部门禁 100% 绿灯。

### Task 1.1：两阶段 `ktest_config_init_early()` + AArch64 `boot_ext` 可选 TLV 透传

* **涉及文件**：

  * `shared/include/arch/aarch64/boot_ext.h`（新增可选 TLV 类型，8 字节对齐，最大负载 256B，`flags = 0` 非 `BOOT_EXT_FLAG_REQUIRED`）

  * `boot/uefi/`（在 `ExitBootServices` 前从 FDT `qemu,fw-cfg-mmio` 或 `LoadOptions` 读取 `opt/os01/test` 写入该可选 TLV；不引入任何 `kernel/` 头文件）

  * `kernel/include/selftest/ktest.h`、`kernel/selftest/ktest_config.c`（新增 `ktest_config_init_early(const void *bootctx)`，扩展 `ktest_config_parse()` 支持 `ktest.case=` 与 `ktest.param=`）

  * `kernel/core/main.c`（在 `arch_early_init(bootctx)` 后、`arch_boot_memory(bootctx)` 前调用 `ktest_config_init_early(bootctx)`；L104 的 `ktest_config_init()` 保留为幂等 Stage 2 兜底）

  * `hosttests/cases/test_ktest_config.c`、`hosttests/cases/test_boot_contract_sequence.c`（补充 `ktest.case=`、`ktest.param=`、Stage 1/2 幂等与 stub 更新）

  * `docs/superpowers/specs/2026-12-18-test-framework-v2-observability-design.md`（对残留 `opt/os01.test` 补充规范键名为 `opt/os01/test` 的统一注释）

* **验收命令**：

  ```
  make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_ktest_config test_boot_contract_sequence"
  python3 qemutests/boot_boundary_audit.py
  make PROFILE=x86_64-clang image && make PROFILE=aarch64-clang image
  
  ```

### Task 1.2：`.ktest_cases` 链接器段统一调度器落地

* **涉及文件**：

  * `kernel/include/selftest/ktest.h`（扩展 `struct ktest_case` 增加 `enum ktest_phase phase` 与 `uint32_t flags`；提供向后兼容的 `KTEST_CASE_EX` 或统一升级 `KTEST_CASE` 宏）

  * `kernel/selftest/ktest_runner.c`（新增：遍历 `__ktest_cases_start`..`__ktest_cases_end`，实现 `ktest_run_phase()`、`ktest.suite=`/`ktest.case=` 过滤、`KTEST_FLAG_DESTRUCTIVE` 保护及 `OS01EV v2` `CASE_START`/`CASE_END` 上报）

  * `kernel/selftest/selftest.c`（在对应阶段挂接 `ktest_run_phase()`，并迁移 1–2 个无风险示例自测验证双架构链接器段回收与执行）

  * `hosttests/cases/test_ktest_config.c`（增加 `ktest_runner` 过滤逻辑宿主单测）

* **验收命令**：

  ```
  make PROFILE=x86_64-clang test-kernel-selftest
  make PROFILE=aarch64-clang test-aarch64 MODE=smp
  
  ```

### Task 1.3：统一用户态测试镜像开关 `OS01_USERSPACE_TEST=1`

* **涉及文件**：

  * `Makefile`、`mk/project.mk`（新增单一正交开关 `OS01_USERSPACE_TEST=1` -> `IMAGE_VARIANT := userspace-test`、`USER_VARIANT := userspace-test`、`INITTAB_FILE := config/inittab.testd`，同时打包 `user/testd` + `systest` + `nettest`，与旧 `OS01_SYSTEST`/`OS01_NETTEST`/`OS01_TESTD` 互斥校验防止空格目录名）

  * `config/inittab.testd`（如尚未独立则新增，保证非交互启动 `testd` 按 `/etc/test.plan` 分发）

  * `qemutests/test_build_flag_names.py`（验证新开关合法）

* **验收命令**：

  ```
  make PROFILE=x86_64-clang OS01_USERSPACE_TEST=1 image
  make PROFILE=aarch64-clang OS01_USERSPACE_TEST=1 image
  
  ```

### Task 1.4：激活 `no-freeform-console-scrape` 门禁并登记存量临时豁免

* **涉及文件**：

  * `qemutests/assertion_policy_audit.py`（将 L479-496 的 `find_console_scrape_hits()` 移入主逻辑并接入 `run_audit()` / `main()`，支持读取 `console-scrape-legacy` 临时豁免）

  * `config/assertion-exemptions.json`（保留现有 4 条 `structural-invariant` 豁免不动，按独立类型 `console-scrape-legacy` 为尚未迁移到 `MachineSession` 的存量旧 runner 登记带迁移追踪标签的临时豁免，两者按类型隔离互不冲突，且严禁新增 runner 绕过）

  * `docs/testing/testing-policy.md`（修正 L139 处 `structural-invariant` 豁免条数为 4 条，补充 `console-scrape-legacy` 烧毁规则）

  * `qemutests/test_assertion_policy_audit.py`（补充 `find_console_scrape_hits()` 拦截与豁免单测）

* **验收命令**：

  ```
  python3 qemutests/assertion_policy_audit.py
  python3 -m unittest qemutests/test_assertion_policy_audit.py
  
  ```

## Phase 2：内核故障点去宏化与首批 QEMU 矩阵合并

> **目标**：用 `KTEST_FAILPOINT()` + `fw_cfg` + `.ktest_cases` 消除全部单故障编译宏，实现 `TEST_SELFTEST_IMAGE` 单次构建覆盖双架构故障矩阵。

### Task 2.1：`aarch64-m1-*` 5 变体去宏化与 `aarch64-m1-matrix` 合并

* **实施步骤**：

  1. 先以 `aarch64-m1-ram` 为金丝雀验证 Stage 1 `boot_ext` TLV -> `KTEST_FAILPOINT("aarch64.m1.ram")` 全链路；

  2. 将 `kernel/arch/aarch64/memory/boot_direct_map.c`（`AARCH64_M1_TABLE_EXHAUST`）、`page_table_selftest.c` / `ram.c`（`AARCH64_M1_SPARSE`）、`smp/smp.c`（`AARCH64_M1_AP_BAD_ROOT`）及 `arena_exhaust` 的 `#ifdef` 替换为 `KTEST_FAILPOINT("aarch64.m1.*")`；

  3. 同步更新 `mk/components/test-aarch64.mk:485-487` 的 `MODE` 白名单加入 `m1-matrix`，在 `qemutests/suites.py` 中将 5 条 `aarch64-m1-*` 收敛为 1 条 `aarch64-m1-matrix`（单次构建 `KERNEL_SELFTEST=1` 镜像，经 `MachineSession` 传 5 组 `fw_cfg` 循环启动）；

  4. 清理 `mk/profiles/aarch64-clang.mk:329-339` 中的 `AARCH64_M1_TEST` 分支。

* **验收命令**：

  ```
  make PROFILE=aarch64-clang test-aarch64 MODE=m1-matrix
  make PROFILE=aarch64-clang image
  llvm-nm build/aarch64-clang/artifacts/kernel.elf | grep -c ktest_fault_active   # 生产镜像预期 0
  
  ```

### Task 2.2：`boot-*` 五套件负向故障矩阵与 `DRIVER_MODEL_FAULT` 去宏化

* **涉及文件**：

  * `kernel/selftest/boot_failure_fixture.c`、`boot_contract_fixture.c`、`boot_irq_time_fixture.c`、`boot_services_fixture.c`、`kernel/device/test_fault.c`（将 `BOOT_FAILURE_CASE`、`BOOT_CONTRACT_TEST`、`BOOT_SERVICES_TEST`、`X86_BOOT_IRQ_TIME_TEST`、`X86_SMP_BOOT_TEST`、`DRIVER_MODEL_FAULT` 替换为 `KTEST_FAILPOINT("boot.*")` / `KTEST_FAILPOINT("driver_model.*")`）

  * `mk/project.mk:60-66, 96-141`（移除上述 6 组独立变体镜像定义，并同步清理 `mk/project.mk:116` 中与其他变体的互斥检查）

  * `qemutests/boot_failure.py`、`boot_contract.py`、`suites.py`（合并 `boot-contract`、`boot-failure`、`boot-irq-time`、`boot-lifecycle`、`boot-services` 为参数化套件 `boot-x86`，支持 `--subsuite=`，接入 `MachineSession`）

* **验收命令**：

  ```
  make PROFILE=x86_64-clang test-qemu SUITE=boot-x86
  make PROFILE=x86_64-clang test-qemu SUITE=driver-model
  
  ```

### Task 2.3：剩余内核/显示/压测单故障宏全面去宏化（同步更新 CI）

* **涉及改动**：

  * **AArch64 调度与异常**：将 `AARCH64_SCHED_TEST`、`AARCH64_AP_SCHED_TEST`、`AARCH64_SCHED_TICK_TEST`、`AARCH64_SMP_TEST_NO_ACK_CPU`、`AARCH64_SYNC_FAULT_TEST`、`AARCH64_SERROR_TEST` 迁入 `.ktest_cases` + `KTEST_FAILPOINT("aarch64.*")`，清理 `mk/components/test-aarch64.mk` 互斥门禁矩阵（保留现有 `MODE=sched` 等入口，套件合并放在 Phase 3 Task 3.2）。

  * **显示与终端**：将 `FB_RESOLUTION_TEST=1` 迁入 `KTEST_FAILPOINT("fb.resolution.*")`，同步移除 `mk/components/sysroot.mk:75-79` 对 `FB_RESOLUTION_TEST` 的缓存键拼接；将 `TERM_PRESENT_TEST=1` 改为 `testd` 计划参数。

  * **容量与压测**：将 `CAPACITY_TEST=1`、`ARCH6_FSSTRESS_TEST=1` 迁入 `.ktest_cases` + `ktest.suite=`/`ktest.param=`，同步清理 `Makefile:28-33` 对 `INITTAB_FILE` 的覆写分支与 `mk/project.mk:143+` 变量定义，复用 `TEST_SELFTEST_IMAGE`。

  * **x86 中断 `--wrap` 探针**：将 `opt/os01/intr-wrap-case` 统一并入 `opt/os01/test`（`ktest.fault=x86.intr.*`），4 个 `X86_INTR_FAULT_TEST_*` 宏收敛为单一 `INTR_WRAP_TEST=1`。

  * **CI 同步更新（防 `test_build_flag_names.py` 报错）**：同步修改 `.github/workflows/ci.yml:477-479`，移除已去宏化的 `FB_RESOLUTION_TEST=1`、`CAPACITY_TEST=1`、`ARCH6_FSSTRESS_TEST=1` 命令行参数。

* **验收命令（使用当前存在的既有套件名，不提前引用 Phase 3 新套件名）**：

  ```
  make PROFILE=x86_64-clang test-qemu SUITE=resolution
  make PROFILE=x86_64-clang test-qemu SUITE=arch10-capacity
  make PROFILE=aarch64-clang test-aarch64 MODE=sched
  python3 -m unittest qemutests/test_build_flag_names.py
  
  ```

### Task 2.4：修复 `test_build_flag_names.py` 源表并建立退役宏 Denylist 负向门禁

* **涉及文件**：

  * `qemutests/test_build_flag_names.py`（将 L64-70 的 `_suite_entrypoints()` 从空转的 `config/test-bridge.json` 切至 `config/test-catalog.json` / `qemutests/suites.py`，使其真正校验全量 suite 入口参数）

  * `qemutests/test_retired_build_flags.py`（新增：扫描 `Makefile`、`mk/**/*.mk`、`kernel/**`、`qemutests/suites.py` 与 `.github/workflows/ci.yml`，禁止已退役的单故障编译宏回流；若 `Makefile` 保留 1 个周期的友好报错提示区，将其限定在显式 `# BEGIN/END RETIRED_FLAGS_GUARD` 注释块内，确保 `test_retired_build_flags.py` 跳过该提示块且不影响 `test_build_flag_names.py` 的 `IDENT_RE` 校验）

* **验收命令**：

  ```
  python3 -m unittest qemutests/test_build_flag_names.py qemutests/test_retired_build_flags.py
  make PROFILE=x86_64-clang image && llvm-nm build/x86_64-clang/artifacts/kernel.elf | grep -c ktest_fault_active
  
  ```

## Phase 3：`qemutests` 全量收敛到 `MachineSession` + 套件合并 + 旧 `harness` 单测退役

> **目标**：完成剩余 \~35 个 E2E runner 迁移，将 `TEST_MANIFEST` 收敛至 20–25 条，退役约 35–41 个旧 runner 单测，`no-freeform-console-scrape` 达到全量零豁免。

### Task 3.1：分批迁移剩余 E2E Runner 至 `MachineSession` + `OS01EV v2` + `testd`

* **迁移批次（按耦合度由低到高）**：

  * **Batch A（用户态与基础生命周期）**：`systest`、`systest-repeat`、`x86_64_systest_repeat`、`network`、`phase-0`、`phase-0.init-pid1`、`inittab-phase`、`init-backoff`、`monitor` -> 切至 `OS01_USERSPACE_TEST=1` + `MachineSession`。

  * **Batch B（图形、显示与终端）**：`gfx`、`gui`、`resolution`、`resolution-fault`、`terminal-present`、`test_display_owner_e2e` -> 统一到 `MachineSession` + `OS01EV v2` 帧断言。

  * **Batch C（AArch64 平台与 USB/其他）**：`aarch64_uefi_smp.py`、`aarch64_user_runtime.py`、`aarch64_boot_logo.py`、`aarch64_lma_layout.py`、`aarch64_serror.py`、`usb_boot.py`、`usb_hid.py`、`doom_test.py`、`test_dynlibc_product.py`。

* **同步清理**：每完成一个 runner，立即移除其在 `config/assertion-exemptions.json` 中的 `console-scrape-legacy` 条目，并删除 `qemutests/run_test.py` / `aarch64_uefi_smp.py` 中对应的旧串口抓取分支。

### Task 3.2：合并 `TEST_MANIFEST` 套件至 20–25 条

* **涉及文件**：`qemutests/suites.py`、`mk/components/run.mk`、`mk/components/test-aarch64.mk`（同步更新 L485-487 `MODE` 白名单，新增 `sched-matrix` 与 `platform-matrix`）、`.github/workflows/ci.yml`、`config/test-scenarios.json`

* **合并映射**：

  * `init-lifecycle`（吸收 `phase-0`、`phase-0.init-pid1`、`inittab-phase`、`init-backoff`）

  * `gui-display`（吸收 `gfx`、`gui`、`gui-desktop`、`resolution`、`resolution-fault`）

  * `terminal-wm`（吸收 `terminal-present`）

  * `userspace-systest`（吸收 `systest`、`systest-repeat`、`x86_64_systest_repeat`、`network`；保留 `make test-syscall` 顶层兼容别名）

  * `aarch64-sched-matrix`（吸收 5 条 `aarch64-sched*`）与 `aarch64-platform-matrix`（吸收 `aarch64-no-ack`、`aarch64-sync-fault`、`aarch64-serror`、`aarch64-gic-spi`、`aarch64-m3-probe`）

* **同步更新**：`config/test-scenarios.json` 中受影响场景同步更新 `primary.selector` 或登记 `overlap_decision: merge`。

### Task 3.3：退役旧 runner 绑定 `harness` 单测并清空 `console-scrape-legacy` 豁免

* **操作准则**：先确认旧 runner 解析函数已彻底删除，再删除对应绑定单测（如 `test_resolution_switcher.py`、`test_run_test_harness.py`、`test_aarch64_harness.py`、`test_gui_runner.py`、`test_terminal_present_runner.py` 等约 35–41 个），并将仍有效的参数拼装断言迁入 `test_machine_session.py`。

* **严格保留**：约 49 个构建契约、场景目录、断言策略、符号表/链接器边界与公共 harness 单测保留并按主题整理。

* **验收命令**：

  ```
  make regen-test-catalog && make check-test-catalog && make check-scenarios
  python3 qemutests/assertion_policy_audit.py     # console-scrape 豁免数必须为 0
  make test-harness
  
  ```

## Phase 4：`hosttests` 声明式收敛、退役 `test-bridge.json` 与零断言损失二进制合并

> **目标**：清空 `config/test-bridge.json`，`hosttests/mk/*.mk` 压至 `< 1,500` 行，宿主二进制从 371 收敛至 80–120 个且断言数零减少。

### Task 4.1：升级 `scan_tests.py`、`scenario_catalog.py` 与 `hosttests/include/test_framework.h`

* **涉及文件**：

  * `tools/tests/scan_tests.py`：扩展 `ALLOWED_FIELDS`；`parse_manifests()` 改用 `_C_BLOCK_RE.finditer(text)` 支持一源多编；对象文件生成改为 `$(TEST_BLD)/{tid}/{src_hash}.o`；支持扫描 `HOST_CASE(...)` 导出 `subcases` 到 `config/test-catalog.json`。

  * `qemutests/scenario_catalog.py`：扩展 `validate_catalog()` 与 `validate_host_mapping()` 支持校验可选 `primary.subcase`。

  * `hosttests/include/test_framework.h` & `hosttests/mk/framework.mk`：新增 `HOST_CASE(suite_id, case_id, setup_fn, fn, teardown_fn)`、`--list`、`--case=<id>`、`--shuffle[=seed]`、静态状态 `reset_fn` 钩子与 `isolation: fork` 支持。

* **验收命令**：

  ```
  python3 -m unittest qemutests/test_scan_tools.py qemutests/test_link_rules.py qemutests/test_catalog_gen.py
  python3 -m unittest qemutests/test_host_build_contract.py
  
  ```

### Task 4.2：立即试点合并 40 个无自定义 `link:` 的已迁移 `@os01-test` 用例

* **实施步骤**：将已接入 `@os01-test` 且无自定义 `link:` 的 40 个纯逻辑用例按子系统合并为 4–6 个聚合二进制（仅合并 `protocol-or-legacy` 用例），为每条场景在 `config/test-scenarios.json` 填入 `primary.selector` + `primary.subcase`。

* **验收命令**：

  ```
  make regen-test-catalog && make check-test-catalog && make check-scenarios
  make PROFILE=x86_64-clang test-host             # 校验 --shuffle 绿灯与断言总数 ≥ 基线
  
  ```

### Task 4.3：按子系统清空 226 条 Legacy 条目并收口 `hosttests/mk/*.mk`

* **中间态绿灯前置（Batch 1 之前必须先完成）**：改造 `qemutests/test_bridge_export.py:64,79-90`，解除对 `len(host_entries) == 226` 与固定 `SPECIAL_ZERO_BIN_IDS` / 4 项源码例外的硬编码，改为“bridge 条目单调递减且全部条目均可在 inventory 中解析”的动态不变量校验，确保每批独立提交均通过 `make test-harness`。

* **分批迁移顺序（每批独立提交并跑 `make regen-test-catalog && make check-test-catalog && make check-scenarios && make test-host && make test-harness`）**：

  1. **小体量子系统（32 条）**：`framework`(4)、`terminal`(5)、`net`(6)、`doom`(7)、`monitor`(10)（含 `runtime/selftest/test_udivti3.c`）

  2. **中体量子系统（113 条）**：`drivers`(13)、`display`(15)、`intr`(19)、`gui`(20)、`libc`(22)、`fs`(24)（含 3 个一源多编文件迁入多块 `@os01-test`）

  3. **大体量子系统（81 条）**：`memory`(37)、`sched`(44)

* **收口**：每批迁完即删除对应 `hosttests/mk/<subsys>.mk` 中的逐用例手写规则，全部完成后 `hosttests/mk/*.mk` 总行数 `< 1,500`。

### Task 4.4：解耦全部强依赖并彻底退役 `config/test-bridge.json`

* **涉及文件**：

  * `mk/components/test-host.mk:59,62`（从 `regen-test-catalog` 与 `check-test-catalog` 移除 `--bridge $(OS01_ROOT)/config/test-bridge.json` 参数）

  * `tools/tests/scan_tests.py`（移除 `_load_bridge_raw()` 对 bridge 文件存在的强制要求并删除 bridge 分支）

  * `qemutests/test_catalog_gen.py`、`test_link_rules.py`、`test_scan_tools.py`、`test_scenario_pilot.py`、`test_timing_policy.py`（移除对 `config/test-bridge.json` 的直接读取；`test_build_flag_names.py` 已在 Task 2.4 迁离）

  * `qemutests/suites.py:5,14`（清理过时的 `test-bridge.json` 注释）

  * 删除 `config/test-bridge.json`、`tools/tests/export_legacy_bridge.py`、`qemutests/test_bridge_export.py`，并运行 `make regen-test-catalog` 自动刷新 `mk/generated/test-harness-modules.mk`（移除 `qemutests.test_bridge_export`）

* **验收命令**：

  ```
  make regen-test-catalog && make check-test-catalog
  make test-harness
  
  ```

### Task 4.5：全量宿主测试二进制聚合（371 -> 80–120）

* **实施步骤**：

  1. 用脚本按 `(subsystem, acceptance, prod_sources, cflags, defines, include_dirs, mock_headers)` 对全部 `protocol-or-legacy` 用例分组；

  2. 保持 `expected-failure` 与未迁协议的 `exit-status` 独立；对含冲突 `-D` 宏或 mock 的分组优先保留独立分组（仅在收益明显时将 mock 参数化为运行时开关）；

  3. 按分组合入 Suite Binary，同步更新 `config/test-scenarios.json` 的 `primary.selector` + `primary.subcase`；

  4. 更新 `qemutests/test_host_build_contract.py:243-244` 的 3 个 `protocol-or-legacy` 锚点为聚合二进制及其 `subcases` 断言（保持 L226-228 的 3 个锚点 `test_framework_contract`、`test_runtime_udivti3`、`test_page_table_runner` 不变）。

* **验收命令**：

  ```
  make regen-test-catalog && make check-test-catalog && make check-scenarios
  make PROFILE=x86_64-clang test-host
  make PROFILE=aarch64-clang image
  python3 -m unittest qemutests/test_host_build_contract.py
  
  ```

## Phase 5：全链路子用例目录化与跨层重叠审计闭环

> **目标**：补齐 `kernel_selftest` 与 `systest` 子用例目录，完成跨层重叠合规审计与终态文档收口。

### Task 5.1：`kernel_selftest` 与 `systest` 子用例级目录扫描

* **涉及文件**：

  * `user/systest/systest.h` & `user/systest/test_*.c`（定义 `SYSTEST_CASE(suite, id, fn)` 宏并统一注册 42+ 项系统测试）

  * `kernel/selftest/**/*.c`（补齐 `KTEST_CASE(...)` 与 `/* @os01-ktest scenarios: [...] */` 关联注释）

  * `tools/tests/scan_tests.py`（扩展 `scan_tree()` 递归扫描 `kernel/selftest/**/*.c` 与 `user/systest/test_*.c`，在 `config/test-catalog.json` 生成 `ktest.<suite>.<id>` 与 `systest.<suite>.<id>` 条目）

* **验收命令**：

  ```
  make regen-test-catalog && make check-test-catalog && make check-scenarios
  
  ```

### Task 5.2：跨层重叠审计工具与合规裁撤

* **涉及文件**：

  * `qemutests/scenario_catalog.py`（为 `kernel_selftest` 54 场景与 `systest` 42 场景启用双向映射校验；新增 `--overlap-report` 报告模式）

  * `Makefile`（新增 `make audit-test-overlap` 目标）

  * `config/test-scenarios.json`（按 `testing-policy.md §5.3` 对全部跨层场景核验 `distinct_risk`，显式标记 `retain`；仅对确认无独立风险的纯重复项吸收断言后标记 `merge`/`remove`）

* **验收命令**：

  ```
  make audit-test-overlap
  make check-scenarios
  
  ```

### Task 5.3：终态文档同步与全量回归验收

* **涉及文件**：`docs/testing/testing-policy.md`、`docs/build/build.md`、`docs/roadmap.md`（更新终态架构、3+1 镜像族、`HOST_CASE`/`KTEST_CASE`/`SYSTEST_CASE` 规范、移除 `test-bridge.json` 与退役宏说明）

* **终态交付检查清单**：

  * \[ \] `config/test-bridge.json` 已删除，`make check-test-catalog`（`--check-drift`）零漂移

  * \[ \] `hosttests/mk/*.mk` 总行数 `< 1,500`，宿主二进制数在 `80–120` 之间且断言总数 ≥ 基线

  * \[ \] `qemutests/test_retired_build_flags.py` 与 `test_build_flag_names.py` 全绿；`build/x86_64-clang/artifacts/kernel.elf` 与 `build/aarch64-clang/artifacts/kernel.elf` 的 `llvm-nm` 对 `ktest_fault_active` 0 引用

  * \[ \] `TEST_MANIFEST` 收敛至 `20–25` 条，`assertion_policy_audit.py` 的 `no-freeform-console-scrape` 零豁免通过

  * \[ \] `make test-harness`、`make test-framework-contract`、`make check-scenarios`、`make audit-test-overlap` 及双架构 PR/Nightly QEMU 套件全绿