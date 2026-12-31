# 现代双架构实机 Bring-up 架构手册与驱动接入模板

> **适用范围**：`x86_64`（UEFI + ACPI）、Raspberry Pi 5（BCM2712 / RP1 / DTB + MIP / VideoCore mailbox）、Radxa Dragon Q8B（SC8280XP / UEFI + ACPI / GICv3 / SPMI / SDHCI-MSM）。
> **定位**：沉淀 OS01 三平台实机取证经验与 UDM-1..4 / `VER-4` 抽象范式，作为新硬件平台 Bring-up 与新驱动接入的独立参考手册。

---

## 1. 架构分层与边界原则

OS01 的驱动与板级代码遵循四层解耦设计，确保协议逻辑可在宿主测试（`OS01_HOST_TEST`）与双架构（`x86_64-clang`、`aarch64-clang`）间零修改复用：

| 层级 | 职责 | 典型位置 | 禁止事项 |
|------|------|----------|----------|
| **1. 纯芯片/协议驱动层** | 寄存器状态机、描述符环、DMA 帧编解码、MDIO/PHY 状态机 | `kernel/driver/uart_{ns16550,pl011,geni}.c`、`cadence_gem.c`、`dwxgmac.c`、`sdhci.c`、`xhci.c` | 禁止包含 `<arch/io.h>`、`<arch/x86_64/apic.h>` 等架构头；寄存器访问一律经 `ops` 函数指针注入 |
| **2. 架构中立核心层** | 设备生命周期、锁序列化、队列/缓冲管理、上层契约适配 | `kernel/driver/serial_core.c`、`kernel/net/device.c`、`kernel/block/blockdev.c` | 禁止按芯片型号枚举分支（如 `is_e1000`、`nic_kind`、`uart_type`、`aarch64_uart_is_geni`） |
| **3. UDM 总线与设备类桥接层** | 将设备注册为 `struct bus_type` 实例，绑定资源与 `device_class`，发布 `/dev` 节点与 `/proc/devices` 拓扑 | `kernel/driver/serial_udm.c`、`virtio_mmio.c`、`xhci_platform.c`、`kernel/bus/{pci,platform,usb,virtio}/` | 禁止直接操作硬件；`probe()` 失败必须返回负 errno，不可吞掉错误 |
| **4. 板级/架构胶水层** | 固件表解析（DTB/ACPI/`boot_ext`）、早期 MMIO 映射、时钟/电源/DMA 窗口策略、IRQ 路由 | `kernel/arch/x86_64/{platform,driver,bus}/`、`kernel/arch/aarch64/{platform,driver,bus}/` | 禁止把通用协议逻辑留在板级文件内 |

---

## 2. UEFI 引导与 `boot_context` v6 / `boot_ext` TLV 契约

`x86_64` 与 `aarch64` 共享 `boot/uefi/main.c` 生命周期，通过 `boot/uefi/arch/<arch>/boot.c` 钩子填充 **`boot_context` v6（216 字节固定头）** 与可选的 **`boot_ext` TLV 扩展流**（定义在 `shared/include/core/bootinfo.h` 与 `shared/include/core/boot_ext.h`）。

### 2.1 跨位宽与缓存交接铁律

1. **LLP64 vs LP64 严格定宽**：`posix-uefi` 为 LLP64（`sizeof(long) == 4`），内核为 LP64（`sizeof(long) == 8`）。所有 `boot_context` 与 `boot_ext` 结构体必须使用 `uint32_t` / `uint64_t`，禁止使用 `unsigned long`；指针与对齐计算统一用 `uint64_t`。
2. **禁止在共享头使用 `UINT16_C(...)`**：`uefi/uefi.h` 未定义该宏，改用显式转换（如 `((uint16_t)(1u << 0))`）。
3. **扩展流容量与对齐硬限**：`BOOT_EXT_MAX_SIZE = 65536`（64 KiB）、`BOOT_EXT_MAX_RECORDS = 64`，总长度与每条记录必须 8 字节对齐，且携带 `_Static_assert` 校验结构体大小。
4. **AArch64 pre-MMU D-cache 交接**：任何在 `struct boot_context` 之外由 UEFI 分配并传递给内核的内存（含 `boot_ext` TLV 页面），必须在 `ExitBootServices` 前显式 D-cache clean 到 PoC（`boot/uefi/arch/aarch64/cache_handoff.h`），内核在开启 MMU 前先校验边界与对齐再解引用。
5. **命名空间约定**：`BOOT_EXT_NS_COMMON (0x0000)`、`BOOT_EXT_NS_X86_64 (0x0001)`、`BOOT_EXT_NS_AARCH64 (0x0002)`。

### 2.2 现有 AArch64 `boot_ext` TLV 记录清单

以下结构体定义在 `shared/include/arch/aarch64/boot_ext.h`：

| 记录结构体 | 编译期大小 | 用途与平台 |
|------------|-----------|-----------|
| `struct boot_ext_rp1_pci` | 56 B | RPi 5 RP1 PCIe 桥/窗口交接 |
| `struct boot_ext_q8b_usb` | 24 B | Dragon Q8B USB xHCI 控制器交接（仅 U 盘启动时下发） |
| `struct boot_ext_q8b_sdhci` | 24 B | Dragon Q8B SDHCI 控制器交接（仅 TF 卡启动时下发） |
| `struct boot_ext_pci_allowlist` | 536 B | AArch64 PCIe 设备枚举白名单 |
| `struct boot_ext_pci_bars` | 2072 B | UEFI 阶段采集的 PCIe BAR 地址/大小（供 TC956x BAR0/BAR4 等预映射） |
| `struct boot_ext_boot_time` | 40 B | 引导阶段耗时统计 |

> **修改提醒**：改动 `shared/include/` 下的引导头后，需确认 `mk/components/uefi.mk` 的 `.aarch64_layout_cfg` 缓存键覆盖该头，并在结构布局变更后执行 `make clean` 防止陈旧 `.o` 导致 `sizeof()` 失配。

---

## 3. 三平台实机 Bring-up 对照矩阵

| 维度 | `x86_64`（UEFI + ACPI） | Raspberry Pi 5（BCM2712 + RP1） | Radxa Dragon Q8B（SC8280XP） |
|------|------------------------|----------------------------------|------------------------------|
| **固件与设备发现** | ACPI `RSDP` / `MADT` / `FADT` / `MCFG` + uACPI 7.0.0 AML（`_PRT`/`_CRS`、`_S5`、FADT reset、共享 SCI/电源键） | DTB（`dtb_parse_rp1.c` / `dtb_parse_pcie.c` / `dtb_parse_thermal.c`）+ `boot_ext` | UEFI + ACPI（`MCFG` → PCIe ECAM、`SPCR`；`FACP`/`DSDT`/`SSDT` 经 uACPI `HW_REDUCED_ACPI` + `_PRT`/`_CRS`）+ `boot_ext` |
| **SMP 启动与限制** | AP trampoline + LAPIC INIT/SIPI | PSCI（强制要求 `enable-method=psci`，无 spin-table） | PSCI（8 核 `requested=8 online=8`，`dynamic_smp_probe` 通过） |
| **中断控制器与 MSI** | 8259A / LAPIC / IOAPIC（ACPI `_PRT` 路由，回退 Q35 公式或 firmware `int_line`）+ PCI MSI | GICv2 + BCM2712 MIP（`bcm2712_mip_msi.c` 接入 `pci_msi_domain_ops`） | **GICv3**（`intids=992`）；不适用 GICv2 Group 1 交接。当前未接入 GICv3 ITS |
| **控制台串口** | NS16550A（`PNP0501`，PIO，`uart-ns16550` → `/dev/ttyS0`） | PL011（`ARMH0011`，MMIO，RP1 `source=25 intid=160` → `/dev/ttyAMA0`） | Qualcomm GENI SE（`QCOM0600`，`SPCR=0x13u` → `/dev/ttyMSM0`） |
| **根盘与存储** | AHCI / VirtIO-BLK / USB MSC (xHCI) | RP1 xHCI（`os01,rp1-xhci`）USB 根盘 | TF 卡：SDHCI-MSM（`0x8804000`，RPMh/SPMI 供电，`ADMA2 64-bit sid=0x4a0`）；U 盘：Q8B xHCI（`os01,q8b-xhci`） |
| **网络与 DMA** | e1000 / VirtIO-Net（PCI） | RP1 Cadence GEM / MACB（`cadence_gem.c` + `rp1_eth.c`，MSI-X + 8 MiB DMA 验证） | TC956x / QPS615（`dwxgmac.c` + `tc956x_net.c`，BAR0 TAMAP 64 GiB + BAR4 SFR，Poll 模式 + 8 MiB DMA 验证） |
| **显示后端** | UEFI GOP / Bochs Display（BGA） | VideoCore property mailbox（`bcm2835_mbox.c` + `rpi5_fb.c` + `fb_remap.h` 4K ping-pong） | UEFI GOP（framebuffer） |
| **实机迭代通道** | SSH / `scp` / `ospkg` | Dropbear SSH + `ospkg` HTTP 热更新（已实测升级 `kernel-rpi5`） | Dropbear SSH + 串口 `/dev/ttyUSB0` 115200 8N1 |

### 3.1 实机取证沉淀的高频踩坑

1. **Q8B `boot_ext` 启动源对称性**：TF 卡启动时 UEFI 只下发 `boot_ext_q8b_sdhci`，内核不会注册 `q8b-xhci`（即使 U 盘已插入）；U 盘启动时反向只下发 `boot_ext_q8b_usb`。排查缺失外设时先核对当前启动源。
2. **ACPI `SPCR` 接口 ID 校验**：Qualcomm GENI 的正确值为 `AARCH64_ACPI_SPCR_IFACE_QCOM_GENI = 0x13u`（`0x0eu` 是 SBSA），配错会导致 `aarch64_uart_is_geni()` 恒假且控制台 RX 静默。
3. **USB MSC `SYNCHRONIZE CACHE` 兼容性**：部分 U 盘（如 RPi 5 实测 Kingston U 盘）对 `SYNCHRONIZE CACHE` 返回 `ILLEGAL REQUEST`（`sense key=5, asc=0x20, ascq=0`）。`kernel/driver/usb_msc.c` 会经 `REQUEST SENSE` 分类，仅对不支持该指令的盘置位 `no_sync_cache` 并跳过，而 `UNIT ATTENTION` 重试一次，介质/传输错误继续向上返回 `-EIO`。
4. **RPi 5 `rpi5-fb` 与页表门禁**：`rpi5-fb` 必须在 `SUBSYS_PHASE_STORAGE` 探测并避免直接修改全局页表，以免违反 SMP VMM 门禁；帧缓冲重映射走 `fb_remap.h` 的 4K ping-pong 窗口。
5. **AArch64 PA 上限与早期映射**：当前未实现 `ID_AA64MMFR0.PARange` 动态探测，PA 上限固定为 40-bit（1 TiB）；M0 页表采用两阶段白名单映射（启动块 B、设备窗口 D 与 handoff/early_arena），`PA [0, 2 MiB)` 始终不映射，M1 后 `TTBR0_EL1` 停共享空根；`AARCH64_BOOT_MAP_END` 按启动块基址取 `0x80000000` / `0xC0000000`。

---

## 4. 启动时序与子系统初始化阶段

平台 Bring-up 必须严格遵守 `kernel/include/subsys/subsys.h` 定义的阶段顺序：

```text
SUBSYS_PHASE_CONTROLLERS (3)   中断控制器（APIC / PIC / GICv2 / GICv3 / MIP）
        │
        ▼
SUBSYS_PHASE_TIME        (4)   定时器与时钟源（PIT / LAPIC / ARM Generic Timer CNTP）
        │
        ▼
SUBSYS_PHASE_DEVICE_IRQ  (5)   基础设备 IRQ 注册（键盘、串口 RX、早期控制台 UDM）
        │
        ▼
SUBSYS_PHASE_STORAGE     (6)   存储与板级显示控制器（AHCI / VirtIO-BLK / xHCI / SDHCI / rpi5-fb）
```

UDM 多总线协调器（`kernel/device/boot.c` 的 `device_boot_init()`）负责统一遍历已注册总线（`pci` / `platform` / `usb` / `virtio`），并在任意总线返回 `DEVICE_UNSAFE` 时立即触发 `device_fail_unsafe()` 停止后续危险操作。

### 4.1 五大标准设备类与 `/dev` 延迟发布

`kernel/include/device/class.h` 预注册了五类设备：

- `DEVICE_CLASS_TTY`
- `DEVICE_CLASS_BLOCK`
- `DEVICE_CLASS_NET`
- `DEVICE_CLASS_INPUT`
- `DEVICE_CLASS_DISPLAY`

驱动通过 `device_class_bind_node()` 声明 `DEV_NODE_CHRDEV`（附 `devfs_ops`）或 `DEV_NODE_BLKDEV`（附 `block_device *`）。若绑定时尚未挂载 `devfs`，节点会自动挂起并在 `device_class_publish_all()` 时幂等补发；若 `devfs` 已就绪则即时发布。所有设备、资源与 `pm=`/`opens=` 元数据会自动导出到 `/proc/devices`（256 KiB 快照，行边界截断带 `truncated=1`）。

---

## 5. 极简 UDM 驱动接入模板

### 5.1 Platform 驱动模板（基于 `VER-4` `serial_udm.c` 范式）

适用于 SoC 片上控制器或由 DTB / ACPI / `boot_ext` 描述的设备（完整生产范例见 `kernel/driver/serial_udm.c`）：

```c
#include <bus/platform/platform.h>
#include <device/class.h>
#include <device/resource.h>
#include <errno.h>
#include <stddef.h>
#include <string.h>

/* 1. 声明芯片匹配表（同时支持 DTB compatible 与 ACPI _HID） */
static const char *const mydev_compat[] = {
    "vendor,mydev-v1",
    NULL,
};

static const char *const mydev_acpi_hid[] = {
    "VEND0001",
    NULL,
};

/* 2. probe()：取资源 → 初始化硬件/核心 → 绑定设备类 → 保存 driver_data */
static int mydev_probe(struct platform_device *pdev)
{
    const struct resource *mmio =
        device_get_resource(&pdev->dev, RESOURCE_MMIO, 0);
    const struct resource *irq =
        device_get_resource(&pdev->dev, RESOURCE_IRQ, 0);
    if (!mmio || !resource_valid(mmio))
        return -EINVAL;
    (void)irq; /* 若设备支持中断，按需注册 IRQ */

    /* TODO: 经 ops 注入层初始化纯芯片驱动，禁止直接写架构寄存器原语 */

    struct device_class_node cnode;
    memset(&cnode, 0, sizeof(cnode));
    cnode.kind = DEV_NODE_CHRDEV;
    strncpy(cnode.devfs_path, "mydev0", sizeof(cnode.devfs_path) - 1);
    cnode.chr_ops = NULL; /* 替换为实际 const struct devfs_ops * */
    cnode.priv    = pdev;

    int rc = device_class_bind_node(&pdev->dev, DEVICE_CLASS_TTY, &cnode);
    if (rc != 0)
        return rc;

    pdev->dev.driver_data = pdev;
    return 0;
}

/* 3. remove() / shutdown()：幂等释放或保留紧急诊断能力 */
static void mydev_remove(struct platform_device *pdev)
{
    if (!pdev)
        return;
    pdev->dev.driver_data = NULL;
}

static void mydev_shutdown(struct platform_device *pdev)
{
    (void)pdev;
}

/* 4. 定义 platform_driver */
static struct platform_driver s_mydev_pdrv = {
    .driver = {
        .name = "mydev",
    },
    .compat_table   = mydev_compat,
    .acpi_hid_table = mydev_acpi_hid,
    .probe          = mydev_probe,
    .remove         = mydev_remove,
    .shutdown       = mydev_shutdown,
};

/* 5. 注册驱动、构造设备并定向绑定 */
int mydev_register_instance(struct platform_device *pdev,
                            const char *name,
                            uint64_t mmio_base, uint64_t mmio_size,
                            uint64_t irq_num, uint32_t irq_flags)
{
    int rc = platform_driver_register(&s_mydev_pdrv);
    if (rc != 0 && rc != -EEXIST)
        return rc;

    memset(pdev, 0, sizeof(*pdev));
    device_init(&pdev->dev, name, NULL);
    strncpy(pdev->compatible, "vendor,mydev-v1", sizeof(pdev->compatible) - 1);
    strncpy(pdev->acpi_hid, "VEND0001", sizeof(pdev->acpi_hid) - 1);

    struct resource r_mmio = resource_mmio(mmio_base, mmio_size, 0, "regs");
    rc = device_add_resource(&pdev->dev, &r_mmio);
    if (rc != 0)
        return rc;

    if (irq_num > 0) {
        struct resource r_irq = resource_irq(irq_num, irq_flags, "irq");
        rc = device_add_resource(&pdev->dev, &r_irq);
        if (rc != 0)
            return rc;
    }

    rc = platform_device_register(pdev);
    if (rc != 0)
        return rc;

    /* 若绑定失败（如 ops 失配返回 -ENODEV），设备保留 DEV_FAILED 供 /proc/devices 诊断 */
    return bus_bind_device(&pdev->dev);
}
```

### 5.2 其他三类总线接入速查

| 总线 | 头文件 | 匹配机制 | 关键参考实现 |
|------|--------|----------|--------------|
| **PCI** | `kernel/include/bus/pci/{pci,driver,msi}.h` | `PCI_DRIVER_DECLARE()` 写入 `.pci_drivers` 段，按 `id_table`（`exact(2) > class(1)`）绑定 | `kernel/driver/{e1000,xhci_pci,virtio_net_pci}.c` |
| **USB** | `kernel/include/bus/usb/usb.h` | VID/PID 精确匹配，或 `USB_ID_ANY_*` 通配 Interface Class / SubClass / Protocol | `kernel/driver/xhci_hid.c`（任务上下文 `device_hot_unplug()`） |
| **VirtIO** | `kernel/include/bus/virtio/virtio.h` | `virtio_transport_ops` 解耦 MMIO/PCI 传输层，同一驱动双传输复用 | `kernel/driver/{virtio_mmio,virtio_blk,virtio_net_core}.c` |

---

## 6. 标准驱动接入检查清单（Checklist）

提交新平台或新驱动 PR 前，按以下顺序逐项核对：

### 架构与资源
- [ ] 纯芯片驱动无 `<arch/io.h>`、`<arch/x86_64/apic.h>`、固定高半地址或 `outb`/`inb`/`wrmsr`/`rdmsr` 内联原语。
- [ ] 无按芯片型号枚举的中心分派逻辑（已通过 `qemutests/driver_model_boundary_audit.py` 静态审计）。
- [ ] 硬件窗口全部通过 `resource_mmio()` / `resource_pio()` / `resource_irq()` / `resource_dma()` 挂载（上限 `DEVICE_MAX_RESOURCES = 8`）。
- [ ] 任何 MMIO 首次读取前均做减法防溢出边界检查（参考 `xhci_dwc3_check_host()`）。
- [ ] 若新增 `boot_ext` TLV 记录，已用固定宽度整数、添加 `_Static_assert` 并在 AArch64 UEFI 交接前 D-cache clean 到 PoC。

### 并发、错误与生命周期
- [ ] `probe()` 失败时完整回滚已申请资源并返回负 errno；不可回滚或 DMA 未确认 halt 时调用 `device_quarantine()` 并返回 `DEVICE_UNSAFE`。
- [ ] 热拔出路径在锁外调用 `device_hot_unplug()`，尊重 `removing` 与 `active_users` 引用计数。
- [ ] `suspend()` / `resume()` / `shutdown()` 幂等；控制台/诊断关键驱动（如串口）在 `shutdown()` 中保留 TX 通道。
- [ ] 已注册到对应 `DEVICE_CLASS_*`（如适用），`/proc/devices` 能正确展示设备树、资源与状态。

### 测试与双架构门禁
- [ ] 为核心协议层或 UDM 桥接层新增宿主单元测试（`hosttests/cases/test_*.c`），并通过 `make check-test-catalog` 与 `make test-host`。
- [ ] 验证双架构构建：`PROFILE=x86_64-clang`（`lib`、`kernel.bin`、`validate-uefi`）与 `PROFILE=aarch64-clang`（`qemu-virt`、`rpi5`、`dragon-q8b` 三平台 `aarch64-uefi-kernel` + `BOOTAA64.EFI`）。
- [ ] 若触及 `shared/include/` 或 `boot/uefi/`，验证增量重建敏感性（修改头会触发 `BOOTAA64.EFI` 重编）。
- [ ] 在 `docs/driver/driver.md` 与 `docs/changelog.md` 同步记录状态、验收结果与已知边界。
