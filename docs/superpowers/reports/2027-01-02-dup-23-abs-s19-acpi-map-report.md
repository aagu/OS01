# DUP-23 + ABS-S19 实施报告：ACPI 跨架构收敛（IOVA 映射编排 + I/O 端口门面）

> 分支 `feat/dup-23-abs-s19`（worktree `.worktrees/dup-23-abs-s19`），基线 `2f756c0df`（master），代码提交 `7d4485a1`。

## 结果

### DUP-23：双架构 `arch_acpi_map/unmap` 编排上提

新增一份架构中立的映射编排，双架构 `acpi_arch.c` 只保留单页回调：

| 文件 | 行数 | 内容 |
|---|---|---|
| `kernel/acpi/acpi_map.c` | 89 | `acpi_map_range()` / `acpi_unmap_range()`：`acpi_iova_align_range` → 延迟窗口初始化 → `acpi_iova_alloc_pages` → 逐页映射 + 失败回滚循环 → `acpi_iova_free_pages`，此前在双架构逐行重复 |
| `kernel/include/acpi/acpi_map.h` | 53 | `acpi_map_ops_t` 契约：`iova_base`、一次性 `arch_init`（x86 页表锁初始化）、按范围 `pte_flags_for_range`（x86 恒 UC / aarch64 Normal-vs-Device 判定）、单页 `map_page` / `unmap_page`、可选 `post_unmap_sync`（x86 `tlb_shootdown`；aarch64 由 `arch_vmm_unmap_4k` 自带广播，置 NULL） |
| `kernel/arch/x86_64/acpi/acpi_arch.c` | 321→300 | 删除 `arch_acpi_map/unmap` 内的编排（align/ensure-init/alloc/回滚/free/shootdown 编排移入中立层）与 `x86_acpi_ensure_iova_init`；保留手写 4K walker 作为 `map_page`/`unmap_page` 回调——`arch_vmm_map_4k_new()` 语义 API 是 aarch64 专属（x86 无此接口），roadmap「评估复用统一 4K 页表映射接口」的结论是不复用 |
| `kernel/arch/aarch64/acpi/acpi_arch.c` | 199→136 | 删除同一段编排与 `a64_acpi_ensure_iova_init`；`arch_vmm_map_4k_new` / `arch_vmm_unmap_4k` 包装成单页回调；`a64_phys_is_normal_memory` 收敛为 `pte_flags_for_range` 回调 |

`kernel/Makefile` 的 `OS01_HAS_AML` 源组加入 `acpi/acpi_map.c`。`kernel_map` 空指针前置检查保留在双架构 `arch_acpi_map/unmap` 包装内（属架构全局，中立层不感知）；`arch_acpi_map/unmap` 门面签名不变，`uacpi_osal.c` 调用点零改动。

### ABS-S19：I/O 端口门面单一入口

- `arch_acpi_io_{read,write}{8,16,32}()` 6 个按位宽强制架构符号 → `arch_acpi_io_read(port, width, *out)` / `arch_acpi_io_write(port, width, value)`（width ∈ 1/2/4 字节）单一入口，声明在 `acpi_core.h`。
- weak `-ENOTSUP` 默认实现放 `kernel/acpi/uacpi_osal.c` SystemIO 段（full-mode 块内；barebones 构建不含 SystemIO，不受影响）；`x86_64/acpi/acpi_arch.c` 提供强符号（`inb/inw/ind` / `outb/outw/outd` 宽度分发），aarch64 零桩——删除 41 行 `-ENOTSUP` 空桩。
- OSL 侧 6 个 `uacpi_kernel_io_{read,write}{8,16,32}` 收敛为经 `osal_io_read/write` 宽度分发到统一入口，`uacpi_kernel_io_*` uACPI API 面不变。

符号解析实测：x86_64 最终 `kernel.elf` 中 `arch_acpi_io_read/write` 为 `T`（强覆盖生效）；aarch64 最终 `kernel.elf` 中为 `W`（weak 默认保留，无架构符号）。内核构建未开 LTO（weak 同 TU 直调无内联风险，且 LLVM 对 weak 定义保持间接调用）。

## 验证（全绿）

| 门禁 | 命令 | 结果 |
|---|---|---|
| x86_64 内核 | `make kernel` | rc=0；`acpi/acpi_map.o` + `arch/x86_64/acpi/acpi_arch.o`；ELF `T arch_acpi_io_*` |
| aarch64 内核 | `make PROFILE=aarch64-clang kernel` | rc=0；ELF `W arch_acpi_io_*`（默认兜底） |
| 宿主测试 | `make test-host` | rc=0；265 PASS / 0 fail，含 `test_uacpi_barebones`、`test_uacpi_aml_eval`、`test_uacpi_osal_sync`、`test_acpi_thermal_fan`（温控）、`test_aarch64_acpi_handoff` |
| 静态审计 | `make test-static` | rc=0；19/19 PASS（user-canary 首跑红为 fresh worktree 缺 compat 镜像清单的环境缺口，`make IMAGE_SET=compat image` 后复跑绿，与代码无关） |
| x86 QEMU ACPI E2E | `python3 qemutests/x86_64_acpi_e2e.py --image build/x86_64-clang/image/disk.img --firmware build/x86_64-clang/firmware/OVMF.fd --poweroff --timeout 120` | PASS（q35 SMP=2：namespace init、_PRT、power button、GPE finalization 全命中，干净 `_S5` 退出） |
| aarch64 QEMU ACPI E2E | `python3 qemutests/aarch64_acpi_e2e.py --image build/aarch64-clang/image/disk.img --firmware build/aarch64-clang/firmware/QEMU_EFI.fd --poweroff` | PASS（virt,acpi=on gic-version=3 SMP=2：UEFI aml=1、HW_REDUCED_ACPI namespace、_PRT、_CRS 全部验证通过） |
| 断言策略 | `python3 qemutests/assertion_policy_audit.py` | PASS |

> fresh worktree 环境配方：uacpi 子模块按 gitdir 复制 + gitfile + config `worktree=` 绝对路径 sed + `reset --hard` 物化；`make lib` 先行；doomgeneric 等包物化结果从主仓 `pkg/{packages,stamps}` 成对复制；OVMF/QEMU_EFI 固件从主仓复制。
