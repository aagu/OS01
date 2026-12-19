# OS01 测试体系终态收敛架构设计方案（TEST-2）

**日期**：2026-12-19  
**基线提交**：`591764f`（`fix(ci): repair host contract, AP idle probe, and user build fixture`）  
**前置基础**：`TEST-1`（`docs/superpowers/specs/2026-12-18-test-framework-v2-observability-design.md`）已落地 `OS01EV v2`、`pvpanic`、QMP 取证、`user/testd`、`MachineSession` 及 `ktest_config` / `fw_cfg` 基础设施。

---

## 1. 背景与现状量化

OS01 当前测试体系已经具备较强的覆盖深度与合规门禁（`docs/testing/testing-policy.md`），但长期按特性增量叠加导致**目标碎片化、构建矩阵膨胀、旧驱动与新框架并存**三大结构性成本。基于当前主干（`591764f`）实测数据如下：

| 维度 | 现状实测值 | 核心结构性痛点 |
| :--- | :--- | :--- |
| **`hosttests` 源码与目录** | `hosttests/cases/` 共 370 个 `.c`；`config/test-catalog.json` 含 371 条 `host` 项（含 `runtime/selftest/test_udivti3.c` 及 3 个一源两编文件） | 仅 145 个 `.c` 写入 `@os01-test` 元数据，225 个未迁移；`config/test-bridge.json` 仍留 226 条 legacy 项，`hosttests/mk/*.mk` 共 20 文件 11,599 行手写构建规则 |
| **`hosttests` 粒度与编译开销** | 几乎 1 个 `.c` 编译链接 1 个独立 `.elf` | 已迁移的 145 个文件里就有 40 个无自定义 `link:` 的纯逻辑用例，以及多组共享完全相同 `link:`/mock 配置的用例，重复编译链接开销大 |
| **`KTEST_FAILPOINT()` 落地度** | `kernel/include/selftest/ktest.h` 已定义，`kernel/selftest/ktest_config.c` 与双架构 `fw_cfg.c` 已实现；**业务内核与 `qemutests/` 引用数为 0** | 1) `kernel/core/main.c:104` 的 `ktest_config_init()` 位于 `arch_boot_memory()`（L92）与 `arch_pre_subsys_selftest()`（L95）**之后**，早期启动/内存故障无法使用；2) `.ktest_cases` 链接器段虽已声明，但无任何 C 代码遍历调度 |
| **`qemutests` 套件与镜像矩阵** | `qemutests/` 共 206 个 `.py`（214 文件）；`TEST_MANIFEST` 47 条 suite，`test-catalog.json` 含 53 `qemu_e2e` / 90 `harness` / 18 `static` / 8 `contract` | 大量故障/变体套件（`aarch64-m1-*` 5 个、`aarch64-sched*` 5 个、`boot-*` 5 个的负向故障矩阵、`driver-model`、`resolution-fault`、`arch10-capacity`、`arch6-fsstress`、`terminal-present` 等）仍依赖独立编译宏与镜像重编 |
| **`MachineSession` 迁移度与防漂移门禁** | 仅约 10 个 E2E runner 接入 `qemutests/harness/machine.py`；`assertion_policy_audit.py:479-496` 的 `find_console_scrape_hits()` 写在 `__main__` 之后尚未接入主流程 | 其余三十余个套件仍用旧串口抓取/自定义循环，连带拖住约 41 个旧 runner 绑定的假串口单测（90 个 `harness` 单测中约 49 个属构建/策略/契约单测，约 41 个属 runner 单测） |
| **跨层目录粒度** | `test-scenarios.json` 共 514 条场景（`host`: 373、`kernel_selftest`: 54、`systest`: 42、`qemu_e2e`: 34 等） | `test-catalog.json` 中 `kernel_selftest` 仅 1 条总入口、`systest` 为 0 条子用例入口，无法对 `hosttests`/`qemutests` 与内核自测/系统测试做自动化交叉审计 |

---

## 2. 终态愿景、设计目标与非目标

### 2.1 终态目标（End-State Targets）

1. **宿主测试声明式收敛 + 零断言损失的聚合二进制**：
   - `config/test-bridge.json` 条目数归零并彻底退役；`hosttests/mk/*.mk` 从 11,599 行手写规则收敛为极薄的公共构建规则 + 全自动生成 `mk/generated/test-link-rules.mk`。
   - 宿主测试二进制数从 **371 个** 收敛至 **~80–120 个按“子系统 + 兼容编译/Mock 配置”聚合的 Suite Binary**，**断言总数零减少**，仅消除冗余二进制与重复链接。
2. **单构建多故障的内核测试矩阵**：
   - 测试镜像收敛为清晰的正交组合（生产镜像、`KERNEL_SELFTEST=1` 镜像、统一 `OS01_USERSPACE_TEST=1` 用户态测试镜像，以及按需独立的 `DOOM_TEST=1`），**消除全部单故障/单用例编译期宏**（含 `AARCH64_M1_*`、`AARCH64_SCHED_*`、`BOOT_FAILURE_TEST`、`BOOT_CONTRACT_TEST`、`BOOT_SERVICES_TEST`、`X86_BOOT_IRQ_TIME_TEST`、`X86_SMP_BOOT_TEST`、`DRIVER_MODEL_FAULT`、`FB_RESOLUTION_TEST`、`CAPACITY_TEST`、`ARCH6_FSSTRESS_TEST`、`TERM_PRESENT_TEST` 等）。
   - `ktest_config_init()` 拆分为两阶段初始化以覆盖早期内存/启动故障，`.ktest_cases` 链接器段成为双架构统一的内核自测调度入口。
3. **QEMU 测试全量统一到 `TEST-1` 栈并精简套件与旧单测**：
   - 100% `qemu_e2e` runner 迁入 `MachineSession` + `OS01EV v2`（+ 必要时 `testd`），并将 `find_console_scrape_hits()` 接入 `assertion_policy_audit.py` 主流程，最终收敛到全量零豁免。
   - 同构套件与多故障变体收敛为参数化矩阵套件（`TEST_MANIFEST` 从 47 条收敛至 **~20–25 条**）；随旧 runner 退役约 35–41 个绑定旧驱动的 `harness` 单测。
4. **全链路子用例级目录与合规跨层治理**：
   - `config/test-catalog.json` 覆盖 `host`、`kernel_selftest`（子用例级）、`systest`（子用例级）、`qemu_e2e`、`harness`、`static`、`contract`，所有跨层覆盖均通过 `test-scenarios.json` 的 `distinct_risk` 显式治理。

### 2.2 非目标（Non-Goals）

- **不以牺牲覆盖率为代价静默删测试**：严格遵守 `docs/testing/testing-policy.md §5.2`，任何用例合并必须先证明断言已完整迁移（或 `overlap_decision` 指向合法 `replacement`）。
- **不破坏跨层防御深度**：遵守 `testing-policy.md §5.3`，对具备 `distinct_risk` 的跨层覆盖（如 Host 算法单测 + QEMU 硬件集成测试）予以保留，不强行合并。
- **不引入实机副作用与架构边界违规**：生产构建（未定义 `OS01_SELFTEST` / `OS01_TEST_FAULT`）下 `KTEST_FAILPOINT()` 保持常量折叠为 `(0)`；`boot/uefi/` 严禁引用 `kernel/` 头文件（遵守 `boot_boundary_audit.py` 与 `ARCH-9`）；`user/testd` 仅在测试镜像下打包。
- **不破坏对外兼容目标契约**：`AGENTS.md` / `docs/build/build.md` 要求的顶层保留目标（如 `make test-host`、`make test-kernel-selftest`、`make test-syscall`、`make check-scenarios`）保持入口可用。

---

## 3. 总体终态架构

```text
┌──────────────────────────────────────────────────────────────────────────────┐
│                 Single Source of Truth: 源码内嵌声明 + 场景目录                 │
│  hosttests/cases/*.c (@os01-test)  |  kernel/selftest/**/*.c (KTEST_CASE)    │
│  user/systest/test_*.c (SYSTEST_CASE) | qemutests/suites.py (TEST_MANIFEST)  │
└───────────────────────────────┬──────────────────────────────────────────────┘
                                │ tools/tests/scan_tests.py (统一扫描)
                                ▼
┌──────────────────────────────────────────────────────────────────────────────┐
│  生成物（CI 零漂移校验）                                                       │
│  - config/test-catalog.json   (全层 + kernel_selftest/systest 子用例级)        │
│  - mk/generated/test-registry.mk & test-link-rules.mk (零 test-bridge.json)   │
│  - qemutests/scenario_catalog.py --check (支持多场景 -> 单聚合二进制+subcase)   │
└───────────────────────────────┬──────────────────────────────────────────────┘
                                │
        ┌───────────────────────┴───────────────────────┐
        ▼                                               ▼
┌──────────────────────────────┐        ┌──────────────────────────────────────┐
│ Layer 1: hosttests (Host)    │        │ Layer 2/3: QEMU + Kernel + Systest   │
│ - 按(子系统, 构建配置签名)聚合 │        │ - 统一镜像: NORMAL / SELFTEST /      │
│ - 保持 Mock / -D .o 严格隔离  │        │   USERSPACE_TEST (+ 按需 DOOM)        │
│ - 单二进制支持 --case=<id>    │        │ - 两阶段 ktest_config_init (fw_cfg /  │
│ - ~80-120 Suite Binaries     │        │   boot_ext optional TLV)             │
│   (断言 100% 保留)            │        │ - .ktest_cases 统一调度 + KTEST_FAILPOINT│
└──────────────────────────────┘        │ - 100% MachineSession + OS01EV v2    │
                                        │ - ~20-25 参数化 Suite + 瘦身 harness  │
                                        └──────────────────────────────────────┘
```

---

## 4. 支柱一：`hosttests` 终态设计

### 4.1 清空 `config/test-bridge.json`、`scan_tests.py` 扩展与 `hosttests/mk/*.mk` 收口

当前 226 条 legacy 条目按子系统集中在 `sched`(44)、`memory`(37)、`fs`(24)、`libc`(22)、`gui`(20)、`intr`(19)、`display`(15)、`drivers`(13)、`monitor`(10)、`doom`(7)、`net`(6)、`terminal`(5)、`framework`(4)。终态演进方案：

1. **扩展 `tools/tests/scan_tests.py` 元数据与规则生成能力**：
   - 扩展 `ALLOWED_FIELDS`（当前 L64-80）：补充 `acceptance`、`sources`（多源/聚合二进制）、`prod_sources`、`cflags`、`defines`、`include_dirs`、`mock_headers`、`variants`、`subcases`、`isolation`。
   - 改造 `parse_manifests()`（当前 L353-355 仅调用 `_C_BLOCK_RE.search(text)` 返回首个块）：改为 `_C_BLOCK_RE.finditer(text)`，原生支持单个 `.c` 文件声明多个 `@os01-test` 块（覆盖 `test_poll_capacity.c`、`test_syscall_dispatch.c`、`test_user_log.c` 三个一源多编文件）。
   - 解除 `scan_tests.py`（当前 L592-594）对 `$(TEST_BLD)/{tid}.o: $(TEST_CASES)/{tid}.c` 的 1:1 文件名硬编码：改为按目标 ID 与源路径生成隔离对象规则 `$(TEST_BLD)/{tid}/{src_hash}.o`，彻底兼容一源多编与多文件聚合二进制，并天然满足 `testing-policy.md §3.2` 与 `test_different_mock_flags_do_not_share_object` 的 `.o` 隔离不变量。
2. **元数据全覆盖与手写 `.mk` 收口**：
   - 将剩余 225 个 `hosttests/cases/**/*.c` 与 `runtime/selftest/test_udivti3.c` 全部迁入 `@os01-test`。
   - `hosttests/mk/<subsys>.mk` 中逐用例的编译链接规则全部由 `mk/generated/test-link-rules.mk` 接管，仅保留 `common.mk`、`depfiles.mk`、`registry.mk`、`runner.mk` 与共享 link profile 定义，总行数从 11,599 行压至 `< 1,500` 行。
3. **完整退役 `config/test-bridge.json` 及其全部硬依赖**：
   - 改造 `tools/tests/scan_tests.py:_load_bridge_raw()`（当前 L480-483 缺失即抛 `ScanError`）：当 `bridge_path` 省略或空时走纯扫描路径，随后移除 bridge 加载逻辑与 `tools/tests/export_legacy_bridge.py`。
   - 同步迁移或退役全部 7 个强依赖 `config/test-bridge.json` 的测试模块：
     - `qemutests/test_bridge_export.py`（随 bridge 退役删除）；
     - `qemutests/test_build_flag_names.py`（L64-70 改为从 `config/test-catalog.json` / `qemutests/suites.py` 读取 suite 入口）；
     - `qemutests/test_catalog_gen.py`、`qemutests/test_link_rules.py`、`qemutests/test_scan_tools.py`、`qemutests/test_scenario_pilot.py`、`qemutests/test_timing_policy.py`（移除对 `config/test-bridge.json` 的读取断言，改为直接验证 `scan_tests.py` + `config/test-catalog.json`）。

### 4.2 零断言损失的聚合二进制（Suite Binary）模型

**合并判定准则（Build-Config Signature Equivalence）**：
两个宿主用例允许合并进同一个 Suite Binary，当且仅当满足：
1. 属于同一 `subsystem` 且均为 `protocol-or-legacy` 退出模式。**`expected-failure`（如 `test_framework_contract`）与 `exit-status`（如 `test_runtime_udivti3`、`test_page_table_runner`）不得与 `protocol-or-legacy` 混编**；`exit-status` 用例默认保持独立，仅当显式将其改造为 `test_framework.h` 协议输出并更新 `acceptance: protocol-or-legacy` 后，才可并入聚合二进制（严格遵守 `testing-policy.md §4.2` 关于 `exit-status` 无标准输出的契约）；
2. 编译期配置签名 `(prod_sources, cflags, defines, include_dirs, mock_headers)` 完全一致——若存在不同 `-D` 宏或冲突 mock 桩，必须先将桩代码参数化为运行时开关，或保留在不同聚合分组中，**绝不违反 Mock 隔离原则**；
3. **状态隔离与静态变量重置**：除遵守 `testing-policy.md §3.3` 的 `malloc_balance_zero` / `slab_balance_zero` 外，聚合二进制中的子用例若包含文件级可变 `static` 状态，必须显式提供 `reset_fn` fixture 钩子在每次子用例前重置；对难以纯函数化重置或涉及全局信号/崩溃路径的用例，声明 `isolation: fork`（由 runner `fork()` 子进程隔离执行）或保持独立二进制。

**聚合二进制运行时接口**（扩展 `hosttests/include/test_framework.h` 与 `hosttests/mk/framework.mk`）：
- 新增 `HOST_CASE(suite_id, case_id, setup_fn, fn, teardown_fn)` 静态注册宏（借助构造段或显式注册表）。
- 单个聚合二进制支持：
  - 默认无参运行：按注册顺序（或 `--shuffle[=seed]`）执行全部子用例，每个子用例前后执行 fixture reset 与内存平衡断言，输出标准 `Total: N | Passed: N | Failed: 0`；
  - `--list`：输出全部注册 `case_id`；
  - `--case=<case_id>`：单跑指定子用例，保持 `make test-<subsys>-host CASE=<id>` 的精准调试体验。
- **优先可合并池**：已迁入 `@os01-test` 的 40 个无自定义 `link:` 纯逻辑用例与共享同 `link:` 分组可立即试点；226 条 legacy 迁完后，全量按 `(subsystem, build_signature)` 归并，目标将 371 个二进制压至 **~80–120 个**。

### 4.3 `test-scenarios.json` 多对一映射与契约门禁演进

- **已验证的现行兼容机制**：`qemutests/scenario_catalog.py:249-255` 的 `validate_host_mapping()` 检查 `entry_id in selectors`（每个 `host` 目录项至少被 1 条 `host` 场景认领），**天然允许 N 条场景的 `primary.selector` 指向同一个聚合二进制 ID**。
- **精细追溯扩展**：
  - 在 `test-scenarios.json` 的 `primary` 对象中新增可选字段 `subcase`（如 `{"layer": "host", "selector": "host_memory_core", "subcase": "brk_pages"}`）。
  - `scan_tests.py` 将聚合二进制的 `subcases: [...]` 列表写入 `config/test-catalog.json` 对应条目（数据源为源码内 `HOST_CASE(...)` 静态扫描，并由构建后 `--list` 一致性抽检兜底）。
  - 同步扩展 `qemutests/scenario_catalog.py` 的 `validate_catalog()` 与 `validate_host_mapping()`：校验每个 `host` 目录项 `id` 至少被 1 条场景认领，且当场景声明 `subcase` 时该值必须存在于对应 catalog 条目的 `subcases` 列表中。
- **`test_host_build_contract.py` 的 6 个硬编码锚点**（L226-228, L243-244）：保留 `expected-failure`（`test_framework_contract`）与 `exit-status`（`test_runtime_udivti3`、`test_page_table_runner`）锚点；将 `protocol-or-legacy` 断言从旧单文件名（`test_switch_complete`、`test_kthread_ctor`、`test_sched_layout_offsets`）更新为对聚合二进制 ID 及其 `subcases` 的断言，避免阻断 `sched` 合并。

---

## 5. 支柱二：内核测试去宏化与运行时故障矩阵

### 5.1 修正 `ktest_config_init()` 启动时序（两阶段初始化与 `boot_ext` ABI）

**现状缺陷**：当前 `kernel/core/main.c:104` 在 Step 5（`arch_boot_devices()` 前）调用 `ktest_config_init()`，而 Step 2（`arch_boot_memory(bootctx)`，L92）与 Step 2.5（`arch_pre_subsys_selftest(bootctx)`，L95）均已执行完毕，导致 `aarch64-m1-*`（页表/arena 耗尽、稀疏 RAM）和早期 `boot-failure` 无法命中 `KTEST_FAILPOINT()`。

**终态设计**（纯静态 BSS，零动态内存分配，严格遵守 `boot_boundary_audit.py` 与 `ARCH-9`）：
1. **Stage 1（`ktest_config_init_early(bootctx)`，置于 `arch_early_init(bootctx)` 之后、`arch_boot_memory(bootctx)` 之前）**：
   - **x86_64**：仅在检测到虚拟化标志（`CPUID.1:ECX[31]`）后，直接经 I/O 端口 `0x510`/`0x511` 读取 `opt/os01/test`（无需堆内存与设备子系统）。
   - **AArch64**：由于 `arch_boot_memory()` 之前尚未建立内核设备 MMIO 映射，由 UEFI 引导程序（`boot/uefi/`）在 `ExitBootServices` 前从 FDT 解析 `qemu,fw-cfg-mmio` 读取 `opt/os01/test`（或从 UEFI `LoadOptions` cmdline 读取），经新增的 `boot_ext` **可选 TLV 记录**透传给内核：
     - **ABI 定义位置**：`shared/include/arch/aarch64/boot_ext.h`（严禁 `boot/uefi/` 引用 `kernel/` 头文件，满足 `boot_boundary_audit.py`）；
     - **TLV 规格**：归属 `BOOT_EXT_NS_COMMON`（或 `BOOT_EXT_NS_AARCH64`），8 字节对齐，负载上限 256 字节（与 `KTEST_FW_CFG_BUF_MAX` 对齐，含 NUL 终止）；
     - **Flags 规则**：**严禁设置 `BOOT_EXT_FLAG_REQUIRED`**（flags 置 `0`）。这样既不影响现有 `aarch64_boot_ext_check_required_at()`（`shared/include/arch/aarch64/boot_ext.h:470-532`）的严格 required 校验，又保证生产内核在无 `OS01_SELFTEST` 时自动静默忽略该 TLV，零实机风险。
2. **Stage 2（`ktest_config_init()`，保留在 Step 5，幂等）**：若 Stage 1 已加载则直接返回；否则走 `arch_fw_cfg_read_file("opt/os01/test", ...)` 兜底。
3. **键名与参数扩展统一**：明确 **`opt/os01/test`** 为代码与文档的唯一 `fw_cfg` 键名（修正 `TEST-1` 历史文档中的 `opt/os01.test`）；扩展 `kernel/selftest/ktest_config.c` 支持 `ktest.case=<id>` 与 `ktest.param=<k=v>`（保留 `KTEST_FW_CFG_BUF_MAX = 256` 静态上限）。

### 5.2 `.ktest_cases` 链接器段统一调度器

当前双架构 `linker.ld` 已定义 `__ktest_cases_start` / `__ktest_cases_end`，但 `kernel/selftest/selftest.c` 仍采用手工调用列表。终态新增 `kernel/selftest/ktest_runner.c`：

- 扩展 `kernel/include/selftest/ktest.h` 的 `struct ktest_case`，增加 `enum ktest_phase phase`（`PRE_SUBSYS`、`POST_DEVICES`、`POST_SMP`）与 `uint32_t flags`（`KTEST_FLAG_DESTRUCTIVE`、`KTEST_FLAG_AARCH64_ONLY`、`KTEST_FLAG_X86_ONLY`）。
- 提供统一调度函数 `int ktest_run_phase(enum ktest_phase phase)`：
  - 遍历 `[__ktest_cases_start, __ktest_cases_end)`；
  - 按 `ktest_suite_filter()` / `ktest_case_filter()` 过滤（默认运行全部非 `DESTRUCTIVE` 用例；显式指定 `ktest.suite=<s|all>` 或 `ktest.case=<id>` 时精确运行目标用例，允许运行 `DESTRUCTIVE` 用例）；
  - 每个用例起止自动通过 `testchan_emit_json()` 发送 `OS01EV v2` 的 `CASE_START` / `CASE_END` 帧；
  - 若 `ktest_expect_panic()` 为真，触发预期 panic 时经 `pvpanic` + QMP `GUEST_PANICKED` 闭环验收，不再依赖串口字符串抓取。

### 5.3 编译期测试/故障宏完整收敛矩阵

| 现行 Make 选择器 / C 编译宏 | 终态归宿 | 改造方式 |
| :--- | :--- | :--- |
| `AARCH64_M1_TEST`（C 宏：`AARCH64_M1_TABLE_EXHAUST`、`AARCH64_M1_SPARSE`、`AARCH64_M1_AP_BAD_ROOT`、`AARCH64_M1_ARENA_EXHAUST`、`AARCH64_M1_RAM`） | **移除** | 改为 Stage 1 驱动的 `KTEST_FAILPOINT("aarch64.m1.*")`（在 `boot_direct_map.c`、`page_table_selftest.c`、`ram.c`、`smp.c` 中替换 `#ifdef`） |
| `AARCH64_SCHED_TEST` / `AARCH64_AP_SCHED_TEST` / `AARCH64_SCHED_TICK_TEST` / `AARCH64_SMP_TEST_NO_ACK_CPU` / `AARCH64_SYNC_FAULT_TEST` / `AARCH64_SERROR_TEST` | **移除** | 迁入 `.ktest_cases`（`KTEST_CASE(aarch64_sched, ...)`）+ `KTEST_FAILPOINT("aarch64.smp.no_ack")` / `sync_fault` / `serror` |
| `BOOT_FAILURE_TEST`（`BOOT_FAILURE_CASE`）、`BOOT_CONTRACT_TEST`、`BOOT_SERVICES_TEST`、`X86_BOOT_IRQ_TIME_TEST`、`X86_SMP_BOOT_TEST` | **移除** | 将 `kernel/selftest/boot_*_fixture.c` 中 17+ 组编译期故障分支改为 Stage 1/2 `KTEST_FAILPOINT("boot.*")` + `ktest.suite=boot_*`，复用 `TEST_SELFTEST_IMAGE` 单次编译运行全矩阵 |
| `DRIVER_MODEL_FAULT` | **移除** | 改为 `KTEST_FAILPOINT("driver_model.*")` 运行时注入，消除多故障镜像重编 |
| `FB_RESOLUTION_TEST=1` | **移除** | 改为 `KTEST_FAILPOINT("fb.resolution.*")`，同时清除 `mk/components/sysroot.mk:75-79` 对 `FB_RESOLUTION_TEST` 的头文件缓存键污染 |
| `CAPACITY_TEST=1` / `ARCH6_FSSTRESS_TEST=1` | **移除** | 迁入 `.ktest_cases` + `ktest.suite=arch10_capacity` / `arch6_fsstress` + `ktest.param=...`，复用 `TEST_SELFTEST_IMAGE` |
| `TERM_PRESENT_TEST=1` | **移除** | 改由 `user/testd` 计划参数或环境变量触发，复用统一用户态测试镜像 |
| `X86_INTR_FAULT_TEST_*`（`BP`/`NMI`/`TRACE_READ`/`TRACE_BAD_FP`） | **收敛** | 将 `opt/os01/intr-wrap-case` 统一并入 `opt/os01/test` 的 `ktest.fault=x86.intr.*`；因链接期 `--wrap` 需替换生产符号，仅保留单一 `INTR_WRAP_TEST=1` 总开关（单份测试镜像跑 4 个故障场景） |
| **顶层镜像族收敛**（替代原 `OS01_SYSTEST` + `OS01_NETTEST` + `OS01_TESTD` + `INITTAB_FILE` 冲突组合） | **收敛为 3+1 标准镜像** | 1) `NORMAL_IMAGE`（生产镜像，零测试宏）；<br>2) `TEST_SELFTEST_IMAGE`（`KERNEL_SELFTEST=1`，覆盖全部内核自测与 `KTEST_FAILPOINT` 故障矩阵）；<br>3) `TEST_USERSPACE_IMAGE`（新增单一正交开关 **`OS01_USERSPACE_TEST=1`**，在 `Makefile` 与 `mk/project.mk` 中映射到单一无空格 slug `IMAGE_VARIANT := userspace-test`、`USER_VARIANT := userspace-test` 与统一 `INITTAB_FILE := config/inittab.testd`，打包 `testd` + `systest` + `nettest` 供 `/etc/test.plan` 动态分发，彻底规避原 `Makefile:22-27` 覆写 `INITTAB_FILE` 及 `mk/project.mk:237-260` 拼接空格/无分隔符冲突）；<br>4) `TEST_DOOM_IMAGE`（`DOOM_TEST=1` 按需独立，避免大资源包拖慢常规测试镜像构建） |

---

## 6. 支柱三：`qemutests` 终态设计

### 6.1 套件合并与参数化矩阵

将 `qemutests/suites.py` 的 47 条 `TEST_MANIFEST` 收敛至 **~20–25 条**，分为两类合并：

1. **同域单构建多故障矩阵收敛（依赖支柱二 `KTEST_FAILPOINT` + `fw_cfg`）**：
   - `boot-contract`、`boot-failure`（17-run 矩阵）、`boot-irq-time`、`boot-lifecycle`、`boot-services`：在将其 5 组编译期故障宏迁入 `KTEST_FAILPOINT("boot.*")` 后，合并为统一套件 `boot-x86`（正常路径复用 `NORMAL_IMAGE`，故障矩阵单次构建 `TEST_SELFTEST_IMAGE` + `fw_cfg` 循环启动，支持 `--subsuite=contract,failure,irq-time,lifecycle,services`）；
   - `aarch64-m1-*`（5 条）收敛为 1 条 `aarch64-m1-matrix`（单次构建 `TEST_SELFTEST_IMAGE`，循环注入 5 组 `ktest.fault=aarch64.m1.*`）；
   - `aarch64-sched`、`aarch64-sched-ap`、`aarch64-sched-ap-fatal`、`aarch64-sched-tick`、`aarch64-sched-wake`（5 条）收敛为 `aarch64-sched-matrix`；
   - `aarch64-no-ack`、`aarch64-sync-fault`、`aarch64-serror`、`aarch64-gic-spi`、`aarch64-m3-probe` 收敛为 `aarch64-platform-matrix`；
   - `driver-model`、`arch10-capacity`、`arch6-fsstress` 收敛为复用 `TEST_SELFTEST_IMAGE` 的参数化矩阵入口。
2. **共享用户态镜像与同构展示套件合并（依赖 `OS01_USERSPACE_TEST=1` + `testd`）**：
   - `phase-0`、`phase-0.init-pid1`、`inittab-phase`、`init-backoff` 收敛为 `init-lifecycle`；
   - `gfx`、`gui`、`gui-desktop`、`resolution`、`resolution-fault` 收敛为 `gui-display`（正常路径复用 `TEST_USERSPACE_IMAGE` + `testd`，分辨率故障通过 `fw_cfg` 注入）；
   - `terminal-present` 并入 `terminal-wm`（通过 `/etc/test.plan` 参数切换断言模式）；
   - `systest`、`systest-repeat`、`x86_64_systest_repeat`、`network` 收敛为 `userspace-systest`（通过 `/etc/test.plan` 控制子集与重复次数）。

### 6.2 剩余 Runner 迁入 `MachineSession` 与防漂移门禁真正落地

- 所有 `qemu_e2e` runner 统一使用 `qemutests/harness/machine.py` 的 `MachineSession`（统一管理 QEMU 启动、`-chardev file` 事件通道、QMP 自动取证 `forensics.json`、`pvpanic` 崩溃判定、`fw_cfg` 注入与 `disk_inspect`）。
- 废弃 `qemutests/run_test.py`（63KB）中的旧串口正则抓取循环与自定义 `Popen` 胶水，以及 `qemutests/aarch64_uefi_smp.py`（66KB）中的多 flavor 拼接逻辑，改为薄入口 + 共享 `MachineSession` 编排器。
- **修复并启用 `no-freeform-console-scrape` 门禁**：
  1. 修正 `qemutests/assertion_policy_audit.py:479-496` 中 `find_console_scrape_hits()` 定义在 `__main__` 之后未被调用的缺陷，正式接入 `run_audit()` 与 `main()`；
  2. 在 `config/assertion-exemptions.json` 中为尚未迁移的旧 runner 登记带过期条件的临时 `console-scrape-legacy` 豁免条目（同步修正 `docs/testing/testing-policy.md:139` 对当前 4 条 `structural-invariant` 豁免的文档计数漂移）；
  3. 随着每批旧 runner 迁入 `MachineSession` + `OS01EV v2`，同步删除其临时豁免条目，终态实现全量零豁免强制拦截。

### 6.3 `harness` 90 个单测的精准分类与瘦身

对现有 90 个 `harness` 单测做严格二分，**避免误删高价值契约测试**：

- **保留并收敛类（~49 个）**：测试构建契约、场景目录、断言策略、符号表/链接器边界、公共 harness 核心（`machine.py`、`forensics.py`、`disk_inspect.py`、`qemu_cmd.py`、`os01ev` 解析器）。保留其全部断言，按主题将过于零碎的小单测合并到对应模块单测文件。
- **随旧 runner 退役类（~41 个）**：绑定旧串口解析与旧 runner 胶水的庞大单测（如 `test_resolution_switcher.py` 132KB、`test_run_test_harness.py` 108KB、`test_aarch64_harness.py` 86KB、`test_gui_runner.py` 80KB、`test_terminal_present_runner.py` 50KB 等）。严格执行“先迁 runner 并删除旧假串口解析函数，再退役对应单测”，由公共 `test_machine_session.py` + `test_os01ev_v2.py` + 轻量矩阵配置单测覆盖新路径。

---

## 7. 支柱四：全链路子用例目录与跨层重叠治理

### 7.1 `kernel_selftest` 与 `systest` 子用例级目录化

扩展 `tools/tests/scan_tests.py` 的 `scan_tree()`（当前 L455-465 仅非递归扫描 `kernel/selftest/test_*.c` 且不扫描 `user/systest/`）与 `user/systest/systest.h`：
- **内核自测**：递归扫描 `kernel/selftest/**/*.c` 中的 `KTEST_CASE(suite, id, phase, flags, fn)` 与配套 `/* @os01-ktest scenarios: [...] */` 注释，在 `config/test-catalog.json` 中生成 `layer: "kernel_selftest"` 的子用例级条目（如 `ktest.<suite>.<id>`）。
- **用户态系统测试**：在 `user/systest/systest.h` 中新增 `SYSTEST_CASE(suite, id, fn)` 注册宏统一 `user/systest/test_*.c` 登记方式，`scan_tests.py` 扫描并生成 `layer: "systest"` 的子用例级条目（如 `systest.<suite>.<id>`）。

### 7.2 跨层重叠审计闭环

- 补齐子用例目录后，`qemutests/scenario_catalog.py --check` 对 `kernel_selftest`（54 条场景）与 `systest`（42 条场景）执行与 `host` 相同的双向存在性校验。
- 新增静态交叉报告命令 `make audit-test-overlap`：按 `component` + `scenarios` 列出被多层或多用例同时覆盖的场景，逐项核验 `supporting[].distinct_risk`：
  - 具备独立失效风险（如 Host 测纯算法边界 vs QEMU 测实机页表/中断/DMA）：按 `testing-policy.md §5.3` 显式标记 `retain` 并保留；
  - 属于纯影子重实现（类似已退役的 `test_slab_basic.c`）或无独立风险的同层/跨层重复：吸收独有断言后标记 `merge` / `remove` 并指向 `replacement`。

---

## 8. 风险、安全边界与缓解措施

| 风险项 | 影响 | 缓解与回滚策略 |
| :--- | :--- | :--- |
| **AArch64 Stage 1 `boot_ext` TLV 破坏启动边界或生产镜像** | `boot_boundary_audit.py` 报错或生产内核拒收未知 TLV | 结构体严格定义在 `shared/include/arch/aarch64/boot_ext.h`、8 字节对齐且 `flags = 0`（非 `REQUIRED`）；先用 `aarch64-m1-ram` 单例验证再批量迁移 |
| **聚合 `hosttests` 二进制引入静态变量或堆状态污染** | 单个用例泄漏静态全局变量导致后续用例假失败 | 强制每用例前后执行 fixture reset + `malloc_balance_zero` / `slab_balance_zero`；含可变全局静态状态的用例要求显式 `reset_fn` 或 `isolation: fork`；CI 开启 `--shuffle` 探测隐式依赖 |
| **合并 QEMU 套件后单次失败定位变慢或超时放大** | 大套件超时拖垮多个子场景诊断 | 所有聚合套件按子用例发送 `OS01EV v2` `CASE_START`/`CASE_END` 帧；支持 `--subsuite=` / `ktest.case=` 单跑；单阶段超时与总超时分开计费 |
| **移除旧 Make 宏或 `test-bridge.json` 破坏既有校验脚本** | 7 个测试脚本或外部命令失效 | 先升级 `test_build_flag_names.py` 等 7 个脚本脱离 bridge，再删 bridge；对退役单故障宏保留 1 个迭代周期的友好报错提示并引入退役宏 denylist 门禁 |
| **删除旧 `harness` 单测误伤仍在使用的辅助逻辑** | 失去对 CLI/参数拼装的快速离线回归 | 严格执行“先迁 runner 并删旧解析函数，再删对应单测”，并核对 `test_machine_session.py` 已覆盖新参数拼装逻辑 |

---

## 9. 终态验收指标与门禁清单

| 指标项 | 当前基线（`591764f`） | 终态目标 | 自动化验收门禁 |
| :--- | :--- | :--- | :--- |
| `config/test-bridge.json` 条目数 | 226 | **0**（文件及 7 处旧依赖全部清理） | `make check-test-catalog` + `test_catalog_gen.py` |
| `hosttests/mk/*.mk` 总行数 | 11,599 | **< 1,500** | `wc -l hosttests/mk/*.mk` |
| `hosttests` 独立二进制数 | 371 | **80 – 120**（断言总数 ≥ 基线） | `make print-host-test-inventory` + 断言计数基线比对 |
| `KTEST_FAILPOINT()` 业务引用 / 单故障编译宏 | 0 处 / 20+ 宏 | 覆盖全部内核故障点 / **0 单故障宏** | 新增 `test_retired_build_flags.py` denylist 负向门禁 + `test_build_flag_names.py`（切至 catalog）+ 生产内核 `llvm-nm` 0 引用校验 |
| `TEST_MANIFEST` QEMU 套件数 | 47 | **20 – 25** | `qemutests/suites.py` + 双架构 CI 绿灯 |
| `MachineSession` 覆盖率 & `no-freeform-console-scrape` | ~10 runner / 死代码未接入 | **100% E2E runner / 接入主流程且零豁免** | `qemutests/assertion_policy_audit.py` |
| `harness` 单测数 | 90（~41 旧 runner） | **~45 – 55**（纯契约/公共框架） | `make test-harness` |
| `kernel_selftest` / `systest` 目录粒度 | 1 条总入口 / 0 | **100% 子用例级条目** | `make check-scenarios` + `make audit-test-overlap` |
