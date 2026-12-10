# ABS-D2：收敛中断分发过度分层与危险 weak 弱桩 — 设计规格书

- **日期**：2026-12-10
- **任务编号**：`ABS-D2`（见 `docs/roadmap.md`）
- **目标分支**：`feat/abs-d2-intr-dispatch`
- **状态**：修订第 2 版（已响应首轮评审全部 7 项意见）

---

## 1. 背景与问题陈述

OS01 的中断与异常分发体系在双架构演进（x86_64 + aarch64）过程中积累了四类具体问题：

1. **x86 256 向量模型泄漏在架构无关目录**
   - `kernel/intr/vector_dispatch.c` 与 `kernel/include/intr/vector_dispatch.h` 位于架构无关的 `kernel/intr/` 目录，却硬编码了 x86 IDT 的 256 向量表（`intr_handler_table[256]`、`intr_handler_param[256]` 以及 `vector < 256` 边界检查）。
   - `kernel/Makefile:280` 仅在 x86_64 分支编译 `intr/vector_dispatch.c`，aarch64 从未使用该文件；其存在破坏了 `kernel/intr/` 的架构中立性。
2. **危险的 weak 弱桩掩盖缺失的架构后端**
   - `kernel/intr/arch_irq_hooks.c` 为全部 6 个 `arch_irq_*` 钩子提供了 `__attribute__((weak))` 默认实现：
     - `arch_irq_select_controller(uint32_t gsi)`：weak 默认调用 `log_err(...)` 并执行 `arch_cpu_halt()`；
     - `arch_irq_dispatch(pt_regs_t *regs, uint64_t hwirq)`：weak 默认仅丢弃参数并静默返回（静默吞掉所有硬件中断）；
     - `arch_irq_gsi_to_vector`、`arch_irq_vector_to_gsi`、`arch_irq_isa_to_gsi`、`arch_irq_route_prepare`：恒等映射与默认路由准备。
   - 前两个钩子属于**强制架构后端契约**：若新架构或重构中遗漏了强实现，链接器不会报错，问题会被推迟到运行期停机或静默丢中断。
3. **单层无语义透传薄壳**
   - `kernel/arch/x86_64/intr/irq_entry.c:44-48` 中的 `x86_handle_registered_irq(pt_regs_t *regs, uint64_t vector)` 仅包含一行 `intr_dispatch_registered_vector(regs, vector);`，既无参数校验也无状态转换，在 `arch_intr_handle_irq -> x86_handle_registered_irq -> intr_dispatch_registered_vector` 链路上多出一层无意义的跨 TU 调用。
4. **`test-aarch64-audit`（`qemutests/intr_dispatch_audit.py`）存在 3 处既有漂移**
   - `_A64_VM_FORBIDDEN_STRONG`（`qemutests/intr_dispatch_audit.py:1883`）及 `1897-1907` 仍禁止 aarch64 内核强定义 `do_futex_wait` 和 `do_futex_wake`（并打印 `"anonymous-VM: no futex definition in the production aarch64 image"`），而 `kernel/Makefile:160` 已双架构编译 `sync/futex.c` 且 `kernel/syscall/sys_mm.c:30-46` 已在 `OS01_SYSCALL_A64_SUBSET` 下合法接入 `SYS_futex`。
   - `qemutests/intr_dispatch_audit.py:2134-2153` 仍断言 aarch64 的 `arch_context_run_deferred_work` 必须为弱符号（`W`），而 `kernel/arch/aarch64/intr/trap.c:63-67` 已实现强符号定义（CPU 0 上调用 `do_softirq()`），与 x86_64 的 `kernel/arch/x86_64/intr/context_return.c:8` 对齐。

---

## 2. 设计目标与非目标

### 2.1 目标
1. **消除 `kernel/intr/` 与 `kernel/include/intr/` 中的全部 x86 256 向量硬编码**，将 256 向量表与分发实现下沉到 `kernel/arch/x86_64/intr/vector_dispatch.c`。
2. **收紧 `arch_irq_hooks.c` 链接期契约**：移除 `arch_irq_select_controller` 和 `arch_irq_dispatch` 的 weak 桩，使其成为强制强符号链接契约；仅保留 4 个语义正确的恒等映射/默认准备 weak 辅助函数。
3. **拍平单层透传薄壳**：消除 `x86_handle_registered_irq -> intr_dispatch_registered_vector` 的双层跳转，同时严格保护 `intr_dispatch_audit.py` 与现有宿主测试所依赖的强契约边界。
4. **修复 `intr_dispatch_audit.py` 的 3 处 aarch64 审计漂移**并同步更新其单元测试夹具与注释。
5. **建立合规的自动化验收测试**（严格遵守 `docs/testing/testing-policy.md` 断言边界与 `tools/tests/scan_tests.py` 目录规范），通过编译产物符号检查与真实链接期负向/正向测试验证 ABS-D2 全部验收标准。

### 2.2 非目标
- 不改变 x86_64 或 aarch64 的中断/异常运行时语义、硬件 ACK/EOI 顺序或栈保护器（`no_stack_protector`）属性。
- 不将 `kernel/intr/irq.c` 强行引入 aarch64 内核（aarch64 当前直接走 GIC/SPI 分发，不在 ABS-D2 范围内）。
- 不修改 `docs/superpowers/` 下任何已有历史文档。
- 不引入新的第三方依赖。

---

## 3. 详细设计

### 3.1 支柱一：下沉 `vector_dispatch` 至 x86_64 架构目录

#### 3.1.1 文件迁移与符号归属
- **删除**：
  - `kernel/intr/vector_dispatch.c`
  - `kernel/include/intr/vector_dispatch.h`
- **新增**：
  - `kernel/arch/x86_64/intr/vector_dispatch.c`
- **表定义与函数收敛**：
  - `kernel/arch/x86_64/intr/vector_dispatch.c` 定义：
    - `arch_intr_handler_fn intr_handler_table[256];`
    - `void *intr_handler_param[256];`
    - `__attribute__((no_stack_protector)) void x86_handle_registered_irq(pt_regs_t *regs, uint64_t vector)`（见 3.3 节，直接查表分发，不再经由 `intr_dispatch_registered_vector`）。
  - `x86_handle_registered_irq` 的声明已位于 `kernel/include/arch/x86_64/intr_dispatch.h:68-69`（含 `__attribute__((no_stack_protector))`），无需再保留 `kernel/include/intr/vector_dispatch.h`。
- **公共头文件清理（`kernel/include/arch/irq.h`）**：
  - 保留 `#if defined(__x86_64__)` 与 `#if defined(OS01_HOST_TEST)` 下 `arch_intr_handler_fn`、`intr_handler_table[256]`、`intr_handler_param[256]` 的外部声明（`kernel/arch/x86_64/smp/boot.c`、`kernel/include/arch/x86_64/gate.h` 以及 `test_x86_madt_parse.c` 等 x86 侧代码依赖这些声明），但更新注释明确其归属为 **x86_64 专用向量表（定义于 `kernel/arch/x86_64/intr/vector_dispatch.c`）**，不再宣称"shared between arch and generic intr/"。
  - `__aarch64__` 分支保持零 `intr_handler_table` / `256` 声明。

#### 3.1.2 构建与引用更新
- `kernel/Makefile:280`：
  - 将 `intr/arch_irq_hooks.c intr/irq.c intr/vector_dispatch.c` 改为 `intr/arch_irq_hooks.c intr/irq.c`。
  - `kernel/Makefile:355-356` 通过 `$(wildcard $(ARCHDIR)/intr/*.c)` 自动发现 `kernel/arch/x86_64/intr/vector_dispatch.c`，无需额外手动列举，且 aarch64 构建自动隔离。
- `kernel/arch/x86_64/intr/irq_entry.c`：
  - 移除 `#include <intr/vector_dispatch.h>` 与 `x86_handle_registered_irq` 透传壳定义。
- `kernel/arch/x86_64/intr/apic/ipi.c:34`：
  - 更新注释中对 `vector_dispatch` 路径的引用。
- `hosttests/mk/intr.mk`（lines 556, 601, 674）：
  - 将 `BOOT2_REG_SOURCES`、`BOOT2_CORE_SOURCES`、`IRQ_CHAIN_SOURCES` 中的 `intr/vector_dispatch.c` 更新为 `arch/x86_64/intr/vector_dispatch.c`。
- `hosttests/cases/test_boot_irq_registration.c:33`：
  - 移除 `#include <intr/vector_dispatch.h>`（该测试不直接调用 `intr_dispatch_registered_vector`，仅清零 `intr_handler_table`/`intr_handler_param`，其声明已来自 `<arch/irq.h>`）。
- `hosttests/cases/test_intr_irq_x86.c`（lines 41, 312, 318, 319）：
  - 第 7 行已包含 `#include <arch/x86_64/intr_dispatch.h>`，直接删除第 41 行 `#include <intr/vector_dispatch.h>`（避免重复包含）；
  - 将 3 处直接调用 `intr_dispatch_registered_vector(&r, ...)` 更新为 `x86_handle_registered_irq(&r, ...)`，保留原有对合法向量 `0x7e` 及越界向量 `256`、`UINT64_MAX` 的边界测试覆盖。

---

### 3.2 支柱二：审计并收敛 `kernel/intr/arch_irq_hooks.c` 的 6 个 weak 桩

对 `kernel/intr/arch_irq_hooks.c` 中全部 6 个钩子逐一分类决策：

| 钩子符号 | 现状（weak 行为） | ABS-D2 决策 | 理由 |
|---|---|---|---|
| `arch_irq_select_controller(uint32_t gsi)` | `log_err(...)` + `arch_cpu_halt()` | **移除 weak 定义（强契约）** | 属于强制架构后端；遗漏必须在链接期暴露为 `undefined symbol`，绝不能延迟到运行期停机。 |
| `arch_irq_dispatch(pt_regs_t *regs, uint64_t hwirq)` | 空函数体，静默返回 | **移除 weak 定义（强契约）** | 属于最危险的静默吞中断弱桩；遗漏必须在链接期失败。 |
| `arch_irq_gsi_to_vector(uint32_t gsi)` | 返回 `(uint64_t)gsi` | **保留 weak 默认** | 对线性 INTID 控制器（如 GIC）恒等映射是语义正确的默认实现。 |
| `arch_irq_vector_to_gsi(uint64_t vector)` | 返回 `(uint32_t)vector` | **保留 weak 默认** | 与 `arch_irq_gsi_to_vector` 对偶的恒等映射默认实现。 |
| `arch_irq_isa_to_gsi(uint8_t source)` | 返回 `(uint32_t)source` | **保留 weak 默认** | 无 MADT Override 的平台直接恒等映射合法合理。 |
| `arch_irq_route_prepare(uint32_t gsi, uint64_t *vector)` | 校验 `vector != NULL` 后写入 `arch_irq_gsi_to_vector(gsi)` | **保留 weak 默认** | 无动态向量分配需求的平台可直接复用恒等路由准备逻辑。 |

#### 清理附带依赖
- 移除 `arch_irq_select_controller` 与 `arch_irq_dispatch` 后，`kernel/intr/arch_irq_hooks.c` 不再需要 `#include <arch/cpu.h>` 和 `#include <log/log.h>`（不再调用 `arch_cpu_halt()` 或 `log_err()`），仅保留 `<arch/irq.h>` 与 `<errno.h>`，降低头文件耦合。
- 同步更新 `kernel/intr/arch_irq_hooks.c` 文件头注释与 `kernel/include/arch/irq.h:12-56` 的契约说明，明确区分：
  - **强契约（Mandatory strong hooks）**：`arch_irq_select_controller`、`arch_irq_dispatch`；
  - **可选弱默认（Optional weak defaults）**：`arch_irq_gsi_to_vector`、`arch_irq_vector_to_gsi`、`arch_irq_isa_to_gsi`、`arch_irq_route_prepare`。
- **现有调用者与宿主测试兼容性核查**：
  - x86_64 内核：`kernel/arch/x86_64/intr/irq_hooks.c:38` 已提供 `arch_irq_select_controller` 强定义，`kernel/arch/x86_64/intr/irq_entry.c:18` 已提供 `arch_irq_dispatch` 强定义。
  - `hosttests/cases/test_irq_capacity.c:109`（唯一链接 `kernel/intr/arch_irq_hooks.c` 的宿主测试）：已提供 `arch_irq_select_controller` 强定义且不引用 `arch_irq_dispatch`，可无修改通过。

---

### 3.3 支柱三：合并单层透传薄壳与保留契约边界

#### 3.3.1 合并项：`x86_handle_registered_irq` 直接实现表查找
- **修改前链路**：
  `arch_intr_handle_irq` (`arch/x86_64/intr/dispatch.c`) → `x86_handle_registered_irq` (`arch/x86_64/intr/irq_entry.c`，1 行透传) → `intr_dispatch_registered_vector` (`intr/vector_dispatch.c`，查 `intr_handler_table[256]`)
- **修改后链路**：
  `arch_intr_handle_irq` (`arch/x86_64/intr/dispatch.c`) → `x86_handle_registered_irq` (`arch/x86_64/intr/vector_dispatch.c`，带 `__attribute__((no_stack_protector))` 直接查 `intr_handler_table[256]`)
- **收益**：
  1. 减少一层纯透传跨 TU 调用；
  2. 消除此前 `intr_dispatch_registered_vector` 缺失 `__attribute__((no_stack_protector))` 的潜在隐患；
  3. 保持 `qemutests/intr_dispatch_audit.py:521` 中的 `_X86_IRQ_BUSINESS`（含 `x86_handle_registered_irq`）与 `hosttests/cases/test_intr_backend_x86.c:607`（mock `x86_handle_registered_irq`）零破坏。

#### 3.3.2 显式保留边界（经审计后确认非过度分层）
为避免破坏跨架构安全不变量和反汇编审计，以下层级显式保留：
1. **`kernel/intr/dispatch.c`（`arch_intr_dispatch`）**：跨架构统一无状态分发入口，负责空指针检查与 `INTR_SYNC`/`INTR_IRQ` 路由。`qemutests/intr_dispatch_audit.py` 在双架构 ELF 上反汇编强制检查其尾调用/分支目标（`arch_intr_handle_sync`、`arch_intr_handle_irq`、`arch_intr_bad_event`），且 3 个宿主测试（`test_intr_dispatch`、`test_intr_backend_x86`、`test_intr_backend_aarch64`）独立链接该 TU。
2. **`kernel/intr/bad_event.c`（`arch_intr_bad_event`）**：保持独立 TU，避免与 `dispatch.c` 合并导致宿主测试自定义 `longjmp` spy 出现多重定义冲突。
3. **`x86_dispatch_irq`（`irq_entry.c` 内 `static` 辅助函数）**：被 3 个入口（`arch_irq_dispatch`、`generic_intr_dispatch`、`x86_irq_entry`）复用，属于去重而非多余透传，且受 `intr_dispatch_audit.py:904,1080` 审计。
4. **`x86_handle_spurious_irq`**：受 `intr_dispatch_audit.py:521`（`_X86_IRQ_BUSINESS`）审计并作为 `test_intr_backend_x86.c` 的隔离接缝，保留。

---

### 3.4 支柱四：修复 `test-aarch64-audit`（`intr_dispatch_audit.py`）3 处既定漂移

1. **删除过时的 futex 禁用强符号检查（`qemutests/intr_dispatch_audit.py:1844,1883,1897-1907,2099`）**：
   - 事实：`kernel/Makefile:160` 双架构编译 `sync/futex.c`，`kernel/syscall/sys_mm.c:30-46` 在 `OS01_SYSCALL_A64_SUBSET` 下已合法分发 `SYS_futex` 至 `do_futex_wait` / `do_futex_wake`。
   - 变更：
     - 删除 `_A64_VM_FORBIDDEN_STRONG = ("do_futex_wait", "do_futex_wake")`（line 1883）及 `1897-1907` 整段过时禁用检查（避免空元组触发反事实日志 `"anonymous-VM: no futex definition in the production aarch64 image"`）；
     - 同步清理 `1844` 与 `2099` 处关于"SYS_futex excluded / x86-only"的过时注释；
     - 同步更新 `kernel/syscall/sys_mm.c:20` 的过时注释，准确说明 `OS01_SYSCALL_A64_SUBSET` 涵盖 5 个 VM 系统调用（`SYS_brk`/`mmap`/`mprotect`/`munmap`/`msync`）及 `SYS_futex`。
2. **对齐 aarch64 `arch_context_run_deferred_work` 强符号审计（`qemutests/intr_dispatch_audit.py:2127-2154`）**：
   - 事实：`kernel/arch/aarch64/intr/trap.c:63-67` 已实现强符号 `void arch_context_run_deferred_work(void)`（在 CPU 0 上执行 `do_softirq()`），与 x86_64 侧 `_audit_x86_context_facade`（`1166-1184`）完全一致。
   - 变更：
     - 将 `"arch_context_run_deferred_work"` 并入 `2127-2132` 行的 `_check_unique_global_text` 循环和 `2147` 行的 `got_strong` 强边检查；
     - 删除 `2134-2142` 与 `2150-2153` 的弱符号（`W`）专用分支，使 aarch64 与 x86_64 审计逻辑完全对称（弱符号退化将被明确拒绝）。
3. **同步更新单元测试（`qemutests/test_intr_dispatch_audit.py`）**：
   - 更新 `1489` 注释与 `1497` 测试夹具（不再把 `do_futex_wait`/`do_futex_wake` 当作非法强符号，改为验证 aarch64 镜像包含强定义 `do_futex_wait`/`do_futex_wake` 正常通过）；
   - 更新 `1557`（`test_vm_wiring_is_resolved`）：移除对 `"anonymous-VM: no futex definition"` 日志的过期断言；
   - 更新 `447, 524, 2059, 2071` 等 `arch_context_run_deferred_work` 夹具与测试：正例使用全局文本强符号 `T`，并新增/更新负例断言 aarch64 若将 `arch_context_run_deferred_work` 退化为弱符号 `W` 会触发审计失败。

---

## 4. 验证策略与独立验收标准映射

所有新增测试严格遵守 `docs/testing/testing-policy.md` §7 断言边界（**禁止在 `qemutests/*.py` 中读取 `kernel/**` 源码文本做字符串/正则匹配**，统一使用编译产物与链接器验证），并按 `tools/tests/scan_tests.py:448-452` 注册完整元数据。

### 4.1 新增测试 `qemutests/test_arch_irq_link_contract.py` 规范
- **强制目录元数据**（满足 `scan_tests.py` fail-closed 要求）：
  ```python
  TEST_MANIFEST = {
      "id": "arch-irq-link-contract",
      "layer": "harness",
      "subsystem": "intr",
      "timing": "strict",
      "tier": "pr",
      "scenarios": [],
  }
  ```
  新增后必须执行 `make regen-test-catalog` 同步更新 `config/test-catalog.json`、`mk/generated/test-harness-modules.mk`、`config/test-ci-schedule.json` 等生成产物（因 `layer == "harness"` 且 `scenarios == []`，`config/test-scenarios.json` 无需改动）。

### 4.2 验收标准映射

| `docs/roadmap.md` ABS-D2 验收标准 | 合规自动化验证手段（零源码文本扫描） |
|---|---|
| 1. `kernel/intr/` 中零 x86 256 向量硬编码 | 在 `qemutests/test_arch_irq_link_contract.py` 中：<br>(a) 路径断言确认 `kernel/intr/vector_dispatch.c` 与 `kernel/include/intr/vector_dispatch.h` 不存在，且 `kernel/arch/x86_64/intr/vector_dispatch.c` 存在；<br>(b) 用 `clang`（宿主/目标编译选项）编译 `kernel/intr/` 下全部 `.c` 文件并用 `llvm-nm` 检查产出符号表，断言不含 `intr_handler_table`、`intr_handler_param`、`intr_dispatch_registered_vector`；<br>(c) 编译 `kernel/arch/x86_64/intr/vector_dispatch.c` 并用 `llvm-nm` 断言产出强全局文本符号 `x86_handle_registered_irq`（`T`）及数据符号 `intr_handler_table`、`intr_handler_param`。 |
| 2. 故意省略架构 IRQ 后端可触发链接期报错 | 在 `qemutests/test_arch_irq_link_contract.py` 中使用真实 `clang` + `ld.lld`（在临时目录编译链接）：<br>(a) 编译 `kernel/intr/arch_irq_hooks.c` 并用 `llvm-nm` 断言产物中**不存在** `arch_irq_select_controller` 和 `arch_irq_dispatch`，且 4 个保留默认（`arch_irq_gsi_to_vector`、`arch_irq_vector_to_gsi`、`arch_irq_isa_to_gsi`、`arch_irq_route_prepare`）均为弱符号（`W`）；<br>(b) 提供一个最小运行时桩（覆盖 `kernel/intr/irq.c` 外部依赖：`kmalloc`/`kfree`/`memset`/`strlen`/`strncpy`/`arch_irq_install`/`softirq_init`/`log_err` 等）与调用入口 `main`，将 `kernel/intr/irq.c` + `kernel/intr/arch_irq_hooks.c` + 运行时桩链接（**省略** `arch_irq_select_controller`），断言链接器返回非零且 stderr 包含 `undefined symbol: arch_irq_select_controller`；<br>(c) 将调用 `arch_irq_dispatch` 的最小桩 + `kernel/intr/arch_irq_hooks.c` 链接（**省略** `arch_irq_dispatch`），断言链接器返回非零且 stderr 包含 `undefined symbol: arch_irq_dispatch`；<br>(d) 为 (b)/(c) 补齐强定义后端后再次链接，断言链接器返回 `0`（正例闭环验证，确保失败确因缺失架构钩子而非其他未定义符号）。 |
| 3. `test-aarch64-audit` 漂移修复 + 双架构中断回归全绿 | 必跑命令清单：<br>• `python3 -m unittest qemutests.test_intr_dispatch_audit -v`<br>• `python3 -m unittest qemutests.test_arch_irq_link_contract -v`<br>• `make regen-test-catalog && make check-test-catalog check-scenarios test-assertion-policy`<br>• 中断相关宿主测试（`test_intr_dispatch`、`test_intr_backend_x86`、`test_intr_backend_aarch64`、`test_intr_irq_x86`、`test_irq_capacity`、`test_boot_irq_registration`、`test_boot_irq_time_registration`、`test_boot_irq_time_handoff`、`test_boot_irq_time_context`、`test_x86_ipi_ready_publish`、`test_x86_madt_parse`）<br>• 双架构内核单 TU 交叉编译检查（使用与 `kernel/Makefile` 一致的 `x86_64-none-elf` 与 `aarch64-none-elf` 编译参数编译全部改动内核 `.c` 文件并做 `llvm-nm` 验证）<br>• 注：当前离线沙箱缺少第三方 Git submodule（`thirdpart/lwip`、`thirdpart/mbedtls` 等），若无法链接完整双架构 `kernel.elf` 与运行全量 QEMU 镜像测试，将在最终交付说明中如实标注。 |

---

## 5. 风险与缓解

| 风险 | 缓解措施 |
|---|---|
| `qemutests/test_arch_irq_link_contract.py` 误触 `make test-assertion-policy` 禁止钉 | 完全不读取 `kernel/**` 源码文本，统一通过路径存在性、编译产物 `llvm-nm` 符号检查及真实链接器退出码/诊断断言，并必跑 `make test-assertion-policy` 验证零违规。 |
| `hosttests/cases/test_intr_backend_x86.c` 或其他宿主测试仍引用旧符号/头文件 | 实施前全仓 `git grep` 清理，运行全部中断与 `boot_irq_time` 宿主测试套件。 |
| `qemutests/intr_dispatch_audit.py` 对 `x86_handle_registered_irq` 的符号表或反汇编校验受影响 | `x86_handle_registered_irq` 保留完全相同的强全局符号名与 `__attribute__((no_stack_protector))` 属性，仅将其实现从 `irq_entry.c` 移入 `kernel/arch/x86_64/intr/vector_dispatch.c`，调用关系 `arch_intr_handle_irq -> x86_handle_registered_irq` 保持不变。 |
| 新增 `qemutests/test_*.py` 未同步目录生成文件导致 CI 门禁失败 | 编写完整 `TEST_MANIFEST` 后必跑 `make regen-test-catalog` 及 `make check-test-catalog check-scenarios`。 |
| 离线沙箱缺少 `thirdpart/lwip` 导致无法链接完整双架构 `kernel.elf` | 使用双架构交叉编译单 TU 验证全部改动内核源文件，并如实说明完整 `kernel.elf` + `test-aarch64-audit` + QEMU 回归需在含 submodules 环境中补跑。 |
