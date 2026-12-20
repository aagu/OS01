# 静态审计处置表 (Audit Dispositions)

本文档依据 [`docs/testing/testing-policy.md`](testing-policy.md) 第 7 节「断言分层与源码断言治理」与「最弱充分断言」原则，登记**当前生效**的处置结论：每个静态审计 / 源码扫描测试用什么证据证明自己的不变量，以及它在 `config/assertion-exemptions.json` 中的登记状态。

门禁：`qemutests/assertion_policy_audit.py`（`make test-assertion-policy`，并入 `make test-static`）对 `qemutests/` 与 `tools/` 做 fail-closed 检查——命中「读生产源码 + 文本断言」且未登记有效豁免的文件一律退出 `1`。

**当前豁免清单：3 条，全部为 `structural-invariant`，`pending` 已清零。**

---

## 1. 静态审计处置总表

| # | 审计名称 | 脚本 / 目标 | 处置 | 证明载体 | 豁免登记 |
|---|---|---|---|---|---|
| 1 | `runtime-audit` | `qemutests/runtime_audit.py` | 允许钉 | `llvm-nm` / `llvm-readobj` 的 ELF 符号与链接回执 | 无（不触发门禁） |
| 2 | `stack-canary-audit` | `qemutests/stack_canary_audit.py` | 允许钉 | `llvm-readelf` / `llvm-objdump` 的重定位与反汇编 | 无（不触发门禁） |
| 3 | `validate-kernel` | `make validate-kernel` | 允许钉 | 构建产物 `kernel.elf` / `kernel.bin` 的节区与引导签名 | 无（不触发门禁） |
| 4 | `runtime-link-order` | `qemutests/runtime_link_order_test.py` | 允许钉 | 链接顺序契约 + `clang` 链接产物 | 无（不触发门禁） |
| 5 | `kernel-runtime-link` | `qemutests/kernel_runtime_link_test.py` | 允许钉 | `kernel-link.receipt` + `llvm-nm` 未定义符号 | 无（不触发门禁） |
| 6 | `syscall-boundary` | `qemutests/syscall_boundary_audit.py` | **替换** | **重定位探针**：`llvm-objdump -r` 读 `trap.o` 的 `do_system_call` 段，重定位里不得出现任何 `do_*` handler 符号；**双架构编译探针**：每个 `kernel/syscall/*.c` 分别用 x86_64 / aarch64 的 `-fsyntax-only -Werror` 编译一次；**UAPI 编译期探针**：临时 TU `#include <uapi/syscall.h>` + 每个 `SYS_*` 的 `_Static_assert` | 无（已清零） |
| 7 | `kernel-layout` | `qemutests/x86_64_kernel_layout_test.py` | 允许钉 | `llvm-nm` / `llvm-readelf` 的地址与段布局 | 无（不触发门禁） |
| 8 | `kernel-canary-contract` | `qemutests/kernel_canary_contract_test.py` | 允许钉 | canary 运行时契约（产物与运行时输出） | 无（不触发门禁） |
| 9 | `header-object-audit` | `qemutests/header_object_audit.py` | 允许钉 | `kernel/include` 的独立 `clang` 编译 + `llvm-nm` 零符号检查 | 无（不触发门禁） |
| 10 | `stack-frame-audit` | `qemutests/stack_frame_audit.py` | 允许钉 | `llvm-objdump` 反汇编的栈帧大小（<= 512B） | 无（不触发门禁） |
| 11 | `driver-model-boundary` | `qemutests/driver_model_boundary_audit.py` | **结构不变量** | ARCH-9 驱动模型的 5 条禁止模式是**全树否定式约束**，单次编译/链接无法证明「不存在」 | `structural-invariant` · `policy_ref`: `docs/driver/driver.md#审计 (ARCH-9 驱动模型)` |
| 12 | `gui-build-audit` | `qemutests/gui_build_audit.py` | **替换** | **求值后的构建变量探针**（`make` 展开 `APP_SOURCES` / `APP_LDLIBS` / `APP_CFLAGS`）+ **真实编译与链接探针**（探针 TU 用求值后的标志编译，缺 `-I`/宏即失败；缺库即链接失败）+ **独立 TU 编译探针**（nonce 头文件的 `_Static_assert`） | 无（已清零） |
| 13 | `intr-dispatch-audit` | `qemutests/intr_dispatch_audit.py` | **替换（ELF 化）** | **生产镜像的指令流**：门描述符写入器的数据流（向量/目标/IST/DPL/类型/selector）、`#GP` 保留的 CR2 诊断与 `#PF` 不复读 CR2、`copy_from_user_ft_res` 的 `-EFAULT` 返回、AP 启动序 `lgdt` < `lidt` < `load_TR` < `lapic_configure_nmi()`、AP 发布序、aarch64 的 272 字节 PT_REGS 帧与 2 KiB 向量表对齐 | 无（已清零） |
| 14 | `arch10-capacity-audit` | `qemutests/arch10_capacity_audit.py` | **替换 + 结构不变量** | **编译期探针**：`#include <config/limits.h>` 的 `_Static_assert(OS01_NOFILE_CAPACITY == 64)` + `#ifdef NR_CPUS` → `#error`；「纯整数头」由 `assembler-with-cpp` 预处理证明；**行为探针**：`make -n -W <header>` 的 what-if 干跑证明汇编 depfile 被消费并触发重链接 | `structural-invariant`（仅 `#define NR_CPUS` 全树不得复现）· `policy_ref`: `docs/smp/smp.md`（boot-time dynamic CPU count, no compile-time CPU cap） |

> 注：`test-static` 另包含 `user-canary`（shell 片段，检查 ELF canary 符号）与 `assertion-policy`（本政策门禁自身），均不涉及业务源码文本断言。
>
> **补充裁决（2026-12-05，mm 边界评审 parked M-3）**：`syscall-boundary` 的双架构编译探针（`probe_handler_arch_neutrality`）对 `kernel/syscall/*.c` **全目录逐文件**执行，无按文件豁免——发现架构沾染时唯一的"豁免"途径是把该文件挪出中立目录（`kernel/arch/<arch>/<subsys>/`）。**裁决：维持目录级粒度，不引入按文件豁免机制。** 理由：MEM-1 确立的边界规则正是「架构沾染代码下沉 `kernel/arch/<arch>/<subsys>/`」；按文件豁免会让文件留在中立目录却豁免双架构编译，等于重开 MEM-1 关掉的门。`kernel/arch/x86_64/syscall/` 目录本身即按文件逃生门，审计从不阻止迁移；未来如出现真实豁免需求，先走目录三分裁决，不加豁免清单。

---

## 2. 已删除的源码扫描测试与源码钉用例

下列测试原先对生产源码做文本匹配，现已由更强的证据载体取代：

| 原件 | 处置 | 取代者 |
|---|---|---|
| `qemutests/test_brk_source_scan.py` | **删除** | `hosttests/cases/test_brk_suite.c` 的 `SYS_brk` 派发组（原 `test_sys_brk_dispatch.c`）：链接真实 `kernel/syscall/sys_mm.c`，观察派发器发布的 break |
| `hosttests/cases/test_brk_pages.c` 的 4 个源码扫描函数 | **删除** | 同上（同一 host 二进制内；原 `test_brk_pages.c` 的页生命周期用例现为其所在的 `test_brk_suite`） |
| `hosttests/cases/test_boot_contract_cpu_prepare.c` / `test_boot_contract_softirq.c` / `test_fork_user_map.c` 的 4 个源码契约函数 | **删除** | 既有行为测试已覆盖 |
| `hosttests/cases/test_process_image_lifecycle.c` 的 4 个源码契约函数 | **删除** | `hosttests/cases/test_x86_aslr_exec.c` 的失败路径断言（spawn/exec 的 `enqueue_calls == 0`、`vma_free_all_calls`、`switch_mm_calls`）与 `kernel/selftest/test_exec_retire.c` 的实机证据 |
| `hosttests/cases/test_gic_marker_lines.c`（整文件） | **删除** | `qemutests/aarch64_uefi_smp.py` 的 `gic_evidence_ok()`：真实 serial 里 4 个 marker 各恰好出现一次 |
| `hosttests/cases/test_aarch64_scratch_probe_logic.c` 的 `main.c` 调用点扫描 | **删除** | `qemutests/boot_contract.py` 的实机 serial 证据（cpus>=2 出 `SHOOTDOWN-PROBE: OK`，cpus==1 出 `SKIP`） |
| `hosttests/cases/test_elf_load_4k.c` 的 `elf.c` over-cap 扫描 | **替换为行为测试** | 同文件新增 `test_elf_overcap_releases_every_leaf_once`：8193 叶子的 PT_LOAD 必须返回 `-ENOMEM`，且 `total_frees == total_allocs`（泄漏与重复释放都被计数捕获） |
| `kernel/arch/x86_64/sched/fork.c` 的 `arch_fork_validate` 入参契约 | **替换为行为测试** | 新增 `hosttests/cases/test_arch_fork_validate.c`：链接**真实生产 TU** `kernel/arch/x86_64/sched/fork.c`，运行 `arch_fork_validate()` 观察 ring0 拒绝、`mm == NULL` 拒绝、`mm->pgdir == NULL` 拒绝，以及 ring3 + 有效地址空间的**正向对照**（证明前面的拒绝不是恒真） |
| `kernel/arch/x86_64/intr/trap.c` 的 `arch_do_signal_delivery` CPL 守卫 | **替换为行为测试** | 新增 `hosttests/cases/test_arch_signal_delivery.c`：链接**真实生产 TU** `kernel/arch/x86_64/intr/trap.c`（`--gc-sections` 丢弃与本用例无关的函数，只需桩住交付路径真正用到的符号），运行 `arch_do_signal_delivery()` 观察 CPL0 帧**保持 pending**、CPL3 帧**交付并终止**（`do_exit(SIGTERM)`）、以及 NULL 帧的三条分支（致命信号保持 pending / 默认忽略信号清除 / PID 1 清除） |

---

## 3. 当前豁免清单（`config/assertion-exemptions.json`）

| 文件路径 | `reason_class` | `policy_ref` | 说明 |
|---|---|---|---|
| `qemutests/arch10_capacity_audit.py` | `structural-invariant` | `docs/smp/smp.md` | 退休的 `#define NR_CPUS` 不得在 `kernel/` 或 `boot/` 任意位置复现；否定式全树约束无法用单次编译证明 |
| `qemutests/driver_model_boundary_audit.py` | `structural-invariant` | `docs/driver/driver.md#审计 (ARCH-9 驱动模型)` | ARCH-9 的 5 条禁止模式是全树否定式约束 |
| `qemutests/test_context_facade.py` | `structural-invariant` | `docs/superpowers/plans/2026-11-20-user-context-facade.md` | context facade 跨汇编/C 边界的 `arch_task_prepare_user_entry` 调用方与 `ARCH_CONTEXT_RESTORE_FRAME` 布局 |

清单中**没有** `pending` 条目：历史过渡登记已全部裁决为「替换」或「结构不变量」。
