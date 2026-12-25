# OS01 测试体系 Schema v2 全量迁移实施计划（TEST-3）

> **日期**：2026-12-25　**基线提交**：`dfe64d2`（`master`）　**状态**：Approved（已评审通过，实施中）
> **关联前序**：`docs/superpowers/plans/2026-12-18-test-framework-v2-observability-plan.md`（TEST-1）、`docs/superpowers/plans/2026-12-19-test-suite-consolidation-implementation-plan.md`（TEST-2）、`docs/testing/testing-policy.md`
> **目标分支**：`feat/test3-schema-v2-full-migration`（按 M1–M10 拆分为独立可审可合入的提交序列）

---

## 0. 背景、目标与实施原则

### 0.1 基线盘点（`dfe64d2`）

仓库的目录配置文件本身已升级至 `schema_version: 2`（`config/test-catalog.json` 667 条、`config/test-scenarios.json` 512 条且 0 条缺失 `owner`），但四个测试执行/归档/注册层面仍存在存量 v1 债务：

1. **`RunReport` 归档（`result.json`）**：`qemutests/harness/result.py` 已定义 v2 可观测性可选字段（`testchan_log`、`forensics_json`、`failure_class`、`proto_version`），但全仓库目前 **0 处** 写入 `schema_version=2`，全部归档仍输出 `schema_version=1`。下游消费方 `qemutests/summarize_results.py` 与 `qemutests/flake_report.py` 不拦截 `result.json` 的 `schema_version=2`（已透明兼容读取）。
2. **QEMU E2E Runner（50 个实际启动 QEMU 的脚本）**：
   - 已迁移至 `MachineSession` + `OS01EV v2`：14 个；
   - 半迁移（已接 `proto_v2`/`testchan`，仍用 `ProcessSession`）：10 个；
   - 未迁移（`ProcessSession`，无 `OS01EV v2`/`testchan`）：20 个（AArch64 12 个 + x86_64/通用 8 个）；
   - 未迁移（直接 `subprocess` 启动 QEMU，无 `MachineSession`/`ProcessSession`/`testchan`）：6 个。
3. **C 侧用例框架与自注册宏**：
   - `user/systest/systest.c`：已接入 `/dev/testchan` 输出 `OS01EV v2`，但 188 个用例仍集中注册于静态数组表，`systest.h` 中的 `SYSTEST_CASE` 尚未接入链接器段分发与 `name`/`required`/`quick` 属性。
   - `kernel/selftest/*.c`：`result.c` 已同步输出 `OS01EV v2`，但 `.ktest_cases`（`KTEST_CASE` / `KTEST_CASE_EX`）仅在 `selftest.c` 使用，其余 57 个文件（27 个架构无关 + 2 个 x86 + 19 个 AArch64 + 5 个 boot/capacity fixture + 4 个辅助）尚未完成自注册收口。
   - `hosttests/cases/*.c`：225 个文件中 222 个具备 `@os01-test` 元数据（3 个公开头文件编译探针无元数据），其中 82 个已用 `HOST_CASE(...)`，**140 个**仍使用传统入口（含 132 个显式 `int main(` 与 8 个宏入口如 `TEST_MAIN()`）。
4. **目录场景反向绑定与防漂移门禁**：
   - `config/test-catalog.json` 中 539 / 667 条目 `scenarios: []`（`systest` 188、`host` 112、`kernel_selftest` 101、`harness` 87、`qemu_e2e` 26、`static` 17、`contract` 8）；且 `tools/tests/scan_tests.py` 当前对 `KTEST_CASE`/`SYSTEST_CASE`/旧表条目硬编码 `"scenarios": []`。
   - 静态门禁尚未禁止新增 `schema_version=1` 的 `RunReport`、`ProcessSession` QEMU runner 或传统注册方式。

### 0.2 实施原则

1. **垂直切片、每批可合入**：M1–M10 每一批次均包含实现、配套单测/回归、`make regen-test-catalog` 更新与门禁验证；不设纯设计或纯测试的悬空批次。
2. **向后兼容读取，前向严格写入**：`RunReport` 消费方（`summarize_results.py`、`flake_report.py`、`test_harness_result.py`）保持兼容读取 `schema_version in (1, 2)`，但所有新/迁移后的写入方统一输出 `schema_version=2`。
3. **零回归约束**：不弱化既有断言，不新增编译期用例宏，不破坏双架构（`x86_64-clang`、`aarch64-clang`）构建与 UEFI 引导路径。
4. **增量目录同步**：凡触及测试文件头、`HOST_CASE`/`SYSTEST_CASE`/`KTEST_CASE` 或 `config/test-scenarios.json` 的批次，批次内必须运行 `make regen-test-catalog && make check-test-catalog && make check-scenarios`。

---

## 1. 批次总览

| 批次 | 目标范围 | 规模 | 依赖 | 核心验收门禁 |
| --- | --- | --- | --- | --- |
| **M1** | `RunReport` schema v2 基础设施 + 14 个已有 `MachineSession` runner + 3 个框架入口 | 17 个脚本 | 无 | `test-harness` + `result.json` `schema_version==2` |
| **M2** | 10 个半迁移 QEMU runner 切离 `ProcessSession` | 10 个 runner | M1 | `test_boot_*.py` / `test_run_test_harness.py` / 双架构 QEMU |
| **M3** | 6 个裸 `subprocess` QEMU runner 迁入 `MachineSession` + `OS01EV v2` | 6 个 runner | M1 | 双架构 ACPI / USB hotplug / driver-model / fb-pixel |
| **M4** | 8 个 x86_64/通用未迁移 QEMU runner | 8 个 runner | M1 | `doom`/`gui`/`monitor`/`terminal-present`/`usb`/`ospkg` |
| **M5** | 12 个 AArch64 未迁移 QEMU runner（M5a 7 个 + M5b 5 个） | 12 个 runner | M1 | `test-aarch64` + `test_aarch64_*.py` |
| **M6** | `user/systest` 188 个用例迁至 `SYSTEST_CASE(...)` 段自注册 | 188 个用例 | M1 | 双架构 `OS01_SYSTEST=1` + `audit_user_pie.py` + `check-test-catalog` |
| **M7** | `kernel/selftest` 57 个文件迁至 `KTEST_CASE` / `KTEST_CASE_EX`（M7a + M7b） | 57 个文件 | M1 | 双架构 `KERNEL_SELFTEST=1` + `-fw_cfg` 过滤 |
| **M8** | `hosttests/cases/*.c` 140 个传统入口迁至 `HOST_CASE(...)`（M8a/b/c） | 140 个文件 | M1 | 全量 `test-host` + `check-test-catalog` |
| **M9** | `scan_tests.py` 场景派生 + `config/test-catalog.json` 539 条空 `scenarios` 绑定（M9a + M9b） | 539 条目 | M6–M8 | `regen-test-catalog` + `check-scenarios` |
| **M10** | 防漂移门禁收紧与旧路径退役 | 审计 + 文档 | M1–M9 | 全量 `make test` + 双架构 QEMU 回归 |

---

## 2. 分批次详细实施计划

### M1：`RunReport` Schema v2 基础设施与首批 14 个 `MachineSession` Runner 收口

- **目标**：打通 `RunReport` `schema_version=2` 的统一构造与归档链路，并让现有 14 个已使用 `MachineSession` 的 runner 及 3 个公共归档入口全部产出 `schema_version=2`。
- **改动文件**：
  1. `qemutests/harness/result.py`：
     - 新增常量 `RUN_REPORT_SCHEMA_VERSION_V1 = 1`、`RUN_REPORT_SCHEMA_VERSION_V2 = 2`、`RUN_REPORT_SCHEMA_VERSION = 2`。
     - 新增工厂函数 `make_run_report_v2(...)`，固定写入 `schema_version=2`，支持透传 `testchan_log`、`forensics_json`、`failure_class`、`proto_version`（默认当提供 `testchan_log` 且未显式传 `proto_version` 时为 `2`）。
     - 保持 `RunReport` dataclass 字段顺序与默认值向后兼容，确保既有显式传 `schema_version=1` 的旧测试不破坏。
  2. `qemutests/boot_suite.py`：
     - `write_suite_report(...)`（第 97 行）新增可选参数 `schema_version: int = RUN_REPORT_SCHEMA_VERSION_V2`、`testchan_log: str | None = None`、`forensics_json: str | None = None`、`failure_class: str | None = None`、`proto_version: int | None = None`；默认输出 `schema_version=2`。
  3. 补齐已有 `MachineSession` runner 与公共入口的 `schema_version=2` 写入：
     - **直接构造 `RunReport` 切 `schema_version=2`（2 个）**：`qemutests/aarch64_systest.py:359`、`qemutests/terminal_wm_e2e.py:1099`（填入 `testchan_log`/`forensics_json`/`failure_class`/`proto_version`）。
     - **已委托 `write_suite_report` 补透传 v2 可观测性字段（6 个）**：`qemutests/run_kernel_selftest.py:87`、`qemutests/wm_e2e_test.py:883`、`qemutests/gui_desktop_test.py:1346`、`qemutests/aarch64_pcie_test.py:548`、`qemutests/exception_trace.py:360,406`、`qemutests/x86_intr_fault.py:440`（经 `write_suite_report` 自动产出 `schema_version=2`，并按实际采集情况透传 `testchan_log`/`forensics_json`/`failure_class`/`proto_version`）。
     - **补接入 `RunArchive` + `write_suite_report(schema_version=2)` 归档（6 个，当提供 `build_dir`/`OS01_BUILD_DIR` 时）**：`qemutests/aarch64_el0_selftest.py`、`qemutests/af_unix_e2e.py`、`qemutests/arch10_capacity.py`、`qemutests/arch6_fsstress.py`、`qemutests/ospkg_e2e.py`、`qemutests/pci_msi_e2e.py`。
     - **公共框架入口升级 `schema_version=2`（3 个）**：`qemutests/run_hosttests.py:350`、`qemutests/run_static_audit.py:155`、`qemutests/boot_suite.py:96`。
  4. 单测与消费方兼容性验证：
     - `qemutests/test_harness_result.py`：保留显式 `schema_version=1` 兼容性测试，新增 `test_report_serializes_to_schema_v2` 覆盖 `make_run_report_v2` 及 4 个 v2 字段。
     - `qemutests/test_boot_suite.py`、`qemutests/test_harness_static.py`、`qemutests/test_resolution_switcher.py:2136`：对齐 `schema_version=2` 断言，并在 `test_run_hosttests.py`、`test_aarch64_systest.py` 中补充 `schema_version == 2` 验证；`summarize_results.py` 与 `flake_report.py` 经确认已透明接受 `schema_version=2`，在单测中补一条回归用例防退化。
- **验证**：
  - `python3 -m unittest qemutests.test_harness_result qemutests.test_boot_suite qemutests.test_run_hosttests qemutests.test_harness_static qemutests.test_aarch64_systest qemutests.test_exception_trace qemutests.test_x86_intr_fault qemutests.test_resolution_switcher qemutests.test_flake_report`
  - 运行 `mk/generated/test-harness-modules.mk` 中的全量 harness 单测模块（排除需外部工具链的慢速构建探针）。
- **回滚与兼容**：`RunReport` 保留 `schema_version=1` 显式传参与读取兼容；若某调用方需回退，仅需显式传 `schema_version=1` 或 `git revert` M1 单提交，无持久化格式破坏。

---

### M2：10 个半迁移 QEMU Runner 切离 `ProcessSession` → `MachineSession`

- **目标**：将已接入 `TestChanReader`/`proto_v2` 但仍由 `ProcessSession` 托管 QEMU 进程的 10 个 runner 全部切至 `MachineSession`，统一 QMP 关机/取证与 `RunReport(schema_version=2)`。
- **文件分组**：
  - **Boot 契约组（5 个）**：`qemutests/boot_contract.py`、`qemutests/boot_failure.py`、`qemutests/boot_irq_time.py`、`qemutests/boot_lifecycle.py`、`qemutests/boot_services.py`（同步更新共享基类 `qemutests/harness/boot_case.py` 及 `test_boot_{contract,failure,irq_time,lifecycle,services}.py`）。
  - **系统与网络/驱动组（5 个）**：`qemutests/run_test.py`、`qemutests/x86_64_systest_repeat.py`、`qemutests/driver_matrix_run.py`、`qemutests/aarch64_user_runtime.py`、`qemutests/aarch64_network_e2e.py`（同步更新 `test_run_test_harness.py`、`test_systest_repeat_harness.py`、`test_aarch64_user_runtime.py`、`test_aarch64_network_e2e.py`）。
- **验证**：
  - 对应 `qemutests/test_*.py` 单测全绿；
  - `x86_64` `SUITE=boot-x86`、`SUITE=systest`、`SUITE=driver-model` 与 `aarch64` `MODE=user-runtime`、`MODE=network-e2e` QEMU 回归通过。
- **回滚与兼容**：保留各 runner 既有 CLI 参数与退出码契约；`ProcessSession` 模块在 M10 前不删除，可按单文件独立回滚。

---

### M3：6 个裸 `subprocess` QEMU Runner 迁入 `MachineSession` + `OS01EV v2`

- **目标**：消除绕过 harness 直接调用 `subprocess.Popen` 启动 `qemu-system-*` 的 6 个脚本，统一走 `MachineProfile` + `MachineSession` + `RunReport(schema_version=2)`。
- **文件**：
  1. `qemutests/x86_64_acpi_e2e.py`（`--test-power-button` 复用 `session.qmp.execute("system_powerdown")`）
  2. `qemutests/aarch64_acpi_e2e.py`
  3. `qemutests/usb_hotplug_e2e.py`（USB 设备热插拔复用 `session.qmp.execute("device_add"/"device_del")`）
  4. `qemutests/aarch64_lma_layout.py`
  5. `qemutests/driver_model_matrix.py`
  6. `qemutests/fb_pixel_verify.py`（截图复用 `session.qmp.screendump()`）
- **验证**：
  - 对应单元测试（`test_driver_model_matrix.py`、`test_fb_pixel_verify_dimensions.py` 等）与双架构 ACPI / USB hotplug / fb-pixel QEMU E2E 全绿。
- **回滚与兼容**：不改动 guest 侧驱动或 ACPI/USB 协议行为，CLI 选项与 Make 目标接口保持 100% 兼容，可按单脚本独立回退。

---

### M4：8 个 x86_64 / 通用未迁移 QEMU Runner 迁移至 `MachineSession` + `OS01EV v2`

- **文件分组**：
  - **图形、终端与监控（4 个）**：`qemutests/doom_test.py`、`qemutests/gui_test.py`、`qemutests/monitor_test.py`、`qemutests/terminal_present_test.py`。保留 QMP 键鼠注入与截屏像素断言，guest 侧就绪信号与探针指标经 `/dev/testchan` 发射，写入 `RunReport(schema_version=2)`。
  - **USB 与包管理（4 个）**：`qemutests/usb_boot.py`、`qemutests/usb_hid.py`、`qemutests/ospkg_v2_e2e.py`、`qemutests/ospkg_gcs_e2e.py`。切至 `MachineSession` + `testd` / `TestChanReader`，消除串口文本刮取。
- **验证**：
  - `test_doom_runner.py`、`test_gui_runner.py`、`test_monitor_runner.py`、`test_terminal_present_runner.py`、`test_usb_boot_runner.py`、`test_usb_hid_runner.py` 全绿；
  - `x86_64` `SUITE=doom`、`SUITE=gui`、`SUITE=terminal-present`、`SUITE=usb-x86` 等 QEMU 回归通过。
- **回滚与兼容**：像素校验与 QMP 输入序列保持既有阈值与时序，仅替换会话托管与事件通道；单个 runner 可独立回退。

---

### M5：12 个 AArch64 未迁移 QEMU Runner 分两小批迁移

- **M5a（调度、中断与异常，7 个）**：
  - `qemutests/aarch64_scheduler.py`、`qemutests/aarch64_ap_scheduler.py`、`qemutests/aarch64_sched_tick.py`、`qemutests/aarch64_gic_spi.py`、`qemutests/aarch64_serror.py`、`qemutests/aarch64_sync_fault.py`、`qemutests/aarch64_uefi_smp.py`。
- **M5b（启动、内存与外设，5 个）**：
  - `qemutests/aarch64_boot_logo.py`、`qemutests/aarch64_m1_matrix.py`、`qemutests/aarch64_m3_probe.py`、`qemutests/aarch64_network_boot.py`、`qemutests/aarch64_usb_boot.py`。
- **要点**：统一 `MachineProfile(arch="aarch64", gic_version=..., modern_virtio_mmio=...)`，依赖内核 `testchan` 静态 BSS 缓冲 + `virtio-console` 回放保持 `seq` 连续；统一产出 `RunReport(schema_version=2)`。完成后 **50/50 QEMU runner 100% 迁移完毕**。
- **验证**：
  - `test_aarch64_ap_scheduler.py`、`test_aarch64_sched_tick.py`、`test_aarch64_serror.py`、`test_aarch64_network_boot.py`、`test_aarch64_usb_boot.py`、`test_aarch64_harness.py` 全绿；
  - `make PROFILE=aarch64-clang test-aarch64` 全套通过。
- **回滚与兼容**：M5a 与 M5b 拆分为独立提交；保留既有 `MODE=` 入口参数，不修改 AArch64 内核引导协议。

---

### M6：`user/systest` 188 个用例迁至 `SYSTEST_CASE(...)` 段自注册

- **目标**：消除 `user/systest/systest.c` 中 188 行集中式静态数组表，实现按模块声明自注册并与 `tools/tests/scan_tests.py` 的 `_SYSTEST_CASE_RE` 对齐。
- **改动**：
  1. 扩展 `user/systest/systest.h` 的 `systest_case_desc_t`，保留 3 参兼容宏 `SYSTEST_CASE(_suite, _id, _fn)` 并新增 `SYSTEST_CASE_EX(_suite, _id, _name, _fn, _required, _quick)`，将描述符放入独立链接段 `section(".systest_cases")`。
  2. 更新 4 份用户态链接脚本 `libc/arch/{x86_64,aarch64}/{user,user-pie}.ld`：
     - 均定义 `PROVIDE(__systest_cases_start = .); KEEP(*(.systest_cases)); PROVIDE(__systest_cases_end = .);`；
     - **PIE 段放置约束**：由于 `systest_case_desc_t` 包含需动态重定位的指针（`id`、`name`、`fn`），在 `user-pie.ld` 中必须将 `.systest_cases` 放入可写/可重定位的 `:data` 段（不得放入 `:text` 的 `PF_R | PF_X` 段），避免破坏 `tools/tests/audit_user_pie.py` 强制校验的只读代码段不变式。
  3. 将 `user/systest/systest.c` 的 188 行静态表按模块拆回 12 个 `user/systest/test_*.c`，`systest.c` 改为遍历 `__systest_cases_start..__systest_cases_end`（按稳定字典序或显式顺序）并发射 `OS01EV v2` 帧。
  4. 同步更新 `tools/tests/scan_tests.py` 以同时解析 `SYSTEST_CASE` 与 `SYSTEST_CASE_EX`，执行 `make regen-test-catalog` 验证 188 个用例 ID 集合 1:1 零丢失。
- **验证**：
  - `make PROFILE=x86_64-clang -j4 OS01_SYSTEST=1 test-qemu SUITE=systest SMP=2` 与 `make PROFILE=aarch64-clang -j4 test-aarch64 MODE=systest SMP=2` 全绿；
  - `tools/tests/audit_user_pie.py` 与 `make check-test-catalog` 通过。
- **回滚与兼容**：保留 3 参 `SYSTEST_CASE` 宏向后兼容，且 `scan_tests.py` 在 M6 锁步升级；若 PIE 重定位异常可整体回退 M6 提交而不影响 M1–M5。

---

### M7：`kernel/selftest` 57 个文件迁至 `KTEST_CASE` / `KTEST_CASE_EX`

- **M7a（架构无关 27 个 + x86 2 个）**：
  - 将 `symlink_selftest.c`、26 个通用 `test_*.c` 及 `test_x86_fork_lifecycle.c`、`test_x86_intr.c` 改为通过 `KTEST_CASE` / `KTEST_CASE_EX` 注册至 `.ktest_cases`（正确标注 `KTEST_PHASE_*` 与 `KTEST_FLAG_DESTRUCTIVE` / `KTEST_FLAG_X86_ONLY`），由 `ktest_run_phase()` 按阶段及 `-fw_cfg` 过滤调度。
- **M7b（AArch64 19 个 + 5 个 boot/capacity fixture）**：
  - 19 个 `test_aarch64_*.c` 切至 `KTEST_CASE_EX(..., KTEST_FLAG_AARCH64_ONLY, ...)`；
  - `arch10_capacity_fixture.c`、`boot_{contract,failure,irq_time,services}_fixture.c` 保留启动期特定注入点，事件上报统一经 `kernel/selftest/result.c` 发射 `OS01EV v2`。
- **验证**：
  - 双架构 `KERNEL_SELFTEST=1` 构建无告警、`test-qemu SUITE=kernel-selftest` 与 `test-aarch64` 对应模式全绿；
  - `make regen-test-catalog && make check-test-catalog` 通过。
- **回滚与兼容**：沿用既有 `kernel/include/selftest/ktest.h` 与内核链接脚本 `.ktest_cases` 段，不改变 `-fw_cfg` 过滤协议；M7a/M7b 分提交可独立回退。

---

### M8：`hosttests/cases/*.c` 140 个传统入口迁至 `HOST_CASE(...)`

- **原则**：复用 `hosttests/include/test_framework.h` 既有的 `HOST_CASE(_suite, _id, _setup, _fn, _teardown)` 与 `HOST_CASE_MAIN(_suite_id)`；3 个纯编译探针（`gui_widget_public_consumer.c`、`gui_widget_public_negative.c`、`probe_gui_ps2_public.c`）保持原状。
- **特殊入口处理**：140 个待迁移文件中，除 132 个显式 `int main(` 外，有 **8 个使用宏入口（如 `TEST_MAIN()`）的文件**（`test_conc_unix_socket.c`、`test_devres.c`、`test_gui_lifecycle.c`、`test_gui_timing.c`、`test_lockdep.c`、`test_netmodeltest_probe.c`、`test_thread_group.c`、`test_udm_driver_sandbox.c`），迁移时需将其宏入口一并展开/替换为 `HOST_CASE` + `HOST_CASE_MAIN`，确保与 `test_framework.h` 生命周期钩子兼容。
- **分 3 子批机械化改造**：
  - **M8a（内核核心，58 个）**：`sched` (30)、`memory` (15)、`intr` (13)。
  - **M8b（驱动、存储与网络，43 个）**：`drivers` (22)、`fs` (12)、`net` (5)、`boot` (4)。
  - **M8c（图形、基础库与用户态，39 个）**：`display` (10)、`gui` (9)、`libc` (7)、`framework` (4)、`doom` (2)、`monitor` (2)、`ipc`/`sync`/`terminal`/`usb`/`userland-ldso` (各 1)。
- **验证**：
  - 每子批完成后运行 `make PROFILE=x86_64-clang -j4 test-host`、`make regen-test-catalog && make check-test-catalog`，确认所有子用例数与覆盖率只增不减。
- **回滚与兼容**：不改动 `hosttests/mk/` 目标命名与单文件运行方式；M8a/b/c 三子批完全解耦，可按子批独立回退。

---

### M9：`scan_tests.py` 场景派生 + `config/test-catalog.json` 539 条空 `scenarios` 反向绑定

- **前置工具改造（解决硬编码 `scenarios: []`）**：
  - `tools/tests/scan_tests.py` 当前在 L705（`KTEST_CASE`/`KTEST_CASE_EX`）、L723（`SYSTEST_CASE`）、L742（旧 `systest.c`）、L763（旧 `selftest.c`）处硬编码 `"scenarios": []`。
  - 在 M9 中先升级 `tools/tests/scan_tests.py`：支持结合 `config/test-scenarios.json` 的 `primary`/`supporting` 映射与源码 `@os01-scenario` / 宏注释元数据反向派生 `scenarios`，消除对 `kernel_selftest`（101）和 `systest`（188）的硬编码空列表。
- **M9a（高价值入口，163 条）**：
  - 为 `qemu_e2e` (26)、`static` (17)、`contract` (8)、`host` (112) 的源码 `@os01-test` / `TEST_MANIFEST` 补全 `scenarios` 字段；
  - 对尚无对应场景的条目，在 `config/test-scenarios.json` 按 schema v2 规范补充完整定义（`id`、`owner`、`component`、`behavior`、`trigger`、`assertions`、`failure_modes`、`primary`、`supporting`、`overlap_decision`）。
- **M9b（批量层映射，376 条）**：
  - 为 `kernel_selftest` (101) 与 `systest` (188) 按子系统聚合绑定对应场景 ID（跨层引用须按 `scenario_catalog.py` 规则在 `supporting` 中注明 `distinct_risk`）；
  - 为 `harness` (87) 归入 `test_framework.*` 场景族。
- **验证**：
  - `make regen-test-catalog && make check-test-catalog && make check-scenarios`
  - `python3 -m unittest qemutests.test_scenario_owner qemutests.test_scenario_catalog qemutests.test_catalog_gen` 全绿。
- **回滚与兼容**：`config/test-catalog.json` 由 `scan_tests.py` 确定性生成；未修改测试执行逻辑，仅增强元数据与场景映射，随时可回退。

---

### M10：防漂移门禁收紧与旧路径退役（Closeout）

- **静态门禁收紧**（仅在 M1–M9 全部合入并通过回归后启用 fail-closed）：
  - `qemutests/assertion_policy_audit.py`：新增 AST 规则禁止 `qemutests/*.py`（排除 `harness/` 与 `test_*.py`）引入 `ProcessSession` 启动 QEMU、裸 `subprocess.Popen` 启动 `qemu-system-*` 或写出 `schema_version=1` 的 `RunReport`。
  - `tools/tests/scan_tests.py`：启用 fail-closed 校验，要求所有 `host` 测试具备 `HOST_CASE`、所有 `systest` 使用 `SYSTEST_CASE`、所有 `kernel_selftest` 使用 `KTEST_CASE`、且 `scenarios` 非空（零豁免白名单）。
- **文档与收尾**：
  - 更新 `docs/testing/testing-policy.md` 与 `docs/roadmap.md`，标记 TEST-3 全量收口。
- **终验门禁**：
  - `make PROFILE=x86_64-clang -j4 test`
  - `make PROFILE=x86_64-clang validate-uefi` 与 `make PROFILE=aarch64-clang build-uefi`
  - 双架构 QEMU 核心套件全绿。
- **回滚与兼容**：门禁规则收紧为独立单提交，如 CI 出现未预料回归可单独回退门禁提交而不影响 M1–M9 已迁移代码。
