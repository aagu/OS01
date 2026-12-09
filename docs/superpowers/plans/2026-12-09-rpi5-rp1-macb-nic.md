# Raspberry Pi 5 板载有线网卡（RP1 Cadence GEM / MACB）实施计划

**状态**：已批准（v2.1；第 3 轮评审 `APPROVE`）
**日期**：2026-12-09
**关联设计文档**：[v2.1 已批准设计方案](../specs/2026-12-09-rpi5-rp1-macb-nic-design.md)
**适用架构与目标仓库**：AArch64（`AARCH64_PLATFORM=rpi5`，OS01 内核）；驱动核心架构中立，x86_64 承担编译覆盖与宿主测试

**Goal** 在 Raspberry Pi 5 物理硬件上驱动板载 RP1 Cadence GEM（MACB）千兆有线网卡与 Broadcom BCM54213PE PHY，完成 DTB 发现、RP1 PCIe BAR1/入站 DMA 窗口校验、非一致 D-cache 64 字节缓存行隔离收发环、`rp1_irq` MSI-X 中断接入（含轮询降级与安全释放）、UDM `platform_driver` 绑定、`net_device` 链路通知及双架构/多平台编译与宿主测试验证，使 RPi 5 无缝接入 OS01 现有 lwIP IPv4 网络栈。

**Architecture** 严格遵循 OS01 分层模型：
- `kernel/driver/cadence_gem.c`（`kernel/include/driver/cadence_gem.h`）：架构中立 Cadence GEM 协议层、64 字节缓存行隔离 RX/TX 描述符环、Clause 22 MDIO / BCM54213PE PHY 管理与 `net_device_ops` 实现。
- `kernel/arch/aarch64/driver/rp1_eth.c`（`kernel/include/arch/aarch64/rp1_eth.h`）：AArch64 / RP1 平台胶水（`aarch64_rp1_eth_prepare` 早期 MMIO 映射、32 位低端 DMA 页分配、D-cache 维护、`rp1_irq` 绑定、UDM `platform_driver("os01,rp1-eth")` 与 `SUBSYS_INITCALL` 注册）。
- 基础设施补齐：`dtb_parse_rp1.c` + `dtb.c`（`rp1_eth` DTB 解析与静态描述符暴露）、`rp1_pcie.c`（共享 BAR1/入站 DMA 解码修复 64 位 BAR0 偏移）、`rp1_irq.c` / `bcm2712_mip.c`（`rp1_irq_release()` 与 GIC `Active == 0` 静止校验）、`kernel/net/device.c` / `lwip.c`（`net_device_set_link()` 与 `ndev->adapter` 原子发布）。

**Tech Stack** freestanding C11、Cadence GEM (MACB)、IEEE 802.3 Clause 22 / BCM54213PE、BCM2712 PCIe/MIP + RP1 MSI-X、lwIP、GNU Make、Clang/lld、hosttests、QEMU `virt` 回归、RPi 5 实机验收。

---

## Global Constraints

- **零 `MAIR_EL1` / 页表改动**：不修改 `MAIR_EL1` 或直接映射页表；通过 RX 缓存行批量哨兵协议（64 槽 = 8 行，7 硬件 + 1 CPU 哨兵）与 TX 同缓存行独占提交协议（全环至多 2 帧在途，`100 µs` 轮询或 `-EBUSY` 快失败）保证非一致 DMA 安全，并在探测期强制校验 `dcache_line_size <= 64 && (64 % dcache_line_size) == 0`。
- **AArch64 栈帧与自测构建门控**：严格遵守 `-Wframe-larger-than=512`（`GEM_POLL_BATCH = 16`，DTB 解析 scratch 放静态存储）；`driver/cadence_gem.c` 放在 `kernel/Makefile` 的 `ifneq ($(ARCH_ENABLE_LWIP),0)` 公共门控下，而 `kernel/arch/aarch64/driver/rp1_eth.c` 被 `ARCH_SOURCE_DIRS` 自动收录，必须在 `#if !defined(OS01_HAS_NET) || !OS01_HAS_NET` 下提供 `aarch64_rp1_eth_prepare()` 空桩，确保 `KERNEL_SELFTEST=1`（`OS01_HAS_NET=0`）与产品内核均干净编译链接。
- **边界与日志规范**：公共头放 `kernel/include/driver/` 或 `kernel/include/arch/aarch64/`；不向 `kernel/net/` 或 `kernel/device/` 引入任何硬件类型判断，通过 `qemutests/driver_model_boundary_audit.py` 静态审计；日志统一使用 `log_info` / `log_warn` / `log_err`。
- **安全停机契约**：`stop()` 与探测回滚严格遵循「BSP 与重入/幂等守卫 → `op_lock` 检 `active_ops == 0`（非零即 `-EAGAIN`）→ 屏蔽 GEM 中断并按 `GEM_INT_ENABLED_MASK` 校验 `GEM_IMR` → `rp1_irq_release()`（返回 `-EIO` 表示隔离）→ `GEM_NCR = THALT` 等 `TGO == 0` 并确认 `(GEM_NCR & (RE | TE)) == 0` → 仅当全步确认静止后释放全部 66 页 DMA，否则保留全部 DMA 页、标记 `retired` 并返回 `DEVICE_UNSAFE`」。
- **测试目录与构建路径**：新增宿主测试须带标准 `@os01-test` 元信息头、在 `config/test-scenarios.json` 登记并通过 `make regen-test-catalog` 更新生成文件；所有临时构建目录路径不得包含 `=` 字符。

---

## 文件改动总览

| Task | 涉及文件 | 用途 |
|---|---|---|
| 1 | 新增 `kernel/include/arch/aarch64/rp1_eth.h`；修改 `kernel/include/arch/aarch64/rp1_xhci.h`（或 `rp1_pcie.h` 声明共享解码）、`kernel/arch/aarch64/platform/dtb_parse_rp1.c`、`kernel/arch/aarch64/platform/dtb.c`、`kernel/arch/aarch64/bus/rp1_pcie.c`、`hosttests/cases/test_aarch64_rp1_topology.c` | 解析 RP1 `ethernet@100000` DTB（含 `dtb.c` 接入与 7 条校验规则）、抽取共享 `aarch64_rp1_pcie_decode_bar1_dma()` 修复 BAR0 64 位偏移并补齐拓扑宿主测试 |
| 2 | 修改 `kernel/include/arch/aarch64/bcm2712_mip.h`、`kernel/arch/aarch64/intr/bcm2712_mip.c`、`kernel/include/arch/aarch64/rp1_irq.h`、`kernel/arch/aarch64/intr/rp1_irq.c`、`hosttests/cases/test_aarch64_rp1_irq.c` | 新增 `rp1_irq_release()`、`RP1_SLOT_RELEASING` 状态机、`gic_spi_get_state` `Active == 0` 静止校验、`abort_internal` 所有权修复与 `RP1_FN_OWNED` 共存保护 |
| 3 | 修改 `kernel/include/net/device.h`、`kernel/net/device.c`、`kernel/net/lwip.c`、`hosttests/mock/arch9/net_runtime.h`、`hosttests/cases/test_net_device.c` | 新增 `net_device_set_link()`、`dev->link_up` 同步、`ndev->adapter` 全路径 `RELEASE`/`ACQUIRE` 原子化与网络宿主测试 mock 补齐 |
| 4 | 新增 `kernel/include/driver/cadence_gem.h`、`kernel/driver/cadence_gem.c`、`hosttests/mock/arch9/cadence_gem_runtime.h`、`hosttests/cases/test_cadence_gem.c`；修改 `kernel/Makefile`、`hosttests/mk/net.mk`、`config/test-scenarios.json`（及 `make regen-test-catalog` 生成物） | 架构中立 Cadence GEM 核心驱动（非一致缓存行隔离收发、BCM54213PE PHY、错误恢复、安全停机）及完整白盒宿主测试 |
| 5 | 完善 `kernel/include/arch/aarch64/rp1_eth.h`；新增 `kernel/arch/aarch64/driver/rp1_eth.c`、`hosttests/cases/test_aarch64_rp1_eth.c`；修改 `kernel/arch/aarch64/boot/main.c`、`hosttests/mk/drivers.mk`、`config/test-scenarios.json`（及 `make regen-test-catalog` 生成物） | AArch64 RP1 平台胶水、早期 MMIO 映射、DMA/D-cache/`rp1_irq` 绑定、UDM `platform_driver`、`OS01_HAS_NET=0` 空桩、多平台构建、静态审计与 QEMU 回归 |
| 6 | 无代码改动（实机验证记录与提交切分） | RPi 5 物理硬件实测验收清单与原子提交切分方案 |

---

## Review Focus

1. **Task 1**：验证 BAR0 32-bit vs 64-bit 下 `aarch64_rp1_pcie_decode_bar1_dma(io, out)` 的偏移选择与非法 BAR0 类型拒收；验证 `dtb_parse_rp1.c` 完整落地设计 §4.1 的 7 条规则（含 `raspberrypi,5-model-b` 校验、`mac-address` 回退、`0x400000` 上限、直属/嵌套 `mdio` 子节点解析与无 `phy-handle` 单 PHY 回退）且在 `dtb.c` 的 `dtb_init()` 正确接线，栈帧 `<= 512 B`。
2. **Task 2**：验证 `rp1_irq_release(struct rp1_irq *irq, bool device_mask_verified)` 与 `RP1_FN_OWNED` 共存逻辑，确认不破坏整卡 MSI-X/`s_msi_win`；验证 `gic_spi_get_state()` `Active == 1` 或 `device_mask_verified == false` 时经 `abort_internal()` 标记 `RP1_SLOT_QUARANTINED` 并返回 `-EIO`；验证 `rp1_irq.c` 中 `irq_save`/`irq_restore` 在 `OS01_HOST_TEST` 下干净编译。
3. **Task 3**：验证 `device.c` 的 `#include "lwip/netif.h"` 位于 `#ifndef OS01_HOST_TEST` 门控内；验证 `lwip.c` 与 `device.c`（含 `net_receive()`、注销路径、`net_device_set_link()`）全部使用 `RELEASE`/`ACQUIRE` 原子访问 `adapter`，并同步维护 `dev->link_up`。
4. **Task 4**：逐项核对 `net_device_ops` 绑定 `xmit`/`poll_rx`/`get_link`/`stop`/`get_irq_count`、`GEM_USRIO = 0x3U`、`GEM_DCFG1.DBWDEF -> GEM_NCFGR.DBW` 映射、BCM54213PE `0x18`/`0x1C` Shadow Selector 写回、TX 恢复先 `THALT` 等 `TGO == 0` 再清 `TE`、`tx_fault` 守卫、`irq_commit` 失败清空 `inst->irq = NULL`，以及 `stop()` 的非 BSP `-EPERM`、`active_ops != 0` 返回 `-EAGAIN`、`GEM_NCR & (RE | TE) == 0` 读回校验。
5. **Task 5**：验证 `aarch64_boot_mmio_ctx_init`/`aarch64_boot_mmio_map` + `ARCH_PAGE_OFFSET`、`SUBSYS_INITCALL` + `register_subsys_deps(..., SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL, {"device-boot"}, 1)`、UDM `platform_driver("os01,rp1-eth")`；验证 `rpi5`/`qemu-virt`/`dragon-q8b`、`KERNEL_SELFTEST=1`（`OS01_HAS_NET=0`）、`BOOTAA64.EFI`、`x86_64` 与 QEMU 回归全部通过。

---

## 任务顺序与构建会话准备

Task 1、Task 2、Task 3 彼此独立，可顺序或并行实施；Task 4 依赖 Task 3 的 `net_device_set_link()`；Task 5 依赖 Task 1、Task 2、Task 4；Task 6 在 Task 1–5 全部验证通过后执行。

在仓库根目录启动同一 Bash 会话并初始化隔离构建目录（路径不含 `=`）：

```bash
a64_dir=$(mktemp -d /tmp/os01-rp1-eth-a64.XXXXXX)
a64_rpi5_dir=$(mktemp -d /tmp/os01-rp1-eth-rpi5.XXXXXX)
a64_q8b_dir=$(mktemp -d /tmp/os01-rp1-eth-q8b.XXXXXX)
a64_st_dir=$(mktemp -d /tmp/os01-rp1-eth-a64-st.XXXXXX)
evidence_dir=$(mktemp -d /tmp/os01-rp1-eth-evidence.XXXXXX)
```

---

### Task 1 — RP1 DTB 网卡节点解析与共享 BAR1/入站 DMA 窗口解码

**Files**

- 新增 `kernel/include/arch/aarch64/rp1_eth.h`（本任务先定义 DTB 描述符与解析/查询声明，Task 5 补入 `aarch64_rp1_eth_prepare()` 与 hosttest 钩子）
- 修改 `kernel/include/arch/aarch64/rp1_xhci.h`（声明共享 `aarch64_rp1_pcie_decode_bar1_dma()`，紧邻 `aarch64_rp1_pcie_resources()`，复用既有 `struct aarch64_rp1_pcie_io` 与 `struct aarch64_rp1_pcie_resources`）
- 修改 `kernel/arch/aarch64/platform/dtb_parse_rp1.c`
- 修改 `kernel/arch/aarch64/platform/dtb.c`（静态保存 `s_rp1_eth_desc`，在 `dtb_init()` 中调用解析并暴露 `aarch64_rp1_eth_desc_get()`）
- 修改 `kernel/arch/aarch64/bus/rp1_pcie.c`
- 修改 `hosttests/cases/test_aarch64_rp1_topology.c`（对应 `hosttests/mk/drivers.mk` 的 `rp1-topology` 链接组）

**Interfaces**

在 `kernel/include/arch/aarch64/rp1_eth.h` 定义（对齐设计 §4.1）：

```c
#ifndef ARCH_AARCH64_RP1_ETH_H
#define ARCH_AARCH64_RP1_ETH_H

#include <core/bootinfo.h>
#include <stdbool.h>
#include <stdint.h>

#define AARCH64_RP1_ETH_MMIO_MIN_SIZE 0x1000ULL
#define AARCH64_RP1_ETH_BAR1_LIMIT    0x400000ULL

enum aarch64_rp1_phy_mode {
    AARCH64_RP1_PHY_MODE_UNKNOWN    = 0,
    AARCH64_RP1_PHY_MODE_RGMII      = 1,
    AARCH64_RP1_PHY_MODE_RGMII_ID   = 2,
    AARCH64_RP1_PHY_MODE_RGMII_RXID = 3,
    AARCH64_RP1_PHY_MODE_RGMII_TXID = 4,
};

struct aarch64_rp1_eth_desc {
    bool     valid;
    uint64_t rc_reg_base;      /* BCM2712 RC 寄存器物理基址（用于解码 BAR1/DMA） */
    uint64_t rc_reg_size;
    uint64_t rp1_child_base;   /* RP1 ranges 子域起始地址 */
    uint64_t eth_offset;       /* 相对 BAR1 偏移，预期 0x100000 */
    uint64_t eth_size;         /* 预期 0x4000 */
    bool     irq_valid;
    uint32_t irq_source;       /* 预期 RP1_INT_ETH = 6 */
    uint32_t irq_flags;        /* 预期 IRQ_TYPE_LEVEL_HIGH = 4 */
    bool     has_mac;
    uint8_t  mac[6];
    uint8_t  phy_mode;         /* enum aarch64_rp1_phy_mode，缺省 RGMII_ID */
    bool     has_phy_addr;
    uint8_t  phy_addr;         /* 0..31，预期 1 */
};

int aarch64_dtb_parse_rp1_eth(const void *blob, uint32_t size,
                              struct aarch64_rp1_eth_desc *out);

const struct aarch64_rp1_eth_desc *aarch64_rp1_eth_desc_get(void);

int aarch64_rp1_eth_prepare(const struct boot_context *ctx);

#endif /* ARCH_AARCH64_RP1_ETH_H */
```

在 `kernel/include/arch/aarch64/rp1_xhci.h` 紧邻 `aarch64_rp1_pcie_resources()` 新增共享声明（对齐设计 §4.2）：

```c
/* 共享 RP1 BAR1 物理基址与入站 DMA 窗口解码（按 BAR0 宽度动态定位 BAR1 偏移） */
int aarch64_rp1_pcie_decode_bar1_dma(const struct aarch64_rp1_pcie_io *io,
                                     struct aarch64_rp1_pcie_resources *out);
```

**Steps**

- [ ] **1.1 抽取共享 BAR1/DMA 解码函数**：在 `kernel/arch/aarch64/bus/rp1_pcie.c` 实现 `aarch64_rp1_pcie_decode_bar1_dma(const struct aarch64_rp1_pcie_io *io, struct aarch64_rp1_pcie_resources *out)`：
  - 校验 `io`、`out` 及回调非空；按既有 `aarch64_rp1_pcie_endpoint()` 逻辑读取 BCM2712 RC 出站窗口、入站 BAR2/UBUS DMA 窗口（上限截断于 `AARCH64_RP1_DMA_HARD_LIMIT = 0xC0000000ULL`）并选通 RP1 endpoint 配置空间。
  - 先读取配置空间 `0x10U` 判定 BAR0 类型 `b0t = (bar0_lo >> 1) & 0x3U`；若 `b0t != 0U && b0t != 2U`（如保留值或 1M 遗留型）则直接返回 `-EINVAL`。
  - 计算 `bar1_off = (b0t == 2U) ? 0x18U : 0x14U`，读取 BAR1 低/高 32 位，校验为内存 BAR、非零、非全 `0xFFFFFFFF`、落在 RC 出站窗口内且不溢出，填充 `out` 并置 `out->valid = true`。
  - 改造既有 `aarch64_rp1_pcie_resources(desc, io, out)` 复用 `aarch64_rp1_pcie_decode_bar1_dma(io, out)`，消除硬编码 `0x14U/0x18U` 的隐蔽缺陷。
- [ ] **1.2 扩展 `dtb_parse_rp1.c` 并接入 `dtb.c`**：
  - 在 `kernel/arch/aarch64/platform/dtb_parse_rp1.c` 实现 `aarch64_dtb_parse_rp1_eth()`，严格落地设计 §4.1 的 7 条规则：
    1. 校验根节点 `compatible` 包含 `"raspberrypi,5-model-b"`，否则返回 `-ENODEV`。
    2. 复用既有 RP1 拓扑遍历定位 BCM2712 RC（提取 `rc_reg_base`、`rc_reg_size`）及 `rp1` 节点（记录 `rp1_phandle` 与 `rp1_child_base`）。
    3. 在 `rp1` 子节点下匹配 `compatible` 含 `"raspberrypi,rp1-gem"` 或 `"cdns,macb"` 且 `status` 为 `"okay"` 或缺失的节点；若发现多个启用节点则返回 `-EINVAL`；若无启用节点返回 `-ENODEV`。
    4. 解析 `reg` 经 `rp1` `ranges` 计算 `eth_offset` 与 `eth_size`，校验 `eth_size >= 0x1000` 且 `eth_offset + eth_size <= 0x400000`（DTB 阶段常量上限，对齐设计 §4.1）。
    5. 解析 `interrupts`（2-cell：`source < AARCH64_RP1_NUM_IRQS` 且 `flags == 4`）并校验节点有效中断父节点 `eff_intr_parent == rp1_phandle`，满足则置 `irq_valid = true`；缺失或不合法时置 `irq_valid = false`（允许后续降级为 `NIC_POLL`）。
    6. 解析 MAC：优先 `local-mac-address`（6 字节且非全零、单播 `(mac[0] & 1) == 0`、非全 `0xFF`），若缺失或无效则回退读 `mac-address` 并做同样校验；均无效时 `has_mac = false`（后续由驱动读硬件 `SA1B`/`SA1T`）。
    7. 解析 `phy-mode` 字符串（缺省默认 `AARCH64_RP1_PHY_MODE_RGMII_ID`）；解析 `phy-handle`（单 cell phandle）并在 `rp1_eth` 直属子节点或 `mdio` 子节点下匹配 `ethernet-phy@N`（`#size-cells = 0` 下读取单 cell `reg <= 31`）；若无 `phy-handle` 且仅发现 1 个合法候选 PHY 子节点则回退采用该节点。解析辅助表放入静态 scratch 存储，确保栈帧远低于 512 B。
  - 在 `kernel/arch/aarch64/platform/dtb.c` 静态定义 `static struct aarch64_rp1_eth_desc s_rp1_eth_desc;`，在 `dtb_init()` 中（紧邻 `aarch64_dtb_parse_rp1_xhci` / `rp1_irq`）调用 `aarch64_dtb_parse_rp1_eth(blob, size, &s_rp1_eth_desc)`，并实现 `const struct aarch64_rp1_eth_desc *aarch64_rp1_eth_desc_get(void)`（返回 `s_rp1_eth_desc.valid ? &s_rp1_eth_desc : NULL`）。
- [ ] **1.3 补充宿主测试**：在 `hosttests/cases/test_aarch64_rp1_topology.c` 增加用例：
  - 正常 RPi 5 DTB（`"raspberrypi,5-model-b"`、`"raspberrypi,rp1-gem", "cdns,macb"`、`reg = <0xc0 0x40100000 0x0 0x4000>`、`interrupts = <6 4>`、`phy-mode = "rgmii-id"`、`local-mac-address`、直属 `ethernet-phy@1`）正确解析全部字段（含 `rc_reg_base`/`rc_reg_size`/`rp1_child_base`）。
  - 旧版仅 `"cdns,macb"` + `mac-address` 回退 + 缺省 `phy-mode` 默认 `RGMII_ID` + `mdio { ethernet-phy@1 { reg = <1>; }; }` 嵌套子节点及无 `phy-handle` 单候选 PHY 回退。
  - 负面用例：非 RPi 5 根节点返回 `-ENODEV`、多启用 eth 节点返回 `-EINVAL`、`status = "disabled"`、`eff_intr_parent != rp1_phandle` 置 `irq_valid = false`、多播/全零 MAC 拒绝、`eth_offset + eth_size > 0x400000` 拒绝。
  - BAR0 为 32-bit（BAR1 在 `0x14`）与 BAR0 为 64-bit（BAR1 在 `0x18`）两种配置空间下 `aarch64_rp1_pcie_decode_bar1_dma()` 与 `aarch64_rp1_pcie_resources()` 均返回正确 BAR1 基址与 DMA 上限，非法 BAR0 类型返回 `-EINVAL`。

**Verification**

```bash
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_rp1_topology test_aarch64_rp1_xhci"
make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_dir" kernel
python3 qemutests/stack_frame_audit.py --elf "$a64_dir/artifacts/kernel.elf" --llvm-objdump llvm-objdump --limit 512
```

---

### Task 2 — `rp1_irq_release()` 安全释放与 `bcm2712_mip` Active 状态静止校验

**Files**

- 修改 `kernel/include/arch/aarch64/bcm2712_mip.h`
- 修改 `kernel/arch/aarch64/intr/bcm2712_mip.c`
- 修改 `kernel/include/arch/aarch64/rp1_irq.h`
- 修改 `kernel/arch/aarch64/intr/rp1_irq.c`
- 修改 `hosttests/cases/test_aarch64_rp1_irq.c`

**Interfaces**

在 `kernel/include/arch/aarch64/bcm2712_mip.h` 新增：

```c
/* 通过 gic_spi_get_state(gic_dev_current(), route->intid, &st) 检查 !st.pending && !st.active */
bool bcm2712_mip_is_quiescent(const struct bcm2712_mip_route *route);
```

在 `kernel/include/arch/aarch64/rp1_irq.h` 新增（对齐现有 `struct rp1_irq` 与设计 §4.6）：

```c
/* 安全释放已 commit 的 RP1 MSI-X 槽位：
 * - device_mask_verified 为 true 且确认硬件屏蔽、PBA 静止、GIC !pending && !active 时，
 *   经 abort_internal() 恢复表项、回收静态槽位并返回 0；
 * - 任一步无法确认静止（或 device_mask_verified == false）时，将槽位标记为
 *   RP1_SLOT_QUARANTINED 并返回 -EIO（由上层驱动转为 DEVICE_UNSAFE）。
 */
int rp1_irq_release(struct rp1_irq *irq, bool device_mask_verified);
```

**Steps**

- [ ] **2.1 强化 `bcm2712_mip.c` 静止校验**：
  - 实现 `bcm2712_mip_is_quiescent(const struct bcm2712_mip_route *route)`：获取 `struct gic_dev *dev = gic_dev_current();`，调用 3 参数 `gic_spi_get_state(dev, route->intid, &st)`，仅当 `dev != NULL && rc == 0 && !st.pending && !st.active` 返回 `true`。
  - 升级 `bcm2712_mip_clear_probe()`，同样通过 `gic_spi_get_state()` 同时校验 `!st.pending && !st.active`，防止仍处于 Active 的探针中断被误判为静止。
- [ ] **2.2 修复 `rp1_irq.c` 状态机、所有权与宿主测试兼容**：
  - 在槽位状态枚举增加 `RP1_SLOT_RELEASING = 4`；所有对 `slot->state` 的发布使用 `__atomic_store_n(..., __ATOMIC_RELEASE)`，ISR 分发读取使用 `__atomic_load_n(..., __ATOMIC_ACQUIRE)`。
  - 修复 `abort_internal()`：仅当 `s_uncommitted == slot` 时才清空 `s_uncommitted = NULL`，避免误清其他槽位的未提交状态。
  - 保护 `RP1_FN_OWNED` 共存：当多个驱动（如 `rp1_xhci` 与 `rp1_eth`）共享 RP1 MSI-X 功能所有权时，单个槽位 `abort` 或 `release` 仅屏蔽并回收/隔离本槽位（APB 源掩码、MSI-X 表项掩码、`slot->mip_route`），**绝不**在仍有其他活跃槽位（`PREPARED`/`COMMITTED`/`QUARANTINED`）时关闭整卡 PCIe MSI-X Enable 或销毁 `s_msi_win`。
  - 为 `rp1_irq.c` 中的本地关中断原语提供 `#ifdef OS01_HOST_TEST` 兼容空桩（`static inline uint64_t rp1_irq_local_save(void) { return 0; }` / `rp1_irq_local_restore(uint64_t)`），非宿主构建调用 `<arch/irq.h>` 的 `irq_save()` / `irq_restore()`，确保 `hosttests/mk/intr.mk` 无需改动即可干净编译。
  - 注：`rp1_irq_prepare()..commit/abort` 全程的关中断区间由调用方 `rp1_eth.c` 以 `irq_save()`/`irq_restore()` 包裹（对齐设计 §4.6）。
- [ ] **2.3 实现 `rp1_irq_release(struct rp1_irq *irq, bool device_mask_verified)`**：
  - 校验 `irq != NULL` 且指向 `s_slots[]` 内的已提交槽位（`RP1_SLOT_COMMITTED`）；无效参数返回 `-EINVAL`。
  - 在 `rp1_irq_local_save()` 保护下将 `slot->state` 原子切为 `RP1_SLOT_RELEASING`（阻断新 ISR 分发）。
  - 复用 `abort_internal(slot, device_mask_verified)` 执行：屏蔽 RP1 APB 源、屏蔽并读回 MSI-X 表项 Mask 位、调用 `bcm2712_mip_disable(&slot->mip_route)`、校验 PBA 位清零及 `bcm2712_mip_is_quiescent(&slot->mip_route)`（带短有界等待，如 2 ms 确认 pending/active 归零）。
  - 若 `device_mask_verified == false` 或任一静止校验失败：`bcm2712_mip_release(&slot->mip_route, false)`，置 `slot->state = RP1_SLOT_QUARANTINED`，返回 `-EIO`。
  - 若全部静止：调用 `bcm2712_mip_release(&slot->mip_route, true)`，恢复保存的 APB/MSI-X 表项并将静态槽位清零 `memset(slot, 0, sizeof(*slot))`（回 `RP1_SLOT_FREE`，不调用 `kfree`），返回 `0`。
- [ ] **2.4 扩充 `hosttests/cases/test_aarch64_rp1_irq.c`**：
  - 正常 `prepare -> commit -> release(true)` 回收静态槽位，且同一槽位可再次 `prepare -> commit` 复用。
  - `release(false)`（调用方未确认设备屏蔽）进入 `RP1_SLOT_QUARANTINED` 并返回 `-EIO`。
  - GIC `st.active == 1` 或 `st.pending == 1` 滞留时 `release(true)` 进入 `RP1_SLOT_QUARANTINED` 并返回 `-EIO`。
  - 双槽共存场景（模拟 xHCI source 31 + eth source 6）：释放 eth 槽位后 xHCI 槽位仍保持 `COMMITTED`、整卡 MSI-X 与 `s_msi_win` 完好且 xHCI 中断可正常触发；对槽位 B 的 `abort` 不清槽位 A 的状态。

**Verification**

```bash
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_rp1_irq test_aarch64_bcm2712_mip"
make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_dir" kernel
```

---

### Task 3 — 网络层链路变更通知 `net_device_set_link()` 与 `ndev->adapter` 原子发布

**Files**

- 修改 `kernel/include/net/device.h`
- 修改 `kernel/net/device.c`
- 修改 `kernel/net/lwip.c`
- 修改 `hosttests/mock/arch9/net_runtime.h`
- 修改 `hosttests/cases/test_net_device.c`

**Interfaces**

在 `kernel/include/net/device.h` 新增：

```c
/* 通知网络栈底层物理链路状态变更（同步 dev->link_up 并通知 lwIP netif） */
void net_device_set_link(struct net_device *dev, bool up);
```

**Steps**

- [ ] **3.1 全面原子化 `ndev->adapter` 的发布、读取与解绑**：
  - 在 `kernel/net/lwip.c`：绑定 `nif` 到 `ndev` 时使用 `__atomic_store_n(&ndev->adapter, nif, __ATOMIC_RELEASE)`，解绑时使用 `__atomic_store_n(&ndev->adapter, NULL, __ATOMIC_RELEASE)`，读取点统一 `__atomic_load_n(&ndev->adapter, __ATOMIC_ACQUIRE)`。
  - 在 `kernel/net/device.c`：将 `net_receive()`（`:175`）读取 `dev->adapter` 升级为 `__atomic_load_n(&dev->adapter, __ATOMIC_ACQUIRE)`；将注册/注销路径（`:92, :118`）写 `dev->adapter = NULL` 升级为 `__atomic_store_n(&dev->adapter, NULL, __ATOMIC_RELEASE)`。
- [ ] **3.2 实现 `net_device_set_link()`**：
  - 在 `kernel/net/device.c` 既有 `#ifndef OS01_HOST_TEST` 块内（`:10-13`）增加 `#include "lwip/netif.h"`（确保 hosttests 的 `NET_HOST_CFLAGS` 无需引入 `thirdpart/lwip/src/include` 即可经 `net_runtime.h` 编译）。
  - 实现 `net_device_set_link(struct net_device *dev, bool up)`：
    - 若 `dev == NULL` 直接返回。
    - 同步更新 `dev->link_up = up;`（或原子存储）。
    - `struct netif *nif = __atomic_load_n(&dev->adapter, __ATOMIC_ACQUIRE);`
    - 若 `nif == NULL` 直接返回（允许在 lwIP 尚未 attach 时安全调用）。
    - 仅当 `up != (bool)netif_is_link_up(nif)` 时调用 `up ? netif_set_link_up(nif) : netif_set_link_down(nif)`，避免重复广播或无意义状态抖动。
- [ ] **3.3 补齐宿主测试 mock 与用例**：
  - 在 `hosttests/mock/arch9/net_runtime.h` 补齐：
    - `netif_set_link_down(struct netif *netif)`（清除 `NETIF_FLAG_LINK_UP` 并递增测试计数钩子）；
    - `#define netif_is_link_up(netif) ((((netif)->flags & NETIF_FLAG_LINK_UP) != 0) ? 1 : 0)`（与真实 lwIP 语义保持一致）。
  - 在 `hosttests/cases/test_net_device.c` 增加测试：`adapter == NULL` 时 `net_device_set_link` 正确更新 `dev->link_up` 且不空指针解引用；`adapter` 绑定后 `up -> down -> up` 正确同步 `dev->link_up` 与 `NETIF_FLAG_LINK_UP`，且重复同态调用幂等不重复触发 `netif_set_link_up/down`。

**Verification**

```bash
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_net_device test_net_lwip test_socket_net_readiness"
make PROFILE=x86_64-clang kernel
make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_dir" kernel
```

---

### Task 4 — 架构中立 Cadence GEM 核心驱动（`cadence_gem`）与宿主测试套件

**Files**

- 新增 `kernel/include/driver/cadence_gem.h`
- 新增 `kernel/driver/cadence_gem.c`
- 修改 `kernel/Makefile`（将 `driver/cadence_gem.c` 加入 `ifneq ($(ARCH_ENABLE_LWIP),0)` 门控下的 `NEUTRAL_KERNEL_C_SOURCES`，紧邻 `driver/virtio_net_mmio.c`）
- 新增 `hosttests/mock/arch9/cadence_gem_runtime.h`（复用 `net_runtime.h` 并补齐 `PBUF_RAW`/`PBUF_POOL`/`pbuf_alloc()`/`pbuf_free()`/`sys_mbox_wake()` 与 `arch_cpu_id()` 桩，供 `cadence_gem_production.o` 宿主测试编译）
- 新增 `hosttests/cases/test_cadence_gem.c`
- 修改 `hosttests/mk/net.mk`（新增 `cadence_gem_production.o`、`LINK_GROUP_cadence-gem` 与 `test-cadence-gem` 目标，链接 `cadence_gem_production.o`、`net_device_production.o` 与 `$(LIBC_OBJS)`）
- 修改 `config/test-scenarios.json` 并运行 `make regen-test-catalog`

**Interfaces**

在 `kernel/include/driver/cadence_gem.h` 定义完整平台解耦接口：

```c
enum cadence_gem_dma_dir {
    CADENCE_GEM_DMA_TO_DEVICE          = 0, /* dc cvac + dsb sy */
    CADENCE_GEM_DMA_FROM_DEVICE_PREP   = 1, /* dc civac + dsb sy */
    CADENCE_GEM_DMA_FROM_DEVICE_DONE   = 2, /* dc ivac + dsb sy */
};

enum cadence_gem_phy_mode {
    CADENCE_GEM_PHY_MODE_UNKNOWN    = 0,
    CADENCE_GEM_PHY_MODE_RGMII      = 1,
    CADENCE_GEM_PHY_MODE_RGMII_ID   = 2,
    CADENCE_GEM_PHY_MODE_RGMII_RXID = 3,
    CADENCE_GEM_PHY_MODE_RGMII_TXID = 4,
};

struct cadence_gem_dma_buf {
    void    *va;
    uint64_t pa;
    size_t   size;
    void    *handle;   /* 平台页句柄（用于 free） */
};

struct cadence_gem_platform_ops {
    uint32_t (*read32)(void *ctx, uint32_t off);
    void     (*write32)(void *ctx, uint32_t off, uint32_t val);

    int  (*dma_alloc)(void *ctx, size_t size, size_t align, struct cadence_gem_dma_buf *out);
    void (*dma_free)(void *ctx, const struct cadence_gem_dma_buf *buf);
    void (*dma_sync)(void *ctx, void *va, size_t len, enum cadence_gem_dma_dir dir);

    void     (*udelay)(void *ctx, uint32_t us);
    uint64_t (*monotonic_ms)(void *ctx);
    bool     (*is_bsp)(void *ctx);

    /* 可选中断回调（均为空时直接进入 NIC_POLL） */
    int  (*irq_prepare)(void *ctx, void (*isr)(void *), void *isr_arg, void **irq_out);
    int  (*irq_commit)(void *ctx, void *irq);
    int  (*irq_abort)(void *ctx, void *irq, bool device_mask_verified);
    int  (*irq_release)(void *ctx, void *irq, bool device_mask_verified);
};

struct cadence_gem_config {
    const char *name;                       /* 仅作驱动实例日志标识（net_device_register 会分配 "eth%d"） */
    uint32_t    dcache_line_size;           /* 运行时 CTR_EL0.DminLine，须 <= 64 且整除 64 */
    bool        has_mac;
    uint8_t     mac[6];
    uint8_t     phy_mode;                   /* enum cadence_gem_phy_mode */
    bool        has_phy_addr;
    uint8_t     phy_addr;                   /* 0..31 */
    const struct cadence_gem_platform_ops *ops;
    void       *ops_ctx;
};

struct cadence_gem_dev;

int cadence_gem_probe(const struct cadence_gem_config *cfg, struct cadence_gem_dev **out);
int cadence_gem_remove(struct cadence_gem_dev *dev);
```

**Steps**

- [ ] **4.1 定义寄存器与描述符布局**：
  - 定义设计方案 §4.3.1 的全部寄存器偏移与位域常量：`GEM_NCR (0x0000)`、`GEM_NCFGR (0x0004)`、`GEM_NSR (0x0008)`、`GEM_USRIO (0x000C)`（`GEM_USRIO_RGMII = 1U << 0`、`GEM_USRIO_CLKEN = 1U << 1`）、`GEM_DMACFG (0x0010)`、`GEM_TSR (0x0014)`、`GEM_RBQP (0x0018)`、`GEM_TBQP (0x001C)`、`GEM_RSR (0x0020)`、`GEM_ISR (0x0024)`、`GEM_IER (0x0028)`、`GEM_IDR (0x002C)`、`GEM_IMR (0x0030)`、`GEM_MAN (0x0034)`、`GEM_HRB/HRT (0x0080/0x0084)`、`GEM_SA1B/SA1T (0x0088/0x008C)`、`GEM_SA2B..SA4T (0x0090..0x00A4)`、`GEM_MID (0x00FC)`、`GEM_DCFG1 (0x0280)`、`GEM_DCFG6 (0x0294)`、`GEM_TBQPH (0x04C8)`、`GEM_RBQPH (0x04D4)`、`GEM_IDR_Q(q) (0x0620 + 4 * (q - 1))`。
  - `GEM_INT_ENABLED_MASK = GEM_INT_RCOMP | GEM_INT_RXUBR | GEM_INT_ROVR`（严禁使能 `GEM_INT_TCOMP`）。
  - `struct gem_desc { uint32_t addr; uint32_t ctrl; };` 配 `_Static_assert(sizeof(struct gem_desc) == 8, ...)`。
  - 环常量：`GEM_RING_SIZE = 64`、`GEM_DESCS_PER_LINE = 8`、`GEM_BUF_STRIDE = 2048`、`GEM_POLL_BATCH = 16`。
- [ ] **4.2 实现探测与严格 8 步初始化（`cadence_gem_probe`）**：
  1. 校验 `cfg` 与必填回调、`dcache_line_size > 0 && dcache_line_size <= 64 && (64 % dcache_line_size) == 0`（否则 `-ENOTSUP`）；读 `GEM_MID` 校验 `mid != 0xFFFFFFFFU && ((mid >> 16) & 0xFFFU) >= 2U`；读 `GEM_DCFG1` 记录 `irq_clear_on_read` 并显式映射 `dbwdef = (dcfg1 >> 25) & 0x7U` 至 `ncfgr_dbw`（`4->2`, `2->1`, 其余 `0`）；读 `GEM_DCFG6` 记录 `queue_mask`。
  2. 静止硬件：写 `GEM_IDR = 0xFFFFFFFFU`；对 `q = 1..7` 中 `queue_mask & (1U << q)` 置位队列写 `GEM_IDR_Q(q) = 0xFFFFFFFFU`；写 `GEM_NCR = GEM_NCR_THALT`；有界等待 `GEM_TSR & GEM_TSR_TGO` 清零（10 ms，每步 `udelay(10)`，超时返回 `-ETIMEDOUT`）；读清 `GEM_ISR`（`!irq_clear_on_read` 时 W1C）、W1C `GEM_TSR` 与 `GEM_RSR`、写 `GEM_NCR = GEM_NCR_CLRSTAT`。
  3. MAC 地址确定：优先 `cfg->has_mac`，否则从 `GEM_SA1B`/`GEM_SA1T` 还原并校验非全零、单播、非全 `0xFF`，无效返回 `-EINVAL`。
  4. 基础寄存器配置：写 `GEM_USRIO = 0x3U`；写 `GEM_NCFGR = CLK_DIV128 | (ncfgr_dbw << 21) | DRFCS | RLCE | FD | GBE`；清零 `HRB/HRT/SA2..SA4`；先写 `SA1B` 再写 `SA1T`；写 `GEM_DMACFG`（`FBLDO=16, RXBMS=3, TXPBMS=1, DRBS=32, DDRP=1`，清零 `ADDR64/RXEXT/TXEXT/TXCOEN`）；写 `TBQPH=0, RBQPH=0`。
  5. MDIO 与 PHY 初始化（`mdio_lock` 保护，5 ms `NSR_IDLE` 超时）：置 `GEM_NCR_MPE`；定位 PHY 地址（`cfg->has_phy_addr` 优先，否则扫 `0..31`）；识别 BCM54213PE（`PHYID1 == 0x600d && (PHYID2 & 0xfff0) == 0x84a0`）后按 `phy_mode` 精确写回：
     - RX 延时：`AUXCTL` `0x18` shadow `0x07` → `(val & ~0x0007U) | 0x8000U | 0x0007U`（bit 8 `0x0100U`）；
     - TX 延时：Shadow `0x1C` selector `0x03` → `0x8000U | (0x03U << 10) | (val & 0x03FFU)`（bit 9 `0x0200U`）。
     - 清除 `BMCR_PDOWN` / `BMCR_ISOLATE`，使能自协商；最多 200 ms 有界等待链路，读取速率/双工并同步至 `GEM_NCFGR`。
  6. 分配 66 页 DMA（RX 环 1 页 + TX 环 1 页 + RX 缓冲 32 页 + TX 缓冲 32 页，校验所有 PA `< 0x100000000ULL` 且 64 字节对齐）：初始化 RX 环（56 项 `USED=0` + 8 项哨兵 `USED=1`，slot 63 `WRAP=1`）并 `TO_DEVICE` 同步全环；初始化 TX 环（64 项 `TX_USED=1`，slot 63 `TX_WRAP=1`）并 `TO_DEVICE` 同步全环；对 56 个初始 RX 缓冲执行 `FROM_DEVICE_PREP`；写 `GEM_RBQP`、`GEM_TBQP`。
  7. 中断接入与降级：若 `ops->irq_prepare != NULL`，先尝试 `irq_prepare`。成功则置 `GEM_NCR |= RE | TE`、写 `GEM_IER = GEM_INT_ENABLED_MASK` 并 `irq_commit`；若 `irq_commit` 失败，写 `GEM_IDR = 0xFFFFFFFFU`，按 `GEM_INT_ENABLED_MASK` 校验 `GEM_IMR` 后调 `irq_abort`，**无论 `irq_abort` 返回 `0` 还是 `-EIO` 均清空 `inst->irq = NULL`**，降级 `NIC_POLL`。若 `irq_prepare` 失败或无中断回调，保持 `GEM_IDR = 0xFFFFFFFFU`，置 `RE | TE` 进入 `NIC_POLL` 并 `log_warn`。
  8. 注册 `struct net_device`：将确定的 6 字节 MAC 写入 `ndev->mac[6]`，`ndev->mtu = 1500`，`ndev->link_up = inst->link_up`，`ndev->ops` 绑定真实接口 `xmit` / `poll_rx` / `get_link` / `stop` / `get_irq_count`（`kernel/include/net/device.h:24-30`）；注册失败执行完整回滚停机。
- [ ] **4.3 实现 RX 缓存行批量哨兵协议与 `poll_rx`**：
  - 栈上 `struct pbuf *batch[GEM_POLL_BATCH]`（128 B）。
  - `rx_lock` 内对 `rx_head` 所在 64 B 行 `L` 执行 `FROM_DEVICE_DONE`，消费期间不写行 `L`；遇到 `USED=1` 且 `SOF && EOF && 14 <= len <= 1518`（非 `SOF|EOF`、短于 14 B 或超 1518 B 帧直接丢弃并计错）则对缓冲 `[0, len)` 执行 `FROM_DEVICE_DONE` 并拷贝至 `pbuf_alloc(PBUF_RAW, len, PBUF_POOL)`；推进 `rx_head = (rx_head + 1) & 63`。
  - 每消费满 8 项（`(rx_head & 7) == 0`），重武装上一哨兵行 `S = rx_sentinel_line`（8 个 2048 B 缓冲 `FROM_DEVICE_PREP` → 写 8 个描述符 `USED=0`、slot 63 置 `WRAP` → 行 `S` 64 B `TO_DEVICE`），更新 `rx_sentinel_line = L`。
  - 若 `GEM_RSR & (BNA | OVR)` 置位则 W1C 恢复；解锁后逐一递交 `net_receive(dev, p)`。
  - 在 `poll_rx` 尾部顺带执行轻量 TX 回收（`tx_try_reclaim`）及 1 Hz 周期 PHY 链路轮询（变化时同步 `GEM_NCFGR` 的 1000M/100M/10M 速率与双工位，并调用 `net_device_set_link(dev, link_up)`）。
- [ ] **4.4 实现 TX 同缓存行独占提交协议与错误恢复（`xmit`）**：
  - 校验 `p && p->tot_len > 0`；超 `1518` 返回 `-EMSGSIZE`。
  - `op_enter` + `spin_lock_irqsave(&tx_lock)` 后：
    - **前置 `tx_fault` 守卫**：若 `inst->tx_fault` 为真，立即解锁并 `op_leave` 返回 `-EIO`。
    - 检查 `GEM_TSR & (TUND | RLE | BEX | HRESP)`：若置位，严格按设计 §4.6 第 3 步顺序执行完整 TX 环重置：**先置 `GEM_NCR_THALT` 并有界等待 `GEM_TSR_TGO == 0`（2 ms，超时置 `inst->tx_fault = true` 返回 `-EIO`），再清 `GEM_NCR_TE`** → 全 64 项重初始化为 `TX_USED=1` + `TO_DEVICE` 同步 → `tx_head = tx_tail = tx_inflight = 0` → 重写 `TBQP`/`TBQPH=0` → W1C `TSR` → 重新置位 `GEM_NCR_TE`。
    - 调用 `tx_reclaim_locked()`。
    - 同缓存行独占判定：当 `tx_inflight > 0` 且 `((tx_head & 7U) != 0U || (tx_tail & ~7U) == (tx_head & ~7U))` 时，关中断有界轮询上限 `100 µs`；超时直接返回 `-EBUSY`。
    - 拷贝帧至 `tx_buf_va[tx_head]`（< 60 B 补零至 60 B）→ 缓冲 `TO_DEVICE` → 写 `desc[tx_head]`（`TXCTRL_USED=0`, `TXCTRL_LAST`, slot 63 置 `WRAP`）→ 所在 64 B 行 `TO_DEVICE` → 更新 `tx_head`/`tx_inflight` → 写 `GEM_NCR |= GEM_NCR_TSTART`。
- [ ] **4.5 实现 ISR 与安全停机（`stop` / `cadence_gem_remove`）**：
  - ISR 读 `GEM_ISR`（`!irq_clear_on_read` 时 W1C），若命中 `GEM_INT_ENABLED_MASK` 则递增 `irq_count` 并唤醒网络接收队列（`sys_mbox_wake()`）。
  - `stop()` 严格遵循设计 §4.7 契约：
    1. 非 BSP（`ops->is_bsp && !ops->is_bsp(ops_ctx)`）直接返回 `-EPERM`。
    2. `op_lock` 下检查：若 `inst->retired` 为真返回 `DEVICE_UNSAFE`；若 `inst->reset_confirmed` 为真幂等返回 `0`；先置 `inst->ready = false` 停止新准入，若 `inst->active_ops != 0` 则保持 `ready = false` 并**立即返回 `-EAGAIN`**（不阻塞自旋）。
    3. 写 `GEM_IDR = 0xFFFFFFFFU`（及 `queue_mask` 多队列 `GEM_IDR_Q`），读回 `GEM_IMR` 按 `(imr & GEM_INT_ENABLED_MASK) == GEM_INT_ENABLED_MASK` 判定 `device_mask_verified`。
    4. 若 `inst->irq != NULL`，调用 `irq_rc = ops->irq_release(ops_ctx, inst->irq, device_mask_verified)` 并置 `inst->irq = NULL`；若 `irq_rc != 0` 记 `irq_quiescent = false`。
    5. 写 `GEM_NCR = GEM_NCR_THALT`（同时清 `RE | TE`），有界等待 `GEM_TSR & GEM_TSR_TGO == 0`（10 ms）并读回确认 `(GEM_NCR & (GEM_NCR_RE | GEM_NCR_TE)) == 0`。
    6. 仅当 `device_mask_verified && irq_quiescent && dma_stopped` 全部为真时，释放全部 66 页 DMA、置 `inst->reset_confirmed = true` 并返回 `0`；否则保留全部 DMA 页、置 `inst->retired = true` 并返回 `DEVICE_UNSAFE`。
- [ ] **4.6 编写白盒宿主测试 `hosttests/cases/test_cadence_gem.c` 并接入测试目录**：
  - 新增 `hosttests/mock/arch9/cadence_gem_runtime.h`（包含 `net_runtime.h` 并补充 `PBUF_RAW`、`PBUF_POOL`、`pbuf_alloc()`、`pbuf_free()`、`sys_mbox_wake()` 桩）。
  - `test_cadence_gem.c` 带标准 `@os01-test` 元信息（`id: test_cadence_gem`、`subsystem: net`、`link: cadence-gem`），完整覆盖设计 §5.1 矩阵：
    1. `dcache_line_size == 128` 返回 `-ENOTSUP`；`GEM_MID` 无效拒收；`GEM_DCFG1.DBWDEF`（1/2/4）映射 `GEM_NCFGR.DBW`（0/1/2）；`GEM_USRIO == 0x3U`；`GEM_DCFG6` 多队列 `GEM_IDR_Q` 屏蔽；`IRQCOR = 1`（读清不 W1C）与 `IRQCOR = 0`（W1C）两条 ISR 路径。
    2. BCM54213PE `rgmii-id` / `rgmii-rxid` / `rgmii-txid` / `rgmii` 精确 shadow `0x18` / `0x1C` 写回校验（验证高 6 位 selector 不被破坏）；1000M / 100M / 10M 链路速率切换同步 `GEM_NCFGR` 并触发 `net_device_set_link` 双向切换。
    3. RX 缓存行批量哨兵协议：连续收包 1..70 帧（跨越 8 槽行边界与 slot 63 -> 0 回绕），断言消费期零写当前行、每 8 槽才重武装上一哨兵行、D-cache 顺序正确、`GEM_POLL_BATCH = 16` 分批递交、短帧（< 14 B）/超长帧（> 1518 B）/非 `SOF|EOF` 丢弃、`BNA | OVR` 恢复。
    4. TX 同缓存行独占协议：同行提交在 `100 µs` 内完成回收与超时返回 `-EBUSY`（不脏写硬件行）；跨缓存行边界允许最多 2 帧在途（含 slot 63 -> 0 回绕）；短帧自动零填充至 60 B；超 1518 B 返回 `-EMSGSIZE`。
    5. TX 致命错误恢复：`TUND | RLE | BEX | HRESP` 严格按「先 `THALT` 等 `TGO==0` 再清 `TE`」触发完整环重置与重新发包；`TGO` 停机超时置 `tx_fault = true` 且后续 `xmit()` 立即返回 `-EIO`。
    6. 中断与安全停机：`GEM_INT_ENABLED_MASK` 不含 `TCOMP`；`irq_prepare` 失败降级 `NIC_POLL`；`irq_commit` 失败调 `irq_abort` 并清 `inst->irq = NULL` 后降级 `NIC_POLL`；`stop()` 非 BSP 返回 `-EPERM`、`active_ops != 0` 返回 `-EAGAIN`、`GEM_IMR` 保留位为 0 时仍正常校验通过并释放全部 66 页 DMA、`reset_confirmed` 幂等返回 `0`；`GEM_IMR` 校验失败、`irq_release` 返回 `-EIO`、`TGO` 超时或 `NCR & (RE|TE) != 0` 时保留全部 66 页 DMA、置 `retired` 返回 `DEVICE_UNSAFE`，且重入仍返回 `DEVICE_UNSAFE`。
  - 在 `hosttests/mk/net.mk` 注册 `LINK_GROUP_cadence-gem`（链接 `cadence_gem_production.o`、`net_device_production.o`、`$(LIBC_OBJS)`），在 `config/test-scenarios.json` 新增 `net.driver.cadence_gem` 场景并执行 `make regen-test-catalog`。

**Verification**

```bash
make regen-test-catalog
make PROFILE=x86_64-clang check-test-catalog check-scenarios
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_cadence_gem"
make PROFILE=x86_64-clang kernel
make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_dir" kernel
python3 qemutests/stack_frame_audit.py --elf "$a64_dir/artifacts/kernel.elf" --llvm-objdump llvm-objdump --limit 512
```

---

### Task 5 — AArch64 RP1 平台胶水（`rp1_eth`）、启动接入与多平台/QEMU 回归验证

**Files**

- 完善 `kernel/include/arch/aarch64/rp1_eth.h`（补齐 `#ifdef OS01_HOST_TEST` 测试复位/注入钩子声明）
- 新增 `kernel/arch/aarch64/driver/rp1_eth.c`
- 修改 `kernel/arch/aarch64/boot/main.c`（在 `:705` `(void)aarch64_rp1_xhci_prepare(bootctx);` 之后增加 `(void)aarch64_rp1_eth_prepare(bootctx);`）
- 新增 `hosttests/cases/test_aarch64_rp1_eth.c`
- 修改 `hosttests/mk/drivers.mk`（新增 `rp1_eth_production.o`、`LINK_GROUP_rp1-eth` 与 `test-aarch64-rp1-eth` 目标）
- 修改 `config/test-scenarios.json` 并运行 `make regen-test-catalog`

**Steps**

- [ ] **5.1 实现 `kernel/arch/aarch64/driver/rp1_eth.c` 的 `OS01_HAS_NET == 0` 门控**：
  - 因 `kernel/arch/aarch64/make.config` 自动收集 `driver/*.c`，在 `#if !defined(OS01_HAS_NET) || !OS01_HAS_NET` 分支下仅编译最小空桩 `int aarch64_rp1_eth_prepare(const struct boot_context *ctx) { (void)ctx; return 0; }`，不引用 `cadence_gem_*` 或 `net/*` 符号，确保 `KERNEL_SELFTEST=1` 零未定义引用。
- [ ] **5.2 实现 `aarch64_rp1_eth_prepare()`（对齐 `rp1_xhci.c:75-120` 与设计 §4.2）**：
  - 调用 `const struct aarch64_rp1_eth_desc *desc = aarch64_rp1_eth_desc_get();`；若 `!desc || !desc->valid` 静默返回 `0`。
  - 调用 `aarch64_boot_mmio_ctx_init(ctx, &mmio_ctx)` 与 `aarch64_boot_mmio_map(&mmio_ctx, desc->rc_reg_base, desc->rc_reg_size)` 映射 BCM2712 RC 窗口，虚拟基址 `rc_va = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + desc->rc_reg_base)`。
  - 构造 `struct aarch64_rp1_pcie_io io` 调用共享 `aarch64_rp1_pcie_decode_bar1_dma(&io, &s_rp1_res)`；校验 `rc == 0 && s_rp1_res.valid`、`desc->eth_size >= AARCH64_RP1_ETH_MMIO_MIN_SIZE`、`s_rp1_res.bar1_cpu_base <= UINT64_MAX - desc->eth_offset` 且入站 DMA 窗口有效。
  - 计算 `cpu_pa = s_rp1_res.bar1_cpu_base + desc->eth_offset`，调用 `aarch64_boot_mmio_map(&mmio_ctx, cpu_pa, desc->eth_size)` 映射为 `Device-nGnRnE`，保存 `mmio_pa = cpu_pa`、`mmio_va = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + cpu_pa)`、`dma_min_pa`/`dma_limit_pa` 并置 `prepared = true`。
  - 任一步失败记录 `log_warn` 并返回 `0`（不阻断启动）。
- [ ] **5.3 实现平台 DMA、D-cache、时间与 `rp1_irq` 适配回调**：
  - `dma_alloc` / `dma_free`：从低端物理内存（复用 `xhci_dma` / PMM 连续页分配策略，限定 PA 落在 `[dma_min_pa, dma_limit_pa)` 且 `< 0x100000000ULL`、64 字节对齐）分配并清零。
  - `dma_sync`：读取运行时 `CTR_EL0.DminLine`（`4U << ((ctr >> 16) & 0xFU)`，缓存于 `dcache_line_size`），按方向执行 `dc cvac` / `dc civac` / `dc ivac` 循环后加 `dsb sy`。
  - `irq_prepare` / `commit` / `abort` / `release`：仅当 `desc->irq_valid` 时接入 `rp1_irq_prepare(desc->irq_source, RP1_IRQ_LEVEL_HIGH, isr, isr_arg, &h)`、`rp1_irq_commit`、`rp1_irq_abort`、`rp1_irq_release`；在 `irq_prepare` 开始时以 `irq_save()` 关本地中断并在 `irq_commit` / `irq_abort` 完成后以 `irq_restore()` 恢复；若 `rp1_irq_prepare()` 自身失败返回，适配回调必须在返回前**立即调用 `irq_restore()`**，避免本地中断泄漏为永久关闭（对齐设计 §4.6）。
- [ ] **5.4 接入 UDM `platform_driver`、子系统注册与 `main.c`（对齐 `rp1_xhci.c:273-370` 与设计 §4.8）**：
  - 定义 `static const char *const s_rp1_eth_compat[] = { "os01,rp1-eth", NULL };` 与 `static struct platform_driver s_rp1_eth_driver`（`.driver = { .name = "rp1-eth" }`, `.compat_table = s_rp1_eth_compat`, `.probe = rp1_eth_platform_probe`, `.remove = rp1_eth_platform_remove`，对齐 `kernel/include/bus/platform/platform.h:20-26`）。
  - 在 `rp1_eth_init(void)` 中：若 `!prepared` 直接返回 `0`；否则注册 `s_rp1_eth_driver` 并创建/注册 `platform_device`（`compatible = "os01,rp1-eth"`），由 `rp1_eth_platform_probe()` 组装 `struct cadence_gem_config` 调用 `cadence_gem_probe()`；失败记录 `log_warn` 并返回 `0`（不阻断启动）。
  - 使用 OS01 真实子系统注册原语（对齐 `kernel/include/subsys/subsys.h:55, 95-97`）：
    ```c
    static int rp1_eth_register(void)
    {
        static const char *const req[] = { "device-boot" };
        return register_subsys_deps("rp1-eth", rp1_eth_init, SUBSYS_PHASE_STORAGE,
                                    SUBSYS_FLAG_OPTIONAL, req, 1);
    }
    SUBSYS_INITCALL(rp1_eth_register);
    ```
  - 在 `kernel/arch/aarch64/boot/main.c:705` 后调用 `(void)aarch64_rp1_eth_prepare(bootctx);`。
- [ ] **5.5 编写平台胶水宿主测试 `hosttests/cases/test_aarch64_rp1_eth.c`**：
  - 验证非 RPi 5（`aarch64_rp1_eth_desc_get() == NULL`）静默跳过返回 `0`；验证 `decode_bar1_dma` / `boot_mmio_map` 失败时记警告返回 `0` 且不注册 UDM 设备；验证成功路径经 UDM `platform_driver("os01,rp1-eth")` 将 DTB 的 MAC / `phy_mode` / `phy_addr` / `dcache_line_size` 与 `RP1_IRQ_LEVEL_HIGH`（含 `irq_save`/`irq_restore` 成对调用）正确透传给 `cadence_gem_probe()`。
  - 在 `hosttests/mk/drivers.mk` 注册 `LINK_GROUP_rp1-eth`，在 `config/test-scenarios.json` 登记并执行 `make regen-test-catalog`。

**Verification**

```bash
make regen-test-catalog
make PROFILE=x86_64-clang check-test-catalog check-scenarios
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_rp1_topology test_aarch64_rp1_irq test_aarch64_bcm2712_mip test_net_device test_cadence_gem test_aarch64_rp1_eth"

# 双架构与三平台内核 + UEFI 产物编译覆盖
make PROFILE=x86_64-clang kernel
make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt  AARCH64_BUILD_ROOT="$a64_dir"      kernel "$a64_dir/artifacts/uefi/BOOTAA64.EFI"
make PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5       AARCH64_BUILD_ROOT="$a64_rpi5_dir" kernel "$a64_rpi5_dir/artifacts/uefi/BOOTAA64.EFI"
make PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b AARCH64_BUILD_ROOT="$a64_q8b_dir"  kernel "$a64_q8b_dir/artifacts/uefi/BOOTAA64.EFI"
make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt  AARCH64_BUILD_ROOT="$a64_st_dir"   KERNEL_SELFTEST=1 kernel

# 静态边界与栈帧审计
make PROFILE=x86_64-clang test-static
make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_dir"      test-aarch64-audit
make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_rpi5_dir" AARCH64_PLATFORM=rpi5 test-aarch64-audit
python3 qemutests/driver_model_boundary_audit.py
python3 qemutests/stack_frame_audit.py --elf "$a64_st_dir/artifacts/kernel.elf" --llvm-objdump llvm-objdump --limit 512

# QEMU virt 回归验证（确认非 RPi 5 平台与现有网络栈零回归）
make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_dir" test-aarch64 MODE=systest
make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_dir" test-aarch64-network
```

---

### Task 6 — Raspberry Pi 5 物理机实测验收清单与提交切分策略

**物理机验收清单（RPi 5 + 串口控制台 + 千兆交换机/路由器）**

1. **探测与寄存器日志**：串口输出 `[rp1-eth]` / `[cadence-gem]` 初始化日志，确认 `GEM_MID`、BAR1 偏移 `0x100000`、`dcache_line_size=64`、MAC 地址与板载出厂 MAC 一致、BCM54213PE PHY ID `0x600d84a2` 及 `rgmii-id` 延时生效。
2. **中断模式验证**：确认 `rp1_irq` source 6（`LEVEL_HIGH`）10 ms 硬件投递探针通过并进入 `NIC_MSIX` 模式（同时确认与 RP1 xHCI USB 键鼠/存储共存正常，无 MSI-X 冲突）。
3. **链路与 IPv4 连通性**：网线接入千兆口后链路协商为 `1000Mbps Full-Duplex`，`lwIP` 获取 DHCP IPv4（或静态回退），完成双向 `ping`（含 64 B 短包与 1472 B 满帧连续 1000 包零丢包/零缓存污染）、TCP 大流量下载与 Dropbear SSH 登录。
4. **热插拔与错误韧性**：拔出网线后 1–2 秒内日志记录链路 down 且 `netif` 同步下线；重插网线自动恢复 up 并继续通信；强制轮询模式（模拟中断探针失败）下仍可正常收发包。

**建议原子提交切分（`git` 作者：`aagu <aaguisme@gmail.com>`）**

1. `aarch64/rp1: parse ethernet DTB node and share BAR1/DMA decoder`（Task 1）
2. `aarch64/rp1_irq: add rp1_irq_release and GIC active-state quiescence checks`（Task 2）
3. `net: add net_device_set_link and atomic adapter publication`（Task 3）
4. `driver/cadence_gem: add arch-neutral Cadence GEM NIC driver and host tests`（Task 4）
5. `aarch64/rp1_eth: wire RP1 Ethernet platform glue into AArch64 boot and driver init`（Task 5）
