# Dragon Q8B ACPI MCFG (PCIe ECAM 枚举) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal** 在 Radxa Dragon Q8B（Qualcomm SC8280XP，UEFI + ACPI 启动）上打通 ACPI `MCFG` → 共享解析器 → `aarch64_pcie_topology` → 现有 ECAM 映射与 `/dev/pci` 发布的端到端闭环，使用户态 `lspci`（含 `-n`、`-x`、`-v`）在 Q8B 真机上正常列出 PCIe 设备并以退出码 `0` 退出。

**Architecture** 保持 `struct boot_context`（248 字节 v5）ABI 零修改。在 UEFI 侧将 `acpi_early.c` 精简 XSDT 打包上限由 3 扩为 4 以可选透传首个合法 `MCFG` 表，并补齐 `boot/uefi/Makefile` 与 `mk/components/uefi.mk` 的 ACPI 增量构建依赖；在共享解析层新增 `parse_mcfg()` 按 PCI Firmware Spec §4.1.2 校验 Bus-0 基址、有效窗口溢出与重复 `segment` 去重；在内核 `dtb_init()` → `acpi_init_platform()` 将 `acpi->mcfg[]` 换算为 `bus_start` 起始物理基址并写入 `s_pcie_topology`，直接复用 `aarch64_pcie_prepare()`、`pci_enumerate()` 与 `pci_devfs_register_all()`。

**Tech Stack** AArch64 UEFI（`posix-uefi` LLP64）、ACPI 2.0 `XSDT`/`MCFG`（PCI Firmware Spec §4.1.2）、OS01 共享 ACPI 解析器与 AArch64 PCIe ECAM 后端、宿主 C 单元测试（`test_aarch64_topology_parse` / `test_aarch64_pcie_ecam`）、静态审计（`test-static`）、QEMU AArch64 PCIe 回归（`test-aarch64-pcie`）。

**Spec** [2026-12-05-dragon-q8b-acpi-mcfg-design.md](../specs/2026-12-05-dragon-q8b-acpi-mcfg-design.md)

## 全局约束

- **ABI 冻结**：`shared/include/core/bootinfo.h` 中的 `struct boot_context`（v3/200B、v4/240B、v5/248B）保持零修改。
- **`posix-uefi` LLP64 兼容**：`shared/include/arch/aarch64/acpi.h` 与 `shared/src/acpi_parse.c` 同时被 UEFI（`aarch64-pc-win32-coff`）与内核编译，禁止使用 `UINT16_C` 宏，禁止使用 `uintptr_t` 做 64 位地址运算，统一使用显式固定宽度整数类型（`uint16_t`、`uint32_t`、`uint64_t`）。
- **内核栈帧预算**：内核 `acpi_init_platform()` 维持堆分配 `struct aarch64_acpi_info`，不得在内核栈上分配该结构体，必须通过 `make PROFILE=aarch64-clang test-static` 的 512 B 栈帧审计。
- **单 domain 单连续区间约束**：`kernel/arch/aarch64/bus/pci.c` 的 `find_ready_root(domain)` 按 `domain` 匹配首个 root，解析层对重复 `segment` 采用“首个合法条目胜出、跳过后续重复项”策略。
- **无 `_CRS` 窗口时的预期行为**：本期不解析 ACPI `_CRS` 与 `_PRT`，`range_count == 0` 导致 `core.c` 对含非零 BAR 的 Type 0 设备打印 `BARx translate failed` 告警并置 `DEV_FAILED` / `enum_error = true`（从而安全阻止驱动绑定），同时 `/dev/pci/<BDF>/` 全部 7 个属性节点仍正常发布供 `lspci` 读取。
- **独立构建目录与命令规范**：多板构建时为 `qemu-virt`、`rpi5`、`dragon-q8b` 使用独立绝对 `AARCH64_BUILD_ROOT`（路径不得含 `=` 字符）；根 Makefile 的 UEFI 产物目标路径为 `$(AARCH64_BUILD_ROOT)/artifacts/uefi/BOOTAA64.EFI`（默认 `BUILD_DIR` 下为 `build/aarch64-clang/artifacts/uefi/BOOTAA64.EFI`）。所有宿主与构建命令在仓库根目录执行，必要时传入 `TMPDIR=/tmp`。

## 重点反例

| 反例 | 可观察结果 | 用例归属 |
| --- | --- | --- |
| `bus_start > 0` 的 MCFG 条目（`base_addr` 为 Bus 0 基址） | 校验 `base_addr + (bus_start << 20)` 与 `eff_base + active_size` 两条溢出路径；`s_pcie_topology.roots[].reg_cpu_base == base_addr + ((uint64_t)bus_start << 20)` | 第 2、4 项 |
| `MCFG` 存在两条同 `segment` 条目 | 保留首个合法条目，跳过后续同 `segment` 条目，不产生重复 root 或幽灵 `DEV_FAILED` | 第 2、4 项 |
| 固件 XSDT 仅含截断 `MCFG`（`tl < 44`）或含多张 `MCFG` 表 | 仅截断表时返回 `0` 且 `mcfg_count == 0`；多张表时 `acpi_early.c` 与 `acpi_parse.c` 均仅消费首个 `tl >= 44u` 的 `MCFG` 表 | 第 2、3 项 |
| `MCFG` 尾部存在非 16 字节对齐残留（如 `len = 44 + 16 + 8`） | 仅解析完整 16 字节条目，忽略尾部 8 字节，无越界读 | 第 2 项 |
| `aarch64_acpi_measure_handoff()` 汇总字节数超过 `UINT32_MAX - 4095u` | 页数向上取整前拦截溢出并返回 `-1` | 第 3 项 |
| 无 `MCFG` 表且此前 `s_pcie_topology` 存有旧值 | `acpi_init_platform()` 以 `volatile` 清零 `s_pcie_topology`，`root_count == 0`、`v2m.valid == false` | 第 4 项 |
| 合法条目超过 `AARCH64_PCIE_MAX_ROOTS`（4）或 `AARCH64_ACPI_MAX_MCFG_ALLOCS`（8） | 解析器在 8 处静默截断，内核在 4 处 `kputs` 提示并截断，不触发 panic | 第 2、4 项 |
| 仅修改 `shared/include/arch/aarch64/acpi.h` 或 `acpi_early.c` | `.aarch64_layout_cfg` / `$(UEFI_RUNTIME_STAMP)` 失效并重编 `BOOTAA64.EFI`，无结构体布局错配 | 第 1、5 项 |

## Task 1 . 修复 AArch64 UEFI 与宿主测试的 ACPI 构建依赖

**文件** 修改 `boot/uefi/Makefile`、`mk/components/uefi.mk`、`hosttests/mk/drivers.mk`。

**接口** 无运行期 ABI 变化；更新构建依赖变量：
- `boot/uefi/Makefile`：AArch64 分支 `UEFI_LAYOUT_HEADERS` 追加 `$(ROOT)/shared/include/arch/aarch64/acpi.h`；
- `mk/components/uefi.mk`：AArch64 分支 `UEFI_BOOT_SRCS` 追加 `boot/uefi/arch/aarch64/acpi_early.c` 与 `shared/src/acpi_parse.c`，`UEFI_BOOT_INPUTS` 追加 `shared/include/arch/aarch64/acpi.h`；
- `hosttests/mk/drivers.mk`：`a64_topo_acpi_parse.o`、`a64_topo_acpi_early.o`、`a64_topo_dtb.o` 的显式先决条件补齐 `$(TESTS_DIR)/shared/include/arch/aarch64/acpi.h`，`a64_topo_acpi_early.o` 同步补齐 `$(TESTS_DIR)/boot/uefi/arch/aarch64/loader.h`，`a64_topo_dtb.o` 同步补齐 `$(TESTS_DIR)/kernel/include/arch/aarch64/pcie.h`（注：`test_aarch64_topology_parse.o` 由全局 `-MMD -MP` 与 `hosttests/mk/depfiles.mk` 自动追踪头文件，无需修改生成文件 `mk/generated/test-link-rules.mk`）。

- [ ] **确认基线缺口。** 检查 `boot/uefi/Makefile` 第 54–59 行与 `mk/components/uefi.mk` 第 83–103 行，确认当前缺少上述 3 处 ACPI 路径；执行一次基线构建并记录产物时间戳：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b \
    AARCH64_BUILD_ROOT=/tmp/os01-mcfg-dragon-q8b \
    /tmp/os01-mcfg-dragon-q8b/artifacts/uefi/BOOTAA64.EFI
  ```
- [ ] **更新依赖列表。** 按上述接口修改 `boot/uefi/Makefile`、`mk/components/uefi.mk` 与 `hosttests/mk/drivers.mk`，保持 x86_64 分支不变。
- [ ] **验证增量构建敏感性并提交。**
  1. 对 `shared/include/arch/aarch64/acpi.h` 做临时注释修改（改变 `sha256sum`），重跑上述 `/tmp/os01-mcfg-dragon-q8b/artifacts/uefi/BOOTAA64.EFI` 构建，确认 `.aarch64_layout_cfg` 刷新、旧 `.o` 被清理且 `BOOTAA64.EFI` 重新生成；恢复临时注释。
  2. 对 `boot/uefi/arch/aarch64/acpi_early.c` 做临时注释修改，重跑同一目标，确认 `$(UEFI_RUNTIME_STAMP)` 与 `$(UEFI_EFI_ARTIFACT)` 均重新触发；恢复临时注释。
  3. 运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_topology_parse'` 与 `make PROFILE=x86_64-clang check-test-catalog` 确认基线全绿，单独提交构建依赖修复。

## Task 2 . 扩展共享 ACPI 头文件与 `parse_mcfg()` 解析器

**文件** 修改 `shared/include/arch/aarch64/acpi.h`、`shared/src/acpi_parse.c`、`hosttests/cases/test_aarch64_topology_parse.c`。

**接口**
- `shared/include/arch/aarch64/acpi.h` 新增：
  - `#define AARCH64_ACPI_MAX_MCFG_ALLOCS 8u`
  - `struct aarch64_acpi_mcfg_alloc { uint64_t base_addr; uint16_t segment; uint8_t bus_start; uint8_t bus_end; };`（注释明确 `base_addr` 为 PCI Firmware Spec §4.1.2 的 Bus-0 ECAM 基准物理地址）
  - `struct aarch64_acpi_info` 追加 `uint32_t mcfg_count;` 与 `struct aarch64_acpi_mcfg_alloc mcfg[AARCH64_ACPI_MAX_MCFG_ALLOCS];`
- `shared/src/acpi_parse.c` 新增静态函数 `acpi_rd16(const uint8_t *p)` 与 `parse_mcfg(const uint8_t *t, uint32_t len, struct aarch64_acpi_info *out)`；在 `aarch64_acpi_parse()` 的 XSDT 循环中维护 `bool seen_mcfg = false;`，仅对首个 `acpi_sig_eq(t, "MCFG") && tl >= 44u` 表调用 `parse_mcfg()`。

- [ ] **编写失败的宿主单元测试。** 在 `hosttests/cases/test_aarch64_topology_parse.c` 中扩展 `struct acpi_fixture`：将 `xsdt` 扩充至 `uint8_t xsdt[128]`（可容纳 ≥ 8 个 64 位表指针，覆盖 SPCR + MADT + GTDT + 最多 3 张 `MCFG` 共 6 个指针即 84 字节），并新增 `uint8_t mcfg[3][256]`（单张表可容纳 10+ 条 16 字节条目，且支持同夹具内构造多张独立 `MCFG` 表）以及 `wr16()` / `build_acpi_fixture_mcfg()` 辅助函数，新增测试用例：
  - `test_acpi_parse_mcfg_basic_and_bus_start_nonzero`：单条及多 segment（含 `bus_start = 4, bus_end = 15`）解析，断言 `mcfg_count`、`base_addr`、`segment`、`bus_start`、`bus_end` 精确匹配；
  - `test_acpi_parse_mcfg_validation_and_limits`：
    1. **仅存在短表头 `MCFG`（`len = 40`）**：断言 `aarch64_acpi_parse()` 返回 `0` 且 `mcfg_count == 0`（不阻断启动）；
    2. **非 16B 对齐尾部截断（`len = 44 + 16 + 8`）**：仅解析首个完整条目，忽略尾部 8 字节；
    3. **非法条目过滤**：`base_addr == 0`、非 4 KiB 对齐（`0x40000100`）、倒置 `bus_start > bus_end`；
    4. **三条独立溢出路径**：
       - `base_addr + (bus_start << 20)` 溢出：`base_addr = UINT64_MAX - 0xFFFULL`、`bus_start = 1`、`bus_end = 1`；
       - `bus_start == 0` 下 `eff_base + active_size` 溢出：`base_addr = 0xFFFFFFFFFF000000ULL`、`bus_start = 0`、`bus_end = 31`；
       - `bus_start > 0` 下 `base_addr + bus_start_off` 不溢出但 `eff_base + active_size` 溢出：`base_addr = 0xFFFFFFFFFE000000ULL`、`bus_start = 1`、`bus_end = 32`；
    5. **重复 `segment` 去重**：保留同 segment 的首个合法条目，跳过后续重复项；
    6. **多张 `MCFG` 表**：XSDT 依次挂接 `mcfg[0]`（`tl = 40` 短表头）、`mcfg[1]`（合法）、`mcfg[2]`（合法），断言跳过 `mcfg[0]`、采用 `mcfg[1]`、忽略 `mcfg[2]`；
    7. **容量上限截断**：10 条合法不同 segment 条目截断至 `AARCH64_ACPI_MAX_MCFG_ALLOCS`（8）且解析返回 `0`。
- [ ] **验证红灯。** 运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_topology_parse'`，确认因缺少 `mcfg_count` / `AARCH64_ACPI_MAX_MCFG_ALLOCS` 导致编译失败或断言失败。
- [ ] **实现共享解析逻辑。**
  - 更新 `shared/include/arch/aarch64/acpi.h` 结构体与头部注释（同时更新 `aarch64_acpi_parse()` 注释涵盖可选 `MCFG`）。
  - 在 `shared/src/acpi_parse.c` 实现 `acpi_rd16()` 与 `parse_mcfg()`：
    1. `if (len < 44u) return;`
    2. `for (uint32_t off = 44u; off + 16u <= len; off += 16u)` 逐条读取 `base_addr`（`+0`）、`segment`（`+8`）、`bus_start`（`+10`）、`bus_end`（`+11`）；
    3. 依次校验 `base_addr == 0u`、`(base_addr & 0xFFFULL) != 0ULL`、`bus_start > bus_end`、`base_addr > UINT64_MAX - bus_start_off`（`bus_start_off = (uint64_t)bus_start << 20`）、`eff_base > UINT64_MAX - active_size`（`eff_base = base_addr + bus_start_off`，`active_size = ((uint64_t)(bus_end - bus_start) + 1ULL) << 20`）；
    4. 遍历 `out->mcfg[0 .. out->mcfg_count - 1]` 检查重复 `segment`，若已存在则跳过；
    5. 若 `out->mcfg_count >= AARCH64_ACPI_MAX_MCFG_ALLOCS` 则 `break;`；否则写入并递增 `out->mcfg_count`。
  - 在 `aarch64_acpi_parse()` 的 XSDT 循环中增加 `else if (!seen_mcfg && acpi_sig_eq(t, "MCFG") && tl >= 44u)` 分支，调用 `parse_mcfg(t, tl, out)` 并置 `seen_mcfg = true`。
- [ ] **验证绿灯并提交。** 重跑 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_topology_parse'` 确认全绿；提交共享解析器与测试变更。

## Task 3 . 扩展 UEFI ACPI handoff 打包层支持可选 `MCFG`

**文件** 修改 `boot/uefi/arch/aarch64/acpi_early.c`、`hosttests/cases/test_aarch64_topology_parse.c`。

**接口** `aarch64_acpi_measure_handoff()` 与 `aarch64_acpi_pack_handoff()` 对外函数签名保持不变；`acpi_early.c` 内部定义 `#define ACPI_PACK_MAX_TABLES 4u`，将 `struct acpi_pack_plan` 与全部打包循环上限统一为 `ACPI_PACK_MAX_TABLES`。

- [ ] **编写失败的宿主单元测试。** 在 `hosttests/cases/test_aarch64_topology_parse.c` 新增 `test_acpi_handoff_pack_mcfg_roundtrip`：
  - 含有效 `MCFG`（单条及多 segment、含 `bus_start > 0`）的固件表经 `aarch64_acpi_measure_handoff()` → `aarch64_acpi_pack_handoff()` 后，验证打包后 XSDT 含 4 张表、RSDP/XSDT 校验和合法，再对打包后缓冲执行 `aarch64_acpi_parse()` 验证 `mcfg_count` 与所有条目完整无损；
  - 固件 XSDT 同时含 1 张 `tl = 40` 的截断 `MCFG` 与 2 张合法 `MCFG` 时，打包结果跳过截断表并仅打包首个合法 `MCFG`（打包后 XSDT 仍含 4 张表）；
  - 无 `MCFG` 时的既有测试保持 XSDT 仅含 3 张表，向后兼容；
  - `pages_out` 向上取整溢出保护：在独立测试夹具的 `GTDT` 表头写入 `tl = 0xFFFFF800u`（`parse_gtdt()` 仅读偏移 `56`/`64` 无越界，汇总后 `plan.total_bytes > UINT32_MAX - 4095u`），断言 `aarch64_acpi_measure_handoff()` 返回 `-1`。
- [ ] **验证红灯。** 运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_topology_parse'`，确认打包往返测试中 `parsed.mcfg_count == 0` 导致断言失败。
- [ ] **实现 UEFI 打包扩展。** 在 `boot/uefi/arch/aarch64/acpi_early.c` 中：
  - 定义 `#define ACPI_PACK_MAX_TABLES 4u`，修改 `struct acpi_pack_plan` 的 `tbls[ACPI_PACK_MAX_TABLES]` 与 `lens[ACPI_PACK_MAX_TABLES]`；
  - 在 `acpi_plan_handoff()` 中增加 `const uint8_t *mcfg = NULL; uint32_t mcfg_len = 0;` 及 `else if (memcmp(t, "MCFG", 4) == 0 && tl >= 44u && !mcfg) { mcfg = t; mcfg_len = tl; }`；
  - 赋值 `plan->tbls[3] = mcfg; plan->lens[3] = mcfg_len;`，将 `plan->n_tbl` 计入 `(mcfg ? 1u : 0u)`；
  - 将 `acpi_plan_handoff()` 与 `aarch64_acpi_pack_handoff()` 两处循环上限由 `3` 改为 `ACPI_PACK_MAX_TABLES`；
  - 在 `aarch64_acpi_measure_handoff()` 中增加 `if (plan.total_bytes > UINT32_MAX - 4095u) return -1;` 溢出检查。
- [ ] **验证绿灯并提交。** 重跑 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_topology_parse'`，并构建 `/tmp/os01-mcfg-dragon-q8b/artifacts/uefi/BOOTAA64.EFI`（确认无 LLP64 警告）；提交 UEFI 打包层变更。

## Task 4 . 内核 `acpi_init_platform()` 对接 `s_pcie_topology`

**文件** 修改 `kernel/arch/aarch64/platform/dtb.c`、`hosttests/cases/test_aarch64_topology_parse.c`。

**接口** 不新增外部接口；在 `kernel/arch/aarch64/platform/dtb.c` 的 `acpi_init_platform(const struct boot_context *handoff)`（`kfree(acpi)` 之前）填充静态全局 `s_pcie_topology`，供既有 `aarch64_pcie_topology_get()` 与 `aarch64_pcie_prepare()` 消费。

- [ ] **编写失败的宿主单元测试。** 在 `hosttests/cases/test_aarch64_topology_parse.c` 中：
  - 引入 `#include <arch/aarch64/pcie.h>`，并将第 65 行 stub 签名 `int aarch64_dtb_parse_pcie(const void *b, uint32_t s, void *out)` 同步修正为 `struct aarch64_pcie_topology *out` 以与头文件一致；
  - 新增 `test_acpi_platform_pcie_topology_handoff`：
    1. 用含 2 条 MCFG（其中一条 `bus_start = 2, bus_end = 5, base_addr = 0x40000000`）的打包 ACPI 调用 `dtb_init(&ctx)`，断言 `aarch64_pcie_topology_get()` 的 `root_count == 2`、`roots[i].valid == true`、`kind == AARCH64_PCIE_CTRL_ECAM_GENERIC`、`range_count == 0`、`v2m.valid == false`，且 `bus_start = 2` 条目的 `reg_cpu_base == 0x40200000`、`reg_size == (4ULL << 20)`；
    2. 用含 6 条不同 segment MCFG 的打包 ACPI 调用 `dtb_init(&ctx)`，断言截断至 `AARCH64_PCIE_MAX_ROOTS`（4）且不触发 `abort()`/`dtb_fatal()`；
    3. 紧接着用不含 `MCFG` 的打包 ACPI 再次调用 `dtb_init(&ctx)`，断言先前非空的 `s_pcie_topology` 被彻底清零（`root_count == 0`、`roots[0].valid == false`、`v2m.valid == false`）。
- [ ] **验证红灯。** 运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_topology_parse'`，确认 `root_count == 0` 导致新断言失败。
- [ ] **实现内核拓扑对接。** 在 `kernel/arch/aarch64/platform/dtb.c` 的 `acpi_init_platform()` 中（`kfree(acpi)` 之前）：
  - 使用 `volatile` 字节循环清零 `s_pcie_topology`；
  - 计算 `uint32_t mcfg_limit = acpi->mcfg_count;` 若 `mcfg_limit > AARCH64_PCIE_MAX_ROOTS`，通过 `kputs("[acpi] warn: MCFG entries truncated to max roots\n")` 输出提示并置 `mcfg_limit = AARCH64_PCIE_MAX_ROOTS`；
  - 遍历 `i = 0 .. mcfg_limit - 1`，填充 `s_pcie_topology.roots[i]`：
    - `valid = true`
    - `kind = AARCH64_PCIE_CTRL_ECAM_GENERIC`
    - `domain = acpi->mcfg[i].segment`
    - `bus_start = acpi->mcfg[i].bus_start`
    - `bus_end = acpi->mcfg[i].bus_end`
    - `reg_cpu_base = acpi->mcfg[i].base_addr + ((uint64_t)acpi->mcfg[i].bus_start << 20)`
    - `reg_size = ((uint64_t)(acpi->mcfg[i].bus_end - acpi->mcfg[i].bus_start) + 1ULL) << 20`
    - `range_count = 0u`
  - 设置 `s_pcie_topology.root_count = mcfg_limit`。
- [ ] **验证绿灯并提交。** 重跑 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_topology_parse test_aarch64_pcie_ecam test_aarch64_dtb_pcie'` 确认全绿；提交内核拓扑对接与测试变更。

## Task 5 . 全量验证、多平台构建、QEMU 回归与 Dragon Q8B 真机验收

**文件** 无生产代码修改；使用现有测试与构建目标完成闭环验收。

- [ ] **宿主全量测试与双架构静态审计。** 依次执行并确认每条命令退出码为 `0`（特别核查 AArch64 512 B 栈帧审计通过）：

  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-static
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-static
  ```

- [ ] **三平台 UEFI 与内核构建（独立构建目录）及增量依赖复核。** 分别为 `qemu-virt`、`rpi5`、`dragon-q8b` 构建内核与 `BOOTAA64.EFI`，并生成 Q8B 完整启动镜像：

  ```bash
  for p in qemu-virt rpi5 dragon-q8b; do
    TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p AARCH64_BUILD_ROOT=/tmp/os01-mcfg-$p aarch64-uefi-kernel
    TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p AARCH64_BUILD_ROOT=/tmp/os01-mcfg-$p /tmp/os01-mcfg-$p/artifacts/uefi/BOOTAA64.EFI
  done
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b AARCH64_BUILD_ROOT=/tmp/os01-mcfg-dragon-q8b aarch64-uefi
  ```

  - 在 `dragon-q8b` 构建目录复核最终增量重编：对 `shared/include/arch/aarch64/acpi.h` 做临时注释变动后重跑 `/tmp/os01-mcfg-dragon-q8b/artifacts/uefi/BOOTAA64.EFI`，确认 `.aarch64_layout_cfg` 刷新并重编 `BOOTAA64.EFI`，随后还原文件。

- [ ] **QEMU AArch64 PCIe 回归。** 确认 DTB 平台（`ecam-virt`、`ahci-virt`、`no-ecam`）零回归：

  ```bash
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt AARCH64_BUILD_ROOT=/tmp/os01-mcfg-qemu-virt test-aarch64-pcie
  ```

- [ ] **Dragon Q8B 真机冷启动验收。**
  - 将新构建的 `dragon-q8b` 镜像写入启动介质并在 Q8B 冷启动，完整保留串口日志；
  - 核查内核日志包含 `pcie: ready <N> ECAM root(s)`（`N >= 1`）与 `pci_devfs: published <M> attribute nodes for <K> PCI devices`（`K >= 1`），记录预期出现的 `BARx translate failed` 告警并确认不阻断启动；
  - 进入 `ash` 后依次运行以下命令并核对输出与退出码：

    ```sh
    lspci; echo "rc=$?"
    lspci -n; echo "rc=$?"
    lspci -x; echo "rc=$?"
    lspci -v; echo "rc=$?"
    ```

  - 确认四条命令均输出 PCIe 设备信息、不再出现 `lspci: cannot open /dev/pci`，且每条命令的退出码均为 `0`。
