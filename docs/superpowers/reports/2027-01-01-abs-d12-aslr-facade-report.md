# ABS-D12 实施报告：删除双架构 ASLR 透传壳

> 分支 `feat/abs-d12-aslr-facade`（worktree `.worktrees/abs-d12-aslr-facade`），基线 `66d331c9c`。

## 结果

- `kernel/memory/aslr.c` 新增中立 `aslr_get_interp_bias()`，基于 `ARCH_USER_INTERP_BIAS_BASE/BITS` 调用 `aslr_get_bias_window()`，并补充解释器偏置窗口 `_Static_assert`。
- `kernel/include/arch/user_layout.h` 为 x86_64 / aarch64 增加 `ARCH_USER_INTERP_BIAS_{BASE,BITS,END}` 映射。
- 删除 `kernel/include/arch/x86_64/aslr.h`、`kernel/include/arch/aarch64/aslr.h` 与 12 个透传函数（双架构各 6 个 `*_aslr_{derive,init}_{mmap,stack}_base` / `*_aslr_get_{pie,interp}_bias`）。
- 双架构 `kernel/arch/*/memory/aslr.c` 仅保留布局 `_Static_assert` 契约校验。
- 调用点直接收敛至 `<memory/aslr.h>`：x86_64 `sched/exec.c`、`fs/elf.c`；aarch64 `memory/user_image.c`、`fs/user_elf.c`；`kernel/selftest/test_aslr_mmap.c`。
- 宿主测试与审计同步：`test_aarch64_aslr` / `test_x86_aslr_mmap` / `test_x86_aslr_exec` / `test_user_vm_stack_suite` / `test_elf_load_4k` 改用中立接口，`test_x86_aslr_mmap` 新增 `test_interp_bias_window`；`qemutests/mm_header_boundary.py` 移除已删除私有头/符号条目；刷新 `config/test-catalog.json`；更新 `docs/memory/cow-mmap.md`。

## 验证（全绿）

| 门禁 | 命令 | 结果 |
|---|---|---|
| ASLR/相关宿主套件 | `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_aslr test_x86_aslr_mmap test_x86_aslr_exec test_elf_load_4k test_user_vm_stack_suite test_boot_services_spawn test_boot_services_vfs"` | 7/7 PASS |
| 双架构内核 | `make PROFILE=x86_64-clang kernel` / `make PROFILE=aarch64-clang kernel` | rc=0；`llvm-nm` 仅见中立 `aslr_*`（含 `aslr_get_interp_bias`），无 `x86_aslr_*`/`aarch64_aslr_*` |
| x86 QEMU 内核自测 | `make PROFILE=x86_64-clang KERNEL_SELFTEST=1 test-kernel-selftest` | PASS（`[TEST] PASS aslr_mmap`） |
| x86 QEMU syscall E2E | `make PROFILE=x86_64-clang OS01_SYSTEST=1 test-syscall` | PASS，193/193 |
| aarch64 QEMU systest | `make PROFILE=aarch64-clang test-aarch64 MODE=systest` | PASS，total=172 passed=171 failed=0 skipped=1 |
| mm 头边界审计（双架构） | `make PROFILE=x86_64-clang test-static CASE=mm-header-boundary` / `make PROFILE=aarch64-clang test-static CASE=mm-header-boundary` | 均 PASS |
| 目录/场景/断言策略 | `make check-test-catalog`、`make check-scenarios`、`python3 qemutests/assertion_policy_audit.py` | PASS |
