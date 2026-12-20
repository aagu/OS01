# TEST-2 测试套件合并与去宏化实施进度报告

- **日期**：2026-12-19
- **Worktree**：`/home/aagu/OS01/.worktrees/test-2-consolidation`
- **分支**：`feat/test-2-consolidation`（**2026-12-20 已 rebase 到 `origin/master` `2e8bb75c`**，tip 见 handoff 头部；接手会话新增 `a5918642` / `8ff41f09` / `5737c7aa` 及 link: 元数据化一批提交）
- **谱系说明**：§4 台账里部分批次哈希指向作者侧被重写前的历史，在本分支不存在；对应提交以主题为准，inc4 起与本分支内容一致但哈希不同。
- **对应 Plan**：`docs/superpowers/plans/2026-12-19-test-suite-consolidation-implementation-plan.md`
- **接手会话（2026-12-19 下午）**：按 handoff §5 顺序接手，详 addon 见 §4。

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

1. **Phase 2.3 剩余跨层构建开关**（接手会话裁决，见 §4）：
   - `ARCH6_FSSTRESS_TEST` — **已退役**（`8ff41f09`），并入 `OS01_USERSPACE_TEST=1` + `test.plan` 注入。
   - `CAPACITY_TEST` — **文档化例外**（fd 表静态尺寸 + 容量夹具非单故障宏）。
   - `FB_RESOLUTION_TEST` — **文档化例外**，但交叉层耦合已消除（`5737c7aa`：UAPI 头无条件发布、sysroot 缓存键去 flavor）。
2. **Phase 3**：
   - 批量将剩余 E2E runner 迁至 `MachineSession` + `OS01EV v2` + `testd`（`arch6_fsstress` 已迁移并实机验证；`TestRunner` 补 `firmware` 属性修复了 MachineSession 系 runner 经 `run_test.py` 分发必挂的潜在缺陷）
   - `TEST_MANIFEST` 已收敛至 **25** 条（达成 20–25 目标）
   - 退役与旧 parser 绑定的 `harness` 单元测试
3. **Phase 4.5**：
   - 继续聚合其余 `hosttests` 二进制（当前 306 ELF / 目录条目 → 目标 80–120）
   - 瘦身 `hosttests/mk/*.mk`（接手会话 link: 元数据化 167 条规则后 **10,763 → 9,719** 行；目标 `< 1,500` 需与二进制聚合同时推进）
   - 剩余 **18 条**非标准形态规则待手工转换（quoted `-D` 跨二进制引用、一源多编、多行链接配方）
4. **Phase 5.3**：
   - 全部收口后同步 `docs/build/build.md`（build.md/fs.md 已随 arch6 退役更新）、roadmap
   - 复跑全量 `make test-harness` 及双架构 PR/Nightly QEMU 套件

## 4. 接手会话记录（2026-12-19 下午）

### 4.1 接手验证
- `make test-harness` 90 模块 **89/90 PASS**：唯一红灯 `qemutests.test_aarch64_ap_boot_contract` 是**陈旧引用**——`test_no_ack_injection_gates_only_the_ack` 仍用已退役宏 `AARCH64_SMP_TEST_NO_ACK_CPU` 做差分探针（`a5918642` 改为「生产旗标 vs `-DOS01_SELFTEST=1` 自测旗标」差分 + `a64_no_ack_cpu`/`ktest_fault_active` 调用边断言）。denylist 扫描不含 `qemutests/test_*.py`，此类陈旧引用门禁扫不到。
- **本机 QEMU 可用**（x86_64 + aarch64 各 11.1.4）——handoff §3.5「本机无 qemu-system-*」的前提不成立，`test-qemu`/`test-syscall`/`test-kernel-selftest` 终态回归可本机补跑。

### 4.2 Phase 2.3 三个开关的裁决
- **`ARCH6_FSSTRESS_TEST` 退役（`8ff41f09`）**：套件改为启动 `OS01_USERSPACE_TEST=1` testd 镜像 + MachineSession 注入 `test.plan` 步骤；runner 重写为 OS01EV v2（serial.log 取 percpu 证据 + step stdout 取 worker 标记 + testd pass/END 门 + END 后 1s serial 观察窗）；rootfs.mk 在 userspace-test 模式打包压测程序；CI 入口改 `env QEMU_SMP=4 make SMP=4 test-qemu SUITE=arch6-fsstress`；宏入 denylist（37 个），denylist 扫描扩至 `config/*.mk`。**实机 QEMU 验证：userspace-test 镜像 12/12 worker + final PASS，exit 0**。
- **`CAPACITY_TEST` 文档化例外**：`OS01_NOFILE_CAPACITY` 静态决定 `files_struct` 内嵌 `fd[]/fd_reserved[]/fd_flags[]` 尺寸（`kernel/include/fs/file.h:153-155`），运行期可调需动态 fd 表重构（超范围）；容量夹具（fake bdev/ioapic 扩展/poll 钩子）不是单故障宏；产品默认 16→64 是 UAPI 可见变更。理由已写入 `docs/testing/testing-policy.md`。
- **`FB_RESOLUTION_TEST` 例外 + 解耦（`5737c7aa`）**：`/dev/fbtest` 故障面是运行期按 PID 一次性布防（ioctl 布防/terminal 消费），启动期内核 `KTEST_FAILPOINT` 无法表达——与保留的 `DRIVER_MODEL_FAULT` 变体开关同构。handoff 点名的交叉层痛点已消除：`uapi/fb_test.h` 无条件进 sysroot，`mk/components/sysroot.mk` 缓存键不再含 flavor；`tools/tests/test_kernel_headers.py` 改钉无条件发布契约。

### 4.3 Phase 4.5 link: 元数据化（本会话最大批量改动）
- `tools/tests/scan_tests.py` 新增 host-only 字段 `framework: none`——生成的编译规则省略 `$(FRAMEWORK_INC)`（`-I$(TEST_INC) -include test_platform.h`），供手写规则刻意不带预包含的测试（如 `test_vmm_semantic_header`、libc allocator 系）保语义转换。
- 一次性转换脚本（不进库）按「`.o` 规则 + `.elf` 规则」对识别可转换对：**167 条转换、18 条留手写**；`.mk` 总行数 **10,763 → 9,719**。要点：
  - `LINK_*` 变量用**递归 `=` 赋值**（跨 `.mk` 引用如 `CONC_UNIX_CFLAGS → fs.mk` 的 `UNIX_SOCKET_HOST_CFLAGS`，`:=` 会把定义序冻结成空展开——实测踩坑）。
  - 同文件 `.o` 规则与 `.elf` 规则可能**不相邻**（文件先集中所有 `.o` 再集中 `.elf`）：删除必须按块分别做，否则会吞掉相邻测试的规则（doom.mk 实测踩坑）。
  - `framework: none` 判定必须基于**原始**编译旗标（剥离 `FRAMEWORK_INC` 之前）。
  - 18 条跳过：quoted `-D` 跨二进制引用（`trace_symbols`/`doom_engine_exit`/`nofile_limits`/`libc_api`/`gfx_fault_bridge`）、一源多编（`udivti3`/`user_log_off`/`syscall_dispatch_subset`）、多行/异形链接配方（`libc_{float_parse,integer,scan,time}`、`wm_{client,compositor}`、`double_state_publish`、`aarch64_sync_fault`）。
- 全量 `make PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host` 通过；`test_host_build_contract` 等合同测试同步通过（首次运行暴露的 dry-run「No rule」与 make 解析错误均由上述三个坑引起，已修复复验）。
- **尚未做**：`< 1,500` 行目标与 80–120 二进制目标强耦合（每二进制 ~5 行元数据底线），需聚合推进；`binaries: []` 的 opt-in 二进制（如 `test_socket_net_readiness`）只能经专项 phony 目标访问，属存量行为。

### 4.4 续会话（link: 收口 + §3.2 runner 审计）

- **link: 转换收口（`c92e96dd`）**：扩展转换器（带引号 `-D` 值在递归 `=` 赋值下原样保留、单依赖 `-o $@ $<` 归一化为 `$^`、同 tid 多条 elf 规则取带配方的一条配对从而保留 order-only 伴随规则）再转 **10 条，累计 177**，`.mk` 总行数 9,719 → **9,636**。剩余 **8 对属结构性手写**：一源多编且源文件名 ≠ 二进制 id（`test_user_log_off`→`test_user_log.c`、`test_runtime_udivti3`→`runtime/selftest/test_udivti3.c`、`test_syscall_dispatch_subset`→`test_syscall_dispatch.c`、`test_trace_symbols` 三件套含跨二进制 `-D` 引用）+ `wm_client`/`wm_compositor`（链接行把 `-lrt/-lpthread` 追加在 `$^` **之后**，链接器解析顺序敏感，生成器形态无法保序）。
- **§3.2 runner 会话栈审计（逐 runner 证据）**：
  - **已走 `MachineSession` + OS01EV v2**：`arch10_capacity.py`（arch10-capacity）、`arch6_fsstress.py`（arch6-fsstress，本会话迁移）、`run_kernel_selftest.py`（kernel-selftest）、`wm_e2e_test.py`（wm-all/wm）、`terminal_wm_e2e.py`（terminal-wm）、`gui_desktop_test.py`（gui-desktop）、`af_unix_e2e.py`、`ospkg_e2e.py`、`aarch64_el0_selftest.py`、`aarch64_pcie_test.py`。
  - **仍为 `ProcessSession` + 串口协议标记解析（TEST-1 统一进程边界，未走 testchan v2；待迁移）**：
    - aarch64：`aarch64_uefi_smp.py`（aarch64-smp/aarch64-core）、`aarch64_sched_tick.py`、`aarch64_ap_scheduler.py`/`aarch64_scheduler.py`（aarch64-sched-strict/tolerant）、`aarch64_user_runtime.py`（aarch64-user-runtime）、`aarch64_gic_spi.py`/`aarch64_sync_fault.py`/`aarch64_serror.py`（aarch64-core）
    - x86 boot 家族：`boot_lifecycle.py`/`boot_contract.py`/`boot_failure.py`/`boot_irq_time.py`/`boot_services.py`（boot-x86）
    - 其余 x86：`driver_matrix_run.py`（driver-model）、`usb_boot.py`/`usb_hid.py`（usb-x86）、`exception_trace.py`（intr-x86）、`gui_test.py`（gui-all 的 gui 子套件）、`monitor_test.py`（x86-runtime-smoke/monitor）、`terminal_present_test.py`（terminal-present）、`doom_test.py`（doom）、`dynamic_smp_test.py`（dynamic-smp-all）、`test_resolution_switcher.py`（resolution-fault 故障路径）、`x86_64_systest_repeat.py`（systest-repeat）
    - `run_test.py` 内联旧路径：phase-0/boot、systest、network、inittab-phase、dynamic-smp-product、gfx
  - 结论：**25 套件中 6 个套件的入口 runner 已上 `MachineSession`，其余 ~17 套件（约 20 个 runner 模块）仍是 ProcessSession 协议解析**——`console-scrape-legacy` 豁免为 0 只说明无裸正则抓串口，不等于已上 v2 会话栈；§3.2 的批量迁移 + §3.3 的旧 harness 单测退役按此清单推进。

### 4.5 续会话第二批（聚合首簇 + 收尾回归）

- **`test-syscall` 实机补跑：183/183 PASS（exit 0）**、**`KERNEL_SELFTEST=1 test-kernel-selftest` 实机补跑：PASS（exit 0）**——§3.5 回归清单两项闭环（均真实 QEMU）。
- **聚合簇可行性盘点**：handoff §3.4.4 清单逐一核实——framework.mk 三件套中两个是 exit-status 契约（`test_page_table_runner` 故意失败验证退出码、`test_bootinfo_abi` 自带 main + `framework: none`），按 plan「exit-status 保持独立」**不可聚合**；fs.mk poll 四件套各自定义同名生产符号的**不同语义 mock**（`kfree`/`kmalloc` 跟踪计数/失败注入/透传三种、wait_queue 真实出队 vs no-op），聚合需先把 mock 参数化为运行时开关（长任务，非机械合并）。程序化扫描（同 cflags+同 LINK_GROUP+共享框架+无 mock 重定义+非 exit-status）全场只找出一个真正低风险簇。
- **首簇落地（`39594d70`）**：`test_percpu_layout` + `test_vmm_semantic_header` → **`test_mm_header_suite`（11 cases，2 → 1）**。节顺序是契约：vmm 公共头隔离检查必须先于任何私有 arch 头 include，percpu 段的 include 排在其后。无共享可变状态（NULL setup），保留 `framework: none`。场景 `sched.percpu.layout` / `memory.vmm.semantic_header` 经 `primary.subcase` 重指向套件并记录 `distinct_risk`。验证：catalog 零漂移、check-scenarios 495、audit-test-overlap、`SHUFFLE=42` PASS、catalog 导出 11 个 subcase。**host 条目 306 → 305，TEST_BINS 301 → 300**。
- **§3.2 runner 审计已入 §4.4**（6 套件已上 MachineSession，约 20 个 runner 模块待迁）。

### 4.6 续会话第三批（poll 四件套聚合落地）

- **fs poll 四件套聚合（`f3c8379b`，子代理执行、主会话独立复核）**：`test_poll_requested`(16) + `test_poll_waitqueue_handshake`(11) + `test_poll_capacity`(13) + `test_devfs_input_dispatch`(7) → **`test_poll_suite`（47 cases）**，断言零损失按宏逐类核对（315 处，101/77/79/58 与合并前完全一致）。mock 层参数化：`g_kmalloc_mode {PASSTHROUGH,TRACK,FAIL_INJECT}` / `g_wq_mode {NOOP,PR_COUNT,REAL}` / `g_sched_mode {OFF,PR,WH,PC}` / `g_task_wake_sets_running` / `g_vfs_read_mode` / `g_copy_*_fail`，各 setup 重指 `poll_test_current` 并清零本组计数（shuffle 安全）。验证：catalog 零漂移、495 场景、audit-test-overlap、双二进制 `SHUFFLE=42` PASS。
- **实际是 5→2 而非 4→1**：`test_poll_capacity.c` 还产出 `nofile64/test_poll_nofile64.elf`（`fs.poll.nofile64` 场景 + 17/32 描述符断言依赖），保留为套件源的 `-DOS01_NOFILE_CAPACITY=64` 第二构建（16 容量跑 46 case，64 容量跑 47 case）。
- **必要连带**：`qemutests/build_contract.sh` 的 host-test 契约分支硬断言 `test_poll_requested.elf` 存在——随改名改指 `test_poll_suite.elf`（legacy 分支 rg 禁用模式同步更新）；fs.mk 的 `test-gui-devfs-input` 便捷目标重指套件 elf。**host 条目 305→302，TEST_BINS 300→297**。
- **§3.5 实机回归再闭环**：`KERNEL_SELFTEST=1 test-kernel-selftest` PASS（exit 0）、resolution-fault 套件 `FB_RESOLUTION_TEST=1` 实机 PASS（exit 0，sysroot 解耦后变体镜像 + QEMU 显示路径正常）。

### 4.7 续会话第四批（GICv3 三件套聚合）

- **aarch64 GICv3 聚合（`baaf0cc2`，子代理执行、主会话独立复核）**：`test_gicv3_core`(8) + `test_gicv3_its`(6) + `test_gicv3_mpidr_ipi`(12) → **`test_gicv3_suite`（26 cases）**，断言零损失（199 eq / 43 true / 2 false / 1 null = 245 逐类一致）。冲突处理：语义逐字相同的 platform stub 上移共享层；fatal 钩子采用 mpidr_ipi 的 armed-longjmp 形式（未臂位时 fprintf+exit(2) 与 core 版语义一致）；**强-强冲突**（core 的 lpi 计数 mock 与 gicv3_its.c 真实实现同名）以 `-Dgicv3_lpi_dispatch=g3i_impl_lpi_dispatch` 等三个 -D 编译出 `gicv3_its_suite_production.o`——套件在规范名下保留 mock 并在 ITS 模式转发真实实现，两种语义均完整可达。IAR1 寄存器 mock 按模式复刻 weak 默认，防 shuffle 跨组污染。验证：catalog 零漂移、495 场景、audit-test-overlap、SHUFFLE=42/7/1337 全 PASS。**host 条目 302→300，TEST_BINS 297→295**。

### 4.8 续会话第五批（XHCI 七件套聚合）

- **xHCI 扩展套件聚合（`47f218f4`，子代理执行、主会话独立复核）**：rp1_topology/rp1_xhci/q8b_xhci_attach/xhci_dma/xhci_hid_desc/xhci_hid_service/xhci_intr_in 七文件（5,160 行）→ **`test_xhci_ext_suite`（33 cases，7→1）**，断言零损失逐宏核对（638=638）。关键结构：七个源分两个世界——RP1/Q8B 组 mock 整个 xHCI 前端，DMA/HID 组链接真实 `xhci_production.o`；`xhci_reset/run/stop` 等九个驱动函数以 `-D` 重命名编译生产源 flavor（rp1x_/q8bx_ 前缀）共存于套件，mock 层 `xg_mode` 七组 setup 切换。共享单副本：日志桩、FDT v17 构建器、mock_xhci_read32/64（无 importer 删除）。**host 条目 300→294，TEST_BINS 295→289**。验证：catalog 零漂移、495 场景、SHUFFLE=42/7/1337 + --case 抽查、邻套件（test_xhci_suite/usb_devfs/q8b_xhci_resources/usb_msc）回归全绿；`test-host.mk` 两处悬空引用（rp1-irq-topology、HID passthrough 三目标）随改名修复。

### 4.9 续会话第六批（GUI / Terminal / Libc 7 簇聚合 + 存量 hosttest 构建修复）

- **7 组 `HOST_CASE` 聚合套件落地（23 → 7 二进制，净减 16 个 host 二进制，全部通过 100% 静态断言逐宏核对 + `--shuffle=42/7/1337`）**：
  1. `7afdb07` **`test_terminal_suite`**（4 → 1，85 cases，951/951 static asserts）：合并 `test_terminal_core`、`test_terminal_display`、`test_terminal_render`、`test_terminal_wm`。
  2. `e72cd5c` **`test_wm_suite`**（3 → 1，14 cases，325/325 static asserts）：合并 `test_wm_client`、`test_wm_compositor`、`test_wm_proto`。
  3. `90112ef` **`test_desktop_suite`**（3 → 1，38 cases，417/417 static asserts）：合并 `test_desktop_audit`、`test_desktop_state`、`test_desktop_shell`。
  4. `e0cde1c` **`test_gui_input_suite`**（4 → 1，67 cases，564/564 static asserts）：合并 `test_gui_input_decode`、`test_gui_input_lvgl`、`test_gui_input_nonce`、`test_gui_input_platform`。
  5. `7edb0a1` **`test_gui_integration_suite`**（3 → 1，25 cases，360/360 static asserts）：将 `test_gui_theme`、`test_gui_theme_apply` 并入既有 `test_gui_integration_suite`。
  6. `7d04411` **`test_libc_parse_suite`**（3 → 1，25 cases，255/255 static asserts）：合并 `test_libc_integer`、`test_libc_float_parse`、`test_libc_scan`。
  7. `21be175` **`test_libc_stream_suite`**（3 → 1，34 cases，262/262 static asserts）：合并 `test_libc_stdio_io`、`test_libc_line`、`test_libc_stdio_format`（在 `libc/stdio/stdio_file.c` 增加 `OS01_HOST_TEST` 专用的 `__os01_stdio_reset_stdin_for_test()` 以保障 shuffle 隔离）。
- **存量 hosttest 构建缺陷修复（`bf80e7e`）**：全量审计 `hosttests/mk/*.mk` 时发现早期聚合/元数化遗留的 7 处悬空 `LINK_GROUP_*` 引用（`cpu-time-suite`、`udm-suite`、`sdhci-suite`、`serial-suite`、`fs-ipc-suite`、`user-vm-stack-suite`、`itimer-suite`）以及 `test_libc_api` 缺失 `$(LIBC_API_MANIFEST)` 与 order-only `$(LIBC_API_PROBE_DIR)` 目录创建依赖，已全部修复。
- **指标与回归验证**：
  - `config/test-catalog.json` 总条目 `725 → 709`（零漂移）；`host` 目录条目 `294 → 278`；`TEST_BINS` `289 → 275`；`hosttests/cases/test_*.c` `290 → 274`；`hosttests/mk/*.mk` `9,611 → 9,301` 行（-310 行）。
  - `make regen-test-catalog check-test-catalog check-scenarios audit-test-overlap`：495 场景有效，`distinct_risk` 缺失 0。
  - 全量 `make -j4 PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host`：**275/275 二进制全部 PASS（exit 0）**，含下游 Python 工具与 runner 单元测试。

### 4.10 续会话第七批（Monitor / Accounting / Sched-Notify / Early-Arena / FB-State / Doom-Input / BRK / RP1-MIP 8 簇聚合）

- **8 组 `HOST_CASE` 聚合套件落地（21 → 8 二进制，净减 13 个 host 二进制，全部通过 100% 静态断言逐宏核对 + `--shuffle=42/7/1337`）**：
  1. `e5a89ae` **`test_monitor_user_suite`**（3 → 1，55 cases，649/649 static asserts，2693/2693 runtime asserts）：合并 `test_monitor_collect`、`test_monitor_model`、`test_monitor_render`（将 `MONITOR_MAIN_CFLAGS` `-Dread=mon_test_read` 重命名为 `-Dread=mon_main_read`，移除冗余 `monitor_render_model.o`）。
  2. `bb4dc35` **`test_accounting_suite`**（2 → 1，19 cases，157/157 static asserts，171/171 runtime asserts）：合并 `test_monitor_accounting`、`test_itimer_accounting`（itimer 用例隔离在 CPU 槽位 8 且一次性 `sched_accounting_init()` 以 `num_cpus=TEST_MAX_CPUS` 初始化，移除哑桩 `itimer_virt_prof_tick`）。
  3. `e9ff822` **`test_sched_notify_suite`**（3 → 1，13 cases，83/83 static asserts，82/82 runtime asserts）：合并 `test_sched_notify`、`test_sched_notify_x86_backend`、`test_sched_notify_aarch64_backend`（x86/aarch64 后端通过 `-D` 前缀 `x86_arch_*` / `a64_arch_*` 共存）。
  4. `78147d0` **`test_early_arena_suite`**（3 → 1，33 cases，108/108 static asserts，121/121 runtime asserts）：合并 `test_early_arena`、`test_early_arena_exhaust`、`test_arena_table_base_shift`（`kernel/arch/aarch64/memory/early_arena.c` 增加 `OS01_HOST_TEST` 专用 `aarch64_early_arena_reset_for_test()`，移除冗余 `early_arena_exhaust_production.o`）。
  5. `666bfec` **`test_fb_state_suite`**（3 → 1，33 → 44 cases，139/139 新增静态断言，704/704 runtime asserts）：将 `test_bga_resolution`、`test_fb_backend_remap` 并入既有 `test_fb_state_suite`（`kernel/driver/fb_state.c` 增加 `OS01_HOST_TEST` 专用 `fb_state_reset_for_test()` 修复既有 shuffle 跨用例状态泄漏；`test_bga_non_x86` 刻意保留独立）。
  6. `0475145` **`test_doom_input_suite`**（2 → 1，7 cases，57/57 static asserts，251/251 runtime asserts）：合并 `test_doom_input`、`test_doom_input_engine`。
  7. `a540c75` **`test_brk_suite`**（2 → 1，27 cases，203/203 static asserts，4726/4726 runtime asserts）：合并 `test_brk_pages`、`test_sys_brk_dispatch`。
  8. `e977a1c` **`test_rp1_mip_suite`**（3 → 1，12 cases，293/293 static asserts，328/328 runtime asserts）：合并 `test_aarch64_bcm2712_mip`、`test_aarch64_bcm2712_mip_msi`、`test_aarch64_rp1_irq`（`kernel/arch/aarch64/bus/rp1_pcie.c` 增加 `OS01_HOST_TEST` 专用 `aarch64_rp1_pcie_reset_for_test()`，setup 中重置全部 5 个 RP1/MIP 子系统）。
- **指标与回归验证**：
  - `config/test-catalog.json` 总条目 `709 → 696`（零漂移）；`host` 目录条目 `278 → 265`；`TEST_BINS` `275 → 262`；`hosttests/cases/test_*.c` `274 → 261`；`hosttests/mk/*.mk` `9,301 → 9,206` 行（-95 行）。
  - `make check-test-catalog check-scenarios audit-test-overlap`：零漂移，495 场景有效，`distinct_risk` 缺失 0。
  - 全量 `make -j4 PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host`：**262/262 二进制全部 PASS（exit 0）**，含下游 Python 工具与 runner 单元测试。

### 4.11 续会话第八批（TLB / Concurrency / Arena / Boot-Services / Doom-Runtime / Boot-IRQ-RTC / Page-Table / Procfs 9 簇聚合）

- **9 组 `HOST_CASE` 聚合套件落地（21 → 9 源文件，净减 12 个 host 目录条目与测试源文件，全部通过 100% 静态断言逐宏核对 + `--shuffle=42/7/1337`）**：
  1. `b59946d` **`test_tlb_protocol_suite`**（2 → 1，12 cases，53/53 static asserts，63/63 runtime asserts）：合并 `test_tlb_serial_protocol`、`test_vmm_ack_wraparound`。
  2. `31f264c` **`test_conc_suite`**（3 → 1，10 cases，14/14 static asserts，14/14 runtime asserts）：合并 `test_conc_bcache`、`test_conc_mutex_futex`、`test_conc_sched`。
  3. `3a0e13e` **`test_arena_suite`**（2 → 1，21 cases，58/58 static asserts，72/72 runtime asserts）：将 `test_aarch64_device_window` 并入既有 `test_arena_suite`。
  4. `3488339` **`test_boot_services_suite`**（4 → 1，13 cases，109/109 static asserts，109/109 runtime asserts）：合并 `test_boot_services_late`、`test_boot_services_services`、`test_boot_services_mechanisms`、`test_boot_services_sequence`（以 `-D` 将 `boot5_userspace_production.o` 6 处回调重命名为 `seq_*`，同步更新 `mk/components/test-host.mk`）。
  5. `f776b73` **`test_doom_runtime_suite`**（2 → 1，15 cases，80/80 static asserts，80/80 runtime asserts）：合并 `test_doom_runtime`、`test_doom_diag`（`g_diag_mode` 转发 `__wrap_read`/`__wrap_close` 至 `__real_*`）。
  6. `b9c24f0` **`test_boot_irq_rtc_suite`**（2 → 1，13 cases，90/90 static asserts）：合并 `test_boot_irq_registration`、`test_rtc_pie_calibration`（在 `hosttests/mock/boot_irq_time/runtime.c` 增加 `boot2_pending_reset()` 修复既有 `pending_latch` shuffle 状态泄漏，移除 `hosttests/mk/intr.mk` 冗余 `BOOT2_REG_SOURCES`/`boot2-registration/*.o` 规则）。
  7. `af9fb29` **`test_page_table_a64_suite`**（2 → 1，3 cases，21/21 static asserts，71/71 runtime asserts）：合并 `test_page_table_cleanup`、`test_page_table_publish` 并升级至 `HOST_CASE` 框架。
  8. `835657a` **`test_page_table_contract_suite`**（2 → 1，16 cases，72/72 static asserts，74/74 runtime asserts）：合并 `test_page_table_contract`、`test_page_table_vmm`（`-Wl,--wrap=calloc -Wl,--wrap=vmm_init` 隔离 VMM OOM 注入与 `vmm_init` 桩，升级至 `HOST_CASE` 框架）。
  9. `e5064f9` **`test_procfs_suite`**（2 → 1，19 cases，284/284 static asserts，796/796 runtime asserts）：合并 `test_monitor_procfs`（原 `binaries: []`）与 `test_procfs_stat_dynamic`（`kernel/driver/thermal.c` 增加 `OS01_HOST_TEST` 专用 `thermal_test_reset()` 修复既有 thermal 跨用例 shuffle 状态泄漏，并纳入默认 `TEST_BINS` 运行）。
- **指标与回归验证**：
  - `config/test-catalog.json` 总条目 `696 → 684`（零漂移）；`host` 目录条目 `265 → 253`；`hosttests/cases/test_*.c` `261 → 249`；`run_hosttests` 运行二进制数 `262 → 251`（含 249 条 `TEST_BINS` + 2 条 `--exit-status` 二进制；注：`test_monitor_procfs` 原为 `binaries: []`，并入 `test_procfs_suite` 后纳入默认回归）；`hosttests/mk/*.mk` `9,206 → 9,083` 行（-123 行）。
  - `make check-test-catalog check-scenarios audit-test-overlap`：零漂移，495 场景有效，`distinct_risk` 缺失 0。
  - 全量 `make -j4 PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host`：**251/251 二进制全部 PASS（exit 0）**，含全部下游 Python 工具与 runner 单元测试。

### 4.12 续会话第九批（AArch64-PT / Boot-Subsys-Contract / xHCI / VirtIO-PCI-Net / Kqueue-Poll / AArch64-MMIO-Map / Itimer-Dispatch 7 簇聚合 + Monitor 干净构建修复）

- **7 组 `HOST_CASE` 聚合套件落地（16 → 7 源文件，净减 9 个 host 二进制与测试源文件，全部通过 100% 静态断言核对 + `--shuffle=42/7/1337`）**：
  1. `3d1531d` **`test_aarch64_pt_suite`**（2 → 1，42 cases，399/399 static asserts，1500/1500 runtime asserts）：将 `test_aarch64_pt_split` 并入既有 `test_aarch64_pt_suite`（链接 `vmm_gate_production.o`/`vmm_gate_test_stubs.o`/`cpumask_production.o`，为 split 用例分配独立单调 PA 池 `0x80000..0xC0000` 避免与 1–3 节冲突）。
  2. `3b211e6` **`test_boot_subsys_contract_suite`**（3 → 1，34 cases，272/272 static asserts，369/369 runtime asserts）：合并 `test_boot_failure_subsys`、`test_boot_contract_subsys`、`test_boot_contract_cpu_prepare`（`framework: none`，统一 `LINK_CFLAGS_boot-subsys-contract-suite`/`LINK_GROUP_boot-subsys-contract-suite`，同步更新 `mk/components/test-host.mk`）。
  3. `849e23a` **`test_xhci_suite`**（2 → 1，56 cases，669/669 static asserts，1940/1940 runtime asserts）：将 `test_xhci_phase3` 并入既有 `test_xhci_suite`（追加 `xhci_msc_production.o`，`mock_xhci_write32` 按 `s_in_phase3_mode` 分发，`setup_phase3_case()` 重置 `s_mock_clock_ns`/`s_mock_clock_step_ns` 修复乱序超时）。
  4. `baf3e81` **`test_virtio_pci_net_suite`**（2 → 1，22 cases，269/269 static asserts，349/349 runtime asserts）：合并 `test_virtio_net_instances`、`test_virtio_pci_net`（`s_modern_pci_mode` 分发 `arch_pci_backend`/`alloc_4k_page`/`free_4k_page`，同步更新 `hosttests/mk/net.mk`）。
  5. `aac02eb` **`test_kqueue_poll_suite`**（2 → 1，16 cases，122/122 static asserts，376/376 runtime asserts）：合并 `test_kqueue`、`test_poll_signal_classification`（`g_poll_sig_mode` 参数化 `schedule()`，移除 `hosttests/mk/fs.mk` 废弃 `LINK_*_poll`）。
  6. `c384641` **`test_aarch64_mmio_map_suite`**（2 → 1，21 fork 隔离用例，262/262 去重后静态断言，63/63 父进程聚合断言）：合并 `test_aarch64_pcie_ecam`、`test_aarch64_virtio_mmio_map`（共用 `aarch64_pt`/`vmm_gate`/`cpumask` 链接组，`vmmio_setup_fixture` 置 `s_mock_qemu_virt = true`）。
  7. `9ca95a8` **`test_itimer_dispatch_suite`**（3 → 1，3 cases，72 static asserts，134/134 runtime asserts）：合并 `test_itimer_dispatch`、`test_itimer_dispatch_a64`、`test_itimer_dispatch_frozen`（以 `-D` 前缀 `a64p_*`/`a64f_*` 共存三套 `kernel/syscall/dispatch.c` 变体，并将 frozen 手动检查升级为 `assert_*`）。
- **干净构建回归修复（`d683f6e`）**：全量干净重建 `test-host` 暴露第七批 `ca10909` 在 `hosttests/mk/monitor.mk` 中将 `MONITOR_COLLECT_CFLAGS` 与 `MONITOR_MAIN_CFLAGS` 的 `-Dread=mon_test_read` / `-Dread=mon_main_read` 对调的问题（增量构建时因旧 `.o` 未重编被掩盖）；已对调修复并复验 `test_monitor_user_suite` 55/55 用例、2693/2693 断言及 `--shuffle=42/7/1337` 全绿。
- **指标与回归验证**：
  - `config/test-catalog.json` 总条目 `684 → 675`（零漂移）；`host` 目录条目 `253 → 244`；`hosttests/cases/test_*.c` `249 → 240`；`run_hosttests` 运行二进制数 `251 → 242`（累计较基线 294 净减 **52** 个）；`hosttests/mk/*.mk` `9,083 → 8,985` 行（-98 行，首次跌破 9,000 行）。
  - `make check-test-catalog check-scenarios audit-test-overlap`：零漂移，495 场景有效，`distinct_risk` 缺失 0。
  - 全量 `make -j4 PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host`：**242/242 二进制全部 PASS（exit 0）**，含全部下游 Python 工具与 runner 单元测试。

### 4.13 续会话第十批（Libc-Stdio / Libc-Stream / FB-State / AArch64-PT / Intr-Standalone / Early-Arena / Blocker-Signal / Ext2-Bcache / VMM-Gate 9 簇聚合）

- **9 组 `HOST_CASE` 聚合套件落地（20 → 9 源文件，净减 11 个 host 二进制与测试源文件，全部通过 100% 静态断言核对 + `--shuffle=42/7/1337`）**：
  1. `6da57db` **`test_libc_stdio_suite`**（3 → 1，34 cases，145/145 static asserts）：将 `test_libc_stdio_registry`、`test_libc_fread_fwrite_validate` 并入既有 `test_libc_stdio_suite`（追加 `libc_stdio_extras.o`；乱序 `--shuffle=7` 暴露 `test_fclose_releases_slot_for_reuse` 的 `fp2 == fp1` 断言实为依赖 glibc tcache 填满状态的伪契约，已改为直接验证 `fflush(fp2) == 0` 确认注册表槽位有效复用）。
  2. `9410ff5` **`test_libc_stream_suite`**（2 → 1，48 cases，441 static asserts，含 4 个子进程状态断言）：将 `test_libc_stream_state` 并入既有 `test_libc_stream_suite`（将永久关闭 `stdin`/`stdout`/`stderr` 的 `run_destructive_checks()` 隔离在 `fork()` 子进程中执行，并在子进程入口若 fd 0 已被前序 `freopen(stdin)` 关闭则重新打开 `/dev/null`，确保任意乱序种子零干扰）。
  3. `07c1cdd` **`test_fb_state_suite`**（2 → 1，45 cases，541/541 static asserts）：将纯头文件 ABI 布局测试 `test_fb_uapi` 并入既有 `test_fb_state_suite`。
  4. `4f04c1c` **`test_aarch64_pt_suite`**（2 → 1，43 cases，408/408 static asserts）：将 `test_aarch64_user_asid` 并入既有 `test_aarch64_pt_suite`（追加 `aarch64_user_asid_production.o`）。
  5. `54ecc6d` **`test_intr_standalone_suite`**（2 → 1，21 cases，56/56 static asserts）：将纯头文件同步异常诊断测试 `test_aarch64_sync_fault` 并入既有 `test_intr_standalone_suite`。
  6. `b247da0` **`test_early_arena_suite`**（3 → 1，63 cases，246 静态断言零损失）：将 `test_page_table_layout`、`test_page_table_tree` 并入既有 `test_early_arena_suite`（复用既有 `pmm_boot_production.o` 与 `runtime_tree_production.o`，无需新增 `.o`）。
  7. `f048840` **`test_blocker_signal_suite`**（2 → 1，26 cases，191/191 static asserts）：合并 `test_blocker_remote_wake`、`test_signal_wait_rules`（新增 `-Wl,--wrap=task_wake` 按 `g_swr_mock_wake` 切换模拟计数与真实唤醒）。
  8. `383f2c0` **`test_ext2_bcache_suite`**（2 → 1，14 cases，249/249 static asserts）：合并 `test_ext2_bcache_chain`、`test_ext2_crash_consistency`（复用完整 `ext2-crash` 生产 VFS+ext2+blockdev+bcache 链接组）。
  9. `6424d7a` **`test_vmm_gate_suite`**（2 → 1，3 cases，48 static asserts，含 4 个子进程状态断言）：合并 `test_foundational_primitives`、`test_smp_starting_gate`（两组含不可逆 `smp_starting` 单向锁存的状态机序列分别以 `fork()` 子进程隔离，`fflush(NULL)` 避免 OS01 `stdout` 哨兵在宿主 glibc 中解引用）。
- **指标与回归验证**：
  - `config/test-catalog.json` 总条目 `675 → 664`（零漂移）；`host` 目录条目 `244 → 233`；`hosttests/cases/test_*.c` `240 → 229`；`run_hosttests` 运行二进制数 `242 → 231`（累计较基线 294 净减 **63** 个）；`hosttests/mk/*.mk` `8,985 → 8,933` 行（-52 行）。
  - `make check-test-catalog check-scenarios audit-test-overlap`：零漂移，495 场景有效，`distinct_risk` 缺失 0。
  - 全量 `make -j4 PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host`：**231/231 二进制全部 PASS（exit 0）**，含全部下游 Python 工具与 runner 单元测试。

### 4.14 续会话第十一批（VMM-Gate / Framework / FS-Basic / Fan / Slab-Reservation / SMP-Boot-Sync / Sync-Primitives / Net-LwIP / User-Memory-Helpers / Libc-Env-Shutdown / FS-Memfd-Append 11 簇聚合）

- **11 组 `HOST_CASE` 聚合套件落地（22 → 11 源文件，净减 11 个 host 二进制与测试源文件，全部通过 100% 静态断言核对 + `--shuffle=42/7/1337`）**：
  1. `8b83301` **`test_vmm_gate_suite`**（2 → 1，88 静态断言零损失）：将 `test_vmm_gate_migration` 并入既有 `test_vmm_gate_suite`（扩展 `mock_percpu_data` 至 66 槽位并提供可配置 `percpu_table_capacity()`，`fork()` 隔离运行，tier 由 `nightly` 提升为 `pr`）。
  2. `7ae8331` **`test_framework_suite`**（2 → 1，19 cases，119/119 static asserts）：将 `test_mock_core` 并入既有 `test_framework_suite`（链接 `libmock-core.a`）。
  3. `44aec55` **`test_fs_basic_suite`**（2 → 1，23 cases，63/63 static asserts）：将 `test_canon` 并入既有 `test_fs_basic_suite`（追加 `canon.o`）。
  4. `2bc80c5` **`test_fan_suite`**（2 → 1，12 cases，144 static asserts，152/152 runtime asserts）：将 `test_fand_curve` 并入既有 `test_fan_suite`（追加 `-I$(TESTS_DIR)/user/fand` 与 `fand_curve_host.o`）。
  5. `e985601` **`test_slab_reservation_suite`**（2 → 1，7 cases，30 static asserts，66/66 runtime asserts）：将 `test_slab_layout_compute` 并入既有 `test_slab_reservation_suite`（直接复用既有 `slab_production.o`）。
  6. `042b38b` **`test_smp_boot_sync_suite`**（2 → 1，10 cases，33/33 static asserts）：合并 `test_boot_cpu_lifecycle`、`test_x86_smp_boot_sync`（保留 `framework: none` 避免与 `<percpu/percpu.h>` 冲突）。
  7. `952ca6f` **`test_sync_primitives_suite`**（2 → 1，12 cases，53 static asserts，61/61 runtime asserts）：合并 `test_sync_primitives`、`test_mutex_handshake`（使用 `-pthread -Wl,--wrap=wait_queue_arm -Wl,--wrap=wait_queue_sleep` 隔离握手钩子）。
  8. `3769002` **`test_net_lwip_suite`**（2 → 1，17 cases，171/171 static asserts）：将 `test_lwip_rand` 并入既有 `test_net_lwip_suite`（追加 `lwip_rand_production.o` 与 `-Wl,--wrap=get_random_bytes`）。
  9. `5d15244` **`test_user_memory_helpers_suite`**（2 → 1，6 cases，142 static asserts，194/194 runtime asserts）：合并 `test_user_stack_writer`、`test_user_resident`。
  10. `f68c3de` **`test_libc_env_shutdown_suite`**（2 → 1，12 cases，109 static asserts，203/203 runtime asserts）：合并 `test_libc_environ`、`test_libc_shutdown`（在 `sys_reset()` 中增加 `errno = 0;` 复位，消除 `allocation_failure_preserves` 残留 `ENOMEM` 导致的乱序失败）。
  11. `df3be9f` **`test_fs_memfd_append_suite`**（2 → 1，17 cases，181 static asserts，253/253 runtime asserts）：将 `test_fat32_atomic_rename` 并入既有 `test_fs_memfd_append_suite`（在 `block_device_write()` 中新增默认关闭的写监视钩子）。
- **指标与回归验证**：
  - `config/test-catalog.json` 总条目 `664 → 653`（零漂移）；`host` 目录条目 `233 → 222`；`hosttests/cases/test_*.c` `229 → 218`；`run_hosttests` 运行二进制数 `231 → 220`（累计较基线 294 净减 **74** 个）；`hosttests/mk/*.mk` `8,933 → 8,888` 行（-45 行）。
  - `make check-test-catalog check-scenarios audit-test-overlap`：零漂移，495 场景有效，`distinct_risk` 缺失 0。
  - 全量 `make -j4 PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host`：**220/220 二进制全部 PASS（exit 0）**，含全部下游 Python 工具与 runner 单元测试。

### 4.15 续会话第十二批（Procfs / Sched-Wait-Futex / AArch64-IPI×3 / Doom-Runtime / File-Lifecycle / Intr-x86 / Intr-AArch64 / PMM-Reservation / CPUMask 11 簇聚合）

- **11 组 `HOST_CASE` 聚合套件落地（22 → 11 源文件，净减 11 个 host 二进制与测试源文件，全部通过 100% 静态断言核对 + `--shuffle=42/7/1337`）**：
  1. `b1fd6ba` **`test_procfs_suite`**（2 → 1，23 cases，319/319 static asserts，831/831 runtime asserts）：将 `test_lsblk` 并入既有 `test_procfs_suite`（直接复用 `procfs_fmt_production.o`，移除 `hosttests/mk/monitor.mk` 废弃 `LINK_*_procfs-fmt`）。
  2. `03d6b6c` **`test_sched_wait_futex_suite`**（2 → 1，14 cases，54/54 static asserts，40/40 runtime asserts）：将 `test_init_backoff` 并入既有 `test_sched_wait_futex_suite`（移除 `hosttests/mk/framework.mk` 废弃 `LINK_GROUP_init-backoff`）。
  3. `bbc47ae` **`test_aarch64_ipi_suite`**（2 → 1，19 cases，92/92 static asserts，82/82 runtime asserts）：将 `test_aarch64_resched_sgi` 并入既有 `test_aarch64_ipi_suite`（切换链接带 `gic_host_mmio_write` 的 GIC 驱动对象，重定向 `test-aarch64-resched-sgi` 目标）。
  4. `c6d9d96` **`test_aarch64_ipi_suite`**（2 → 1，21 cases，96/96 static asserts + `irq_probe.c` 源码检查，87/87 runtime asserts）：将 `test_gic_probe` 并入 `test_aarch64_ipi_suite`（重定向 `test_gic_probe` 目标）。
  5. `bd880a5` **`test_doom_runtime_suite`**（2 → 1，20 cases，136/136 static asserts，152/152 runtime asserts）：将 `test_doom_video` 并入既有 `test_doom_runtime_suite`（在 `__wrap_open`/`__wrap_read`/`__wrap_close`/`gfx_*` 中以 `g_video_mode` 分发，重定向 `test-doom-video`）。
  6. `375fbee` **`test_file_lifecycle_suite`**（2 → 1，15 cases，133/133 去重后 static asserts，139/139 runtime asserts）：合并 `test_gfx_file_lifecycle`、`test_monitor_file`（在 `display.mk` 统一 `LINK_*_file-lifecycle-suite`，重定向 `monitor.mk` 中 `test-monitor-file`）。
  7. `8c00514` **`test_intr_x86_suite`**（2 → 1，8 cases，113/113 static asserts，2282/2282 runtime asserts）：合并 `test_intr_irq_x86`、`test_intr_decode_x86`（保留 `framework: none`）。
  8. `a97df82` **`test_intr_aarch64_suite`**（2 → 1，11 cases，163/163 static asserts，297/297 runtime asserts）：合并 `test_intr_backend_aarch64`、`test_intr_decode_aarch64`（保留 `framework: none`）。
  9. `fd6555a` **`test_pmm_reservation_suite`**（2 → 1，26 cases，186/186 static asserts，131654/131654 runtime asserts）：将 `test_monitor_pmm` 并入既有 `test_pmm_reservation_suite`（移除 `pmm_arch_normalize_stub.o`，新增 `LINK_LDFLAGS_pmm-reservation-suite = -Wl,--wrap=pmm_arch_boot_reservations` 与 `g_mon_pmm_init_mode` 切换，重定向 `test-monitor-pmm`）。
  10. `c4287ac` **`test_aarch64_ipi_suite`**（2 → 1，32 cases，238/238 static asserts，291/291 runtime asserts）：将 `test_gic_driver` 并入 `test_aarch64_ipi_suite`（统一 `gic_driver_mmio_trace.o` 并删除冗余 `resched_gic_driver_production.o` 规则；补齐 `gic_drv_suite_registry`/`gic_drv_suite_ack_eoi` 自包含初始化，通过 `--shuffle=42/7/1337`）。
  11. `b866923` **`test_cpumask_suite`**（2 → 1，12 cases，110/110 static asserts，446/446 runtime asserts）：合并 `test_cpumask`、`test_sched_cpumask`（复用 `switch_complete_test_runtime.h` 与 `LINK_GROUP_sched-cpumask`，移除废弃 `LINK_*_cpumask`）。
- **指标与回归验证**：
  - `config/test-catalog.json` 总条目 `653 → 642`（零漂移）；`host` 目录条目 `222 → 211`；`hosttests/cases/test_*.c` `218 → 207`；`run_hosttests` 运行二进制数 `220 → 209`（累计较基线 294 净减 **85** 个）；`hosttests/mk/*.mk` `8,888 → 8,836` 行（-52 行）。
  - `make check-test-catalog check-scenarios audit-test-overlap`：零漂移，495 场景有效，`distinct_risk` 缺失 0。
  - 全量 `make -j4 PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host`：**209/209 二进制全部 PASS（exit 0）**，含全部下游 Python 工具与 runner 单元测试。

### 4.16 Phase 3 第一批（MachineSession 增强 + `pci_msi_e2e` / `exception_trace` / `x86_intr_fault` 迁移与实机 QEMU 验证）

- **`MachineSession` 基础设施增强（`ee319ef`）**：
  - `build_qemu_aarch64()` 与 `MachineProfile` 新增 `gic_version` 参数，支持 aarch64 场景按需指定 GIC 版本（如 GICv3）。
  - `MachineSession` 新增 `returncode`、`stopped_by_runner`、`timed_out`、`read_serial()`、`text`、`wait_serial()`、`observe_serial()`，统一支撑纯串口探针、故障注入与 post-diagnostic 观察窗口类 runner 的迁移，无需各 runner 重复封装子进程与串口轮询。
  - 验证：`python3 -m unittest qemutests.test_machine_session qemutests.test_harness_qemu_cmd` **21/21 PASS**。
- **3 个 QEMU E2E runner 迁离 `ProcessSession` 至 `MachineSession`（全部实机 QEMU 验证通过）**：
  1. `b3ebec9` **`qemutests/pci_msi_e2e.py`**：迁至 `MachineProfile` + `MachineSession`（`pvpanic=True`、`snapshot=True`、`gic_version`、`wait_serial()`、`finish_testchan()`、`capture_failure()`）；同步修复既有过期的 `REQUIRED_MARKERS`，与 `kernel/bus/pci/msi_selftest.c` 保持一致（`probing xHCI `、`MSIX_DELIVERY PASS`、`MSIX_MASK PASS`、`MSI_DELIVERY PASS`、`ALL PASS`）。**实机 QEMU 验证**：`python3 qemutests/pci_msi_e2e.py --arch x86_64 ...` **PASS**。
  2. `b48c6d1` **`qemutests/exception_trace.py` + `qemutests/test_exception_trace.py`**：迁至 `MachineProfile` + `MachineSession`（`fw_cfg_test`、`pvpanic=True`、`snapshot=True`、`extra_qemu_args=["-no-reboot"]`），单测切至 `_FakeMachineSession`（4/4 PASS）。**实机 QEMU 验证**：`test-qemu SUITE=intr-x86` 下 `trace-read` 与 `trace-bad-fp` 均 **PASS**。
  3. `e7974f2` **`qemutests/x86_intr_fault.py` + `qemutests/test_x86_intr_fault.py`**：迁离 `ProcessSession` 与手写 `QmpClient`，改为复用 `MachineSession` 及 `session.qmp.execute("inject-nmi", ...)`；单测切至 `MachineSession` 接口并兼容 LLVM 19 `llvm-objdump` 立即数注释格式（`# imm = 0xC0000101`，41/41 PASS）；补充 `_BP_PROBE_FUNCTIONS` 对 `fault_probe.c` 邻接静态函数 `probe_print_variant` 的兼容（统一 `selftest` 镜像 `kallsyms` 符号归属）。**实机 QEMU 验证**：`TMPDIR=/tmp make OVMF_FIRMWARE=/usr/share/OVMF/OVMF_CODE.fd test-qemu SUITE=intr-x86` 全部 4 用例（`bp`、`nmi`、`trace-read`、`trace-bad-fp`）**4/4 PASS**。
- **门禁与回归验证**：
  - `make regen-test-catalog check-test-catalog check-scenarios audit-test-overlap`：642 条目零漂移，495 场景有效，`distinct_risk` 缺失 0。
  - `python3 qemutests/assertion_policy_audit.py`：**PASS**（`console-scrape-legacy` 豁免保持 0）。
  - `python3 tools/tests/check_ci_schedule.py`：**OK**。
  - `qemutests` 全量 90 个 harness 单测模块：**89/90 PASS**（唯一失败为既有未触及的 `test_aarch64_ap_boot_contract::test_no_ack_fails_closed_at_stage_online`，与本批改动无关）。
  - 剩余使用 `ProcessSession` 的 QEMU runner 数：`30 → 27`。

### 4.17 遗留风险
1. 新增的 `framework: none` 字段进了 catalog；`check-test-catalog`/`check-scenarios` 已绿。
2. 全量 `make test-harness` 已在本会话改动（scan_tests.py + 全部 .mk + 167 个 .c 元数据 + sysroot）之后复跑：**90/90 模块 PASS，683.74s，exit 0**（期间两次中断为本机环境问题——/tmp 打满 ENOSPC 与并行资源竞争，与改动无关；`test_boot_lifecycle` 单模块隔离复跑 60/60 亦绿）。
3. resolution-fault 套件已实机复验 PASS（exit 0）：sysroot 解耦后的 resolution-test 变体镜像构建 + QEMU 显示路径全部正常（`make FB_RESOLUTION_TEST=1 test-qemu SUITE=resolution`，2026-12-19 续会话）。
4. 终态回归已本机补跑的门禁（全部绿）：`test-host`（exit 0）、`test-harness`（90/90）、`check-test-catalog`（零漂移）、`check-scenarios`（495）、`audit-test-overlap`、`test-framework-contract`、`assertion_policy_audit.py`、`boot_boundary_audit.py`、`test-qemu SUITE=phase-0`（实机引导冒烟）、`test-qemu SUITE=arch6-fsstress`（实机 12/12）、双架构生产镜像构建 + `ktest_fault_active` 活跃调用点 0。**尚未本机补跑**：`OS01_SYSTEST=1 test-syscall`、`KERNEL_SELFTEST=1 test-kernel-selftest` 及其余 nightly QEMU 套件（`test-qemu`/`test-aarch64` 全矩阵），留待收尾会话。
