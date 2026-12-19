# TEST-2 测试套件合并与去宏化实施进度报告

- **日期**：2026-12-19
- **Worktree**：`/home/aagu/OS01/.worktrees/test-2-consolidation`
- **分支**：`feat/test-2-consolidation`（基线 `master` `97057e38` + 补丁 `36d97ed6`，当前 `99` 个实现提交，最新提交 `1d038f05`）
- **对应 Plan**：`docs/superpowers/plans/2026-12-19-test-suite-consolidation-implementation-plan.md`

## 1. 核心指标对比

| 指标 | 基线（Phase 0） | 当前状态 |
| --- | ---: | ---: |
| 总目录条目（`config/test-catalog.json`） | 824 | **740** |
| `TEST_MANIFEST` 套件数（`qemutests/suites.py`） | 47 | **25**（-46.8%，**已达成 20–25 目标**） |
| `host` 测试条目 / 二进制数 | 374 | **309**（306 ELF + 3 脚本；38 组 `HOST_CASE` 聚合套件替代 100 个二进制，全量 `test-host` 306/306 PASS） |
| `console-scrape-legacy` 临时豁免 | 3 | **0** |
| 退役编译期故障宏（`test_retired_build_flags.py`） | 0 | **36**（全仓 0 命中；新增退役 `TERM_PRESENT_TEST`） |
| `config/test-bridge.json` | 存在（226 条 legacy） | **已删除**（226/226 已迁移至 `@os01-test`） |
| 跨层场景 `distinct_risk` 缺失数 | >0 | **0**（498 场景全部通过） |
| 生产内核 `ktest_fault_active` 调用点（x86_64 / AArch64） | — | **0 / 0** |
| `make test-harness`（90 模块） | 641.34s PASS | 87/90 PASS（661.54s）+ 3 处陈旧引用已修复并单独验证 PASS（`test_aarch64_harness`、`test_gfx_runner`、`test_os01_test_cli`） |
| `hosttests/mk/*.mk` 总行数 | 11,650 | **10,798**（目标 `< 1,500`，待 Phase 4.5） |

## 2. 已完成里程碑

### Phase 1：基础设施解锁与门禁修补（全部完成）
- 两阶段 `ktest_config_init_early()` + AArch64 `boot_ext` 可选 TLV（`BOOT_EXT_A64_KTEST_CONFIG`）+ FDT `qemu,fw-cfg-mmio` 读取。
- `.ktest_cases` 链接器段统一调度器（`kernel/selftest/ktest_runner.c`）。
- 正交 `OS01_USERSPACE_TEST=1` + `config/inittab.testd` 用户态测试镜像开关。
- `no-freeform-console-scrape` AST 门禁激活，`console-scrape-legacy` 豁免清零（commit `d9983d5c`）。

### Phase 2：内核故障点去宏化与退役门禁（部分完成）
- **已迁移至 `KTEST_FAILPOINT()` 并彻底删除编译期宏（35 个宏，锁定于 `qemutests/test_retired_build_flags.py`）**：
  - AArch64 M1：`AARCH64_M1_TEST`, `AARCH64_M1_SPARSE`, `AARCH64_EARLY_ARENA_EXHAUST`, `AARCH64_M1_TABLE_EXHAUST`, `AARCH64_M1_AP_BAD_ROOT`
  - AArch64 异常/SMP/调度：`AARCH64_SYNC_FAULT_TEST`, `AARCH64_SMP_TEST_NO_ACK_CPU`, `AARCH64_SCHED_FAULT_{SP_TOP,SP_LOW,PC_LOW,PC_DATA}`, `AARCH64_EXCEPTION_TRACE_{TEST,READ,BAD_FP,TASK}`, `AARCH64_SERROR_TEST`, `AARCH64_SERROR_TEST_ORIGIN_{EL1T,EL1H,EL0T}`
  - x86_64 启动矩阵：`BOOT_CONTRACT_CASE_{REVERSE,MISSING,CYCLE}`, `BOOT_FAILURE_CASE`, `X86_BOOT_IRQ_TIME_{RTC_TIMEOUT,FORCE_RTC,BSP_LAPIC_FAIL,UNSAFE_OPEN}`, `X86_SMP_BOOT_TEST_{DELAY_ONLINE,NO_ONLINE,NO_SCHEDULER}`, `BOOT_SERVICES_TEST_OVERLAP`, `DRIVER_MODEL_FAULT_NAME`
  - x86_64 中断/异常探针：`X86_INTR_FAULT_TEST_{BP,NMI,TRACE_READ,TRACE_BAD_FP}`
- **实机 QEMU 验证**：
  - AArch64 单镜像 `build/aarch64-clang/image/selftest/disk.img`：**16/16 PASS**（M1×4、`sync-fault`、`no-ack`、`sched-fault`×4、`exception-trace`×3、`serror`×3）。
  - x86_64 单镜像 `build/x86_64-clang/image/selftest/disk.img`：`intr-x86`（`bp`、`nmi`、`read`、`bad-fp`）**4/4 PASS**；`boot-services` `overlap` 证据 + `kernel-selftest` **49/49 PASS**。

### Phase 3.2：`TEST_MANIFEST` 套件收敛（47 → 25，达成 20–25 目标）
- `b1181f75`：`aarch64-m1-*`（5）→ `aarch64-m1-matrix`
- `fa44fdbf`：x86 `boot-*`（5）→ `boot-x86`
- `ab85ade6`：`aarch64-gic-spi` / `no-ack` / `sync-fault` → `aarch64-core`
- `b0e08a5c`：`usb-boot` + `usb-hid` → `usb-x86`
- `25c5c114`：`dynamic-smp` + `dynamic-smp-product` → `dynamic-smp-all`
- `24d690d9`：`wm` + `terminal-wm` → `wm-all`
- `5be0fc4c`：`aarch64-sched-ap-fatal` + `aarch64-sched-wake` → `aarch64-sched-aux`
- `d12e750d`：`gfx` + `resolution` → `display-smoke`；`gui` + `gui-desktop` → `gui-all`；`aarch64-sched-ap` + `aarch64-sched-tick` → `aarch64-sched-tolerant`（同步更新 `tools/tests/scan_tests.py` `TOLERANT_ALLOWLIST`）
- `edc60d3a`：`aarch64-m3-probe` 并入 `aarch64-core`；`aarch64-sched` + `aarch64-sched-aux` → `aarch64-sched-strict`
- `b6b666e9`：`display-smoke` + `monitor` + `inittab-phase` → `x86-runtime-smoke`；`aarch64-m1-matrix` 并入 `aarch64-core`（28 → **25**）
- `5d784cb2`：在 `mk/components/test-qemu.mk` 新增 `TEST_QEMU_SUBSUITES` 白名单与 `FLAVOR`/`IMG` 兜底，修复 umbrella 目标及 `FB_RESOLUTION_TEST=1 SUITE=resolution` 的 parse-time 校验；对齐 `test_timing_policy.py` 与 `test_make_qemu_failure.py`（44/44 PASS）

### Phase 4：声明式宿主测试收敛与首批聚合
- 升级 `tools/tests/scan_tests.py`、`qemutests/scenario_catalog.py`、`hosttests/include/test_framework.h`（`HOST_CASE` / `HOST_CASE_MAIN` / `--list` / `--case=` / `--shuffle`）。
- 226/226 legacy `host_test` 迁移至 `@os01-test`，彻底删除 `config/test-bridge.json`、`tools/tests/export_legacy_bridge.py`、`qemutests/test_bridge_export.py`。
- **已完成 30 组 `HOST_CASE` 聚合套件（75 → 30 二进制，全部通过 `--shuffle=42`）**：
  - `test_boot_uefi_aarch64_suite`（9 cases, 1022 assertions）
  - `test_pci_extended_config_suite`（12 cases, 366 assertions，含 `pci_msi_core`）
  - `test_ospkg_suite`（7 cases）
  - `test_framework_suite`（15 cases, 100 assertions）
  - `test_fan_suite`（8 cases, 110 assertions）
  - `test_sdhci_suite`（19 cases, 279 assertions）
  - `test_udm_suite`（20 cases, 1839 assertions）
  - `test_boot_loader_suite`（30 cases, 161 assertions，含 `boot_devpath`）
  - `test_boot_abi_suite`（13 cases, 320 assertions）
  - `test_serial_suite`（10 cases, 165 assertions）
  - `test_itimer_suite`（13 cases, 130 assertions）
  - `test_net_eth_suite`（12 cases, 1582 assertions）
  - `test_cpu_time_suite`（7 cases, 109 assertions）
  - `test_fs_ipc_suite`（20 cases, 456 assertions）
  - `test_user_vm_stack_suite`（17 cases, 289 assertions）
  - `test_thermal_suite`（21 cases, 46 assertions，`0e3a1029`）
  - `test_aarch64_thermal_suite`（13 cases, 1705 assertions，`e84629b3`）
  - `test_libc_core_suite`（21 cases, 85 assertions，`84dabf68`）
  - `test_arena_suite`（12 cases, 38 assertions，`0ee03065`）
  - `test_unwind_x86_suite`（4 cases, 44 assertions，`1f71ae94`）
  - `test_libc_stdio_suite`（24 cases, 89 assertions，`32136280`）
  - `test_slab_reservation_suite`（4 cases, 60 assertions，`bd6de0d0`）
  - `test_aarch64_ipi_suite`（13 cases, 39 assertions，`3e7912c0`）
  - `test_page_table_install_suite`（7 cases, 50 assertions，`c9f0c0b6`）
  - `test_boot_irq_suite`（11 cases, 22 assertions，`a2a1370c`）
  - `test_pmm_reservation_suite`（20 cases, 496 assertions，`0e72eecc`）
  - `test_pmm_slab_lock_suite`（6 cases, 20 assertions，`1ba009f2`）
  - `test_vmm_backend_suite`（21 cases, 174 assertions，`7631e9df`）
  - `test_fs_memfd_append_suite`（14 cases, 221 assertions，`73610425`）
  - `test_fs_basic_suite`（18 cases, 44 assertions，`ab1962d6`）
  - `test_sched_wait_futex_suite`（12 cases, 18 assertions，`1118edd2`）
  - `test_aarch64_pt_suite`（34 cases, 396 assertions，`6550eba4`）
  - `test_xhci_suite`（38 cases, 1672 assertions，`6f0beb40`）
  - `test_vfs_devfs_suite`（48 cases, 2272 assertions，`6f20f07b`）
  - `test_gui_widget_suite`（83 cases, 5286 assertions，`6c6a6e86`）
  - `test_gui_integration_suite`（11 cases, 747 assertions，`4b898b01`）
  - `test_intr_standalone_suite`（15 cases, 37 assertions，`acc88121`）
  - `test_vmm_standalone_suite`（10 cases, 73 assertions，`1d038f05`）
- **新增退役构建开关（`d52dee26`）**：彻底删除 `TERM_PRESENT_TEST` 并切至 `USER_DEBUG=1`（Denylist 增至 **36**）。
- **终态门禁复验**：`make audit-test-overlap`（0 缺失 `distinct_risk`）、`make test-framework-contract`（PASS）、`make check-test-catalog`（零漂移）、`make check-scenarios`（515 场景有效）、`assertion_policy_audit.py`（PASS）、`boot_boundary_audit.py`（PASS）。
- **全量宿主回归修复（`9fd264ef`, `4bda8064`）**：补齐 `early_arena`、`boot_direct_map`、`boot_irq_time`、`boot5` 的 `ktest_fault_active` / `_log_err_impl` / `boot5_test_*` 桩，移除 `memory.mk` 残留的 `-DAARCH64_EARLY_ARENA_EXHAUST=1`，并为 `test_boot_task_init.elf` 提供非 selftest 的 `boot3_userspace_production.o`；`make PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host` **333/333 PASS**。

### Phase 5.1 & 5.2：子用例目录化与重叠审计
- `scan_tests.py` 扫描 `KTEST_CASE` / `SYSTEST_CASE` / `tests[]` / `selftest_register*` 至 `config/test-catalog.json`。
- `make audit-test-overlap` 校验全部 515 个场景，`distinct_risk` 缺失数 `0`。

## 3. 待办事项（尚未完成，未标记 `GOAL_COMPLETE`）

1. **Phase 2.3 剩余跨层构建开关**：
   - `CAPACITY_TEST=1`（绑定编译期数组上限 `-DOS01_NOFILE_CAPACITY=64`）
   - `FB_RESOLUTION_TEST=1`（绑定 `/dev/fbtest` UAPI 头发布与 `mk/components/sysroot.mk` 缓存键）
   - `ARCH6_FSSTRESS_TEST=1`（纯 `IMAGE_VARIANT`/`inittab` 选择器；`TERM_PRESENT_TEST` 已在 `d52dee26` 彻底退役）
2. **Phase 3**：
   - 批量将剩余 E2E runner 迁至 `MachineSession` + `OS01EV v2` + `testd`
   - `TEST_MANIFEST` 已收敛至 **25** 条（达成 20–25 目标）
   - 退役与旧 parser 绑定的 `harness` 单元测试
3. **Phase 4.5**：
   - 继续聚合其余 `hosttests` 二进制（当前 306 ELF / 309 目录项 → 目标 80–120）
   - 瘦身 `hosttests/mk/*.mk`（当前 10,798 → 目标 `< 1,500` 行）
4. **Phase 5.3**：
   - 全部收口后同步 `docs/testing/testing-policy.md`、`docs/build/build.md`、`docs/roadmap.md`
   - 复跑全量 `make test-harness` 及双架构 PR/Nightly QEMU 套件
