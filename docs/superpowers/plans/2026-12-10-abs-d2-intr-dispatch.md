# ABS-D2：收敛中断分发过度分层与危险 weak 弱桩 — 实施计划

- **日期**：2026-12-10
- **对应规格书**：`docs/superpowers/specs/2026-12-10-abs-d2-intr-dispatch-design.md`（已评审通过）
- **目标分支**：`feat/abs-d2-intr-dispatch`
- **提交作者**：`aagu <aaguisme@gmail.com>`
- **状态**：修订第 2 版（已响应首轮计划评审全部意见）

---

## 执行原则

1. 按 Task 顺序逐项实施；每个 Task 完成后立即运行该 Task 对应的自动化验证命令，确认全部通过后再创建原子 git commit。
2. 严禁修改 `docs/superpowers/` 下任何既有历史文件；本任务新增的 spec/plan 文档在 Task 0 独立提交入库。
3. 所有新增测试严格遵守 `docs/testing/testing-policy.md` §7（不扫描 `kernel/**` 源码文本）与 `tools/tests/scan_tests.py` 目录门禁。
4. 沙箱中执行 `make` / `clang` 命令时统一携带 `TMPDIR=/tmp`，宿主测试统一通过 `hosttests/mk/runner.mk:34-40` 的 `run-selected` 目标与精确的二进制 ID（不带 `.elf`）调用：
   `TMPDIR=/tmp make -C hosttests OS01_PROFILE_FILE=$PWD/mk/profiles/x86_64-clang.mk PROFILE=x86_64-clang run-selected HOST_TEST_BINARIES="<ids>"`
   （绕开离线环境下缺少 `thirdpart/mbedtls` 导致的 `$(SYSROOT_STAMP)` 阻断）。

---

## Task 0：提交设计规格书与实施计划文档

- **涉及文件**：
  - `docs/superpowers/specs/2026-12-10-abs-d2-intr-dispatch-design.md`
  - `docs/superpowers/plans/2026-12-10-abs-d2-intr-dispatch.md`
- **提交信息**：`docs(intr): add ABS-D2 design spec and implementation plan`
- **验收**：`git status` 仅包含上述两个新文档并已干净提交。

---

## Task 1：下沉 `vector_dispatch` 至 x86_64 并拍平 `x86_handle_registered_irq` 单层透传壳

- **目标**：消除 `kernel/intr/` 与 `kernel/include/intr/` 中的全部 x86 256 向量硬编码，并消除 `x86_handle_registered_irq -> intr_dispatch_registered_vector` 的多余跨 TU 透传层。
- **修改清单**：
  1. **新建** `kernel/arch/x86_64/intr/vector_dispatch.c`：
     - 包含 `<arch/irq.h>` 与 `<arch/x86_64/intr_dispatch.h>`；
     - 定义 `arch_intr_handler_fn intr_handler_table[256];` 与 `void *intr_handler_param[256];`；
     - 定义带 `__attribute__((no_stack_protector))` 的 `void x86_handle_registered_irq(pt_regs_t *regs, uint64_t vector)`，直接查表 `if (vector < 256 && intr_handler_table[vector])` 并调用 handler。
  2. **删除** `kernel/intr/vector_dispatch.c` 与 `kernel/include/intr/vector_dispatch.h`。
  3. **修改** `kernel/Makefile:280`：从 x86_64 `KERNEL_C_SOURCES`（L275）中移除 `intr/vector_dispatch.c`（由 `kernel/Makefile:355-356` 的 `$(ARCHDIR)/intr/*.c` 通配符自动发现）。
  4. **修改** `kernel/arch/x86_64/intr/irq_entry.c`：移除 `#include <intr/vector_dispatch.h>` 及第 44–48 行的 `x86_handle_registered_irq` 单行透传定义。
  5. **修改** `kernel/arch/x86_64/intr/apic/ipi.c:34`：更新注释中对 `vector_dispatch` 路径与入口的引用。
  6. **修改** `kernel/include/arch/irq.h:90`：更新注释明确 `intr_handler_table[256]` / `intr_handler_param[256]` 为 x86_64 专用向量表（定义于 `kernel/arch/x86_64/intr/vector_dispatch.c`）。
  7. **修改** `hosttests/mk/intr.mk`（lines 556, 601, 674）：将 `intr/vector_dispatch.c` 更新为 `arch/x86_64/intr/vector_dispatch.c`。
  8. **修改** `hosttests/cases/test_boot_irq_registration.c:33`：移除 `#include <intr/vector_dispatch.h>`。
  9. **修改** `hosttests/cases/test_intr_irq_x86.c`：删除第 41 行 `#include <intr/vector_dispatch.h>`（第 7 行已包含 `<arch/x86_64/intr_dispatch.h>`），将 lines 312, 318, 319 的 `intr_dispatch_registered_vector` 调用替换为 `x86_handle_registered_irq`。
- **验证步骤**：
  - `git grep -n "vector_dispatch\|intr_dispatch_registered_vector" kernel/ hosttests/` 确认无遗留旧路径或旧符号；
  - 运行宿主测试：
    `TMPDIR=/tmp make -C hosttests OS01_PROFILE_FILE=$PWD/mk/profiles/x86_64-clang.mk PROFILE=x86_64-clang run-selected HOST_TEST_BINARIES="test_intr_dispatch test_intr_backend_x86 test_intr_backend_aarch64 test_intr_irq_x86 test_boot_irq_registration test_boot_tick_handoff test_boot_irq_context test_x86_ipi_ready_publish test_x86_madt_parse"`
- **提交信息**：`intr(x86_64): sink vector_dispatch to x86_64 and flatten x86_handle_registered_irq`

---

## Task 2：移除 `kernel/intr/arch_irq_hooks.c` 危险 weak 弱桩

- **目标**：将 `arch_irq_select_controller` 和 `arch_irq_dispatch` 转为强制链接期契约，仅保留 4 个恒等映射/默认路由 weak 辅助函数。
- **修改清单**：
  1. **修改** `kernel/intr/arch_irq_hooks.c`：
     - 移除 `#include <arch/cpu.h>` 与 `#include <log/log.h>`（仅保留 `<arch/irq.h>` 与 `<errno.h>`）；
     - 删除 `__attribute__((weak)) hw_int_controller_t *arch_irq_select_controller(uint32_t gsi)` 与 `__attribute__((weak)) void arch_irq_dispatch(pt_regs_t *regs, uint64_t hwirq)`；
     - 保留其余 4 个 weak 默认：`arch_irq_gsi_to_vector`、`arch_irq_vector_to_gsi`、`arch_irq_isa_to_gsi`、`arch_irq_route_prepare`；
     - 更新文件头注释，明确 2 个强制强契约 vs 4 个可选弱默认。
  2. **修改** `kernel/include/arch/irq.h:12-56`：更新注释，明确 `arch_irq_select_controller` 与 `arch_irq_dispatch` 为架构必须提供的强定义（无 weak 默认），其余 4 个有 weak 恒等/默认实现。
- **验证步骤**：
  - 编译 `kernel/intr/arch_irq_hooks.c` 并用 `llvm-nm` 确认仅存在 4 个 `W` 符号，无 `arch_irq_select_controller` 与 `arch_irq_dispatch`；
  - 运行宿主测试：
    `TMPDIR=/tmp make -C hosttests OS01_PROFILE_FILE=$PWD/mk/profiles/x86_64-clang.mk PROFILE=x86_64-clang run-selected HOST_TEST_BINARIES="test_irq_capacity test_intr_irq_x86 test_boot_irq_registration"`
- **提交信息**：`intr: remove dangerous weak stubs for arch_irq_select_controller and arch_irq_dispatch`

---

## Task 3：修复 `qemutests/intr_dispatch_audit.py` 的 3 处 aarch64 审计漂移

- **目标**：消除 `test-aarch64-audit` 中关于 `do_futex_wait`、`do_futex_wake` 和 `arch_context_run_deferred_work` 的 3 处既有漂移，并同步单元测试。
- **修改清单**：
  1. **修改** `kernel/syscall/sys_mm.c:20`：更新过时注释，准确描述 `OS01_SYSCALL_A64_SUBSET` 覆盖 5 个 VM 系统调用（`SYS_brk`/`mmap`/`mprotect`/`munmap`/`msync`）及 `SYS_futex`。
  2. **修改** `qemutests/intr_dispatch_audit.py`：
     - 删除 `_A64_VM_FORBIDDEN_STRONG`（line 1883）及 `1897-1907` 整段过时 futex 禁用检查；
     - 清理 `1844` 与 `2099` 处关于 `SYS_futex` 被排除的过时注释；
     - 在 `_audit_aarch64_context_facade`（L2124，主体 `2127-2154`）中将 `"arch_context_run_deferred_work"` 并入 `_check_unique_global_text` 循环（`2127-2132`）和 `got_strong` 强边检查（`2147`），删除 `2134-2142` 与 `2150-2153` 的弱符号专用逻辑，使双架构审计完全对称。
  3. **修改** `qemutests/test_intr_dispatch_audit.py`：
     - 更新 `1489` 注释、`1497` 测试夹具（验证 aarch64 镜像包含强定义 `do_futex_wait`/`do_futex_wake` 通过审计）与 `1557`（移除 `"anonymous-VM: no futex definition"` 期望）；
     - 更新 `447, 524, 2059, 2071` 等 `arch_context_run_deferred_work` 夹具与断言（正例使用 `T`，并确认负例断言 aarch64 若退化为弱符号 `W` 会被审计拒绝）。
- **验证步骤**：
  - 运行 `TMPDIR=/tmp python3 -m unittest qemutests.test_intr_dispatch_audit -v`，确认全部用例 0 failed / 0 errors。
- **提交信息**：`audit(aarch64): align intr_dispatch_audit with futex and strong deferred_work`

---

## Task 4：新增合规链接期契约测试 `qemutests/test_arch_irq_link_contract.py` 并更新测试目录

- **目标**：以零源码文本扫描的合规方式自动化验证 ABS-D2 验收标准 1 与 2，并通过全部目录与断言策略门禁。
- **修改清单**：
  1. **新建** `qemutests/test_arch_irq_link_contract.py`：
     - 声明与规格书一致的目录元数据：
       `TEST_MANIFEST = {"id": "arch-irq-link-contract", "layer": "harness", "subsystem": "intr", "timing": "strict", "tier": "pr", "scenarios": []}`；
     - **严禁**读取或扫描 `kernel/**` 源码文本；
     - 统一编译参数：`-DOS01_HOST_TEST -Ikernel/include -Ilibc/include -Ihosttests/include`（保证 `kernel/intr/irq.c` 通过 `<memory/slab.h>` 引入 `<list.h>` 顺利编译）；
     - 实现 4 个测试方法：
       1. `test_neutral_intr_has_no_x86_vector_table`：路径断言 `kernel/intr/vector_dispatch.c` 与 `kernel/include/intr/vector_dispatch.h` 不存在且 `kernel/arch/x86_64/intr/vector_dispatch.c` 存在；编译 `kernel/intr/*.c` 并用 `llvm-nm` 断言无 `intr_handler_table`/`intr_handler_param`/`intr_dispatch_registered_vector`；编译 `kernel/arch/x86_64/intr/vector_dispatch.c` 并用 `llvm-nm` 断言产出 `T x86_handle_registered_irq` 以及 `intr_handler_table`/`intr_handler_param`。
       2. `test_arch_irq_hooks_symbol_contract`：编译 `kernel/intr/arch_irq_hooks.c` 并用 `llvm-nm` 断言不含 `arch_irq_select_controller` 和 `arch_irq_dispatch`，且 4 个保留默认钩子均为 `W`。
       3. `test_missing_select_controller_fails_link_and_strong_backend_succeeds`：编译 `kernel/intr/irq.c` + `kernel/intr/arch_irq_hooks.c` + 最小运行时桩（提供 `kmalloc`/`kfree`/`arch_irq_install`/`softirq_init` 与 `main` 调用 `register_irq`；`memset`/`strlen`/`strncpy` 由宿主 libc 提供），使用 `clang -fuse-ld=lld` 链接：省略 `arch_irq_select_controller` 时断言返回非零且 stderr 含 `undefined symbol: arch_irq_select_controller`；补齐强定义后断言返回 `0`。
       4. `test_missing_arch_irq_dispatch_fails_link_and_strong_backend_succeeds`：编译调用 `arch_irq_dispatch` 的最小桩 + `kernel/intr/arch_irq_hooks.c`，使用 `clang -fuse-ld=lld` 链接：省略 `arch_irq_dispatch` 时断言返回非零且 stderr 含 `undefined symbol: arch_irq_dispatch`；补齐强定义后断言返回 `0`。
  2. **运行目录生成器**：执行 `TMPDIR=/tmp make regen-test-catalog`，同步更新生成的目录文件（`config/test-catalog.json`、`mk/generated/test-harness-modules.mk`、`config/test-ci-schedule.json` 等）。
- **验证步骤**：
  - `TMPDIR=/tmp python3 -m unittest qemutests.test_arch_irq_link_contract -v`
  - `TMPDIR=/tmp make check-test-catalog check-scenarios test-assertion-policy`
- **提交信息**：`test(intr): add link-time contract verification for arch_irq hooks and vector_dispatch`

---

## Task 5：同步文档与路线图

- **目标**：确保架构文档、目录结构文档、中断文档和路线图与代码变更完全一致。
- **修改清单**：
  1. `docs/arch.md:103-104`：更新 `arch_irq_hooks.c` 强/弱契约说明（`arch_irq_select_controller` 与 `arch_irq_dispatch` 为强制强契约，仅 4 个映射/准备钩子保留 weak 默认）以及 `vector_dispatch` 归属（下沉至 `kernel/arch/x86_64/intr/vector_dispatch.c`）。
  2. `docs/structure.md:23,160`：更新 `kernel/intr/vector_dispatch.c` / `vector_dispatch.h` 旧路径描述。
  3. `docs/interrupt/interrupt.md`：在 `## 代码结构`（L183-189）按需补充 `kernel/arch/x86_64/intr/vector_dispatch.c` 与 `arch_irq_hooks.c` 强契约说明。
  4. `docs/roadmap.md`：更新 `ABS-D2` 条目状态与验收结果记录（如实注明离线沙箱未含第三方 submodules，完整 `kernel.elf` 与 QEMU 回归待在含 submodules 环境补跑）。
- **验证步骤**：
  - `git grep -n "intr/vector_dispatch" docs/` 确认非历史归档文档（`docs/superpowers/` 以外）中已无过时路径。
- **提交信息**：`docs(intr): update interrupt docs and roadmap for ABS-D2`

---

## Task 6：全量回归验证、双架构单 TU 交叉编译与独立分支评审

- **验证清单**：
  1. 运行全部 10 个中断相关宿主测试：
     `TMPDIR=/tmp make -C hosttests OS01_PROFILE_FILE=$PWD/mk/profiles/x86_64-clang.mk PROFILE=x86_64-clang run-selected HOST_TEST_BINARIES="test_intr_dispatch test_intr_backend_x86 test_intr_backend_aarch64 test_intr_irq_x86 test_irq_capacity test_boot_irq_registration test_boot_tick_handoff test_boot_irq_context test_x86_ipi_ready_publish test_x86_madt_parse"`
  2. 运行 Python 单元测试与门禁：`qemutests.test_intr_dispatch_audit`、`qemutests.test_arch_irq_link_contract`、`make check-test-catalog check-scenarios test-assertion-policy`；
  3. 使用内核交叉编译参数（`clang --target=x86_64-none-elf` 与 `clang --target=aarch64-none-elf`）编译全部改动过的内核 `.c` 文件（`kernel/intr/arch_irq_hooks.c`、`kernel/intr/irq.c`、`kernel/intr/dispatch.c`、`kernel/arch/x86_64/intr/vector_dispatch.c`、`kernel/arch/x86_64/intr/irq_entry.c`、`kernel/arch/x86_64/intr/dispatch.c`、`kernel/syscall/sys_mm.c`），验证双架构零错误、零警告；
  4. 派遣独立子代理评审整个分支差异（`git diff master..HEAD`）与提交历史，修复所有合理发现；
  5. 导出 `git format-patch master..HEAD` 补丁包与 `APPLY.md` 至交付目录并呈现给用户。
