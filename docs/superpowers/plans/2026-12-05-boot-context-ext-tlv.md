# `boot_context` 可扩展 TLV 架构 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal** 将 `struct boot_context` 核心头永久冻结为 216 字节（v6），将 `rp1_pci`、`q8b_usb` 等板级/设备级 handoff 信息迁入自描述的 TLV 扩展流（Boot Extension Stream），并建立双架构一致的 Pre-MMU 与 `BOOT_EXT_FLAG_REQUIRED` fail-closed 校验机制，使后续新增设备 handoff 时 `bootinfo.h`、`head.S`、`boot/uefi/main.c`、`kernel/core/main.c` 与另一架构零改动。

**Architecture** 核心头仅在偏移 `200` 处追加 16 字节的 `struct boot_ext_region { phys, size, reserved }`（不暴露 loader `capacity`）。UEFI loader 通过独立的 freestanding 状态机头 `boot/uefi/arch/aarch64/ext_alloc.h` 管理两档分配：默认复用 `boot_context` 同页尾部 `[ctx + 256, ctx + 4096)`（零额外分配），超 3840 字节自动经回调 `alloc_handoff_pages()` 扩容至独立 `EfiLoaderData` 页（≤ 16 页 / 64 KiB）并纳入 `cache_handoff.h` D-cache flush 与 MMIO 重叠检查。内核侧在 `.boot.text.early_mmu` 先校验跨度再扫描 TLV 流，随后由 `kernel/core/main.c` 统一触发双架构 `arch_boot_ext_check_required()`，并通过 `arch_boot_disk_profile_id()` 解除 `kernel/fs/boot.c` 的板级耦合。

**Tech Stack** C11 freestanding（LP64 / LLP64 共享 ABI）、x86_64 & AArch64 UEFI（`posix-uefi`）、AArch64 M0/M1 页表与 D-cache 维护、OS01 宿主 C 测试（`@os01-test`）、静态审计与 QEMU 回归。

**Spec** [`boot_context` 可扩展 TLV 架构设计](../specs/2026-12-05-boot-context-ext-tlv-design.md)

## 全局约束

- **跨边界红线**：`boot/` 不得引用 `kernel/` 头文件或源文件；共享头只放 `shared/include/`，全部使用定宽整数，严禁 `unsigned long`、`<errno.h>`、`memcpy`/`memset`。
- **汇编偏移冻结**：`struct boot_context` 偏移 `0..199` 与 `kernel/include/arch/aarch64/boot_offsets.h` 字节级保持不变，`head.S` 零改动。
- **M1 页表与 KASan 约束**：aarch64 上 `EfiLoaderData` 不保证映射到 M1 `TTBR1`，阶段 0–6 通过 TTBR0 恒等映射读取 `ext.phys` 并在 `boot-5` 前完成解析拷贝，禁止对 `ext.phys` 调用 `Phy_To_Virt()`；x86_64 上访问 `ext.phys` 前必须先校验落于早期 32 MiB 直映窗口再通过 `Phy_To_Virt()` 读取（兼容 KASan）。
- **构建与测试规范**：命令从仓库根目录执行；新增宿主测试必须标注 `@os01-test` 并在 `hosttests/mk/*.mk` 仅定义 `LINK_CFLAGS_<group>` / `LINK_GROUP_<group>`（不手写 `.o`/`.elf` 配方），运行 `make PROFILE=x86_64-clang regen-test-catalog` 一并提交生成物；aarch64 多平台构建各自使用独立绝对路径 `AARCH64_BUILD_ROOT`（不含 `=`）。内核日志一律使用日志门面。

## 重点反例

| 反例 | 可观察结果 | 用例归属 |
| --- | --- | --- |
| 无扩展启动（`HAS_EXT == 0`）但 `ext` 字段非零，或 `HAS_EXT != 0` 且 `ext.size == 0` | `boot_context_valid()` 返回 `false` | 第 3 项 |
| `ctx` 位于 `BOOT_MAP_END - 200` 或 `BOOT_BLOCK_BASE - 200`，v6 尾部越界 | `early_mmu` 在读取 `ctx->ext` 前拒绝 | 第 4 项 |
| `ext` 跨页重叠 `ctx`，或与早期 MMIO 窗口/控制台 2 MiB 块重叠 | `early_mmu` / `arch_build_memory` 拒绝 | 第 3、4 项 |
| TLV 流损坏、记录非 8B 对齐、截断、超 `MAX_RECORDS`/`MAX_SIZE` 或 `reserved != 0` | `boot_ext_validate_stream()` 拒绝，消费者不降级 | 第 1、4 项 |
| Q8B 存在重复记录、缺 `REQUIRED` 标志或流损坏 | `arch_boot_disk_profile_id()` 返回负错误码，`fs_boot_mounts()` 停机，禁止回退首盘 | 第 3、4 项 |
| x86_64 或 aarch64 遇到未知 `BOOT_EXT_FLAG_REQUIRED` 记录，或 x86_64 `ext` 越出 32 MiB 直映窗口 | `kernel_main` 在 `arch_early_init` 后于 `arch_boot_memory` 前 fail-closed 停机 | 第 4 项 |
| 扩展总长超过 3840B 触发外置页扩容，或超过 64 KiB（16 页）上限 | 前者迁至独立页、flush 覆盖且 `arch_release` 不二次释放 `ctx`；后者返回 `BOOT_EXT_ERR_NOSPC` 且 `cache_handoff` 跳过 >16 页异常值 | 第 1、2、3 项 |

---

## 1. 引入通用 TLV 扩展头与 freestanding 原语（纯增量）

**文件** 新建 `shared/include/core/boot_ext.h`、`hosttests/cases/test_boot_ext_tlv.c`；修改 `hosttests/mk/framework.mk` 与 `regen-test-catalog` 生成物。

**接口** 在 `shared/include/core/boot_ext.h` 定义：
- `struct boot_ext_region { uint64_t phys; uint32_t size; uint32_t reserved; };`（16B）
- `struct boot_ext_header { uint32_t type; uint32_t size; uint16_t rev; uint16_t flags; uint32_t reserved; };`（16B）
- 常量：`BOOT_EXT_TYPE(ns, id)`、`BOOT_EXT_NS_COMMON`（0）、`BOOT_EXT_NS_X86_64`（1）、`BOOT_EXT_NS_AARCH64`（2）、`BOOT_EXT_FLAG_REQUIRED`（`1u << 0`）、`BOOT_EXT_MAX_RECORDS`（64）、`BOOT_EXT_MAX_SIZE`（65536）、`enum boot_ext_status`（`BOOT_EXT_OK = 0`、`BOOT_EXT_ERR_INVALID = -1`、`BOOT_EXT_ERR_NOSPC = -2`、`BOOT_EXT_ERR_LIMIT = -3`）
- 内联函数：`always_inline` 的 `boot_ext_validate_stream(const void *base, uint32_t size)`、`boot_ext_next(...)`、`boot_ext_find(...)`、`boot_ext_count(...)`、`boot_ext_append_raw(...)`（全部零 libc 调用，手写字节循环拷贝并显式清零 `[payload_size, aligned_payload)` padding）。

- [ ] **写失败用例。** 在 `hosttests/cases/test_boot_ext_tlv.c` 顶部标注 `@os01-test` 元数据并声明 `link: boot-ext-tlv`，编写针对 `shared/include/core/boot_ext.h` 的纯内存单测，覆盖：
  - 空流拒绝（`size == 0` 对 `validate_stream` 返回 `false`）；
  - 单/多记录追加、8B 对齐填充且 padding 字节清零、`boot_ext_next` / `boot_ext_find`（含同类型多实例 `index = 0, 1`）与 `boot_ext_count`；
  - 畸形流拒绝：`type == 0`、`reserved != 0`、非法 `flags`、`hdr->size < 16`、非 8B 对齐、截断/尾部残留字节、`payload_size` 加法溢出、超过 `BOOT_EXT_MAX_RECORDS`（返回 `BOOT_EXT_ERR_LIMIT`）、超出 `capacity` 或 `BOOT_EXT_MAX_SIZE`（返回 `BOOT_EXT_ERR_NOSPC`）。
  在 `hosttests/mk/framework.mk` 仅定义 `LINK_CFLAGS_boot-ext-tlv := $(HOST_CFLAGS) -I$(TESTS_DIR)/shared/include` 与 `LINK_GROUP_boot-ext-tlv :=`（不手写 `.o`/`.elf` 配方），运行 `make PROFILE=x86_64-clang regen-test-catalog` 生成 `mk/generated/test-link-rules.mk` 规则。
- [ ] **验证红灯。** 运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_boot_ext_tlv'`，确认因缺少 `shared/include/core/boot_ext.h` 编译失败。
- [ ] **实现。** 创建 `shared/include/core/boot_ext.h`，加入结构体大小与字段偏移 `_Static_assert`（LP64/LLP64 一致），实现上述 freestanding 内联原语并确认无 `<errno.h>`、`memcpy`/`memset` 依赖。
- [ ] **验证绿灯并提交。** 重跑 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_boot_ext_tlv'` 与 `make PROFILE=x86_64-clang check-test-catalog`，确认全绿后提交。

---

## 2. 扩展 `cache_handoff.h` 支持外置扩展页 D-cache 清理（纯增量）

**文件** 修改 `boot/uefi/arch/aarch64/cache_handoff.h` 与 `hosttests/cases/test_aarch64_handoff_cache.c`。

**接口** 在 `boot/uefi/arch/aarch64/cache_handoff.h` 包含 `<core/boot_ext.h>`，在 `struct aarch64_handoff_cache_regions` 尾部追加 `uint64_t ext_phys; uint64_t ext_pages;`；在 `aarch64_flush_handoff_caches()` 中，当 `r->ext_phys != 0u && r->ext_pages != 0u && r->page_size != 0u && r->ext_pages <= (uint64_t)BOOT_EXT_MAX_SIZE / r->page_size` 时调用 `aarch64_clean_invalidate_dcache_range(r->ext_phys, r->ext_pages * r->page_size, line, ops, ctx)`（与现有 `fdt`/`mmap` 同位于 `dsb sy` 之前）。

- [ ] **写失败用例。** 在 `hosttests/cases/test_aarch64_handoff_cache.c` 新增用例：
  - 外置扩展页（`ext_phys != 0 && ext_pages == 2`）被完整按 cache line 执行 `dc civac` 且位于 `dsb sy` 之前；
  - 同页内联态（`ext_phys == 0 && ext_pages == 0`）不产生多余 flush（仅 `ctx_phys` 被 flush 一次）；
  - 超上限页数（`ext_pages == 17`，超过 `BOOT_EXT_MAX_SIZE / 4096 = 16` 页）及极大值安全跳过，不崩溃且不产生海量 `dc civac`。
- [ ] **验证红灯。** 运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_handoff_cache'`，确认因缺少 `ext_phys`/`ext_pages` 字段失败。
- [ ] **实现。** 更新 `boot/uefi/arch/aarch64/cache_handoff.h`。
- [ ] **验证绿灯并提交。** 重跑 `test_aarch64_handoff_cache` 确认通过后提交。

---

## 3. 冻结 `boot_context` 核心头（v6 / 216B）、迁移 RP1/Q8B 写入与消费端并解耦 `fs/boot.c`

**文件**
- 共享 ABI：修改 `shared/include/core/bootinfo.h`；新建 `shared/include/arch/aarch64/boot_ext.h`。
- UEFI loader 与构建清单：新建 `boot/uefi/arch/aarch64/ext_alloc.h`；修改 `boot/uefi/main.c`、`boot/uefi/arch/aarch64/boot.c`、`boot/uefi/arch/aarch64/rp1_pci.h`、`boot/uefi/arch/aarch64/rp1_pci.c`、`mk/components/uefi.mk`、`boot/uefi/Makefile`。
- 内核消费者与通用层：修改 `kernel/core/main.c`、`kernel/include/arch/boot.h`、`kernel/arch/x86_64/platform/boot.c`、`kernel/arch/aarch64/boot/main.c`、`kernel/include/arch/aarch64/rp1_pcie.h`、`kernel/arch/aarch64/bus/rp1_pcie_hw.c`、`kernel/arch/aarch64/driver/q8b_xhci_resources.c`、`kernel/fs/boot.c`。
- 受影响既有宿主测试：修改 `hosttests/cases/test_bootinfo_abi.c`、`test_boot_ext_tlv.c`、`test_aarch64_boot_layout.c`、`test_aarch64_rp1_topology.c`、`test_aarch64_rp1_console.c`、`test_aarch64_uefi_rp1_pci.c`、`test_q8b_xhci_resources.c`、`test_gpt_bootdev.c`、`test_boot_failure_mounts.c`、`test_device_boot.c`、`test_pmm_boot_reservation.c`、`test_boot_contract_sequence.c`、`test_aarch64_topology_parse.c`、`test_aarch64_device_window.c`。

**接口**
- `shared/include/core/bootinfo.h`：包含 `<core/boot_ext.h>`；移除 `BOOT_CONTEXT_HAS_RP1_PCI`、`BOOT_CONTEXT_HAS_Q8B_USB`、`BOOT_CONTEXT_VERSION_RP1_PCI/Q8B_USB`、`BOOT_CONTEXT_V4_SIZE/V5_SIZE`、`boot_rp1_pci_info`、`boot_q8b_usb_info` 及对应 setter/getter；定义 `BOOT_CONTEXT_HAS_EXT = 1u << 9`、`BOOT_CONTEXT_VERSION_V3 = 3u`、`BOOT_CONTEXT_V3_SIZE = 200u`、`BOOT_CONTEXT_VERSION = 6u`、`BOOT_CONTEXT_SIZE = 216u`、`struct boot_ext_region ext`（offset 200）；更新 `boot_context_init()`（默认初始化 v6/216B、全零）与 `boot_context_valid()`（支持 v3/200B 与 v6/216B 精确校验）。
- `shared/include/arch/aarch64/boot_ext.h`：定义 `BOOT_EXT_A64_RP1_PCI`（tag 1）、`BOOT_EXT_A64_Q8B_USB`（tag 2）、`struct boot_rp1_pci_info`（40B）、`struct boot_q8b_usb_info`（8B）、包装结构 `struct boot_ext_rp1_pci`（56B）与 `struct boot_ext_q8b_usb`（24B）；提供可复用的纯内联校验/查询函数：
  - `aarch64_rp1_pci_handoff_get(ctx, ext_base, out)`（先验证流合法、单例 `count == 1`、`rev == 1`、精确尺寸 56B）；
  - `aarch64_q8b_usb_handoff_valid(ctx, ext_base, out)`（先验证流合法、单例 `count == 1`、`BOOT_EXT_FLAG_REQUIRED`、`rev == 1`、精确尺寸 24B、`profile_id != 0`、`reserved == 0`、`HAS_ACPI`、`HAS_BOOT_DEVICE`、GPT `signature_type == 2`、非零分区号/长度/GUID）；
  - `aarch64_boot_disk_profile_id_from_ctx(ctx, ext_base, profile_id_out)`（供 `kernel/arch/aarch64/boot/main.c` 与 `test_gpt_bootdev.c` 共用同一份生产逻辑）。
- `boot/uefi/arch/aarch64/ext_alloc.h`：效仿 `cache_handoff.h` 抽离两档分配状态机（`struct aarch64_ext_alloc_state` + `struct aarch64_ext_alloc_ops { alloc_pages, free_pages }` + `aarch64_ext_alloc_init/append/release`），供 `boot/uefi/arch/aarch64/boot.c` 与 `test_boot_ext_tlv.c` 共同直接测试。
- `kernel/include/arch/boot.h`：声明 `int arch_boot_disk_profile_id(const struct boot_context *bootctx, uint32_t *profile_id_out);`。

- [ ] **写失败用例。**
  - 更新 `test_bootinfo_abi.c`：锁定 `BOOT_CONTEXT_VERSION == 6u`、`BOOT_CONTEXT_SIZE == 216u`、`offsetof(ext) == 200`；验证 v3/200 兼容、v6 无扩展（全零）、v6 有扩展（`size >= 16`、8B 对齐），拒绝 v4/v5、拒绝 `HAS_EXT == 0` 时 `ext` 非零、拒绝 `HAS_EXT != 0` 时 `ext.size == 0` / 非对齐 / `reserved != 0` / 超 `BOOT_EXT_MAX_SIZE`。
  - 在 `test_boot_ext_tlv.c` 增加 `aarch64_rp1_pci_handoff_get()`、`aarch64_q8b_usb_handoff_valid()`（含单例重复拒绝、缺 `REQUIRED` 拒绝、错误 `rev`/尺寸拒绝、RP1 与 Q8B 同流共存）以及直接针对 `boot/uefi/arch/aarch64/ext_alloc.h` 的两档扩容单测（同页 ≤ 3840B 保持 `ext_phys == 0 && ext_pages == 0`；超 3840B 经 mock ops 迁至外置页、≤ 16 页封顶、超 64 KiB 返回 `BOOT_EXT_ERR_NOSPC`、以及 `release` 不二次释放 `ctx` 页）。
  - 更新 `test_q8b_xhci_resources.c`、`test_gpt_bootdev.c`、`test_aarch64_rp1_topology.c`、`test_aarch64_rp1_console.c`、`test_aarch64_uefi_rp1_pci.c`、`test_aarch64_boot_layout.c` 改用 TLV 构造 helper；在 `test_gpt_bootdev.c` 中 `arch_boot_disk_profile_id()` 直接调用生产函数 `aarch64_boot_disk_profile_id_from_ctx()`，新增“TLV 流损坏 / 重复 Q8B 记录 / 缺 `REQUIRED` 标志时 `fs_boot_mounts()` 停机且不回退首盘”的阴性用例。
  - 在同样链接 `kernel/fs/boot.c` 的 `hosttests/cases/test_boot_failure_mounts.c` 与 `hosttests/cases/test_device_boot.c` 补充默认桩 `int arch_boot_disk_profile_id(const struct boot_context *bootctx, uint32_t *profile_id_out) { (void)bootctx; if (profile_id_out) *profile_id_out = 0u; return 0; }`。
  - 更新 4 处旧构造点（`test_pmm_boot_reservation.c`、`test_boot_contract_sequence.c`、`test_aarch64_topology_parse.c`、`test_aarch64_device_window.c`）使用 `BOOT_CONTEXT_VERSION_V3` 或 `BOOT_CONTEXT_SIZE`。
- [ ] **验证红灯。** 运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_bootinfo_abi test_boot_ext_tlv test_q8b_xhci_resources test_gpt_bootdev test_boot_failure_mounts test_device_boot'`，确认按预期报错。
- [ ] **实现共享 ABI 与构建清单。**
  - 修订 `shared/include/core/bootinfo.h`，新建 `shared/include/arch/aarch64/boot_ext.h` 与 `boot/uefi/arch/aarch64/ext_alloc.h`。
  - 更新 `boot/uefi/main.c`（L11–24）与 `kernel/core/main.c`（L11–22）的 `_Static_assert`。
  - 更新 `mk/components/uefi.mk`：`UEFI_BOOT_INPUTS` 公共项加 `shared/include/core/boot_ext.h`；aarch64 项加 `shared/include/arch/aarch64/boot_ext.h`、`boot/uefi/arch/aarch64/cache_handoff.h` 与 `boot/uefi/arch/aarch64/ext_alloc.h`。
  - 更新 `boot/uefi/Makefile`：公共依赖（L152–156）仅加 `$(ROOT)/shared/include/core/boot_ext.h`；aarch64 专属 `UEFI_LAYOUT_HEADERS`（L54–59）加 `shared/include/core/boot_ext.h`、`shared/include/arch/aarch64/boot_ext.h`、`boot/uefi/arch/aarch64/cache_handoff.h`、`boot/uefi/arch/aarch64/ext_alloc.h`。
- [ ] **实现 UEFI Loader 两档分配与接入。**
  - `boot/uefi/arch/aarch64/rp1_pci.{h,c}` 改为 `#include <arch/aarch64/boot_ext.h>`。
  - 在 `boot/uefi/arch/aarch64/boot.c` 中将 `aarch64_ext_alloc_state` 接入 `alloc_handoff_pages` / `BS->FreePages` 回调：
    - `arch_init_handoff()` 初始化同页内联态（`ext_phys == 0 && ext_pages == 0`，默认容量 3840B，`ctx->ext` 保持全零）；
    - `arch_fill_firmware()` 写入 `BOOT_EXT_A64_RP1_PCI`（`rev=1, flags=0`）；
    - `fill_dragon_q8b_acpi()` 写入 `BOOT_EXT_A64_Q8B_USB`（`rev=1, flags=BOOT_EXT_FLAG_REQUIRED`），**若追加失败立即打日志并返回 `EFI_LOAD_ERROR` 中止启动**（绝不保留 `HAS_BOOT_DEVICE` 继续启动）；
    - `arch_build_memory()` 对外置扩展页检查 `range_overlaps_mmio()`，并在 `HAS_EXT` 置位时调用 `boot_ext_validate_stream()` 做 EBS 前自检；
    - `arch_release()` 调用 `aarch64_ext_alloc_release()` 仅释放外置页（不触碰 `aarch64_ctx_phys`）；
    - `flush_handoff_caches()` 将外置态 `ext_phys` / `ext_pages` 填入 `aarch64_handoff_cache_regions`。
- [ ] **实现内核消费者与 `fs/boot.c` 解耦。**
  - `kernel/include/arch/aarch64/rp1_pcie.h` 改为 `#include <arch/aarch64/boot_ext.h>`；`kernel/arch/aarch64/bus/rp1_pcie_hw.c`（`void` 函数）改用 `aarch64_rp1_pci_handoff_get()`，流畸形或重复时通过日志门面报错并直接返回、不填充 `s_platform`、不降级；`kernel/arch/aarch64/driver/q8b_xhci_resources.c` 改用 `aarch64_q8b_usb_handoff_valid()`（流畸形返回错误不降级，`q8b_usb_profile_lookup` 白名单留在此处）。
  - 在 `kernel/include/arch/boot.h` 声明并在 `kernel/arch/x86_64/platform/boot.c`（返回 `0, *profile_id_out = 0`）与 `kernel/arch/aarch64/boot/main.c`（调用 `aarch64_boot_disk_profile_id_from_ctx()`）实现 `arch_boot_disk_profile_id()`；修改 `kernel/fs/boot.c` 彻底移除 `BOOT_CONTEXT_HAS_Q8B_USB` / `BOOT_CONTEXT_VERSION_Q8B_USB`，改为调用 `arch_boot_disk_profile_id()`，负错误码直接 `boot_failure_stop("fs", "root", rc, -1, -1)`。
- [ ] **验证绿灯并提交。** 运行 `make PROFILE=x86_64-clang test-host` 以及 `make -j4 PROFILE=x86_64-clang kernel.bin validate-uefi` 和 `make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt AARCH64_BUILD_ROOT=/tmp/os01-ext-t3 aarch64-uefi-kernel aarch64-uefi`，确认零错误后提交。

---

## 4. 加固 Pre-MMU 校验与双架构 `BOOT_EXT_FLAG_REQUIRED` 统一门禁

**文件** 新建 `shared/include/arch/x86_64/boot_ext.h`；修改 `shared/include/arch/aarch64/boot_ext.h`、`kernel/arch/aarch64/boot/early_mmu.c`、`kernel/arch/aarch64/boot/main.c`、`kernel/include/arch/boot.h`、`kernel/core/main.c`、`kernel/arch/x86_64/platform/boot.c`、`hosttests/cases/test_boot_contract_sequence.c`、`hosttests/cases/test_aarch64_boot_layout.c`、`hosttests/cases/test_boot_ext_tlv.c`。

**接口**
- `kernel/arch/aarch64/boot/early_mmu.c`：抽离可宿主单测的 `.boot.text.early_mmu` 函数 `bool aarch64_boot_validate_handoff_at(uint64_t ctx_pa, const struct boot_context *ctx, const void *ext_base)`；原 `aarch64_boot_validate_handoff(ctx)` 作为薄包装调用它（传入 `(uint64_t)(uintptr_t)ctx`、`ctx`，并在确认 `HAS_EXT` 后传入 `(const void *)(uintptr_t)ctx->ext.phys`），避免宿主测试传合成物理地址导致越界或 SIGSEGV。
- `shared/include/arch/x86_64/boot_ext.h`：提供纯校验原语 `x86_64_boot_ext_check_required_at(const struct boot_context *ctx, const void *ext_va, uint64_t direct_map_limit)`（先校验 `ext.phys + ext.size` 不溢出且 `<= direct_map_limit`（32 MiB），再校验 `boot_ext_validate_stream(ext_va, ctx->ext.size)`，遇任意 `BOOT_EXT_FLAG_REQUIRED` 返回 `-ENOTSUP` / 对应状态码）。
- `shared/include/arch/aarch64/boot_ext.h`：提供纯校验原语 `aarch64_boot_ext_check_required_at(const struct boot_context *ctx, const void *ext_base)`（先校验流完整，检查 `BOOT_EXT_A64_RP1_PCI` / `BOOT_EXT_A64_Q8B_USB` 单例唯一性与格式，Q8B 调 `aarch64_q8b_usb_handoff_valid()`，其他未知 `REQUIRED` 返回负错误码）。
- `kernel/include/arch/boot.h`：声明 `int arch_boot_ext_check_required(const struct boot_context *bootctx);`；`kernel/core/main.c` 紧随 `arch_early_init(bootctx)` 调用，返回非 0 时 `log_err` 并 `boot_failure_stop("boot", "boot-ext", rc, -1, -1)`。

- [ ] **写失败用例。**
  - 在 `test_aarch64_boot_layout.c` 调用 `aarch64_boot_validate_handoff_at()` 新增 5 类 Pre-MMU 边界用例：
    - `ctx_pa = AARCH64_BOOT_MAP_END - 200` 与 `AARCH64_BOOT_BLOCK_BASE - 200`（v3 前缀可读但 216B 越界）返回 `false`；
    - `ext` 跨页重叠 `ctx`（起始于 `ctx` 前一页、尾部侵入 `[ctx_pa, ctx_pa + 216)`）返回 `false`；
    - `ext` 与早期 MMIO 设备窗口或固件控制台 2 MiB 块重叠返回 `false`；
    - `ext` 内 TLV 流畸形（截断/非对齐/超记录数）返回 `false`；
    - 同页合法扩展与外置页合法扩展均返回 `true`。
  - 在 `test_boot_ext_tlv.c` 直接调用 `x86_64_boot_ext_check_required_at()` 与 `aarch64_boot_ext_check_required_at()` 覆盖：未知可选 tag 放行、双架构未知 `REQUIRED` tag 拒绝、x86_64 `ext` 越出 32 MiB 早期直映窗口拒绝、aarch64 Q8B 合法放行与重复/畸形拒绝。
  - 在 `test_boot_contract_sequence.c`（直接 `#include "../../../kernel/core/main.c"`）补充 `arch_boot_ext_check_required()` 桩与故障注入用例，验证其返回非 0 时 `kernel_main` 在 `arch_boot_memory` 之前调用 `boot_failure_stop("boot", "boot-ext", rc, -1, -1)` 停机。
- [ ] **验证红灯。** 运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_boot_layout test_boot_ext_tlv test_boot_contract_sequence'`，确认新用例失败。
- [ ] **实现。**
  - 更新 `kernel/arch/aarch64/boot/early_mmu.c`，实现 `aarch64_boot_validate_handoff_at()` 与薄包装 `aarch64_boot_validate_handoff()`，严格按序执行「200B 基础跨度 → 仅读 `magic/version/size` → 完整 `ctx->size` 跨度 → `boot_context_valid(ctx)` → `aarch64_early_mmio_valid(ctx)` → `HAS_EXT` 跨度 + 通用区间不相交 `!(ext_pa < ctx_end && ext_end > ctx_pa)` + 避早期 MMIO 设备窗口与控制台 2 MiB 块 + `boot_ext_validate_stream()`」。
  - 核对 `kernel/arch/aarch64/boot/main.c:493` 对 `boot_context` 尺寸校验覆盖 216B 核心头。
  - 新建 `shared/include/arch/x86_64/boot_ext.h`，扩充 `shared/include/arch/aarch64/boot_ext.h`，并在 `kernel/core/main.c`、`kernel/arch/x86_64/platform/boot.c`（经 `Phy_To_Virt(bootctx->ext.phys)` 传给 `x86_64_boot_ext_check_required_at(..., 32 MiB)`）与 `kernel/arch/aarch64/boot/main.c`（经 TTBR0 恒等地址传给 `aarch64_boot_ext_check_required_at()`）完成接线。
- [ ] **验证绿灯并提交。** 重跑 `test_aarch64_boot_layout`、`test_boot_ext_tlv`、`test_boot_contract_sequence` 与全量 `make PROFILE=x86_64-clang test-host` 确认通过后提交。

---

## 5. 全量验证、多平台构建与 QEMU 回归

**文件** 无新功能代码；验证全部目标与增量重编行为。

- [ ] **运行宿主测试与静态审计。** 每条命令单独返回 0：

  ```bash
  make PROFILE=x86_64-clang check-test-catalog test-static test-host
  ```

- [ ] **运行双架构与多平台构建。** x86_64 覆盖内核与 `BOOTX64.EFI`（`validate-uefi`），aarch64 各平台使用独立绝对 `AARCH64_BUILD_ROOT` 并构建 `aarch64-uefi-kernel` + `aarch64-uefi`：

  ```bash
  make -j4 PROFILE=x86_64-clang kernel.bin validate-uefi
  make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt AARCH64_BUILD_ROOT=/tmp/os01-ext-virt aarch64-uefi-kernel aarch64-uefi
  make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 AARCH64_BUILD_ROOT=/tmp/os01-ext-rpi5 aarch64-uefi-kernel aarch64-uefi
  make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b AARCH64_BUILD_ROOT=/tmp/os01-ext-q8b aarch64-uefi-kernel aarch64-uefi
  ```

- [ ] **验证 UEFI 增量缓存键生效（基于内容哈希）。** 分别向 `shared/include/core/boot_ext.h` 与 `shared/include/arch/aarch64/boot_ext.h` 末尾追加一行无语义注释（改变 `sha256sum` 摘要），重跑 `aarch64-uefi` 构建，确认 `.aarch64_layout_cfg` 刷新、旧 `*.o` 被清理并重新链接 `BOOTAA64.EFI`，验证完毕后还原注释。
- [ ] **运行 QEMU 回归。**

  ```bash
  make PROFILE=x86_64-clang test-qemu SUITE=phase-0
  make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt AARCH64_BUILD_ROOT=/tmp/os01-ext-virt test-aarch64-usb-boot
  ```

  确认无扩展启动（x86_64 & QEMU virt）正常进入系统，且无 Q8B/RP1 误探测。
- [ ] **收尾。** 核对 `git status` 无未跟踪临时产物，确认提交历史按上述 4 个功能提交清晰拆分。
