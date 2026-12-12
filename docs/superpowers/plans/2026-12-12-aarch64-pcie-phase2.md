# AArch64 PCIe 总线二期实施计划（R2）

> **给执行代理的说明**：严格按 Task 1 → Task 9 顺序实施，每个 Task 遵循「先核对基线/写测 → 最小清晰实现 → 运行对应单测与审计 → 独立提交（`aagu <aaguisme@gmail.com>`）」。严禁修改与本计划无关的文件（如 `user/tetris/tetris.c`），严禁在未运行验证的情况下声称通过。

**目标**：一次性闭环 `docs/roadmap.md` 与 `docs/arch.md` 记录的 AArch64 PCIe 总线二期三大支柱——(1) Type 1 桥父子拓扑、INTx Swizzle 路由与跨架构 GSI 注册；(2) DTB `dma-ranges` 解析与跨架构 PCI DMA 地址翻译；(3) 架构中立 Modern VirtIO 1.0+ PCI 传输层、跨架构 `virtio-net-pci` 驱动及 AArch64 Stage-3 桥后 MMIO64 BAR 预映射。

**关联设计**：[`docs/superpowers/specs/2026-12-12-aarch64-pcie-phase2-design.md`](../specs/2026-12-12-aarch64-pcie-phase2-design.md)（R2，已获 subagent 评审 `APPROVE`）

**关键基线与环境约束**：
- 仓库分支：`feat/aarch64-pcie-phase2`（基线 `b509a0fa`）
- 宿主测试一律从仓库根目录通过 `TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="..."` 执行（禁止 `make -C hosttests` 直接调用）
- 审计硬门禁：
  - `kernel/bus/`、`kernel/driver/`、`kernel/include/bus/`、`kernel/include/driver/` 严禁出现 `__x86_64__` / `__aarch64__` / `<arch/{x86_64,aarch64}/*>`（`qemutests/driver_model_boundary_audit.py`）
  - `kernel/include/` 全部头文件需通过独立 freestanding 编译且 `DBCRT == 0`（`qemutests/header_object_audit.py`）
  - `dtb_init <= 512 B`，所有 AArch64 函数栈帧 `< 512 B`（`-Wframe-larger-than=512` + `qemutests/stack_frame_audit.py`）
  - 新增宿主测试文件必须使用 `tools/tests/scan_tests.py` 白名单字段（`id`、`layer: host`、`subsystem`、`timing: strict`、`tier: pr`、`link`、`scenarios`，严禁使用非法键 `target`），同步更新 `config/test-scenarios.json` 并运行 `make regen-test-catalog` + `make PROFILE=x86_64-clang check-test-catalog`

---

## Task 1：PCI Core 桥父子拓扑、INTx Swizzle、祖先 BME 联动与 DMA 翻译接口

**涉及文件**：
- 修改：`kernel/include/arch/pci.h`
- 修改：`kernel/include/bus/pci/pci.h`
- 修改：`kernel/bus/pci/core.c`
- 新增：`hosttests/cases/test_pci_phase2_bridge_dma.c`
- 修改：`hosttests/mk/drivers.mk`（若需新增或复用既有 `LINK_GROUP_pci-core` / `LINK_GROUP_pci-driver-model`）
- 修改：`config/test-scenarios.json`（登记 `drivers.pci.phase2_bridge_dma`）
- 自动生成更新：`mk/generated/test-registry.mk`、`mk/generated/test-link-rules.mk`（通过 `make regen-test-catalog`）

**具体实施步骤**：
1. **`kernel/include/arch/pci.h`**：在 `struct pci_backend` 末尾追加两个零默认回调：
   ```c
   int (*translate_dma)(uint16_t domain, uint64_t cpu_phys, uint64_t size,
                        uint64_t *out_dma_addr);
   int (*translate_dma_to_cpu)(uint16_t domain, uint64_t dma_addr, uint64_t size,
                               uint64_t *out_cpu_phys);
   ```
2. **`kernel/include/bus/pci/pci.h`**：
   - 新增 `#define PCI_MAX_BRIDGE_DEPTH 32U`；
   - 在 `struct pci_device` 中新增 `struct pci_device *parent_bridge;`、`uint8_t header_type;`、`uint8_t secondary_bus;`、`uint8_t subordinate_bus;`；
   - 将 `pci_swizzle_intx_pin(uint8_t pin, uint8_t slot)` 定义为 `static inline`（纯算术无外部符号依赖，保证 `test_aarch64_pcie_ecam.elf` 在不链接 `pci_core_production.o` 时也能零耦合复用，且满足 `header_object_audit.py` 的 `DBCRT == 0` 门禁）：
     ```c
     static inline uint8_t pci_swizzle_intx_pin(uint8_t pin, uint8_t slot)
     {
         if (pin < 1U || pin > 4U) {
             return 0U;
         }
         return (uint8_t)((((uint32_t)(pin - 1U) + (uint32_t)(slot & 0x1FU)) & 3U) + 1U);
     }
     ```
   - 声明 `int pci_dma_translate(const struct pci_device *pdev, uint64_t cpu_phys, uint64_t size, uint64_t *out_dma_addr);` 与 `int pci_dma_to_phys(const struct pci_device *pdev, uint64_t dma_addr, uint64_t size, uint64_t *out_cpu_phys);`。
3. **`kernel/bus/pci/core.c`**：
   - 更新 `scan_bus()` 与 `pci_scan_function()` 接收 `struct pci_device *parent_bridge`；根总线传 `NULL`；创建 `pdev` 时赋值 `pdev->parent_bridge = parent_bridge`、`pdev->dev.parent = parent_bridge ? &parent_bridge->dev : NULL`、`pdev->header_type = hdr_layout`；合法 Type 1 桥记录 `secondary_bus` / `subordinate_bus` 并在 `for (b = secondary; b <= subordinate; b++)` 递归调用 `scan_bus(backend, domain, (uint8_t)b, pdev)`；
   - 升级 `pci_set_bus_master(pdev, enable)`：
     - 严格以 `cmd = reg & 0xFFFFU` 屏蔽高 16 位 RW1C Status（写 `cmd | (1U << 2)` 或 `cmd & ~(1U << 2)`）；
     - `enable == true` 时先沿 `anc = pdev->parent_bridge` 向上遍历（超过 `PCI_MAX_BRIDGE_DEPTH` 立即返回 `-ELOOP`），任一祖先读写失败直接返回错误且不置位 `pdev`；仅对未置位 bit 2 的祖先执行写操作；
     - `enable == false` 时仅清 `pdev` 自身 bit 2，不关闭祖先桥；
   - 实现 `pci_dma_translate()` 与 `pci_dma_to_phys()`（参数校验 `-EINVAL` / `-EOVERFLOW`、`!backend` 返回 `BUS_UNAVAILABLE`、回调为 `NULL` 恒等返回 `0`、否则转发 `backend->translate_dma*`）；
   - 将 `pci_core_reset_for_test()` 改为两阶段：Pass 1 对全部已注册节点调用 `device_unregister(&p->dev)`（绝不提前清 `p->dev.parent`）；Pass 2 逐个 `kfree(p)` 并清空表头与计数。
4. **宿主测试 `hosttests/cases/test_pci_phase2_bridge_dma.c`** + `config/test-scenarios.json` + `regen-test-catalog`：
   - 标准 `@os01-test` 头：`id: test_pci_phase2_bridge_dma`、`layer: host`、`subsystem: drivers`、`timing: strict`、`tier: pr`、`link: pci-driver-model`（复用 `hosttests/mk/drivers.mk` 已有 `pci-driver-model` link group 或补建专用 `LINK_GROUP_pci-phase2`）、`scenarios: [drivers.pci.phase2_bridge_dma]`；
   - 在 `config/test-scenarios.json` 注册 `drivers.pci.phase2_bridge_dma` 并立即运行 `make regen-test-catalog`；
   - 覆盖单级与两级 Type 1 桥 `parent_bridge`/`dev.parent` 链路、`pci_swizzle_intx_pin` 全 16 组合 + 非法 pin 0/5、`pci_set_bus_master` 祖先 BME 联动 + RW1C Status 高 16 位不被清除 + 环路 `-ELOOP` + 祖先写失败中止、`pci_dma_translate`/`pci_dma_to_phys` 恒等/偏移/多窗/`-ERANGE`/`-EOVERFLOW`/`-EINVAL`。

**验证命令**：
```bash
TMPDIR=/tmp make regen-test-catalog
TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog
TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case \
  HOST_TEST_BINARIES="test_pci_phase2_bridge_dma test_pci_driver_model test_pci_extended_config test_pci_msi_core test_pci_backend_irq test_pci_devfs"
```

---

## Task 2：架构中立 `arch_irq_register_gsi()` / `arch_irq_unregister_gsi()` 契约与双架构实现

**涉及文件**：
- 修改：`kernel/include/arch/irq.h`
- 修改：`kernel/intr/arch_irq_hooks.c`
- 修改：`kernel/arch/x86_64/intr/irq_hooks.c`（补齐 `#include <errno.h>`）
- 修改：`kernel/arch/aarch64/intr/gic.c`（补齐 `#include <arch/irq.h>` 与 `#include <errno.h>`）

**具体实施步骤**：
1. **`kernel/include/arch/irq.h`**：声明：
   ```c
   typedef void (*arch_gsi_handler_fn)(uint32_t gsi, void *ctx, pt_regs_t *regs);
   int arch_irq_register_gsi(uint32_t gsi, arch_gsi_handler_fn handler,
                             void *ctx, const char *name);
   int arch_irq_unregister_gsi(uint32_t gsi);
   ```
2. **`kernel/intr/arch_irq_hooks.c`**：提供 `__attribute__((weak))` 默认实现，返回 `-ENOTSUP`。
3. **`kernel/arch/x86_64/intr/irq_hooks.c`**：补齐 `#include <errno.h>`；实现 32 槽静态表（`in_use / gsi / handler / ctx`）与 `x86_gsi_trampoline`，在 `arch_local_irq_save/restore` 下分配槽位（重复 GSI 返回 `-EBUSY`，满返回 `-ENOSPC`），调用 `register_irq(gsi, NULL, x86_gsi_trampoline, (uint64_t)(uintptr_t)slot, IRQF_TRIGGER_LEVEL, name)`（返回 0 失败时回滚槽位返回 `-EIO`）；注销调用 `unregister_irq(gsi)` 并释放槽位。
4. **`kernel/arch/aarch64/intr/gic.c`**：补齐 `#include <arch/irq.h>` 与 `#include <errno.h>`；实现同类 32 槽静态表与 `aarch64_gsi_trampoline`：
   - 校验 `handler && name && name[0]`、`gic_dev_current()->nr_intids > gsi`、`gsi >= GIC_INTID_SPI_FIRST && gsi <= GIC_INTID_SPI_LAST`；
   - 顺序执行 `gic_register_handler(gsi, aarch64_gsi_trampoline, (uint64_t)(uintptr_t)slot, name)` → `gic_spi_set_edge(gic_dev_current(), gsi, false)`（level-triggered）→ `gic_irq_configure_cpu(gsi, true, 0x00, 0u)`（兼容 GICv2/v3，路由 BSP）；任一步失败严格回滚已注册 handler 与槽位；
   - `arch_irq_unregister_gsi(gsi)` 执行 `gic_irq_configure_cpu(gsi, false, 0x00, 0u)` → `gic_unregister_handler(gsi)` → 清槽位。

**验证命令**：
```bash
TMPDIR=/tmp make PROFILE=x86_64-clang test-header-object-audit
python3 -m unittest qemutests.test_arch_irq_link_contract
TMPDIR=/tmp make PROFILE=x86_64-clang kernel.bin
TMPDIR=/tmp make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt aarch64-uefi-kernel
```

---

## Task 3：DTB `dma-ranges` 解析（`.bss` scratch + 祖先翻译）与宿主单测

**涉及文件**：
- 修改：`kernel/include/arch/aarch64/pcie.h`
- 修改：`kernel/arch/aarch64/platform/dtb_parse_pcie.c`
- 修改：`hosttests/cases/test_aarch64_dtb_pcie.c`

**具体实施步骤**：
1. **`kernel/include/arch/aarch64/pcie.h`**：
   - 新增 `#define AARCH64_PCIE_MAX_DMA_RANGES 8U` 与 `struct aarch64_pcie_dma_range { uint64_t pci_base; uint64_t cpu_base; uint64_t size; };`；
   - 在 `struct aarch64_pcie_root_desc` 末尾追加 `bool has_dma_ranges; uint8_t dma_range_count; struct aarch64_pcie_dma_range dma_ranges[AARCH64_PCIE_MAX_DMA_RANGES];`。
2. **`kernel/arch/aarch64/platform/dtb_parse_pcie.c`**：
   - 在 `struct pcie_bus_frame` 中追加 `uint32_t dma_ranges_off; uint32_t dma_ranges_len; bool has_dma_ranges;`；在 `struct pcie_fdt_node` 中追加 `struct pcie_prop dma_ranges;`；
   - 将 `aarch64_dtb_parse_pcie()` 内局部 `stack[PCIE_FDT_MAX_DEPTH]` 与 `current` 移至文件作用域 `static` `.bss` scratch（`s_pcie_parse_stack` / `s_pcie_parse_node`，每次入口清零），确保 `dtb_init <= 512 B`；
   - 实现 `static __attribute__((noinline)) bool pcie_dma_to_cpu_pa(...)`：沿 `d = depth - 1U .. 2U` 查询祖先 `dma-ranges`（无或空则 1:1 透传，非空则调用 `shared/include/arch/aarch64/fdt_address.h::aarch64_fdt_translate_reg_step()`）；
   - 实现 `static __attribute__((noinline)) bool pcie_decode_dma_ranges(...)`：按 Spec §4.2 严格校验 `#address-cells == 3`、`#size-cells == 2`、步长整除、仅接受 MEM32/MEM64、溢出校验、祖先翻译、上限 8 条、非空但 0 有效窗口时 fail-closed 返回 `false`；
   - 在 `pcie_commit_root()` 中调用 `pcie_decode_dma_ranges()`，失败则拒绝该坏 root（不污染 `out->roots`）。
3. **扩展 `hosttests/cases/test_aarch64_dtb_pcie.c`**：
   - 新增测试用例：无/空 `dma-ranges` 恒等、RPi5 `PCI 0x10_00000000 <-> CPU 0x0` 单窗与多窗、`simple-bus` 祖先含 `dma-ranges` 叠加平移（同时验证与 outbound `ranges` 互不串扰）、畸形 `dma-ranges`（非整除/溢出/超限/坏 cells/全 0 size）fail-closed 跳过坏 root 并保留正常 root。

**验证命令**：
```bash
TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_dtb_pcie"
```

---

## Task 4：AArch64 ECAM 桥后 INTx Swizzle、DMA 翻译与 Stage-3 VirtIO-PCI MMIO64 BAR 预映射

**涉及文件**：
- 修改：`kernel/arch/aarch64/bus/pci.c`
- 修改：`hosttests/cases/test_aarch64_pcie_ecam.c`

**具体实施步骤**：
1. **桥后 INTx Swizzle（`aarch64_pci_route_gsi`）**：
   - 沿 `cur->parent_bridge` 向上循环至 `cur->bus == r->bus_start`，每次调用头文件 `static inline` 的 `pci_swizzle_intx_pin(pin, cur->slot)` 并检测 `++steps > PCI_MAX_BRIDGE_DEPTH` 返回 `-ELOOP`，再用最终 `(cur->bus, cur->slot, cur->fn, pin)` 匹配 `r->int_map`。
2. **DMA 翻译回调（`aarch64_pci_translate_dma` / `aarch64_pci_translate_dma_to_cpu`）**：
   - 挂入 `s_aarch64_pci_backend.translate_dma` 与 `.translate_dma_to_cpu`；
   - 严格检查 `size == 0ULL`（`-EINVAL`）、`addr > UINT64_MAX - size`（`-EOVERFLOW`）、`!r->has_dma_ranges` 恒等返回 `0`、非空窗口用 `pcie_range_contains()` 并检查终点溢出 `base <= UINT64_MAX - off && size <= UINT64_MAX - (base + off)`、未命中返回 `-ERANGE`。
3. **Stage-3 迭代式 VirtIO-PCI / MSI-X BAR 预映射**：
   - 新增静态表 `s_virtio_pci_bar_windows[AARCH64_PCIE_MAX_VIRTIO_BARS]`（16 项）与 `s_virtio_pci_bar_count`，在 `aarch64_pcie_prepare()` 入口（与 `s_xhci_bar0_count`、`s_bochs_bar0_window`、`s_tc956x_bar_count` 同处，L1026-1052）统一清零；
   - 实现 `static __attribute__((noinline)) int pcie_prepare_virtio_pci_dev(const struct aarch64_pcie_root_desc *ready, uint8_t bus, uint8_t slot, uint8_t fn, const struct aarch64_boot_mmio_ctx *mmio_ctx)`：
     - 构造 `struct pci_bdf bdf = { ready->domain, bus, slot, fn }`，若 `!aarch64_pci_can_size_bar(bdf)` 直接返回 `0`；
     - 用 `uint64_t cap_visited[4]` 遍历 Capability 链表（最多 48 步），收集 `cap_id == 0x09`（`cfg_type` 1..4）与 `cap_id == 0x11`（MSI-X Table BIR）引用的 BAR 掩码；
     - 对每个 BAR：读 BAR（跳过 I/O 或 0）→ **先 `pci_probe_bar_size()`**（传播 `DEVICE_UNSAFE`，过滤 `0` 或 `> 16 MiB`）→ **再 `aarch64_pci_translate_resource(ready->domain, ...)`** → 检查是否已被已映射 MMIO32 覆盖（覆盖则跳过）→ 调用 `pcie_map_device_window_2m()` 预映射并登记入 `s_virtio_pci_bar_windows[]`；
   - 实现 `static __attribute__((noinline)) int pcie_prepare_virtio_pci_bars(const struct aarch64_pcie_root_desc *ready, const struct aarch64_boot_mmio_ctx *mmio_ctx)`：
     - 入口处加 `#ifdef AARCH64_PCIE_HOST_TEST` `msync((void *)(uintptr_t)(ARCH_PAGE_OFFSET + ready->reg_cpu_base), 4096U, MS_ASYNC) != 0` 保护（与 `pci.c:523-528` 一致）；
     - 采用迭代 BFS 队列 `uint8_t bus_queue[32]` + `uint8_t visited[32]` 从 `ready->bus_start` 遍历 Type 1 桥及 VirtIO 1.0+ 设备（`0x1af4:0x1040..0x107f`），绝不递归；
   - 在 `aarch64_pcie_prepare()` 的 MMIO32 映射循环之后调用 `pcie_prepare_virtio_pci_bars(ready, &mmio_ctx)`，若返回 `DEVICE_UNSAFE` 则按既有模式执行 `s_ready_root_count--; kfree(ready); return DEVICE_UNSAFE;`；
   - 更新 `aarch64_pci_map_mmio()`（按 `win->valid && win->domain == domain && pcie_range_contains(win->cpu_pa, win->map_size, cpu_phys, length, NULL)` 查 `s_virtio_pci_bar_windows[]`）与 `aarch64_pci_prepared_bar_size()`（用 `pci_bar_window_match()` 查 `s_virtio_pci_bar_windows[]`）。
4. **扩展 `hosttests/cases/test_aarch64_pcie_ecam.c`**：
   - 新增单级与两级桥后 `aarch64_pci_route_gsi()` Swizzle + `-ELOOP` 测试；
   - 新增 `aarch64_pci_translate_dma` / `translate_dma_to_cpu` 恒等/偏移/终点溢出/`-ERANGE` 测试；
   - 新增 Stage-3 桥后 `0x1af4:0x1041` MMIO64 BAR4 + MSI-X Table BAR 预映射与 Stage-5 `aarch64_pci_map_mmio` / `DEVICE_UNSAFE` 回滚测试。

**验证命令**：
```bash
TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_pcie_ecam"
```

---

## Task 5：架构中立 Modern VirtIO 1.0+ PCI 传输层

**涉及文件**：
- 新增：`kernel/include/bus/virtio/virtio_pci.h`
- 新增：`kernel/bus/virtio/virtio_pci.c`
- 修改：`kernel/Makefile`（将 `bus/virtio/virtio_pci.c` 加入 `NEUTRAL_KERNEL_C_SOURCES`，与 `bus/virtio/core.c` 并列）

**具体实施步骤**：
1. **`kernel/include/bus/virtio/virtio_pci.h`**：
   - 保持完全 freestanding（仅依赖 `<stdint.h>` / `<stdbool.h>` / `<stddef.h>` 及前置声明 `struct pci_device`），确保 `test-header-object-audit` 通过且 `DBCRT == 0`；
   - 定义 VirtIO 1.2 PCI 常量、Common Config 寄存器偏移、`struct virtio_pci_cap_region`、`struct virtio_pci_modern` 及全部传输 API（`virtio_pci_modern_init`、`reset`、`get_status`、`set_status`、`read_features`、`finalize_features`、`set_config_msix`、`queue_max_size`、`queue_enable`、`queue_notify`、`read_isr`、`config_gen`、`dev_read8`、`dev_read16`）。
2. **`kernel/bus/virtio/virtio_pci.c`**：
   - 仿照 `kernel/driver/virtio_mmio.c:59-79` 提供本地 `static inline` `volatile` 8/16/32 位 MMIO 读写 helper（配合 `<arch/barrier.h>` 的 `arch_rmb()` / `arch_wmb()`），既 100% 架构中立、零架构宏与端口 I/O，又避免宿主测试中 `virtio_runtime.h` 屏蔽 `_ARCH_IO_H` 的编译冲突；
   - `virtio_pci_modern_init()` 使用 `uint64_t cap_visited[4]` + 48 步上限扫描 `cap_id == 0x09`，映射 `common`/`notify`/`isr`/可选 `device`，启用 MMIO decode 与 BME；
   - `virtio_pci_modern_queue_enable()` 先调用 `pci_dma_translate()` 翻译 `desc`/`avail`/`used` 三个环地址（任一失败直接返回，不写设备寄存器），配置队列与可选 `queue_msix_vector`（读回校验），写 `queue_enable = 1` 并校验 `notify_off * notify_off_multiplier + 2 <= notify.length`。
3. **`kernel/Makefile`**：在 `NEUTRAL_KERNEL_C_SOURCES` 中 `bus/virtio/core.c` 后追加 `bus/virtio/virtio_pci.c`。

**验证命令**：
```bash
TMPDIR=/tmp make PROFILE=x86_64-clang test-header-object-audit test-driver-model-boundary
```

---

## Task 6：`virtio_net_core` 可选 `dma_map` 回调与 `rx_buf_dma[]` 缓存扩展

**涉及文件**：
- 修改：`kernel/include/driver/virtio_net_core.h`
- 修改：`kernel/driver/virtio_net_core.c`

**具体实施步骤**：
1. **`kernel/include/driver/virtio_net_core.h`**：
   - 在 `struct virtio_net_transport_ops` 末尾追加可选回调 `int (*dma_map)(void *ctx, uint64_t cpu_pa, uint64_t size, uint64_t *out_dma_addr);`；
   - 在 `struct virtio_net_core` 中追加 `uint64_t rx_buf_dma[VIRTIO_NET_CORE_MAX_QUEUE];`。
2. **`kernel/driver/virtio_net_core.c`**：
   - 新增 `static int core_dma_map(struct virtio_net_core *core, uint64_t pa, uint64_t size, uint64_t *out_dma)`（`dma_map == NULL` 时恒等返回 `pa`）；
   - `core_xmit()`：在写入 `tx_buf_pa[id]`、`tx_busy[id]`、`tx_inflight++` **之前**调用 `core_dma_map(core, pa, total_len, &dma_addr)`；若失败则立即调用 `free_4k_page(pa)` 并返回 `-EIO`，不产生任何脏状态；成功则写 `desc[id].addr = dma_addr`；
   - `virtio_net_core_prefill_rx()`：对每页调用 `core_dma_map(core, pa, VIRTIO_NET_CORE_PAGE_SIZE, &dma_addr)`，失败则 `free_4k_page(pa)` 并返回错误；成功则保存 `core->rx_buf_dma[i] = dma_addr` 并写 `desc[i].addr = dma_addr`；
   - `core_poll_rx()`：重投 RX 描述符时直接写 `desc[id].addr = core->rx_buf_dma[id]`。

**验证命令**：
```bash
TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_virtio_net_instances test_virtio_net_mmio"
```

---

## Task 7：跨架构 `virtio-net-pci` 驱动与宿主全栈测试

**涉及文件**：
- 新增：`kernel/driver/virtio_net_pci.c`
- 修改：`kernel/Makefile`（将 `driver/virtio_net_pci.c` 加入 `ifneq ($(ARCH_ENABLE_LWIP),0)` 块，与 `driver/virtio_net_core.c` 并列）
- 新增：`hosttests/cases/test_virtio_pci_net.c`
- 修改：`hosttests/mk/net.mk`（新增 `virtio_pci_production.o`、`virtio_net_pci_production.o` 与 `LINK_CFLAGS_virtio-pci-net` / `LINK_GROUP_virtio-pci-net`）
- 修改：`config/test-scenarios.json`（登记 `net.virtio.pci_modern`）
- 自动生成更新：`mk/generated/test-registry.mk`、`mk/generated/test-link-rules.mk`（通过 `make regen-test-catalog`）

**具体实施步骤**：
1. **`kernel/driver/virtio_net_pci.c`**：
   - 100% 架构中立，匹配 `0x1af4:0x1041`（`PCI_DRIVER_DECLARE(virtio_net_modern_pci_driver)`）；
   - 复用 `virtio_net_core`（12 字节 `virtio_net_hdr_v1` profile），为 RX/TX 各分配 3 个独立 4 KiB 页（`desc`/`avail`/`used`），`vnp_dma_map()` 转发至 `pci_dma_translate()`；
   - 实现三级中断策略：
     1. MSI-X：`pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_FLAG_MSIX)` + `pci_irq_request(pdev, 0, vnp_irq_handler, inst, "virtio-net-pci")` + `virtio_pci_modern_set_config_msix(&inst->vp, VIRTIO_MSI_NO_VECTOR)` + 队列绑定 vector 0；
     2. INTx：`pci_route_gsi(pdev, &gsi)` + `arch_irq_register_gsi(gsi, vnp_irq_handler, inst, "virtio-net-pci")` + `pci_set_intx(pdev, true)`；
     3. Poll：降级为 `NIC_POLL` 并调用 `virtio_net_core_suppress_queue_irqs()`，输出 `log_info`（无 `ERROR`/`FATAL`）；
   - `vnp_ack_irq()`：MSI-X 模式直接返回 `true`（边缘触发），INTx 模式读 `virtio_pci_modern_read_isr(&inst->vp)` 判非零；
   - `quiesce` / `remove` / `shutdown`：先释放 MSI-X 或注销 INTx（`arch_irq_unregister_gsi` + `pci_set_intx(false)`），再 `virtio_pci_modern_reset()` + `virtio_net_core_stop()` + `device_quarantine()`。
2. **`hosttests/cases/test_virtio_pci_net.c`** + **`hosttests/mk/net.mk`** + **`config/test-scenarios.json`**：
   - 标准 `@os01-test` 头：`id: test_virtio_pci_net`、`layer: host`、`subsystem: net`、`timing: strict`、`tier: pr`、`link: virtio-pci-net`、`scenarios: [net.virtio.pci_modern]`；
   - 在 `hosttests/mk/net.mk` 定义 `LINK_CFLAGS_virtio-pci-net` 与 `LINK_GROUP_virtio-pci-net`，完整包含：
     `virtio_pci_production.o`、`virtio_net_pci_production.o`、`virtio_net_core_production.o`、`net_device_production.o`、`device_core_production.o`、`pci_bus_production.o`、`pci_core_production.o`、`pci_bar_production.o`、`pci_match_production.o`、`pci_platform_production.o`、`pci_msi_production.o` 与 `$(LIBC_OBJS)`；测试文件内提供 mock `arch_irq_register_gsi` / `arch_irq_unregister_gsi`；
   - 覆盖 Cap `0x09` 解析/缺失/环路/越界、`VIRTIO_F_VERSION_1` 与 `FEATURES_OK`、非恒等 `dma-ranges` 下 ring + RX/TX 描述符全部写入翻译后 DMA 地址、`core_xmit()` 翻译失败不泄露 `tx_busy`/`tx_inflight`、MSI-X → INTx → Poll 三级降级与 `remove`/`shutdown` 静默卸载。
3. 运行 `make regen-test-catalog` 生成 `mk/generated/test-registry.mk` 与 `mk/generated/test-link-rules.mk`。

**验证命令**：
```bash
TMPDIR=/tmp make regen-test-catalog
TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog
TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case \
  HOST_TEST_BINARIES="test_virtio_pci_net test_virtio_net_instances test_virtio_net_mmio"
```

---

## Task 8：扩展 `qemutests/aarch64_pcie_test.py` 与更新架构/路线图文档

**涉及文件**：
- 修改：`qemutests/aarch64_pcie_test.py`
- 修改：`docs/arch.md`
- 修改：`docs/roadmap.md`

**具体实施步骤**：
1. **`qemutests/aarch64_pcie_test.py`**：
   - 在 `--check` 中新增 `root-port`（QEMU 参数追加 `-device pcie-root-port,id=rp0,slot=1,chassis=1 -device virtio-rng-pci,bus=rp0,rng=rng0`，验证 bus 1 枚举、`lspci -v` 存在有效 Swizzle GIC INTID 且非 `none`、`/proc/devices` 呈现父子关系）与 `virtio-net-pci`（QEMU 参数追加 `-device pcie-root-port,id=rp0,slot=1,chassis=1 -netdev user,id=net0 -device virtio-net-pci,bus=rp0,netdev=net0,disable-legacy=on`，验证 Stage-3 BAR4 预映射、`driver: virtio-net-pci` 绑定与无 `FATAL`/`PANIC`）；
   - 同步扩展 `--self-test` 覆盖新 check 的成功与失败匹配逻辑。
2. **`docs/arch.md` & `docs/roadmap.md`**：
   - 更新 PCIe 总线二期完成状态（标注 Type 1 桥 Swizzle、`dma-ranges`、Modern `virtio-pci` + `virtio-net-pci` 已实现并通过宿主单测与双架构构建；明确标注 RPi5 `dma-ranges` 实机与后续真机外设待实机硬件验证）。

**验证命令**：
```bash
python3 qemutests/aarch64_pcie_test.py --self-test
TMPDIR=/tmp make PROFILE=x86_64-clang test-harness HARNESS_MODULE=qemutests.test_aarch64_pcie
```

---

## Task 9：全量静态审计、双架构三平台内核构建、栈帧审计与最终验证

**执行全量门禁**：
1. 静态与目录审计：
   ```bash
   TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog test-header-object-audit test-driver-model-boundary
   python3 -m unittest qemutests.test_arch_irq_link_contract
   ```
2. 全部相关宿主单测：
   ```bash
   TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES="test_pci_phase2_bridge_dma test_pci_driver_model test_pci_extended_config test_pci_msi_core test_pci_backend_irq test_pci_devfs test_aarch64_dtb_pcie test_aarch64_pcie_ecam test_virtio_pci_net test_virtio_net_instances test_virtio_net_mmio"
   ```
3. 双架构 + AArch64 三平台产品内核构建与逐平台栈帧审计（验证 `dtb_init <= 512 B` 及所有函数 `< 512 B`）：
   ```bash
   TMPDIR=/tmp make PROFILE=x86_64-clang kernel.bin test-stack-frame-audit
   for p in qemu-virt rpi5 dragon-q8b; do
       TMPDIR=/tmp make PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel
       python3 qemutests/stack_frame_audit.py \
         --elf build/aarch64-clang/kernel/kernel.elf \
         --llvm-objdump llvm-objdump --limit 512
   done
   ```
4. QEMU `aarch64_pcie_test.py --self-test` + `test-harness HARNESS_MODULE=qemutests.test_aarch64_pcie` 与（若可构建/复用内核镜像）QEMU 实测；如沙箱 Clang 14 受 `user/tetris/tetris.c` C23 语法限制无法重编整盘 rootfs，则实事求是记录已跑过的全部验证与真机/整盘 QEMU 复验命令。
