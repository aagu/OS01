# 第二阶段设计：源码文本钉治理与用例精简

日期：2026-12-02

状态：草案，待用户评审；本文不表示实现已完成。

## 1. 目标与范围

第一阶段把 `qemutests/` 全量迁到 `@os01-test` 一等元数据，legacy 桥只剩 227 条宿主条目。第二阶段回答一个具体问题：**用例数量能否精简，重点是那些「钳制源码文本、而非验证功能」的用例**。

三条轨道：

| 轨道 | 内容 | 产出 |
|---|---|---|
| 轨道 1 | 消除源码文本钉 | Python 侧 -20 个用例、C 侧 -4 个函数（另 8 个由真实行为测试替换） |
| 轨道 2 | 门禁精度修复 + 豁免清单收口 | `config/assertion-exemptions.json` 19 条 → 4 条 |
| 轨道 3 | 表驱动合并同形用例 | unittest 方法 1795 → ~1431（-364），断言一条不减 |

**不在范围内**：C 侧源码钉的 always-on 门禁（用户已裁决不做，改挂 roadmap）；内核功能改动；`test_boot_facade_headers` 的 9 vs 11 契约漂移（第一阶段已记录，属产品契约决策）。

## 2. 现状依据

### 2.1 政策基线

`docs/testing/testing-policy.md` §7 的断言分层：

- **允许钉**：编译产物 / ELF 符号与节区布局断言、独立编译探针（`#ifdef` 禁止宏、`sizeof` 未声明符号 compile-fail）、运行时真实输出协议与配置元数据。
- **禁止钉**：Python 测试/审计脚本读取**生产源码路径**（`kernel/**`、`boot/**`、`user/**`、`libc/**`、`runtime/**`、`include/**`）并对源码文本做 `re.search` / `in` / `assertIn` 等文本匹配。
- **结构不变量**：仅当全局架构约束确实无法用单次编译/链接/运行时测试等价证明时保留源码扫描，且必须指向明确的规范依据。

### 2.2 豁免清单现状

`config/assertion-exemptions.json` 共 19 条：2 条已裁决为 `structural-invariant`（`qemutests/intr_dispatch_audit.py`、`qemutests/test_context_facade.py`），17 条 `pending`。

`docs/testing/audit-dispositions.md` 已对 14 项静态审计逐项给出处置方向（替换 / 豁免 / 降级），本文是其执行方案。

### 2.3 门禁判定精度缺陷

`qemutests/assertion_policy_audit.py` 当前是**文件级**判定：一个文件只要「存在生产路径读取」**且**「文件内任意位置有文本断言」就整文件命中。由此产生两类误差：

| 误报 | 原因 |
|---|---|
| `qemutests/kernel_runtime_link_test.py` | 读的是 `build/x86_64-clang/runtime/kernel-link.receipt`，路径含 `/runtime/` 被误判为生产源码 |
| `tools/tests/scan_tests.py` | 读的是 `hosttests/`、`kernel/selftest/`、`user/systest/` 这些**测试源**，不是生产源码 |
| `tools/tests/test_kernel_headers.py` | 断言是 staged 产物的**字节比对**，不是文本断言 |

另有一类**漏判**：判定只问「有没有文本断言」，不问「断言消费的是不是这份生产源码读取的结果」，因此同一文件里的无关文本断言会连带把生产读取变成命中。

### 2.4 穷尽性核查

按「读取点 → 变量 → 断言」做数据流追踪后确认：**不存在未登记的源码文本钉**，17 条 `pending` 即全部。C 侧的 14 个源码扫描函数位于 `hosttests/`，Python 门禁的扫描范围（`qemutests/`、`tools/`）覆盖不到，属门禁盲区。

## 3. 轨道 1：消除源码文本钉

### 3.1 Python 侧（-19 个用例）

| 文件 | 钉住的内容 | 动作 | 替代手段 |
|---|---|---|---|
| `qemutests/test_brk_source_scan.py` | 整个文件 3 个用例，只为测 `hosttests/cases/test_brk_pages.c` 里 4 个扫内核源码的 C 函数 | 删文件（-3 用例、-1 catalog 条目） | 连带删 C 侧 4 个扫描函数，改由 1 个 host 行为测试覆盖 `SYS_brk` 派发契约 |
| `qemutests/test_kernel_sanitizers.py` | 10 个用例里 9 个 grep `mk/project.mk` / `kernel/Makefile` / `head.S` / kasan 源码 | 10 → 2（-8）：9 个静态钉合并为 1 个产物检查，live probe 保留 | 改读**构建产物**：编译命令、variant slug、ELF 符号 |
| `qemutests/test_doom_build_contract.py` | 3 个用例 grep `user/doom/app.mk`、`engine.mk`、profile 文本 | 3 → 0（-3） | `make -n` 依赖图契约 + 编译/链接探针 |
| `qemutests/test_x86_intr_fault.py` | 1 个用例钉 `smp.c` / `trampoline.S` 的语句先后顺序 | -1 | 优先改 ELF 反汇编判序（`llvm-objdump` 取 `arch_smp_ap_cpu_init` 指令序列，判 `lgdt` < `lidt` < `lapic_configure_nmi`）。**退化判据**：若该函数被优化内联或 `lapic_configure_nmi` 在 `.text` 中不可唯一定位，则改判结构不变量 |
| `qemutests/test_monitor_runner.py` | 1 个用例钉 `user/terminal/*.c` 两条日志字面量 | -1 | 改运行时协议观测（终端真实输出） |
| `qemutests/test_build_incremental.py` | 1 个用例钉 `kernel/Makefile` 的 `ALL_DEPS` 文本 | -1 | 行为：touch `trampoline.S` → 断言重链 |
| `qemutests/test_intr_dispatch_audit.py` | 1 个用例读生产 `trap.c` 当夹具 | -1 | 合成夹具替代 |
| `qemutests/test_arch10_capacity_runner.py` | 1 个用例钉 `kernel/Makefile` 的 filter-out 文本 | -1 | 构建图检查（`make -n`） |

### 3.2 审计脚本内部（catalog 条目数不变，豁免消除）

| 文件 | 钉点 | 替代手段 |
|---|---|---|
| `qemutests/syscall_boundary_audit.py` | `trap.c` / `dispatch.c` / `uapi/syscall.h` 文本 | **编译期探针**：两架构各编译一次 handler TU（捕获「含 per-arch 头 / 依赖 `pt_regs_t` / 访问寄存器字段」）；**链接期探针**：每个 `SYS_*` 必须有 handler 符号（捕获「表项缺失」）。文档表比对保留——`docs/syscall/syscall.md` 是规范依据，不是生产源码 |
| `qemutests/arch10_capacity_audit.py` | `kernel/include/config/limits.h` / `kernel/Makefile` | `limits.h` → `_Static_assert` 编译探针；`ALL_DEPS` → 构建图行为检查；**`NR_CPUS` 退役保留为结构不变量**（否定式全局约束，单次编译无法证明全树不存在） |
| `qemutests/gui_build_audit.py` | `user/test_gui_input/app.mk` + `gui_input_nonce.h` | `app.mk` → 用 `make -f <tmp> print-VARS` 取得**求值后**的 `APP_SOURCES` / `APP_CFLAGS` / `APP_LDLIBS`，再用这些值真实编译并链接 `user/test_gui_input/test_gui_input.c`；nonce 头 → 编译探针（`hosttests/cases/test_gui_input_nonce.c` 已有行为覆盖） |
| `qemutests/aarch64_boot_logo.py` | `kernel/driver/logo.c` 的 glyph 位图表 | 从编译产物 `logo.o` 的 `glyphs[]` 符号提取（允许钉 ELF，且保留「派生而非硬编码」的初衷） |
| `qemutests/aarch64_smp_test.py` | `kernel/arch/aarch64/intr/entry.S` 的 `sync_entry` 源码顺序 | 改 ELF 指令序列检查（该文件已有 `_decode_aarch64_b32` 反汇编基础设施） |
| `qemutests/driver_model_boundary_audit.py` | `kernel/**` 的 5 条禁止模式 | **改判 `structural-invariant`**：`docs/driver/driver.md:69-83` 逐条列出同样 5 条模式，是现成的规范依据 |

### 3.3 C 侧（-4 删 + 8 替换 + 2 不动）

核查方式：逐个函数确认「钉住的行为是否已被真行为测试覆盖」，并确认被钉代码**是否被 host 测试链接**。关键事实：`kernel/arch/x86_64/intr/trap.c`、`kernel/arch/x86_64/sched/fork.c`、arch 层 `smp.c` 目前**没有被任何 host 测试链接**，所以这批不能简单删。

| 文件 | 函数 | 裁决 |
|---|---|---|
| `hosttests/cases/test_brk_pages.c` | 4 个源码扫描函数 | **替换**：新写 1 个 host 行为测试链接 `kernel/syscall/sys_mm.c`，覆盖 `SYS_brk` 派发契约（当前**无任何测试执行 x86 的 SYS_brk 派发器**——host 侧是桩） |
| `hosttests/cases/test_smp_boot_unified.c` | 2 个进度快照源码契约 | **替换**：arch TU 未被链接，SMP 失败时的零进度填充与 `status < 0` 守卫当前无观测 |
| `hosttests/cases/test_fork_user_map.c` | `test_fork_rejections_and_vma_copy_order`、`test_retirement_and_signal_source_contract` 的 signal 半段 | **替换**：ring0 fork 拒绝与 CPL0 信号挂起当前无覆盖 |
| `hosttests/cases/test_fork_user_map.c` | `test_fork_mm_copy_source_layout`、`test_do_fork_releases_task_on_oom` | **删**：已由 `kernel/selftest/test_x86_fork_lifecycle.c`（真实注入 OOM 与 publish 失败，断言 `resource_delta[i] == 0`）与 `test_sched_fork.c` 覆盖 |
| `hosttests/cases/test_boot_contract_cpu_prepare.c` | `test_cpu_prepare_source_contract` | **删**：效果已由同文件 L154-410 的执行器测试 + `test_smp_boot_unified.c` 覆盖 |
| `hosttests/cases/test_boot_contract_softirq.c` | `test_softirq_aarch64_source_contract` | **删**：效果已由 wipe 复现测试 + `test_softirq_claim.c` + aarch64 runtime tick 覆盖 |
| `hosttests/cases/test_fork_user_map.c` | `test_vma_free_all_then_user_map_no_double_free` | **不动**：它执行真实 `vma_free_all`，不是源码钉（但其中两条断言是恒真式，属另一议题，本阶段不改） |
| `hosttests/cases/test_user_protected_ranges.c` | `test_mprotect_rejects_protected_ranges` | **不动**：它执行真实 `do_mprotect`，是源码钉的**替代物** |

## 4. 轨道 2：门禁精度修复 + 豁免清单收口

### 4.1 判定细化

`assertion_policy_audit.py` 的判定收紧为「排除构建产物与测试源 + 区分文本读与字节读」：

1. **生产路径判定排除**：build 产物目录（`build/**`）与测试源目录（`hosttests/`、`kernel/selftest/`、`user/systest/`、`runtime/selftest/`）不算生产源码。
2. **文本读与字节读分治**：`read_bytes()` / `open(..., 'rb')` 读到的是二进制，与**构建产物一致性契约**（staged 头文件与源文件逐字节相同）同属允许钉；只有 `read_text()` / `open(..., 'r')` 这类**文本读**才构成「生产源码文本读取」。
3. **判定保持文件级**：只要文件里存在一处生产源码**文本读**，且文件内有文本断言，整文件命中。**这是有意的保守取向**——门禁宁可多报也不漏报。（曾考虑改成「读取点级」，即只有当文本断言消费的是该次读取的结果才命中；但那要求完整的数据流分析，而 helper 中转读取（`def read(p): return Path(p).read_text()` 后跨函数传递）会让实现极易漏判，故不采用。）
4. **保持 fail-closed**：豁免清单缺失/格式错误、`structural-invariant` 缺 `policy_ref`、未豁免的命中 → 一律 exit 1。

### 4.2 裁决结果

19 条 → 4 条（若 3.1 的 ELF 判序不可行则为 5 条——`test_x86_intr_fault.py` 转为结构不变量豁免）：

| 路径 | 裁决 | 依据 |
|---|---|---|
| `qemutests/intr_dispatch_audit.py` | `structural-invariant`（保留） | `AGENTS.md#Critical gotchas (set_intr_gate_raw / DEFINE_INTR_STUB + REGISTER_INTR_HANDLER)` |
| `qemutests/test_context_facade.py` | `structural-invariant`（保留） | `docs/superpowers/plans/2026-11-20-user-context-facade.md` |
| `qemutests/driver_model_boundary_audit.py` | `structural-invariant`（新） | `docs/driver/driver.md#审计 (ARCH-9 驱动模型)`——该文档 69-83 行逐条列出同样 5 条禁止模式 |
| `qemutests/test_x86_intr_fault.py` | `structural-invariant`（新，仅当 ELF 判序不可行时） | `AGENTS.md#Critical gotchas` 的 AP 启动顺序约束 |

其余 15 条（12 条 pending 完成替换后删除 + 3 条误报随门禁精度修复自然消失）在替换完成后直接删除豁免条目。

其中 `arch10_capacity_audit.py` 的 **NR_CPUS 退役**检查作为结构不变量保留，`policy_ref` 指向 `docs/smp/smp.md`（该文档第 3 行明写「boot-time dynamic CPU count… no compile-time CPU cap」）。

**风险**：判定收紧后可能**暴露**此前被文件级判定掩盖的新命中。实施时若出现，按同一套四分类逐条裁决，不得直接加豁免。

## 5. 轨道 3：表驱动合并同形用例

### 5.1 量化

按「同一 class 内、断言调用序列相同」聚类方法（忽略字面量与变量名），可合并方法簇：

| 文件 | 可合并 | 主要来源 |
|---|---|---|
| `qemutests/test_intr_dispatch_audit.py` | -60 | `IntrDispatchAuditEl0UserTaskTests` -25、`InstalledSurfaceTests` -16、`IntrDispatchAuditScenarioTests` -12 |
| `qemutests/test_gui_runner.py` | -47 | `GuiInputRunnerTests` -40 |
| `qemutests/test_aarch64_harness.py` | -35 | `SchedulerEvidenceParserTests` -15、`UefiSmpEvidenceTests` -7 |
| `qemutests/test_run_test_harness.py` | -33 | `NetworkSuiteTests` -11、四个 suite 类各 -4 |
| `qemutests/test_x86_intr_fault.py` | -18 | `EvidenceTests` -18 |
| 其余 33 个文件 | -171 | — |
| **合计** | **-364** | 1795 → ~1431 |

### 5.2 规则

- 只合并**同 class 内断言调用序列相同**的方法簇；不同语义的用例不合并。
- 用 `subTest` 参数表承载差异，**断言一条不减**。
- 失败粒度从「方法名」变为「方法名[case 名]」，此代价写入 changelog。
- 合并后必须逐模块复跑，changelog 里记录的方法数同步更新。

## 6. 文档同步

| 文件 | 改动 |
|---|---|
| `config/assertion-exemptions.json` | 19 → 4 条 |
| `docs/testing/audit-dispositions.md` | 14 项处置表逐项标「已裁决」+ 新增本阶段裁决记录 |
| `docs/testing/testing-policy.md` | 补充「读取点级判定」与「C 侧源码扫描同样受约束」的说明 |
| `docs/roadmap.md` | 挂「C 侧源码钉 always-on 门禁」（本阶段不做） |
| `docs/changelog.md` | 新增 `2026-12-02` 第二阶段条目 |
| `docs/build/build.md` | 若静态审计计数变化则同步 |

## 7. 验证

| 命令 | 期望 |
|---|---|
| `make check-test-catalog` | 无漂移 |
| `tools/tests/os01-test check` | 通过 |
| `python3 qemutests/scenario_catalog.py --check` | 场景全绿 |
| `python3 qemutests/assertion_policy_audit.py` | PASS（fail-closed 仍生效） |
| `make test-host` | 全绿（须在真 `rm` 下运行，见 2026-11-30 条目记录的 shim 问题） |
| `make test-harness` | 全绿，方法数与预期一致 |
| `make test-static` | 全绿 |

## 8. 风险与已知代价

| 风险 | 处置 |
|---|---|
| 判定收紧后暴露新命中 | 逐条裁决，不直接加豁免 |
| C 侧新行为测试要把 arch TU 链接进 host | 链接配置改动可能影响其他 host 测试；逐个 host 二进制复跑 |
| 表驱动后失败粒度变粗 | changelog 明示；失败信息带 case 名 |
| 轨道 3 触及 38 个文件、约 364 个方法 | 分批提交，每批跑一次全量 harness 回归 |
| C 侧门禁缺位（用户已裁决不做） | 挂 `docs/roadmap.md`，本阶段只做减法不做门禁 |

## 9. 不做什么

- 不改内核功能代码。
- 不修 `test_boot_facade_headers` 的 9 vs 11 漂移（属产品契约决策）。
- 不新增 C 侧源码钉门禁。
- 不改 `docs/` 里描述历史状态的文档（除 `changelog.md` / `roadmap.md`）。

