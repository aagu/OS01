# Orange Pi 6 Plus (CIX P1 CD8160) UEFI 硬件信息采集报告

> 采集时间：2026-12-29  
> 接入方式：`/dev/ttyUSB0`（`115200 8N1`）  
> 采集环境：UEFI Interactive Shell v2.2（`EDK II`, `UEFI v2.70`, `BiosV1.4-W20260130-97268c4c`）  
> 用途：供后续 OS01 `aarch64` 硬件适配会话直接查阅，避免重复连接串口采集。

---

## 1. 速查表（OS01 适配关键参数）

| 类别 | 参数 | 值 | 来源 |
| --- | --- | --- | --- |
| 板卡 / SKU | ProductName / PCB SKU | `CIX Phecda Board` / `PHECDA` `Rev A` | SMBIOS Type 1/2, BIOS |
| SoC | Processor | `CIX P1 CD8160`（12C/12T，Max 2600 MHz，Current 1500 MHz） | SMBIOS Type 4 |
| 固件 | UEFI / BIOS | `BiosV1.4-W20260130-97268c4c`（`01/30/2026`） | BIOS Hardware Info |
| 固件 | ATF / PBL | `v2.7-6f1cdf4f3a61` | BIOS Hardware Info |
| 固件 | SE / PM / TEE / STMM / EC | `beta2.0-6d1f22fac075` / `00.10.002-8b80e7d12d8d` / `Beta_2.1.3_release-3.17-7c1538ba6c38` / `Beta2-W28M250709N-59816c6b3a81` / `V1.13-7e90ed4de22c` | BIOS Hardware Info |
| 固件模式 | System Table Selection | `<ACPI>`（无 DTB；共 15 张 ACPI 表） | BIOS, `acpiview -l` |
| 固件选项 | Support SPCR | `<Disabled>`（**无 SPCR 表**） | BIOS, `acpiview -s SPCR` |
| 固件选项 | SOC Watchdog Timer | `<Enabled>`（bring-up 注意喂狗或禁用） | BIOS |
| 固件选项 | Network Stack | `<Disabled>` | BIOS |
| 串口 | PL011 UART (`\_SB.COM2`) | Base `0x040D0000`, Size `0x1000`, SubType `0x0003` (PL011), `115200 8N1` | `DBG2` |
| GIC | 版本 | **GICv4**（GICv3 兼容，Redistributor 步长 256 KB） | `APIC` (MADT) |
| GIC | GICD Base | `0x0E010000` | `APIC` (MADT) |
| GIC | GICR Discovery Range | `0x0E090000`, Len `0x300000`（12 × 256 KB） | `APIC` (MADT) |
| GIC | GIC ITS (ID 0) Base | `0x0E050000` | `APIC` (MADT) |
| 电源/SMP | PSCI / FADT | `HW_REDUCED_ACPI=1`, `ARM_BOOT_ARCH=0x1` → **PSCI 合规，conduit = SMC** | `FACP` (FADT) |
| 定时器 | ARM Generic Timer GSIV | Sec EL1 `0x1D`, NS EL1 `0x1E`, Virt `0x1B`, NS EL2 `0x1A`, Virt EL2 `0x1C`（Flags=`0x2`） | `GTDT` |
| 看门狗 | ARM Generic Watchdog | Refresh `0x16008000`, Control `0x16003000`, GSIV `0x198` | `GTDT` |
| 内存 | 总容量 / 频率 | `16,208 MB`（`16,996,360,192` bytes）/ `6400MHz` | `memmap`, BIOS |
| 内存 | 物理范围 | 低端 `0x80000000–0xFFFFFFFF`（含保留空洞）；高端 `0x100000000–0x47FFFFFFF` | `memmap`, SMBIOS T19 |
| 显示 | GOP Framebuffer | Base `0x84800000`, Size `0x007E9000`, `1920x1080`, `PPSL=1920`, BGRX32 | `dh -p GraphicsOutput -v` |
| PCIe | ECAM (Seg 0) | Base `0x20000000`; Bus `0x30–0x4F` (`PciRoot(0x2)`), Bus `0x60–0x7F` (`PciRoot(0x3)`) | `MCFG`, `pci` |
| 网卡 | 双 RTL8126 5GbE | `00:31:00.0` (BAR2 `0x38000000`, BAR4 `0x38010000`); `00:61:00.0` (BAR2 `0x40000000`, BAR4 `0x40010000`) | `pci -i` |
| SMMUv3 | 两个 SMMUv3 节点 | `0x0B010000` (Evt `0x6B`), `0x0B1B0000` (Evt `0x8D`) | `IORT` |
| USB | xHCI 控制器 | 10 个（Handle `C3`–`CC`），含 USB 键鼠 | `devices` |
| 板载网卡 | SimpleNetwork | `MAC(3A0E03040506)`（未启用 Network Stack） | `dh -p SimpleNetwork` |
| 存储 | BlockIo / `map` | 采集时无 NVMe/SD/U 盘可见 | `dh -p BlockIo`, `map` |

## 2. 适配注意事项（给后续 Agent）

1. **无 `SPCR`，有 `DBG2`**：BIOS 默认关闭 `Support SPCR`，早期控制台应优先解析 `DBG2`（`0x040D0000` PL011），不要依赖 `SPCR`。
2. **GICv4 Redistributor 步长**：`GICR` 范围为 `0x0E090000`–`0x0E38FFFF`（3 MB = 12 核 × 256 KB），确认 GICR 枚举按 `GICR_TYPER.VLPIS`（bit 1）正确跳过 VLPI/Reserved 帧。
3. **MPIDR 顺序与 Aff1 编号**：MADT 中 12 核的 UID 顺序为 `0xA00, 0xB00, 0x000..0x900`（非递增、非从 0 开始，且使用 Aff1）。SMP 唤醒与 per-CPU 索引不要假设 `MPIDR == cpu_id`。
4. **PSCI conduit 为 SMC**：`FADT.ARM_BOOT_ARCH = 0x1`（`PSCI_COMPLIANT=1`, `PSCI_USE_HVC=0`），使用 `smc #0` 而非 `hvc #0`。
5. **内存低端空洞较多**：`0x80000000–0x824FFFFF` Reserved、`0x82500000–0x843FFFFF` RT_Data、`0x84800000–0x84FFFFFF` GOP FB Reserved、`0xA0000000–0xA7FFFFFF` Reserved；RAM 并非从 `0x80000000` 连续可用。
6. **RTL8126 默认未开启 MMIO/BusMaster**：采集时 `00:31:00.0` 和 `00:61:00.0` 的 PCI `Command` 寄存器均为 `0x0000`，驱动初始化前需使能 Memory Space 与 Bus Master。
7. **ACPI 映射与 `ExitBootServices`**：`RSDP` 位于 `0x4798D0018`（超过 4 GB），`XSDT` 位于 `0x4798DFE98`，`ACPI_Recl` 在 `0x4798B0000–0x4798DFFFF`；内核 `arch_acpi_map()` / 直接映射需支持 64 位物理地址。
8. **SOC Watchdog 默认开启**：若长时间停留在早期启动/调试阶段且不喂狗，可能触发复位；可在 UEFI 设置里临时关闭 `Platform Configuration -> SOC Watchdog Timer` 验证。
9. **AML 表已于 2026-12-30 补采**：已通过 UEFI Shell `acpiview -s <SIG> -d` 导出 13 张原始 `.bin`（全部校验 OK）并用 `iasl -d` 反编译 `DSDT`/`SSDT0000`/`SSDT0001`，摘要见文末第 6 节。

## 3. CPU 拓扑（来自 MADT + PPTT）

| ACPI UID | MPIDR | PPTT Cluster |
| --- | --- | --- |
| `0x0` | `0xA00` | Cluster 1 |
| `0x1` | `0xB00` | Cluster 1 |
| `0x2`–`0x5` | `0x000`–`0x300` | Cluster 2 |
| `0x6`–`0x7` | `0x400`–`0x500` | Cluster 3 |
| `0x8`–`0x9` | `0x600`–`0x700` | Cluster 4 |
| `0xA`–`0xB` | `0x800`–`0x900` | Cluster 5 |

Cache（SMBIOS Type 7）：L1I `0x280` (4-way)、L1D `0x280` (4-way)、L2 `0x1000` (8-way)、L3 `0x3000` (12-way)。

## 4. IORT 设备与 SMMUv3 节点摘要

- `ITS Group Node`：1 个 ITS（ID 0）
- `SMMUV3 Node` #0：Base `0x0B010000`（Event `0x6B`, PRI `0x74`, GERR `0x70`, Sync `0x6C`）
- `Root Complex Node`：PCI Segment `0x0`
- `SMMUV3 Node` #1：Base `0x0B1B0000`（Event `0x8D`, PRI `0x96`, GERR `0x92`, Sync `0x8E`）
- `Named Component Node` 对象：`\_SB_.DPU0`–`DPU4`、`\_SB_.AEU0`–`AEU4`、`\_SB_.NPU0`、`\_SB_.ISPM`、`\_SB_.CBD0`、`\_SB_.CBD2`

## 5. 原始采集数据

### 5.1 `ver`

```text
ver
UEFI Interactive Shell v2.2
EDK II
UEFI v2.70 (EDK II, 0x00000005)
Shell>
```

### 5.2 `memmap`

```text
memmap
Type       Start            End              # Pages          Attributes
Reserved   0000000080000000-00000000824FFFFF 0000000000002500 000000000000000E
RT_Data    0000000082500000-00000000843FFFFF 0000000000001F00 800000000000000E
BS_Data    0000000084400000-00000000845FFFFF 0000000000000200 000000000000000E
Available  0000000085000000-0000000085EFFFFF 0000000000000F00 000000000000000E
RT_Data    0000000085F00000-0000000085FFFFFF 0000000000000100 800000000000000E
Available  0000000086000000-000000009FFFFFFF 000000000001A000 000000000000000E
Reserved   00000000A0000000-00000000A7FFFFFF 0000000000008000 000000000000000E
Available  00000000A8000000-00000000FFFDFFFF 0000000000057FE0 000000000000000E
ACPI_NVS   00000000FFFE0000-00000000FFFEFFFF 0000000000000010 000000000000000E
Available  00000000FFFF0000-00000000FFFFDFFF 000000000000000E 000000000000000E
Reserved   00000000FFFFE000-00000000FFFFFFFF 0000000000000002 000000000000000E
Available  0000000100000000-0000000479884FFF 0000000000379885 000000000000000E
BS_Code    0000000479885000-00000004798AFFFF 000000000000002B 000000000000000E
ACPI_Recl  00000004798B0000-00000004798DFFFF 0000000000000030 000000000000000E
Available  00000004798E0000-000000047A7C0FFF 0000000000000EE1 000000000000000E
LoaderCode 000000047A7C1000-000000047A8EBFFF 000000000000012B 000000000000000E
Available  000000047A8EC000-000000047BAD1FFF 00000000000011E6 000000000000000E
BS_Data    000000047BAD2000-000000047BBF3FFF 0000000000000122 000000000000000E
Available  000000047BBF4000-000000047BBF7FFF 0000000000000004 000000000000000E
BS_Data    000000047BBF8000-000000047BBFAFFF 0000000000000003 000000000000000E
Available  000000047BBFB000-000000047BC28FFF 000000000000002E 000000000000000E
BS_Data    000000047BC29000-000000047BC29FFF 0000000000000001 000000000000000E
Available  000000047BC2A000-000000047BC3AFFF 0000000000000011 000000000000000E
BS_Data    000000047BC3B000-000000047BC3BFFF 0000000000000001 000000000000000E
Available  000000047BC3C000-000000047BC3DFFF 0000000000000002 000000000000000E
BS_Data    000000047BC3E000-000000047BC3EFFF 0000000000000001 000000000000000E
Available  000000047BC3F000-000000047BC4AFFF 000000000000000C 000000000000000E
BS_Data    000000047BC4B000-000000047DBB3FFF 0000000000001F69 000000000000000E
Available  000000047DBB4000-000000047DBC2FFF 000000000000000F 000000000000000E
BS_Code    000000047DBC3000-000000047E18FFFF 00000000000005CD 000000000000000E
RT_Code    000000047E190000-000000047E63FFFF 00000000000004B0 800000000000000E
RT_Data    000000047E640000-000000047EA8FFFF 0000000000000450 800000000000000E
Available  000000047EA90000-000000047EA9EFFF 000000000000000F 000000000000000E
BS_Data    000000047EA9F000-000000047EA9FFFF 0000000000000001 000000000000000E
BS_Code    000000047EAA0000-000000047EAE5FFF 0000000000000046 000000000000000E
BS_Data    000000047EAE6000-000000047FFFFFFF 000000000000151A 000000000000000E
MMIO       0000000000010000-000000000080FFFF 0000000000000800 8000000000000001
MMIO       0000000004040000-0000000004040FFF 0000000000000001 8000000000000001
MMIO       0000000004070000-0000000004070FFF 0000000000000001 8000000000000001
MMIO       0000000004120000-000000000415FFFF 0000000000000040 8000000000000001
MMIO       0000000004170000-000000000417FFFF 0000000000000010 8000000000000001
MMIO       0000000006510000-0000000006510FFF 0000000000000001 8000000000000001
MMIO       0000000006590000-0000000006590FFF 0000000000000001 8000000000000001
MMIO       0000000016004000-0000000016007FFF 0000000000000004 8000000000000001
Reserved   0000000084800000-0000000084FFFFFF 0000000000000800 0000000000000000
 
  Reserved  :         44,290 Pages (181,411,840 Bytes)
  LoaderCode:            299 Pages (1,224,704 Bytes)
  LoaderData:              0 Pages (0 Bytes)
  BS_Code   :          1,598 Pages (6,545,408 Bytes)
  BS_Data   :         14,252 Pages (58,376,192 Bytes)
  RT_Code   :          1,200 Pages (4,915,200 Bytes)
  RT_Data   :          9,296 Pages (38,076,416 Bytes)
  ACPI_Recl :             48 Pages (196,608 Bytes)
  ACPI_NVS  :             16 Pages (65,536 Bytes)
  MMIO      :          2,136 Pages (8,749,056 Bytes)
  MMIO_Port :              0 Pages (0 Bytes)
  PalCode   :              0 Pages (0 Bytes)
  Available :      4,122,793 Pages (16,886,960,128 Bytes)
  Persistent:              0 Pages (0 Bytes)
              -------------- 
Total Memory:         16,208 MB (16,996,360,192 Bytes)
Shell>
```

### 5.3 `acpiview -l`

```text
acpiview -l

Installed Table(s):
	   1. RSDP
	   2. XSDT
	   3. FACP
	   4. DSDT
	   5. SSDT
	   6. CSRT
	   7. DBG2
	   8. GTDT
	   9. IORT
	  10. PCCT
	  11. SDEI
	  12. APIC
	  13. SSDT
	  14. PPTT
	  15. MCFG
Shell>
```

### 5.4 `acpiview -s RSDP`

```text
acpiview -s RSDP


 --------------- RSDP Table --------------- 

Address  : 0x4798D0018
Length   : 36
  
00000000 : 52 53 44 20 50 54 52 20 - 17 43 49 58 54 45 4B 02   RSD PTR .CIXTEK.
00000010 : 00 00 00 00 24 00 00 00 - 98 FE 8D 79 04 00 00 00   ....$......y....
00000020 : 3C 00 00 00                                         <...

Table Checksum : OK

RSDP                                 :
  Signature                          : RSD PTR 
  Checksum                           : 0x17
  Oem ID                             : CIXTEK
  Revision                           : 2
  RSDT Address                       : 0x0
  Length                             : 36
  XSDT Address                       : 0x4798DFE98
  Extended Checksum                  : 0x3C
  Reserved                           : 0 0 0

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

### 5.5 `acpiview -s XSDT`

```text
acpiview -s XSDT


 --------------- XSDT Table --------------- 

Address  : 0x4798DFE98
Length   : 132
  
00000000 : 58 53 44 54 84 00 00 00 - 01 6C 43 49 58 54 45 4B   XSDT.....lCIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 20 20 20 20   SKY1EDK2....    
00000020 : 13 00 00 01 98 FC 8D 79 - 04 00 00 00 18 75 8D 79   .......y.....u.y
00000030 : 04 00 00 00 98 FA 8D 79 - 04 00 00 00 98 FB 8D 79   .......y.......y
00000040 : 04 00 00 00 98 E9 8D 79 - 04 00 00 00 18 BD 8D 79   .......y.......y
00000050 : 04 00 00 00 18 F9 8D 79 - 04 00 00 00 18 FA 8D 79   .......y.......y
00000060 : 04 00 00 00 98 EA 8D 79 - 04 00 00 00 18 CE 8D 79   .......y.......y
00000070 : 04 00 00 00 18 F1 8D 79 - 04 00 00 00 98 FF 8D 79   .......y.......y
00000080 : 04 00 00 00                                         ....

Table Checksum : OK

XSDT                                 :
  Signature                          : XSDT
  Length                             : 132
  Revision                           : 1
  Checksum                           : 0x6C
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         :     
  Creator Revision                   : 0x1000013
  Entry[0] - FACP                    : 0x4798DFC98
  Entry[1] - SSDT                    : 0x4798D7518
  Entry[2] - CSRT                    : 0x4798DFA98
  Entry[3] - DBG2                    : 0x4798DFB98
  Entry[4] - GTDT                    : 0x4798DE998
  Entry[5] - IORT                    : 0x4798DBD18
  Entry[6] - PCCT                    : 0x4798DF918
  Entry[7] - SDEI                    : 0x4798DFA18
  Entry[8] - APIC                    : 0x4798DEA98
  Entry[9] - SSDT                    : 0x4798DCE18
  Entry[10] - PPTT                   : 0x4798DF118
  Entry[11] - MCFG                   : 0x4798DFF98

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

### 5.6 `acpiview -s DBG2`

```text
acpiview -s DBG2


 --------------- DBG2 Table --------------- 

Address  : 0x4798DFB98
Length   : 92
  
00000000 : 44 42 47 32 5C 00 00 00 - 00 8B 43 49 58 54 45 4B   DBG2\.....CIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 43 49 58 20   SKY1EDK2....CIX 
00000020 : 01 00 00 00 2C 00 00 00 - 01 00 00 00 00 30 00 01   ....,........0..
00000030 : 0A 00 26 00 00 00 00 00 - 00 80 03 00 00 00 16 00   ..&.............
00000040 : 22 00 00 20 00 03 00 00 - 0D 04 00 00 00 00 00 10   ".. ............
00000050 : 00 00 5C 5F 53 42 2E 43 - 4F 4D 32 00               ..\_SB.COM2.

Table Checksum : OK

DBG2                                 :
  Signature                          : DBG2
  Length                             : 92
  Revision                           : 0
  Checksum                           : 0x8B
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         : CIX 
  Creator Revision                   : 0x1
  OffsetDbgDeviceInfo                : 0x2C
  NumberDbgDeviceInfo                : 1
  Debug Device Info                  :
    Revision                         : 0x0
    Length                           : 48
    Generic Address Registers Count  : 0x1
    NameSpace String Length          : 10
    NameSpace String Offset          : 0x26
    OEM Data Length                  : 0
    OEM Data Offset                  : 0x0
    Port Type                        : 0x8000
    Port SubType                     : 0x3
    Reserved                         : 0
    Base Address Register Offset     : 0x16
    Address Size Offset              : 0x22
    BaseAddressRegister              : 
      Address Space ID               : 0x0
      Register Bit Width             : 0x20
      Register Bit Offset            : 0x0
      Access Size                    : 0x3
      Address                        : 0x40D0000
    Address Size                     : 0x1000
    NameSpace String                 : \_SB.COM2 

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

### 5.7 `acpiview -s GTDT`

```text
acpiview -s GTDT


 --------------- GTDT Table --------------- 

Address  : 0x4798DE998
Length   : 132
  
00000000 : 47 54 44 54 84 00 00 00 - 03 C7 43 49 58 54 45 4B   GTDT......CIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 43 49 58 20   SKY1EDK2....CIX 
00000020 : 01 00 00 00 FF FF FF FF - FF FF FF FF 00 00 00 00   ................
00000030 : 1D 00 00 00 02 00 00 00 - 1E 00 00 00 02 00 00 00   ................
00000040 : 1B 00 00 00 02 00 00 00 - 1A 00 00 00 02 00 00 00   ................
00000050 : FF FF FF FF FF FF FF FF - 01 00 00 00 68 00 00 00   ............h...
00000060 : 1C 00 00 00 02 00 00 00 - 01 1C 00 00 00 80 00 16   ................
00000070 : 00 00 00 00 00 30 00 16 - 00 00 00 00 98 01 00 00   .....0..........
00000080 : 00 00 00 00                                         ....

Table Checksum : OK

GTDT                                 :
  Signature                          : GTDT
  Length                             : 132
  Revision                           : 3
  Checksum                           : 0xC7
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         : CIX 
  Creator Revision                   : 0x1
  CntControlBase Physical Address    : 0xFFFFFFFFFFFFFFFF
  Reserved                           : 0x0
  Secure EL1 timer GSIV              : 0x1D
  Secure EL1 timer FLAGS             : 0x2
  Non-Secure EL1 timer GSIV          : 0x1E
  Non-Secure EL1 timer FLAGS         : 0x2
  Virtual timer GSIV                 : 0x1B
  Virtual timer FLAGS                : 0x2
  Non-Secure EL2 timer GSIV          : 0x1A
  Non-Secure EL2 timer FLAGS         : 0x2
  CntReadBase Physical address       : 0xFFFFFFFFFFFFFFFF
  Platform Timer Count               : 1
  Platform Timer Offset              : 0x68
  Virtual EL2 Timer GSIV             : 0x1C
  Virtual EL2 Timer Flags            : 0x2
  Arm Generic Watchdog               :
    Type                             : 1
    Length                           : 28
    Reserved                         : 0
    RefreshFrame Physical address    : 0x16008000
    ControlFrame Physical address    : 0x16003000
    Watchdog Timer GSIV              : 0x198
    Watchdog Timer Flags             : 0x0

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

### 5.8 `acpiview -s MCFG`

```text
acpiview -s MCFG


 --------------- MCFG Table --------------- 

Address  : 0x4798DFF98
Length   : 76
  
00000000 : 4D 43 46 47 4C 00 00 00 - 01 FA 43 49 58 54 45 4B   MCFGL.....CIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 43 49 58 20   SKY1EDK2....CIX 
00000020 : 01 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 20   ............... 
00000030 : 00 00 00 00 00 00 60 7F - 00 00 00 00 00 00 00 20   ......`........ 
00000040 : 00 00 00 00 00 00 30 4F - 00 00 00 00               ......0O....

Table Checksum : OK

MCFG                                 :
  Signature                          : MCFG
  Length                             : 76
  Revision                           : 1
  Checksum                           : 0xFA
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         : CIX 
  Creator Revision                   : 0x1
  Reserved                           : 0x0
  PCI Configuration Space            :
    Base Address                     : 0x20000000
    PCI Segment Group No.            : 0x0
    Start Bus No.                    : 0x60
    End Bus No.                      : 0x7F
    Reserved                         : 0x0
  PCI Configuration Space            :
    Base Address                     : 0x20000000
    PCI Segment Group No.            : 0x0
    Start Bus No.                    : 0x30
    End Bus No.                      : 0x4F
    Reserved                         : 0x0

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

### 5.9 `acpiview -s PCCT`

```text
acpiview -s PCCT


 --------------- PCCT Table --------------- 

Address  : 0x4798DF918
Length   : 138
  
00000000 : 50 43 43 54 8A 00 00 00 - 02 4F 43 49 58 54 45 4B   PCCT.....OCIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 43 49 58 20   SKY1EDK2....CIX 
00000020 : 01 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000030 : 02 5A 00 00 00 00 00 00 - 80 12 BF 83 00 00 00 00   .Z..............
00000040 : 00 10 00 00 00 00 00 00 - 00 20 00 03 90 00 59 06   ......... ....Y.
00000050 : 00 00 00 00 FE FF FF FF - 00 00 00 00 01 00 00 00   ................
00000060 : 00 00 00 00 F4 01 00 00 - 60 09 00 00 32 00 00 20   ........`...2.. 
00000070 : 00 03 00 00 00 00 00 00 - 00 00 FE FF FF FF 00 00   ................
00000080 : 00 00 01 00 00 00 00 00 - 00 00                     ..........

Table Checksum : OK

PCCT                                 :
  Signature                          : PCCT
  Length                             : 138
  Revision                           : 2
  Checksum                           : 0x4F
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         : CIX 
  Creator Revision                   : 0x1
  Flags                              : 
  Reserved                           : 
  Subspace Type 2                    :
    Type                             : 0x2
    Length                           : 90
    Platform Interrupt               : 0x0
    Platform Interrupt Flags         : 0x0
    Reserved                         : 0x0
    Base Address                     : 0x83BF1280
    Memory Range Length              : 0x1000
    Doorbell Register                : 
      Address Space ID               : 0x0
      Register Bit Width             : 0x20
      Register Bit Offset            : 0x0
      Access Size                    : 0x3
      Address                        : 0x6590090

    Doorbell Preserve                : 0xFFFFFFFE
    Doorbell Write                   : 0x1
    Nominal Latency                  : 500
    Maximum Periodic Access Rate     : 2400
    Minimum Request Turnaround Time  : 50
    Platform Interrupt Ack Register  : 
      Address Space ID               : 0x0
      Register Bit Width             : 0x20
      Register Bit Offset            : 0x0
      Access Size                    : 0x3
      Address                        : 0x0

    Platform Interrupt Ack Preserve  : 0xFFFFFFFE
    Platform Interrupt Ack Write     : 0x1

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

### 5.10 `acpiview -s CSRT`

```text
acpiview -s CSRT


 --------------- CSRT Table --------------- 

Address  : 0x4798DFA98
Length   : 140
  
00000000 : 43 53 52 54 8C 00 00 00 - 00 65 43 49 58 54 45 4B   CSRT.....eCIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 43 49 58 20   SKY1EDK2....CIX 
00000020 : 01 00 00 00 34 00 00 00 - 43 49 58 20 00 00 00 00   ....4...CIX ....
00000030 : 00 00 00 00 00 00 00 00 - 1C 00 00 00 00 00 00 00   ................
00000040 : 00 00 19 04 00 00 00 00 - 4F 01 00 00 00 00 08 20   ........O...... 
00000050 : 00 00 20 00 00 00 00 00 - 34 00 00 00 43 49 58 20   .. .....4...CIX 
00000060 : 00 00 00 00 01 00 00 00 - 00 00 00 00 1C 00 00 00   ................
00000070 : 00 00 00 00 00 00 01 07 - 00 00 00 00 06 01 00 00   ................
00000080 : 00 00 08 20 20 00 20 00 - 00 00 00 00               ...  . .....

Table Checksum : OK

ACPI Table Header                    :
  Signature                          : CSRT
  Length                             : 140
  Revision                           : 0
  Checksum                           : 0x65
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         : CIX 
  Creator Revision                   : 0x1

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

### 5.11 `acpiview -s SDEI`

```text
acpiview -s SDEI


 --------------- SDEI Table --------------- 

Address  : 0x4798DFA18
Length   : 36
  
00000000 : 53 44 45 49 24 00 00 00 - 01 B8 43 49 58 54 45 4B   SDEI$.....CIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 43 49 58 20   SKY1EDK2....CIX 
00000020 : 01 00 00 00                                         ....

Table Checksum : OK

ACPI Table Header                    :
  Signature                          : SDEI
  Length                             : 36
  Revision                           : 1
  Checksum                           : 0xB8
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         : CIX 
  Creator Revision                   : 0x1

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

### 5.12 `pci` & `dh -p PciRootBridgeIo`

```text
pci
   Seg  Bus  Dev  Func
   ---  ---  ---  ----
    00   60   00    00 ==> Bridge Device - PCI/PCI bridge
             Vendor 17CD Device 0100 Prog Interface 0
    00   61   00    00 ==> Network Controller - Ethernet controller
             Vendor 10EC Device 8126 Prog Interface 0
    00   30   00    00 ==> Bridge Device - PCI/PCI bridge
             Vendor 17CD Device 0100 Prog Interface 0
    00   31   00    00 ==> Network Controller - Ethernet controller
             Vendor 10EC Device 8126 Prog Interface 0
Shell>
```

### 5.13 `dh -p GraphicsOutput -v`

```text
dh -p GraphicsOutput -v
Handle dump by protocol 'GraphicsOutput'
A0: StdErr(0) ConsoleOut(0) SimpleTextOut(7C9938B0)   Address: 7C9938B0 Attrib 0
7
  *  mode 0: Col 80 Row 25
     mode 1: Col 80 Row 50
     mode 2: Col 100 Row 31
     mode 3: Col 128 Row 40
     mode 4: Col 160 Row 42
     mode 5: Col 240 Row 56 DevicePath(7C996398)   VenHw(70CB8A73-5B96-32B9-8F78
-F6248A92F3FE) GraphicsOutput(7C996378)   Max Mode..............: 0x00000001
  Current Mode..........: 0x00000000
  Frame Buffer Base.....: 0x0000000084800000
  Frame Buffer Size.....: 0x00000000007E9000
  Mode Info Size........: 0x0000000000000024
  Information
    Version.............: 0x00000000
    HorizontalResolution: 1920
    VerticalResolution..: 1080
    Pixel Format........: PixelBlueGreenRedReserved8BitPerColor
    Pixels / Scan Line..: 1920
    Pixel Info
      RedMask...........: 0x00000000
      GreenMask.........: 0x00000000
      BlueMask..........: 0x00000000
  Supported Resolution List
    Resolution[0]:
      Horizontal........: 1920
      Vertical..........: 1080 
98: UGADraw(7DD62330) GraphicsOutput(7DD62358)   Max Mode..............: 0x00000
001
  Current Mode..........: 0x00000000
  Frame Buffer Base.....: 0x0000000084800000
  Frame Buffer Size.....: 0x00000000007E9000
  Mode Info Size........: 0x0000000000000024
  Information
    Version.............: 0x00000000
    HorizontalResolution: 1920
    VerticalResolution..: 1080
    Pixel Format........: PixelBlueGreenRedReserved8BitPerColor
    Pixels / Scan Line..: 1920
    Pixel Info
      RedMask...........: 0x00000000
      GreenMask.........: 0x00000000
      BlueMask..........: 0x00000000
  Supported Resolution List
    Resolution[0]:
      Horizontal........: 1920
      Vertical..........: 1080 SimpleTextOut(7DD622C8)   Address: 7DD622C8 Attri
b 07
  *  mode 0: Col 80 Row 25
     mode 1: Col 80 Row 50
     mode 2: Col 100 Row 31 
Shell>
```

### 5.14 `dh -p SerialIo` / `SimpleNetwork -v`

```text
dh -p SimpleNetwork -v
Handle dump by protocol 'SimpleNetwork'
45: E4F61863-FE2C-4B56-A8F4-08519BC439DF(7C350118) ManagedNetworkServiceBinding(
7C350CC0) VlanConfig(7C781D30) SimpleNetwork(7C9E700C) DevicePath(7C9E6018)   Ve
nHw(0D51905B-B77E-452A-A2C0-ECA0CC8D514A,000032090000000000)/MAC(3A0E03040506,0x
1) 0D51905B-B77E-452A-A2C0-ECA0CC8D514A(7CDE9D18) 
Shell>
```

### 5.15 `devices`

```text
devices
     T   D
     Y C I
     P F A
CTRL E G G #P #D #C  Device Name
==== = = = == == === =========================================================
  42 R - -  0  1   1 VenHw(D3987D4B-971A-435F-8CAF-4967EB627241)/Uart(115200,8,N
,1)
  45 R - -  0  3   7 VenHw(0D51905B-B77E-452A-A2C0-ECA0CC8D514A,0000320900000000
00)/MAC(3A0E03040506,0x1)
  78 R - -  0  1   2 PciRoot(0x2)
  79 R - -  0  1   2 PciRoot(0x3)
  97 D - -  3  0   0 Primary Console Input Device
  98 D - -  2  0   0 Primary Console Output Device
  99 D - -  2  0   0 Primary Standard Error Device
  A0 R - -  0  4   2 VenHw(70CB8A73-5B96-32B9-8F78-F6248A92F3FE)
  C3 R - -  0  3   2 eXtensible Host Controller (USB 3.0)
  C4 R - -  0  3   0 eXtensible Host Controller (USB 3.0)
  C5 R - -  0  3   0 eXtensible Host Controller (USB 3.0)
  C6 R - -  0  3   0 eXtensible Host Controller (USB 3.0)
  C7 R - -  0  3   0 eXtensible Host Controller (USB 3.0)
  C8 R - -  0  3   0 eXtensible Host Controller (USB 3.0)
  C9 R - -  0  3   0 eXtensible Host Controller (USB 3.0)
  CA R - -  0  3   0 eXtensible Host Controller (USB 3.0)
  CB R - -  0  3   0 eXtensible Host Controller (USB 3.0)
  CC R - -  0  3   0 eXtensible Host Controller (USB 3.0)
  CD D - -  1  0   0 PciRoot(0x2)/Pci(0x0,0x0)
  CE D - -  1  0   0 PciRoot(0x2)/Pci(0x0,0x0)/Pci(0x0,0x0)
  CF D - -  1  0   0 PciRoot(0x3)/Pci(0x0,0x0)
  D0 D - -  1  0   0 PciRoot(0x3)/Pci(0x0,0x0)/Pci(0x0,0x0)
  D1 B - -  1  5   3 Tty Terminal Serial Console
  D2 D - -  1  0   0 VenHw(0D51905B-B77E-452A-A2C0-ECA0CC8D514A,0000320900000000
00)/MAC(3A0E03040506,0x1)/VenHw(D79DF6B0-EF44-43BD-9797-43E93BCF5FA8)
  D3 D - -  1  1   0 MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
  D4 B - -  1  3   1 Generic Usb Keyboard
  D5 B - -  1  2   1 Generic Usb Mouse
  D6 D - -  1  1   0 MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
  D7 D - -  1  1   0 MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
  D8 D - -  1  1   0 MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
  DD D - -  1  1   0 MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
  E0 D - -  1  1   0 MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
Shell>
```

### 5.16 `drivers`

```text
drivers
            T   D
D           Y C I
R           P F A
V  VERSION  E G G #D #C DRIVER NAME                         IMAGE NAME
== ======== = = = == == =================================== ==========
44 0000000A D - -  1  - SNP GMAC Driver                     GmacSnpDxe
85 00000010 D - - 10  - PCI I/O protocol emulation driver f NonDiscoverablePciDe
viceDxe
86 00000020 ? - -  -  - Usb Uhci Driver                     UhciDxe
87 00000030 ? - -  -  - Usb Ehci Driver                     EhciDxe
88 00000030 D - - 10  - Usb Xhci Driver                     XhciDxe
89 0000000A B - - 10  2 Usb Bus Driver                      UsbBusDxe
8A 00000011 ? - -  -  - Usb Mass Storage Driver             UsbMassStorageDxe
8B 0000000A D - -  1  - Usb Keyboard Driver                 UsbKbDxe
8C 0000000A D - -  1  - Usb Mouse Driver                    UsbMouseDxe
90 0000000A D - -  2  - Platform Console Management Driver  ConPlatformDxe
91 0000000A D - -  2  - Platform Console Management Driver  ConPlatformDxe
92 0000000A B - -  2  2 Console Splitter Driver             ConSplitterDxe
93 0000000A B - -  1  1 Console Splitter Driver             ConSplitterDxe
94 0000000A ? - -  -  - Console Splitter Driver             ConSplitterDxe
95 0000000A B - -  2  2 Console Splitter Driver             ConSplitterDxe
96 0000000A B - -  2  2 Console Splitter Driver             ConSplitterDxe
9A 0000000A D - -  1  - Graphics Console Driver             GraphicsConsoleDxe
9B 0000000A B - -  1  1 Serial Terminal Driver              TerminalDxe
9C 00000010 ? - -  -  - Cix I2c Hid keyboard Driver         I2cHidKeyboard
9E 00000010 ? - -  -  - Cix Hid Service Driver              I2cHidServiceDriver
A2 00014400 ? - X  -  - AMD GOP ARM64 Release Driver, Rev.  AmdGop
A3 0000000A ? - -  -  - Generic Disk I/O Driver             DiskIoDxe
A4 0000000B ? - -  -  - Partition Driver(MBR/GPT/El Torito) PartitionDxe
A5 0000000A ? - -  -  - FAT File System Driver              Fat
A8 0000000A B - -  2  4 PCI Bus Driver                      PciBusDxe
AA 00000010 ? - -  -  - NVM Express Driver                  NvmExpressDxe
AB 0000000A ? - -  -  - Simple Network Protocol Driver      SnpDxe
AC 0000000A B - -  1  1 VLAN Configuration Driver           VlanConfigDxe
AD 0000000A B - -  1  6 MNP Network Service Driver          MnpDxe
AE 0000000A ? - -  -  - ARP Network Service Driver          ArpDxe
AF 0000000A ? - -  -  - DHCP Protocol Driver                Dhcp4Dxe
B0 0000000A ? - -  -  - IP4 Network Service Driver          Ip4Dxe
B1 0000000A ? - -  -  - UDP Network Service Driver          Udp4Dxe
B2 0000000A ? - -  -  - MTFTP4 Network Service              Mtftp4Dxe
B3 0000000A ? - -  -  - DHCP6 Protocol Driver               Dhcp6Dxe
B4 0000000A D - -  6  - IP6 Network Service Driver          Ip6Dxe
B5 0000000A ? - -  -  - UDP6 Network Service Driver         Udp6Dxe
B6 0000000A ? - -  -  - MTFTP6 Network Service Driver       Mtftp6Dxe
B7 0000000A ? - -  -  - TCP Network Service Driver          TcpDxe
B8 0000000A ? - -  -  - TCP Network Service Driver          TcpDxe
B9 0000000A ? - -  -  - UEFI PXE Base Code Driver           UefiPxeBcDxe
BA 0000000A ? - -  -  - UEFI PXE Base Code Driver           UefiPxeBcDxe
BB 00000000 ? - -  -  - DNS Network Service Driver          DnsDxe
BC 00000000 ? - -  -  - DNS Network Service Driver          DnsDxe
BD 0000000A ? - -  -  - HttpDxe                             HttpDxe
BE 0000000A ? - -  -  - HttpDxe                             HttpDxe
BF 0000000A ? - -  -  - UEFI HTTP Boot Driver               HttpBootDxe
C0 0000000A ? - -  -  - UEFI HTTP Boot Driver               HttpBootDxe
Shell>
```

### 5.17 `devtree`

```text
devtree
 Ctrl[03] MemoryMapped(0xB,0x84400000,0x845FFFFF)
 Ctrl[04] Fv(9A15AA37-D555-4A4E-B541-86391FF68164)
 Ctrl[17] VenHw(7D4BC61B-2E8D-4886-BE2E-ADF8919E738B,00)
 Ctrl[42] VenHw(D3987D4B-971A-435F-8CAF-4967EB627241)/Uart(115200,8,N,1)
   Ctrl[D1] Tty Terminal Serial Console
     Ctrl[97] Primary Console Input Device
     Ctrl[98] Primary Console Output Device
     Ctrl[99] Primary Standard Error Device
 Ctrl[45] VenHw(0D51905B-B77E-452A-A2C0-ECA0CC8D514A,000032090000000000)/MAC(3A0
E03040506,0x1)
   Ctrl[D2] VenHw(0D51905B-B77E-452A-A2C0-ECA0CC8D514A,000032090000000000)/MAC(3
A0E03040506,0x1)/VenHw(D79DF6B0-EF44-43BD-9797-43E93BCF5FA8)
   Ctrl[D3] MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
   Ctrl[D6] MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
   Ctrl[D7] MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
   Ctrl[D8] MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
   Ctrl[DD] MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
   Ctrl[E0] MNP (MAC=3A-0E-03-04-05-06, ProtocolType=0x86DD, VlanId=0)
 Ctrl[48] VenHw(85127A3C-3F52-A0F8-3BE8-03D5CC56266F,000001040000000000)
 Ctrl[49] VenHw(85127A3C-3F52-A0F8-3BE8-03D5CC56266F,000002040000000001)
 Ctrl[4A] VenHw(85127A3C-3F52-A0F8-3BE8-03D5CC56266F,000003040000000002)
 Ctrl[4B] VenHw(85127A3C-3F52-A0F8-3BE8-03D5CC56266F,000004040000000003)
 Ctrl[4C] VenHw(85127A3C-3F52-A0F8-3BE8-03D5CC56266F,000005040000000004)
 Ctrl[4D] VenHw(85127A3C-3F52-A0F8-3BE8-03D5CC56266F,000006040000000005)
 Ctrl[4E] VenHw(85127A3C-3F52-A0F8-3BE8-03D5CC56266F,000007040000000006)
 Ctrl[4F] VenHw(85127A3C-3F52-A0F8-3BE8-03D5CC56266F,000008040000000007)
 Ctrl[51] VenHw(DEB15FAE-C007-4A82-B72F-2E6E39C02FF5,01EE01B94ED5452149B28D15908
89A9F7A)
 Ctrl[53] VenHw(EE36E7A4-B9C2-4978-96BA-2C92982E37C5,000009040000000000)
 Ctrl[78] PciRoot(0x2)
   Ctrl[CD] PciRoot(0x2)/Pci(0x0,0x0)
   Ctrl[CE] PciRoot(0x2)/Pci(0x0,0x0)/Pci(0x0,0x0)
 Ctrl[79] PciRoot(0x3)
   Ctrl[CF] PciRoot(0x3)/Pci(0x0,0x0)
   Ctrl[D0] PciRoot(0x3)/Pci(0x0,0x0)/Pci(0x0,0x0)
 Ctrl[7E] VenHw(9781127C-C158-42C9-8263-033D98101EC6)
 Ctrl[8E] VenHw(F0E6A44F-7195-41C3-AC64-54F202CD0A21)
 Ctrl[8F] VenHw(5DAF50A5-EA81-4DE2-8F9B-CABDA9CF5C14)
 Ctrl[A0] VenHw(70CB8A73-5B96-32B9-8F78-F6248A92F3FE)
   Ctrl[98] Primary Console Output Device
   Ctrl[99] Primary Standard Error Device
 Ctrl[C3] eXtensible Host Controller (USB 3.0)
   Ctrl[D4] Generic Usb Keyboard
     Ctrl[97] Primary Console Input Device
   Ctrl[D5] Generic Usb Mouse
     Ctrl[97] Primary Console Input Device
 Ctrl[C4] eXtensible Host Controller (USB 3.0)
 Ctrl[C5] eXtensible Host Controller (USB 3.0)
 Ctrl[C6] eXtensible Host Controller (USB 3.0)
 Ctrl[C7] eXtensible Host Controller (USB 3.0)
 Ctrl[C8] eXtensible Host Controller (USB 3.0)
 Ctrl[C9] eXtensible Host Controller (USB 3.0)
 Ctrl[CA] eXtensible Host Controller (USB 3.0)
 Ctrl[CB] eXtensible Host Controller (USB 3.0)
 Ctrl[CC] eXtensible Host Controller (USB 3.0)
 Ctrl[DA] VenHw(462CAA21-7614-4503-836E-8AB6F4662331)
 Ctrl[DB] VenHw(5B6F7107-BB3C-4660-92CD-542690280BBD)
 Ctrl[DC] VenHw(102579A0-3686-466E-ACD8-80C087044F4A)
 Ctrl[DE] VenHw(1DDDBE15-481D-4D2B-8277-B191EAF66525)
 Ctrl[DF] VenHw(165A028F-0BB2-4B5F-8747-77592E3F6499)
 Ctrl[E1] VenHw(8E6D99EE-7531-48F8-8745-7F6144468FF2)
Shell>
```

### 5.18 `smbiosview -t 1` (System)

```text
smbiosview -t 1
SMBIOS 3.0 (64-bit) Entry Point Structure:
Anchor String:        _SM3_
EPS Checksum:         0xBC
Entry Point Len:      24
Version:              3.6
SMBIOS Docrev:        0x0
Table Max Size:       2177
Table Address:        0x47E860000
Entry Point revision: 0x1

=========================================================
Query Structure, conditions are:
QueryType   = 1
QueryHandle = Random
ShowType    = SHOW_DETAIL


=========================================================
Type=1, Handle=0xB
Dump Structure as:
Index=12,Length=0x92,Addr=0x47E8603C3
00000000: 01 1B 0B 00 01 08 03 04-FF FF FF FF FF FF FF FF  *................*
00000010: FF FF FF FF FF FF FF FF-06 05 06 43 69 78 20 54  *...........Cix T*
00000020: 65 63 68 6E 6F 6C 6F 67-79 20 47 72 6F 75 70 20  *echnology Group *
00000030: 43 6F 2E 2C 20 4C 74 64-2E 00 43 49 58 20 42 6F  *Co., Ltd..CIX Bo*
00000040: 61 72 64 00 31 2E 30 00-43 69 78 20 53 79 73 74  *ard.1.0.Cix Syst*
00000050: 65 6D 20 53 65 72 69 61-6C 20 4E 75 6D 62 65 00  *em Serial Numbe.*
00000060: 44 65 66 61 75 6C 74 00-44 65 66 61 75 6C 74 00  *Default.Default.*
00000070: 43 49 58 20 4D 65 72 61-6B 20 42 6F 61 72 64 00  *CIX Merak Board.*
00000080: 43 49 58 20 50 68 65 63-64 61 20 42 6F 61 72 64  *CIX Phecda Board*
00000090: 00 00                                            *..*
Structure Type: System Information
Format part Len : 27
Structure Handle: 11
Manufacturer: Cix Technology Group Co., Ltd.
ProductName: CIX Phecda Board
Version: 1.0
SerialNumber: Cix System Serial Numbe
Dump Uuid
size=16:
00000000: FF FF FF FF FF FF FF FF-FF FF FF FF FF FF FF FF  *................*
System Wakeup Type: Power Switch
SKUNumber: Default
Family: Default


=========================================================
Shell>
```

### 5.19 `smbiosview -t 2` (Base Board)

```text
smbiosview -t 2
SMBIOS 3.0 (64-bit) Entry Point Structure:
Anchor String:        _SM3_
EPS Checksum:         0xBC
Entry Point Len:      24
Version:              3.6
SMBIOS Docrev:        0x0
Table Max Size:       2177
Table Address:        0x47E860000
Entry Point revision: 0x1

=========================================================
Query Structure, conditions are:
QueryType   = 2
QueryHandle = Random
ShowType    = SHOW_DETAIL


=========================================================
Type=2, Handle=0x1000
Dump Structure as:
Index=13,Length=0xA5,Addr=0x47E860455
00000000: 02 11 00 10 01 08 03 04-05 01 06 01 10 0A 01 04  *................*
00000010: 00 43 69 78 20 54 65 63-68 6E 6F 6C 6F 67 79 20  *.Cix Technology *
00000020: 47 72 6F 75 70 20 43 6F-2E 2C 20 4C 74 64 2E 00  *Group Co., Ltd..*
00000030: 43 49 58 20 42 6F 61 72-64 00 31 2E 30 00 43 69  *CIX Board.1.0.Ci*
00000040: 78 20 42 61 73 65 20 42-6F 61 72 64 20 53 65 72  *x Base Board Ser*
00000050: 69 61 6C 20 4E 75 6D 62-65 72 00 43 69 78 20 42  *ial Number.Cix B*
00000060: 61 73 65 20 42 6F 61 72-64 20 41 73 73 65 74 20  *ase Board Asset *
00000070: 54 61 67 00 50 61 72 74-20 43 6F 6D 70 6F 6E 65  *Tag.Part Compone*
00000080: 6E 74 00 43 49 58 20 4D-65 72 61 6B 20 42 6F 61  *nt.CIX Merak Boa*
00000090: 72 64 00 43 49 58 20 50-68 65 63 64 61 20 42 6F  *rd.CIX Phecda Bo*
000000A0: 61 72 64 00 00                                   *ard..*
Structure Type: Base Board Information
Format part Len : 17
Structure Handle: 4096
Manufacturer: Cix Technology Group Co., Ltd.
ProductName: CIX Phecda Board
Version: 1.0
SerialNumber: Cix Base Board Serial Number
AssetTag: Cix Base Board Asset Tag
Base Board Feature Flags: Hosting board
LocationInChassis: Part Component
ChassisHandle: 0x1001
Base Board Board Type: Motherboard


=========================================================
Shell>
```

### 5.20 `smbiosview -t 4` (Processor)

```text
smbiosview -t 4
SMBIOS 3.0 (64-bit) Entry Point Structure:
Anchor String:        _SM3_
EPS Checksum:         0xBC
Entry Point Len:      24
Version:              3.6
SMBIOS Docrev:        0x0
Table Max Size:       2177
Table Address:        0x47E860000
Entry Point revision: 0x1

=========================================================
Query Structure, conditions are:
QueryType   = 4
QueryHandle = Random
ShowType    = SHOW_DETAIL


=========================================================
Type=4, Handle=0x4
Dump Structure as:
Index=4,Length=0x7B,Addr=0x47E8600A5
00000000: 04 32 04 00 01 03 FE 02-11 D8 0F 41 00 00 00 00  *.2.........A....*
00000010: 03 00 E8 03 28 0A DC 05-41 02 01 00 02 00 03 00  *....(...A.......*
00000020: 04 05 06 0C 0C 0C AC 00-02 01 0C 00 0C 00 0C 00  *................*
00000030: 00 00 43 50 55 30 31 00-43 69 78 20 54 65 63 68  *..CPU01.Cix Tech*
00000040: 6E 6F 6C 6F 67 79 20 47-72 6F 75 70 20 43 6F 2E  *nology Group Co.*
00000050: 2C 20 4C 74 64 2E 00 43-49 58 20 50 31 20 43 44  *, Ltd..CIX P1 CD*
00000060: 38 31 36 30 00 30 30 34-43 30 43 30 38 30 34 39  *8160.004C0C08049*
00000070: 31 43 43 39 31 00 20 00-20 00 00                 *1CC91. . ..*
Structure Type: Processor Information
Format part Len : 50
Structure Handle: 4
SocketDesignation: CPU01
Processor Type:  Central Processor
Processor Family: Undefined processor family and type
ProcessorManufacturer: Cix Technology Group Co., Ltd.
Dump ProcessorId
size=8:
00000000: 11 D8 0F 41 00 00 00 00-                         *...A....*
ProcessorVersion: CIX P1 CD8160
Processor Information -  Voltage:
ExternalClock: 1000
MaxSpeed: 2600
CurrentSpeed: 1500
Processor Status:
CPU Socket Populated
CPU Enabled
Processor Upgrade: Unknown
L1CacheHandle: 0x1
L2CacheHandle: 0x2
L3CacheHandle: 0x3
SerialNumber: 004C0C080491CC91
AssetTag:  
PartNumber:  
CoreCount: 12
EnabledCoreCount: 12
ThreadCount: 12
Processor Characteristics:  64-bit Capable |  Multi-Core |  Execute Protection |
  Power/Performance Control
CoreCount2: 12
EnabledCoreCount2: 12
ThreadCount2: 12


=========================================================
Shell>
```

### 5.21 `smbiosview -t 16` (Memory Array)

```text
smbiosview -t 16
SMBIOS 3.0 (64-bit) Entry Point Structure:
Anchor String:        _SM3_
EPS Checksum:         0xBC
Entry Point Len:      24
Version:              3.6
SMBIOS Docrev:        0x0
Table Max Size:       2177
Table Address:        0x47E860000
Entry Point revision: 0x1

=========================================================
Query Structure, conditions are:
QueryType   = 16
QueryHandle = Random
ShowType    = SHOW_DETAIL


=========================================================
Type=16, Handle=0x800
Dump Structure as:
Index=5,Length=0x19,Addr=0x47E860120
00000000: 10 17 00 08 03 03 05 00-00 00 04 FE FF 04 00 00  *................*
00000010: 00 00 00 00 00 00 00 00-00                       *.........*
Structure Type: Physical Memory Array 
Format part Len : 23
Structure Handle: 2048
Physical Memory Array Location:   System board or motherboard
Physical Memory Array Use:  System memory
Physical Memory Array Error Correction Types:   Single-bit ECC
MaximumCapacity: 0x4000000
MemoryErrorInformationHandle: 0xFFFE
NumberOfMemoryDevices: 0x4
ExtendedMaximumCapacity: 0x0


=========================================================
Shell>
```

### 5.22 `smbiosview -t 19` (Memory Mapped Address)

```text
smbiosview -t 19
SMBIOS 3.0 (64-bit) Entry Point Structure:
Anchor String:        _SM3_
EPS Checksum:         0xBC
Entry Point Len:      24
Version:              3.6
SMBIOS Docrev:        0x0
Table Max Size:       2177
Table Address:        0x47E860000
Entry Point revision: 0x1

=========================================================
Query Structure, conditions are:
QueryType   = 19
QueryHandle = Random
ShowType    = SHOW_DETAIL


=========================================================
Type=19, Handle=0x9
Dump Structure as:
Index=10,Length=0x21,Addr=0x47E860359
00000000: 13 1F 09 00 FF FF FF FF-FF FF FF FF 00 08 01 00  *................*
00000010: 00 00 80 00 00 00 00 FF-FF FF 7F 04 00 00 00 00  *................*
00000020: 00                                               *.*
Structure Type: Memory Array Mapped Address 
Format part Len : 31
Structure Handle: 9
StartingAddress: 0xFFFFFFFF
EndingAddress: 0xFFFFFFFF
MemoryArrayHandle: 0x800
PartitionWidth: 0x1
ExtendedStartingAddress: 0x80000000
ExtendedEndingAddress: 0x47FFFFFFF


=========================================================
Shell>
```

### 5.23 PCIe 配置空间前 256 字节（`00:30/31` 与 `00:60/61`）

#### `pci_30`
```text
pci 30 00 00 -i
  PCI Segment 00 Bus 30 Device 00 Func 00 [EFI 0030000000]
  00000000: CD 17 00 01 07 00 10 00-00 00 04 06 00 00 01 00  *................*
  00000010: 00 00 00 00 00 00 00 00-30 31 31 00 00 00 00 00  *........011.....*
  00000020: 00 38 00 38 F1 FF 01 00-FF FF FF FF 00 00 00 00  *.8.8............*
  00000030: 00 00 00 00 80 00 00 00-00 00 00 00 FF 01 00 00  *................*

  00000040: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000050: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000060: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000070: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000080: 01 90 03 5A 08 00 00 00-00 00 00 00 00 00 00 00  *...Z............*
  00000090: 05 B0 8A 01 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  000000A0: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  000000B0: 11 C0 01 00 40 00 00 00-40 00 00 00 00 00 00 00  *....@...@.......*
  000000C0: 10 00 42 00 02 80 00 00-50 38 00 00 14 AC 51 00  *..B.....P8....Q.*
  000000D0: 00 00 13 30 00 00 00 00-00 00 00 00 00 00 00 00  *...0............*
  000000E0: 00 00 00 00 DF 0B 75 00-00 00 00 00 1E 00 80 01  *......u.........*
```

#### `pci_31`
```text
pci 31 00 00 -i
  PCI Segment 00 Bus 31 Device 00 Func 00 [EFI 0031000000]
  00000000: EC 10 26 81 00 00 10 00-01 00 00 02 00 00 00 00  *..&.............*
  00000010: 01 10 00 00 00 00 00 00-04 00 00 38 00 00 00 00  *...........8....*
  00000020: 04 00 01 38 00 00 00 00-00 00 00 00 EC 10 23 01  *...8..........#.*
  00000030: 00 00 00 00 40 00 00 00-00 00 00 00 FF 01 00 00  *....@...........*

  00000040: 01 50 C3 FF 08 00 00 00-00 00 00 00 00 00 00 00  *.P..............*
  00000050: 05 70 80 01 00 00 00 00-00 00 00 00 00 00 00 00  *.p..............*
  00000060: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000070: 10 B0 02 02 C2 8C 00 00-50 20 10 00 13 7C 47 00  *........P ...|G.*
  00000080: 00 00 13 10 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000090: 00 00 00 00 1F 18 0C 00-00 00 00 00 0E 00 00 00  *................*
  000000A0: 03 00 1E 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  000000B0: 11 D0 1F 00 04 00 00 00-04 08 00 00 00 00 00 00  *................*
  000000C0: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  000000D0: 03 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  000000E0: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
```

#### `pci_60`
```text
pci 60 00 00 -i
  PCI Segment 00 Bus 60 Device 00 Func 00 [EFI 0060000000]
  00000000: CD 17 00 01 07 00 10 00-00 00 04 06 00 00 01 00  *................*
  00000010: 00 00 00 00 00 00 00 00-60 61 61 00 00 00 00 00  *........`aa.....*
  00000020: 00 40 00 40 F1 FF 01 00-FF FF FF FF 00 00 00 00  *.@.@............*
  00000030: 00 00 00 00 80 00 00 00-00 00 00 00 FF 01 00 00  *................*

  00000040: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000050: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000060: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000070: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000080: 01 90 03 5A 08 00 00 00-00 00 00 00 00 00 00 00  *...Z............*
  00000090: 05 B0 8A 01 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  000000A0: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  000000B0: 11 C0 01 00 40 00 00 00-40 00 00 00 00 00 00 00  *....@...@.......*
  000000C0: 10 00 42 00 02 80 00 00-50 38 00 00 14 AC 51 00  *..B.....P8....Q.*
  000000D0: 00 00 13 30 00 00 00 00-00 00 00 00 00 00 00 00  *...0............*
  000000E0: 00 00 00 00 DF 0B 75 00-00 00 00 00 1E 00 80 01  *......u.........*
```

#### `pci_61`
```text
pci 61 00 00 -i
  PCI Segment 00 Bus 61 Device 00 Func 00 [EFI 0061000000]
  00000000: EC 10 26 81 00 00 10 00-01 00 00 02 00 00 00 00  *..&.............*
  00000010: 01 00 00 00 00 00 00 00-04 00 00 40 00 00 00 00  *...........@....*
  00000020: 04 00 01 40 00 00 00 00-00 00 00 00 EC 10 23 01  *...@..........#.*
  00000030: 00 00 00 00 40 00 00 00-00 00 00 00 FF 01 00 00  *....@...........*

  00000040: 01 50 C3 FF 08 00 00 00-00 00 00 00 00 00 00 00  *.P..............*
  00000050: 05 70 80 01 00 00 00 00-00 00 00 00 00 00 00 00  *.p..............*
  00000060: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000070: 10 B0 02 02 C2 8C 00 00-50 20 10 00 13 7C 47 00  *........P ...|G.*
  00000080: 00 00 13 10 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  00000090: 00 00 00 00 1F 18 0C 00-00 00 00 00 0E 00 00 00  *................*
  000000A0: 03 00 1E 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  000000B0: 11 D0 1F 00 04 00 00 00-04 08 00 00 00 00 00 00  *................*
  000000C0: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  000000D0: 03 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
  000000E0: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
```

### 5.24 完整 `acpiview -s APIC` (MADT)

<details>
<summary>展开查看 5.24 完整 `acpiview -s APIC` (MADT)</summary>

```text
acpiview -s APIC


 --------------- APIC Table --------------- 

Address  : 0x4798DEA98
Length   : 1064
  
00000000 : 41 50 49 43 28 04 00 00 - 05 1A 43 49 58 54 45 4B   APIC(.....CIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 43 49 58 20   SKY1EDK2....CIX 
00000020 : 01 00 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
00000030 : 00 00 00 00 00 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000040 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
00000050 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000060 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000070 : 00 0A 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
00000080 : 00 00 00 00 01 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000090 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
000000A0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000000B0 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
000000C0 : 00 0B 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
000000D0 : 00 00 00 00 02 00 00 00 - 01 00 00 00 00 00 00 00   ................
000000E0 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
000000F0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000100 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000110 : 00 00 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
00000120 : 00 00 00 00 03 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000130 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
00000140 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000150 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000160 : 00 01 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
00000170 : 00 00 00 00 04 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000180 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
00000190 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000001A0 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
000001B0 : 00 02 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
000001C0 : 00 00 00 00 05 00 00 00 - 01 00 00 00 00 00 00 00   ................
000001D0 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
000001E0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000001F0 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000200 : 00 03 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
00000210 : 00 00 00 00 06 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000220 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
00000230 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000240 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000250 : 00 04 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
00000260 : 00 00 00 00 07 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000270 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
00000280 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000290 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
000002A0 : 00 05 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
000002B0 : 00 00 00 00 08 00 00 00 - 01 00 00 00 00 00 00 00   ................
000002C0 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
000002D0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000002E0 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
000002F0 : 00 06 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
00000300 : 00 00 00 00 09 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000310 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
00000320 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000330 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000340 : 00 07 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
00000350 : 00 00 00 00 0A 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000360 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
00000370 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000380 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000390 : 00 08 00 00 00 00 00 00 - 00 00 00 00 0B 50 00 00   .............P..
000003A0 : 00 00 00 00 0B 00 00 00 - 01 00 00 00 00 00 00 00   ................
000003B0 : 17 00 00 00 00 00 00 00 - 00 00 00 00 00 00 01 0E   ................
000003C0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000003D0 : 00 00 00 00 19 00 00 00 - 00 00 00 00 00 00 00 00   ................
000003E0 : 00 09 00 00 00 00 00 00 - 00 00 00 00 0C 18 00 00   ................
000003F0 : 00 00 00 00 00 00 01 0E - 00 00 00 00 00 00 00 00   ................
00000400 : 04 00 00 00 0E 10 00 00 - 00 00 09 0E 00 00 00 00   ................
00000410 : 00 00 30 00 0F 14 00 00 - 00 00 00 00 00 00 05 0E   ..0.............
00000420 : 00 00 00 00 00 00 00 00                             ........

Table Checksum : OK

MADT                                 :
  Signature                          : APIC
  Length                             : 1064
  Revision                           : 5
  Checksum                           : 0x1A
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         : CIX 
  Creator Revision                   : 0x1
  Local Interrupt Controller Address : 0x0
  Flags                              : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0x0
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0xA00
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0x1
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0xB00
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0x2
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0x0
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0x3
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0x100
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0x4
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0x200
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0x5
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0x300
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0x6
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0x400
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0x7
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0x500
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0x8
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0x600
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0x9
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0x700
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0xA
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0x800
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICC                               :
    Type                             : 0xB
    Length                           : 80
    Reserved                         : 0x0
    CPU Interface Number             : 0x0
    ACPI Processor UID               : 0xB
    Flags                            : 0x1
    Parking Protocol Version         : 0x0
    Performance Interrupt GSIV       : 0x17
    Parked Address                   : 0x0
    Physical Base Address            : 0xE010000
    GICV                             : 0x0
    GICH                             : 0x0
    VGIC Maintenance interrupt       : 0x19
    GICR Base Address                : 0x0
    MPIDR                            : 0x900
    Processor Power Efficiency Class : 0x0
    Reserved                         : 0x0
    SPE overflow Interrupt           : 0x0
  GICD                               :
    Type                             : 0xC
    Length                           : 24
    Reserved                         : 0x0
    GIC ID                           : 0x0
    Physical Base Address            : 0xE010000
    System Vector Base               : 0x0
    GIC Version                      : 4
    Reserved                         : 0 0 0
  GICR                               :
    Type                             : 0xE
    Length                           : 16
    Reserved                         : 0x0
    Discovery Range Base Address     : 0xE090000
    Discovery Range Length           : 0x300000
  GIC ITS                            :
    Type                             : 0xF
    Length                           : 20
    Reserved                         : 0x0
    GIC ITS ID                       : 0x0
    Physical Base Address            : 0xE050000
    Reserved                         : 0x0

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

</details>

### 5.25 完整 `acpiview -s FACP` (FADT)

<details>
<summary>展开查看 5.25 完整 `acpiview -s FACP` (FADT)</summary>

```text
acpiview -s FACP


 --------------- FACP Table --------------- 

Address  : 0x4798DFC98
Length   : 276
  
00000000 : 46 41 43 50 14 01 00 00 - 06 77 43 49 58 54 45 4B   FACP.....wCIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 43 49 58 20   SKY1EDK2....CIX 
00000020 : 01 00 00 00 00 00 00 00 - 00 00 00 00 00 02 00 00   ................
00000030 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000040 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000050 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000060 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000070 : 00 00 30 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ..0.............
00000080 : 00 01 00 03 00 00 00 00 - 00 00 00 00 18 00 8B 79   ...............y
00000090 : 04 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000000A0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000000B0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000000C0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000000D0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000000E0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000000F0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000100 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000110 : 00 00 00 00                                         ....

Table Checksum : OK

FADT                                 :
  Signature                          : FACP
  Length                             : 276
  Revision                           : 6
  Checksum                           : 0x77
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         : CIX 
  Creator Revision                   : 0x1
  FIRMWARE_CTRL                      : 0x0
  DSDT                               : 0x0
  Reserved                           : 0
  Preferred_PM_Profile               : 0x2
  SCI_INT                            : 0x0
  SMI_CMD                            : 0x0
  ACPI_ENABLE                        : 0x0
  ACPI_DISABLE                       : 0x0
  S4BIOS_REQ                         : 0x0
  PSTATE_CNT                         : 0x0
  PM1a_EVT_BLK                       : 0x0
  PM1b_EVT_BLK                       : 0x0
  PM1a_CNT_BLK                       : 0x0
  PM1b_CNT_BLK                       : 0x0
  PM2_CNT_BLK                        : 0x0
  PM_TMR_BLK                         : 0x0
  GPE0_BLK                           : 0x0
  GPE1_BLK                           : 0x0
  PM1_EVT_LEN                        : 0x0
  PM1_CNT_LEN                        : 0x0
  PM2_CNT_LEN                        : 0x0
  PM_TMR_LEN                         : 0x0
  GPE0_BLK_LEN                       : 0x0
  GPE1_BLK_LEN                       : 0x0
  GPE1_BASE                          : 0x0
  CST_CNT                            : 0x0
  P_LVL2_LAT                         : 0x0
  P_LVL3_LAT                         : 0x0
  FLUSH_SIZE                         : 0x0
  FLUSH_STRIDE                       : 0x0
  DUTY_OFFSET                        : 0x0
  DUTY_WIDTH                         : 0x0
  DAY_ALRM                           : 0x0
  MON_ALRM                           : 0x0
  CENTURY                            : 0x0
  IAPC_BOOT_ARCH                     : 0x0
  Reserved                           : 0x0
  Flags                              : 0x300000
    WBINVD                           : 0
    WBINVD_FLUSH                     : 0
    PROC_C1                          : 0
    P_LVL2_UP                        : 0
    PWR_BUTTON                       : 0
    SLP_BUTTON                       : 0
    FIX_RTC                          : 0
    RTC_S4                           : 0
    TMR_VAL_EXT                      : 0
    DCK_CAP                          : 0
    RESET_REG_SUP                    : 0
    SEALED_CASE                      : 0
    HEADLESS                         : 0
    CPU_SW_SLP                       : 0
    PCI_EXP_WAK                      : 0
    USE_PLATFORM_CLOCK               : 0
    S4_RTC_STS_VALID                 : 0
    REMOTE_POWER_ON_CAPABLE          : 0
    FORCE_APIC_CLUSTER_MODEL         : 0
    FORCE_APIC_PHYSICAL_DESTINATION_MODE : 0
    HW_REDUCED_ACPI                  : 1
    LOW_POWER_S0_IDLE_CAPABLE        : 1
    Reserved                         : 0

  RESET_REG                          : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  RESET_VALUE                        : 0x0
  ARM_BOOT_ARCH                      : 0x1
  FADT Minor Version                 : 0x3
  X_FIRMWARE_CTRL                    : 0x0
  X_DSDT                             : 0x4798B0018
  X_PM1a_EVT_BLK                     : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  X_PM1b_EVT_BLK                     : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  X_PM1a_CNT_BLK                     : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  X_PM1b_CNT_BLK                     : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  X_PM2_CNT_BLK                      : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  X_PM_TMR_BLK                       : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  X_GPE0_BLK                         : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  X_GPE1_BLK                         : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  SLEEP_CONTROL_REG                  : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  SLEEP_STATUS_REG                   : 
    Address Space ID                 : 0x0
    Register Bit Width               : 0x0
    Register Bit Offset              : 0x0
    Access Size                      : 0x0
    Address                          : 0x0

  Hypervisor VendorIdentity          : 0

Summary:
  FADT Version                       : 6.3

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

</details>

### 5.26 完整 `acpiview -s PPTT`

<details>
<summary>展开查看 5.26 完整 `acpiview -s PPTT`</summary>

```text
acpiview -s PPTT


 --------------- PPTT Table --------------- 

Address  : 0x4798DF118
Length   : 396
  
00000000 : 50 50 54 54 8C 01 00 00 - 02 6D 43 49 58 54 45 4B   PPTT.....mCIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 43 49 58 20   SKY1EDK2....CIX 
00000020 : 01 00 00 00 00 14 00 00 - 03 00 00 00 00 00 00 00   ................
00000030 : 00 00 00 00 00 00 00 00 - 00 14 00 00 12 00 00 00   ................
00000040 : 24 00 00 00 01 00 00 00 - 00 00 00 00 00 14 00 00   $...............
00000050 : 1A 00 00 00 38 00 00 00 - 00 00 00 00 00 00 00 00   ....8...........
00000060 : 00 14 00 00 1A 00 00 00 - 38 00 00 00 01 00 00 00   ........8.......
00000070 : 00 00 00 00 00 14 00 00 - 12 00 00 00 24 00 00 00   ............$...
00000080 : 02 00 00 00 00 00 00 00 - 00 14 00 00 1A 00 00 00   ................
00000090 : 74 00 00 00 02 00 00 00 - 00 00 00 00 00 14 00 00   t...............
000000A0 : 1A 00 00 00 74 00 00 00 - 03 00 00 00 00 00 00 00   ....t...........
000000B0 : 00 14 00 00 1A 00 00 00 - 74 00 00 00 04 00 00 00   ........t.......
000000C0 : 00 00 00 00 00 14 00 00 - 1A 00 00 00 74 00 00 00   ............t...
000000D0 : 05 00 00 00 00 00 00 00 - 00 14 00 00 12 00 00 00   ................
000000E0 : 24 00 00 00 03 00 00 00 - 00 00 00 00 00 14 00 00   $...............
000000F0 : 1A 00 00 00 D8 00 00 00 - 06 00 00 00 00 00 00 00   ................
00000100 : 00 14 00 00 1A 00 00 00 - D8 00 00 00 07 00 00 00   ................
00000110 : 00 00 00 00 00 14 00 00 - 12 00 00 00 24 00 00 00   ............$...
00000120 : 04 00 00 00 00 00 00 00 - 00 14 00 00 1A 00 00 00   ................
00000130 : 14 01 00 00 08 00 00 00 - 00 00 00 00 00 14 00 00   ................
00000140 : 1A 00 00 00 14 01 00 00 - 09 00 00 00 00 00 00 00   ................
00000150 : 00 14 00 00 12 00 00 00 - 24 00 00 00 05 00 00 00   ........$.......
00000160 : 00 00 00 00 00 14 00 00 - 1A 00 00 00 50 01 00 00   ............P...
00000170 : 0A 00 00 00 00 00 00 00 - 00 14 00 00 1A 00 00 00   ................
00000180 : 50 01 00 00 0B 00 00 00 - 00 00 00 00               P...........

Table Checksum : OK

PPTT                                 :
  Signature                          : PPTT
  Length                             : 396
  Revision                           : 2
  Checksum                           : 0x6D
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         : CIX 
  Creator Revision                   : 0x1
  * Structure Offset *               : 0x24
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x3
    Parent                           : 0x0
    ACPI Processor ID                : 0x0
    Number of private resources      : 0
  * Structure Offset *               : 0x38
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x12
    Parent                           : 0x24
    ACPI Processor ID                : 0x1
    Number of private resources      : 0
  * Structure Offset *               : 0x4C
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0x38
    ACPI Processor ID                : 0x0
    Number of private resources      : 0
  * Structure Offset *               : 0x60
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0x38
    ACPI Processor ID                : 0x1
    Number of private resources      : 0
  * Structure Offset *               : 0x74
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x12
    Parent                           : 0x24
    ACPI Processor ID                : 0x2
    Number of private resources      : 0
  * Structure Offset *               : 0x88
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0x74
    ACPI Processor ID                : 0x2
    Number of private resources      : 0
  * Structure Offset *               : 0x9C
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0x74
    ACPI Processor ID                : 0x3
    Number of private resources      : 0
  * Structure Offset *               : 0xB0
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0x74
    ACPI Processor ID                : 0x4
    Number of private resources      : 0
  * Structure Offset *               : 0xC4
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0x74
    ACPI Processor ID                : 0x5
    Number of private resources      : 0
  * Structure Offset *               : 0xD8
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x12
    Parent                           : 0x24
    ACPI Processor ID                : 0x3
    Number of private resources      : 0
  * Structure Offset *               : 0xEC
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0xD8
    ACPI Processor ID                : 0x6
    Number of private resources      : 0
  * Structure Offset *               : 0x100
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0xD8
    ACPI Processor ID                : 0x7
    Number of private resources      : 0
  * Structure Offset *               : 0x114
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x12
    Parent                           : 0x24
    ACPI Processor ID                : 0x4
    Number of private resources      : 0
  * Structure Offset *               : 0x128
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0x114
    ACPI Processor ID                : 0x8
    Number of private resources      : 0
  * Structure Offset *               : 0x13C
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0x114
    ACPI Processor ID                : 0x9
    Number of private resources      : 0
  * Structure Offset *               : 0x150
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x12
    Parent                           : 0x24
    ACPI Processor ID                : 0x5
    Number of private resources      : 0
  * Structure Offset *               : 0x164
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0x150
    ACPI Processor ID                : 0xA
    Number of private resources      : 0
  * Structure Offset *               : 0x178
  Processor Hierarchy Node Structure :
    Type                             : 0x0
    Length                           : 20
    Reserved                         : 0x0
    Flags                            : 0x1A
    Parent                           : 0x150
    ACPI Processor ID                : 0xB
    Number of private resources      : 0

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

</details>

### 5.27 完整 `acpiview -s IORT`

<details>
<summary>展开查看 5.27 完整 `acpiview -s IORT`</summary>

```text
acpiview -s IORT


 --------------- IORT Table --------------- 

Address  : 0x4798DBD18
Length   : 2776
  
00000000 : 49 4F 52 54 D8 0A 00 00 - 05 7E 43 49 58 54 45 4B   IORT.....~CIXTEK
00000010 : 53 4B 59 31 45 44 4B 32 - 01 01 00 01 43 49 58 20   SKY1EDK2....CIX 
00000020 : 01 00 00 00 13 00 00 00 - 30 00 00 00 00 00 00 00   ........0.......
00000030 : 00 18 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000040 : 01 00 00 00 00 00 00 00 - 04 58 00 02 00 00 00 00   .........X......
00000050 : 01 00 00 00 44 00 00 00 - 00 00 01 0B 00 00 00 00   ....D...........
00000060 : 01 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000070 : 00 00 00 00 6B 00 00 00 - 74 00 00 00 70 00 00 00   ....k...t...p...
00000080 : 6C 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   l...............
00000090 : FF FF 00 00 00 00 00 00 - 30 00 00 00 00 00 00 00   ........0.......
000000A0 : 02 3C 00 00 00 00 00 00 - 01 00 00 00 28 00 00 00   .<..........(...
000000B0 : 01 00 00 00 00 00 00 03 - 01 00 00 00 00 00 00 00   ................
000000C0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 FF FF 00 00   ................
000000D0 : 00 00 00 00 48 00 00 00 - 00 00 00 00 04 44 00 02   ....H........D..
000000E0 : 01 00 00 00 00 00 00 00 - 00 00 00 00 00 00 1B 0B   ................
000000F0 : 00 00 00 00 01 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000100 : 00 00 00 00 00 00 00 00 - 8D 00 00 00 96 00 00 00   ................
00000110 : 92 00 00 00 8E 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000120 : 01 A0 00 00 00 00 00 00 - 05 00 00 00 28 00 00 00   ............(...
00000130 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
00000140 : 42 5F 2E 44 50 55 30 00 - 00 00 00 00 00 00 00 00   B_.DPU0.........
00000150 : 00 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000160 : 00 00 00 00 01 00 00 00 - DC 00 00 00 01 00 00 00   ................
00000170 : 00 00 00 00 00 00 00 00 - 03 00 00 00 DC 00 00 00   ................
00000180 : 01 00 00 00 00 00 00 00 - 00 00 00 00 04 00 00 00   ................
00000190 : DC 00 00 00 01 00 00 00 - 00 00 00 00 00 00 00 00   ................
000001A0 : 05 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
000001B0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000001C0 : 01 A0 00 00 00 00 00 00 - 01 00 00 00 28 00 00 00   ............(...
000001D0 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
000001E0 : 42 5F 2E 41 45 55 30 00 - 00 00 00 00 00 00 00 00   B_.AEU0.........
000001F0 : 02 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000200 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000210 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000220 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000230 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000240 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000250 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000260 : 01 A0 00 00 00 00 00 00 - 05 00 00 00 28 00 00 00   ............(...
00000270 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
00000280 : 42 5F 2E 44 50 55 31 00 - 00 00 00 00 00 00 00 00   B_.DPU1.........
00000290 : 06 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
000002A0 : 00 00 00 00 07 00 00 00 - DC 00 00 00 01 00 00 00   ................
000002B0 : 00 00 00 00 00 00 00 00 - 09 00 00 00 DC 00 00 00   ................
000002C0 : 01 00 00 00 00 00 00 00 - 00 00 00 00 0A 00 00 00   ................
000002D0 : DC 00 00 00 01 00 00 00 - 00 00 00 00 00 00 00 00   ................
000002E0 : 0B 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
000002F0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000300 : 01 A0 00 00 00 00 00 00 - 01 00 00 00 28 00 00 00   ............(...
00000310 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
00000320 : 42 5F 2E 41 45 55 31 00 - 00 00 00 00 00 00 00 00   B_.AEU1.........
00000330 : 08 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000340 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000350 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000360 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000370 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000380 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000390 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000003A0 : 01 A0 00 00 00 00 00 00 - 05 00 00 00 28 00 00 00   ............(...
000003B0 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
000003C0 : 42 5F 2E 44 50 55 32 00 - 00 00 00 00 00 00 00 00   B_.DPU2.........
000003D0 : 0C 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
000003E0 : 00 00 00 00 0D 00 00 00 - DC 00 00 00 01 00 00 00   ................
000003F0 : 00 00 00 00 00 00 00 00 - 0F 00 00 00 DC 00 00 00   ................
00000400 : 01 00 00 00 00 00 00 00 - 00 00 00 00 10 00 00 00   ................
00000410 : DC 00 00 00 01 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000420 : 11 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000430 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000440 : 01 A0 00 00 00 00 00 00 - 01 00 00 00 28 00 00 00   ............(...
00000450 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
00000460 : 42 5F 2E 41 45 55 32 00 - 00 00 00 00 00 00 00 00   B_.AEU2.........
00000470 : 0E 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000480 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000490 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000004A0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000004B0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000004C0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000004D0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000004E0 : 01 A0 00 00 00 00 00 00 - 05 00 00 00 28 00 00 00   ............(...
000004F0 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
00000500 : 42 5F 2E 44 50 55 33 00 - 00 00 00 00 00 00 00 00   B_.DPU3.........
00000510 : 12 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000520 : 00 00 00 00 13 00 00 00 - DC 00 00 00 01 00 00 00   ................
00000530 : 00 00 00 00 00 00 00 00 - 15 00 00 00 DC 00 00 00   ................
00000540 : 01 00 00 00 00 00 00 00 - 00 00 00 00 16 00 00 00   ................
00000550 : DC 00 00 00 01 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000560 : 17 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000570 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000580 : 01 A0 00 00 00 00 00 00 - 01 00 00 00 28 00 00 00   ............(...
00000590 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
000005A0 : 42 5F 2E 41 45 55 33 00 - 00 00 00 00 00 00 00 00   B_.AEU3.........
000005B0 : 14 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
000005C0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000005D0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000005E0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000005F0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000600 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000610 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000620 : 01 A0 00 00 00 00 00 00 - 05 00 00 00 28 00 00 00   ............(...
00000630 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
00000640 : 42 5F 2E 44 50 55 34 00 - 00 00 00 00 00 00 00 00   B_.DPU4.........
00000650 : 18 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000660 : 00 00 00 00 19 00 00 00 - DC 00 00 00 01 00 00 00   ................
00000670 : 00 00 00 00 00 00 00 00 - 1B 00 00 00 DC 00 00 00   ................
00000680 : 01 00 00 00 00 00 00 00 - 00 00 00 00 1C 00 00 00   ................
00000690 : DC 00 00 00 01 00 00 00 - 00 00 00 00 00 00 00 00   ................
000006A0 : 1D 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
000006B0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000006C0 : 01 A0 00 00 00 00 00 00 - 01 00 00 00 28 00 00 00   ............(...
000006D0 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
000006E0 : 42 5F 2E 41 45 55 34 00 - 00 00 00 00 00 00 00 00   B_.AEU4.........
000006F0 : 1A 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000700 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000710 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000720 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000730 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000740 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000750 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000760 : 01 A0 00 00 00 00 00 00 - 01 00 00 00 28 00 00 00   ............(...
00000770 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
00000780 : 42 5F 2E 4E 50 55 30 00 - 00 00 00 00 00 00 00 00   B_.NPU0.........
00000790 : 1E 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
000007A0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000007B0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000007C0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000007D0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000007E0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000007F0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000800 : 01 A0 00 00 00 00 00 00 - 01 00 00 00 28 00 00 00   ............(...
00000810 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
00000820 : 42 5F 2E 49 53 50 4D 00 - 00 00 00 00 00 00 00 00   B_.ISPM.........
00000830 : 1F 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000840 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000850 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000860 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000870 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000880 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000890 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000008A0 : 01 A0 00 00 00 00 00 00 - 01 00 00 00 28 00 00 00   ............(...
000008B0 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
000008C0 : 42 5F 2E 43 42 44 30 00 - 00 00 00 00 00 00 00 00   B_.CBD0.........
000008D0 : 21 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   !...............
000008E0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000008F0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000900 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000910 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000920 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000930 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000940 : 01 A0 00 00 00 00 00 00 - 01 00 00 00 28 00 00 00   ............(...
00000950 : 00 00 00 00 01 00 00 00 - 00 00 00 03 28 5C 5F 53   ............(\_S
00000960 : 42 5F 2E 43 42 44 32 00 - 00 00 00 00 00 00 00 00   B_.CBD2.........
00000970 : 22 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   "...............
00000980 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000990 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000009A0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000009B0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000009C0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000009D0 : 00 00 00 00 00 00 00 00 - 00 00 00 00 00 00 00 00   ................
000009E0 : 06 F8 00 03 00 00 00 00 - 0A 00 00 00 1C 00 00 00   ................
000009F0 : 11 00 00 00 01 00 00 00 - E4 00 00 00 00 00 00 00   ................
00000A00 : 00 00 00 00 00 00 00 00 - DC 00 00 00 01 00 00 00   ................
00000A10 : 00 00 00 00 00 00 00 00 - 01 00 00 00 DC 00 00 00   ................
00000A20 : 01 00 00 00 00 00 00 00 - 00 00 00 00 06 00 00 00   ................
00000A30 : DC 00 00 00 01 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000A40 : 07 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000A50 : 00 00 00 00 0C 00 00 00 - DC 00 00 00 01 00 00 00   ................
00000A60 : 00 00 00 00 00 00 00 00 - 0D 00 00 00 DC 00 00 00   ................
00000A70 : 01 00 00 00 00 00 00 00 - 00 00 00 00 12 00 00 00   ................
00000A80 : DC 00 00 00 01 00 00 00 - 00 00 00 00 00 00 00 00   ................
00000A90 : 13 00 00 00 DC 00 00 00 - 01 00 00 00 00 00 00 00   ................
00000AA0 : 00 00 00 00 18 00 00 00 - DC 00 00 00 01 00 00 00   ................
00000AB0 : 00 00 00 00 00 00 00 00 - 19 00 00 00 DC 00 00 00   ................
00000AC0 : 01 00 00 00 00 00 80 84 - 00 00 00 00 00 00 80 00   ................
00000AD0 : 00 00 00 00 00 00 00 00                             ........

Table Checksum : OK

IORT                                 :
  Signature                          : IORT
  Length                             : 2776
  Revision                           : 5
  Checksum                           : 0x7E
  Oem ID                             : CIXTEK
  Oem Table ID                       : SKY1EDK2
  Oem Revision                       : 0x1000101
  Creator ID                         : CIX 
  Creator Revision                   : 0x1
  Number of IORT Nodes               : 19
  Offset to Array of IORT Nodes      : 0x30
  Reserved                           : 0x0
  * Node Offset *                    : 0x30
  ITS Node                           :
    Type                             : 0
    Length                           : 24
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 0
    Reference to ID Array            : 0x0
    Number of ITSs                   : 1
    GIC ITS Identifier Array [0]     :
      GIC ITS Identifier             : 0
  * Node Offset *                    : 0x48
  SMMUV3 Node                        :
    Type                             : 4
    Length                           : 88
    Revision                         : 2
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x44
    Base Address                     : 0xB010000
    Flags                            : 0x1
    Reserved                         : 0x0
    VATOS Address                    : 0x0
    Model                            : 0
    Event                            : 0x6B
    PRI                              : 0x74
    GERR                             : 0x70
    Sync                             : 0x6C
    Proximity domain                 : 0x0
    Device ID mapping index          : 0
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0xFFFF
      Output base                    : 0x0
      Output reference               : 0x30
      Flags                          : 0x0
  * Node Offset *                    : 0xA0
  Root Complex Node                  :
    Type                             : 2
    Length                           : 60
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x28
    Memory access properties         : 0x300000000000001
    ATS Attribute                    : 0x1
    PCI Segment number               : 0x0
    Memory access size limit         : 0x0
    PASID capabilities               : 0x0
    Reserved                         : 0
    Flags                            : 0x0
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0xFFFF
      Output base                    : 0x0
      Output reference               : 0x48
      Flags                          : 0x0
  * Node Offset *                    : 0xDC
  SMMUV3 Node                        :
    Type                             : 4
    Length                           : 68
    Revision                         : 2
    Identifier                       : 0x1
    Number of ID mappings            : 0
    Reference to ID Array            : 0x0
    Base Address                     : 0xB1B0000
    Flags                            : 0x1
    Reserved                         : 0x0
    VATOS Address                    : 0x0
    Model                            : 0
    Event                            : 0x8D
    PRI                              : 0x96
    GERR                             : 0x92
    Sync                             : 0x8E
    Proximity domain                 : 0x0
    Device ID mapping index          : 0
  * Node Offset *                    : 0x120
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 5
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.DPU0
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x0
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [1]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x1
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [2]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x3
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [3]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x4
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [4]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x5
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x1C0
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.AEU0
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x2
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x260
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 5
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.DPU1
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x6
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [1]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x7
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [2]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x9
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [3]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0xA
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [4]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0xB
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x300
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.AEU1
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x8
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x3A0
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 5
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.DPU2
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0xC
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [1]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0xD
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [2]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0xF
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [3]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x10
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [4]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x11
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x440
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.AEU2
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0xE
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x4E0
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 5
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.DPU3
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x12
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [1]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x13
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [2]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x15
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [3]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x16
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [4]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x17
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x580
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.AEU3
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x14
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x620
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 5
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.DPU4
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x18
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [1]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x19
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [2]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x1B
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [3]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x1C
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [4]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x1D
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x6C0
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.AEU4
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x1A
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x760
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.NPU0
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x1E
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x800
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.ISPM
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x1F
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x8A0
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.CBD0
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x21
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x940
  Named Component Node               :
    Type                             : 1
    Length                           : 160
    Revision                         : 0
    Identifier                       : 0x0
    Number of ID mappings            : 1
    Reference to ID Array            : 0x28
    Node Flags                       : 0
    Memory access properties         : 0x300000000000001
    Device memory address size limit : 40
  Device Object Name                 : \_SB_.CBD2
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x22
      Output reference               : 0xDC
      Flags                          : 0x1
  * Node Offset *                    : 0x9E0
  RMR Node                           :
    Type                             : 6
    Length                           : 248
    Revision                         : 3
    Identifier                       : 0x0
    Number of ID mappings            : 10
    Reference to ID Array            : 0x1C
    Flags                            : 0x11
    Memory Range Desc count          : 1
    Memory Range Desc Ref            : 0xE4
    ID Mapping [0]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x0
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [1]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x1
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [2]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x6
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [3]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x7
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [4]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0xC
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [5]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0xD
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [6]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x12
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [7]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x13
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [8]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x18
      Output reference               : 0xDC
      Flags                          : 0x1
    ID Mapping [9]                   :
      Input base                     : 0x0
      Number of IDs                  : 0x0
      Output base                    : 0x19
      Output reference               : 0xDC
      Flags                          : 0x1
    Mem range Descriptor [0]         :
      Physical Range offset          : 0x84800000
      Physical Range length          : 0x800000
      Reserved                       : 0x0

Table Statistics:
	0 Error(s)
	0 Warning(s)
Shell>
```

</details>

### 5.28 完整 `smbiosview -t 7` (Cache)

<details>
<summary>展开查看 5.28 完整 `smbiosview -t 7` (Cache)</summary>

```text
smbiosview -t 7
SMBIOS 3.0 (64-bit) Entry Point Structure:
Anchor String:        _SM3_
EPS Checksum:         0xBC
Entry Point Len:      24
Version:              3.6
SMBIOS Docrev:        0x0
Table Max Size:       2177
Table Address:        0x47E860000
Entry Point revision: 0x1

=========================================================
Query Structure, conditions are:
QueryType   = 7
QueryHandle = Random
ShowType    = SHOW_DETAIL


=========================================================
Type=7, Handle=0x0
Dump Structure as:
Index=0,Length=0x31,Addr=0x47E860000
00000000: 07 1B 00 00 01 80 02 80-02 80 02 02 00 02 00 00  *................*
00000010: 02 03 05 80 02 00 00 80-02 00 00 4C 31 20 49 6E  *...........L1 In*
00000020: 73 74 72 75 63 74 69 6F-6E 20 43 61 63 68 65 00  *struction Cache.*
00000030: 00                                               *.*
Structure Type: Cache Information 
Format part Len : 27
Structure Handle: 0
SocketDesignation: L1 Instruction Cache
Cache Configuration:
Varies with Memory Address
Enabled Internal
Not Socketed
Level 1
MaximumCacheSize: 0x280
InstalledSize: 0x280
SupportedSRAMType: 0x2
CurrentSRAMType: 0x2
Cache SRAM Type:  Unknown
CacheSpeed: 0x0
Cache Error Correcting Type: Unknown
Cache System Cache Type:Instruction
Cache Associativity:4-way Set-Associative
MaximumCacheSize2: 0x280
InstalledSize2: 0x280


=========================================================
Type=7, Handle=0x1
Dump Structure as:
Index=1,Length=0x2A,Addr=0x47E860031
00000000: 07 1B 01 00 01 80 02 80-02 80 02 02 00 02 00 00  *................*
00000010: 02 04 05 80 02 00 00 80-02 00 00 4C 31 20 44 61  *...........L1 Da*
00000020: 74 61 20 43 61 63 68 65-00 00                    *ta Cache..*
Structure Type: Cache Information 
Format part Len : 27
Structure Handle: 1
SocketDesignation: L1 Data Cache
Cache Configuration:
Varies with Memory Address
Enabled Internal
Not Socketed
Level 1
MaximumCacheSize: 0x280
InstalledSize: 0x280
SupportedSRAMType: 0x2
CurrentSRAMType: 0x2
Cache SRAM Type:  Unknown
CacheSpeed: 0x0
Cache Error Correcting Type: Unknown
Cache System Cache Type:Data
Cache Associativity:4-way Set-Associative
MaximumCacheSize2: 0x280
InstalledSize2: 0x280


=========================================================
Type=7, Handle=0x2
Dump Structure as:
Index=2,Length=0x25,Addr=0x47E86005B
00000000: 07 1B 02 00 01 81 02 00-10 00 10 02 00 02 00 00  *................*
00000010: 02 05 07 00 10 00 00 00-10 00 00 4C 32 20 43 61  *...........L2 Ca*
00000020: 63 68 65 00 00                                   *che..*
Structure Type: Cache Information 
Format part Len : 27
Structure Handle: 2
SocketDesignation: L2 Cache
Cache Configuration:
Varies with Memory Address
Enabled Internal
Not Socketed
Level 2
MaximumCacheSize: 0x1000
InstalledSize: 0x1000
SupportedSRAMType: 0x2
CurrentSRAMType: 0x2
Cache SRAM Type:  Unknown
CacheSpeed: 0x0
Cache Error Correcting Type: Unknown
Cache System Cache Type:Unified
Cache Associativity:8-way Set-Associative
MaximumCacheSize2: 0x1000
InstalledSize2: 0x1000


=========================================================
Type=7, Handle=0x3
Dump Structure as:
Index=3,Length=0x25,Addr=0x47E860080
00000000: 07 1B 03 00 01 82 02 00-30 00 30 02 00 02 00 00  *........0.0.....*
00000010: 02 05 09 00 30 00 00 00-30 00 00 4C 33 20 43 61  *....0...0..L3 Ca*
00000020: 63 68 65 00 00                                   *che..*
Structure Type: Cache Information 
Format part Len : 27
Structure Handle: 3
SocketDesignation: L3 Cache
Cache Configuration:
Varies with Memory Address
Enabled Internal
Not Socketed
Level 3
MaximumCacheSize: 0x3000
InstalledSize: 0x3000
SupportedSRAMType: 0x2
CurrentSRAMType: 0x2
Cache SRAM Type:  Unknown
CacheSpeed: 0x0
Cache Error Correcting Type: Unknown
Cache System Cache Type:Unified
Cache Associativity:12-way Set-Associative
MaximumCacheSize2: 0x3000
InstalledSize2: 0x3000


=========================================================
Shell>
```

</details>

### 5.29 完整 `smbiosview -t 17` (Memory Devices)

<details>
<summary>展开查看 5.29 完整 `smbiosview -t 17` (Memory Devices)</summary>

```text
smbiosview -t 17
SMBIOS 3.0 (64-bit) Entry Point Structure:
Anchor String:        _SM3_
EPS Checksum:         0xBC
Entry Point Len:      24
Version:              3.6
SMBIOS Docrev:        0x0
Table Max Size:       2177
Table Address:        0x47E860000
Entry Point revision: 0x1

=========================================================
Query Structure, conditions are:
QueryType   = 17
QueryHandle = Random
ShowType    = SHOW_DETAIL


=========================================================
Type=17, Handle=0x5
Dump Structure as:
Index=6,Length=0x88,Addr=0x47E860139
00000000: 11 5C 05 00 00 08 FE FF-20 00 20 00 00 10 0B 00  *.\...... . .....*
00000010: 01 02 23 00 40 00 19 00-00 00 00 01 00 00 00 00  *..#.@...........*
00000020: 00 19 00 00 00 00 00 00-03 00 00 00 00 00 00 00  *................*
00000030: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
00000040: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
00000050: 00 00 00 00 00 00 00 00-00 00 00 00 54 6F 70 20  *............Top *
00000060: 2D 20 6F 6E 20 62 6F 61-72 64 00 42 41 4E 4B 20  *- on board.BANK *
00000070: 30 00 42 41 4E 4B 20 31-00 42 41 4E 4B 20 32 00  *0.BANK 1.BANK 2.*
00000080: 42 41 4E 4B 20 33 00 00-                         *BANK 3..*
Structure Type: Memory Device 
Format part Len : 92
Structure Handle: 5
MemoryArrayHandle: 0x800
MemoryErrorInformationHandle: 0xFFFE
TotalWidth: 0x20
DataWidth: 0x20
Size: 4096
Memory Device - Form Factor:   Row of chips
DeviceSet: 0x0
DeviceLocator: Top - on board
BankLocator: BANK 0
Memory Device - Type:   LPDDR5
Memory Device - Type Detail:  Unbuffered(Unregistered)
Speed: 0x1900
Manufacturer: 
SerialNumber: 
AssetTag: 
PartNumber: 
Attributes: 0x1
ExtendedSize: 0
ConfiguredMemoryClockSpeed: 0x1900
MinimumVoltage: 0
MaximumVoltage: 0
ConfiguredVoltage: 0
Memory Device - Memory Technology:  DRAM
Memory Device - Memory Operating Mode Capability: No Info
FirmwareVersion: 
ModuleManufacturerID: 0x0
ModuleProductID: 0x0
MemorySubsystemControllerManufacturerID: 0x0
MemorySubsystemControllerProductID: 0x0
NonVolatileSize: 0x0
VolatileSize: 0x0
CacheSize: 0x0
LogicalSize: 0x0
ExtendedSpeed: 0x0
ExtendedConfiguredMemorySpeed: 0x0


=========================================================
Type=17, Handle=0x6
Dump Structure as:
Index=7,Length=0x88,Addr=0x47E8601C1
00000000: 11 5C 06 00 00 08 FE FF-20 00 20 00 00 10 0B 00  *.\...... . .....*
00000010: 01 03 23 00 40 00 19 00-00 00 00 01 00 00 00 00  *..#.@...........*
00000020: 00 19 00 00 00 00 00 00-03 00 00 00 00 00 00 00  *................*
00000030: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
00000040: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
00000050: 00 00 00 00 00 00 00 00-00 00 00 00 54 6F 70 20  *............Top *
00000060: 2D 20 6F 6E 20 62 6F 61-72 64 00 42 41 4E 4B 20  *- on board.BANK *
00000070: 30 00 42 41 4E 4B 20 31-00 42 41 4E 4B 20 32 00  *0.BANK 1.BANK 2.*
00000080: 42 41 4E 4B 20 33 00 00-                         *BANK 3..*
Structure Type: Memory Device 
Format part Len : 92
Structure Handle: 6
MemoryArrayHandle: 0x800
MemoryErrorInformationHandle: 0xFFFE
TotalWidth: 0x20
DataWidth: 0x20
Size: 4096
Memory Device - Form Factor:   Row of chips
DeviceSet: 0x0
DeviceLocator: Top - on board
BankLocator: BANK 1
Memory Device - Type:   LPDDR5
Memory Device - Type Detail:  Unbuffered(Unregistered)
Speed: 0x1900
Manufacturer: 
SerialNumber: 
AssetTag: 
PartNumber: 
Attributes: 0x1
ExtendedSize: 0
ConfiguredMemoryClockSpeed: 0x1900
MinimumVoltage: 0
MaximumVoltage: 0
ConfiguredVoltage: 0
Memory Device - Memory Technology:  DRAM
Memory Device - Memory Operating Mode Capability: No Info
FirmwareVersion: 
ModuleManufacturerID: 0x0
ModuleProductID: 0x0
MemorySubsystemControllerManufacturerID: 0x0
MemorySubsystemControllerProductID: 0x0
NonVolatileSize: 0x0
VolatileSize: 0x0
CacheSize: 0x0
LogicalSize: 0x0
ExtendedSpeed: 0x0
ExtendedConfiguredMemorySpeed: 0x0


=========================================================
Type=17, Handle=0x7
Dump Structure as:
Index=8,Length=0x88,Addr=0x47E860249
00000000: 11 5C 07 00 00 08 FE FF-20 00 20 00 00 10 0B 00  *.\...... . .....*
00000010: 01 04 23 00 40 00 19 00-00 00 00 01 00 00 00 00  *..#.@...........*
00000020: 00 19 00 00 00 00 00 00-03 00 00 00 00 00 00 00  *................*
00000030: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
00000040: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
00000050: 00 00 00 00 00 00 00 00-00 00 00 00 54 6F 70 20  *............Top *
00000060: 2D 20 6F 6E 20 62 6F 61-72 64 00 42 41 4E 4B 20  *- on board.BANK *
00000070: 30 00 42 41 4E 4B 20 31-00 42 41 4E 4B 20 32 00  *0.BANK 1.BANK 2.*
00000080: 42 41 4E 4B 20 33 00 00-                         *BANK 3..*
Structure Type: Memory Device 
Format part Len : 92
Structure Handle: 7
MemoryArrayHandle: 0x800
MemoryErrorInformationHandle: 0xFFFE
TotalWidth: 0x20
DataWidth: 0x20
Size: 4096
Memory Device - Form Factor:   Row of chips
DeviceSet: 0x0
DeviceLocator: Top - on board
BankLocator: BANK 2
Memory Device - Type:   LPDDR5
Memory Device - Type Detail:  Unbuffered(Unregistered)
Speed: 0x1900
Manufacturer: 
SerialNumber: 
AssetTag: 
PartNumber: 
Attributes: 0x1
ExtendedSize: 0
ConfiguredMemoryClockSpeed: 0x1900
MinimumVoltage: 0
MaximumVoltage: 0
ConfiguredVoltage: 0
Memory Device - Memory Technology:  DRAM
Memory Device - Memory Operating Mode Capability: No Info
FirmwareVersion: 
ModuleManufacturerID: 0x0
ModuleProductID: 0x0
MemorySubsystemControllerManufacturerID: 0x0
MemorySubsystemControllerProductID: 0x0
NonVolatileSize: 0x0
VolatileSize: 0x0
CacheSize: 0x0
LogicalSize: 0x0
ExtendedSpeed: 0x0
ExtendedConfiguredMemorySpeed: 0x0


=========================================================
Type=17, Handle=0x8
Dump Structure as:
Index=9,Length=0x88,Addr=0x47E8602D1
00000000: 11 5C 08 00 00 08 FE FF-20 00 20 00 00 10 0B 00  *.\...... . .....*
00000010: 01 05 23 00 40 00 19 00-00 00 00 01 00 00 00 00  *..#.@...........*
00000020: 00 19 00 00 00 00 00 00-03 00 00 00 00 00 00 00  *................*
00000030: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
00000040: 00 00 00 00 00 00 00 00-00 00 00 00 00 00 00 00  *................*
00000050: 00 00 00 00 00 00 00 00-00 00 00 00 54 6F 70 20  *............Top *
00000060: 2D 20 6F 6E 20 62 6F 61-72 64 00 42 41 4E 4B 20  *- on board.BANK *
00000070: 30 00 42 41 4E 4B 20 31-00 42 41 4E 4B 20 32 00  *0.BANK 1.BANK 2.*
00000080: 42 41 4E 4B 20 33 00 00-                         *BANK 3..*
Structure Type: Memory Device 
Format part Len : 92
Structure Handle: 8
MemoryArrayHandle: 0x800
MemoryErrorInformationHandle: 0xFFFE
TotalWidth: 0x20
DataWidth: 0x20
Size: 4096
Memory Device - Form Factor:   Row of chips
DeviceSet: 0x0
DeviceLocator: Top - on board
BankLocator: BANK 3
Memory Device - Type:   LPDDR5
Memory Device - Type Detail:  Unbuffered(Unregistered)
Speed: 0x1900
Manufacturer: 
SerialNumber: 
AssetTag: 
PartNumber: 
Attributes: 0x1
ExtendedSize: 0
ConfiguredMemoryClockSpeed: 0x1900
MinimumVoltage: 0
MaximumVoltage: 0
ConfiguredVoltage: 0
Memory Device - Memory Technology:  DRAM
Memory Device - Memory Operating Mode Capability: No Info
FirmwareVersion: 
ModuleManufacturerID: 0x0
ModuleProductID: 0x0
MemorySubsystemControllerManufacturerID: 0x0
MemorySubsystemControllerProductID: 0x0
NonVolatileSize: 0x0
VolatileSize: 0x0
CacheSize: 0x0
LogicalSize: 0x0
ExtendedSpeed: 0x0
ExtendedConfiguredMemorySpeed: 0x0


=========================================================
Shell>
```

</details>

---

## 6. DSDT / SSDT 补充采集（2026-12-30）

> 采集方式：UEFI Shell `FS0:\acpi\` 下执行 `acpiview -s <SIG> -d`，并由宿主机 `iasl -d`（ACPICA 20261217）零错误反编译。  
> 归档包：`/home/aagu/Downloads/opi6p-acpi-tables.tar.gz`（含 `.bin` 与 `.dsl`）。

### 6.1 导出表与校验（13/13 OK）

| 文件 | 签名 | 修订号 | 大小 (bytes) | 校验 |
| --- | --- | --- | --- | --- |
| `APIC0000.bin` | `APIC` | 5 | 1,064 | OK |
| `CSRT0000.bin` | `CSRT` | 0 | 140 | OK |
| `DBG20000.bin` | `DBG2` | 0 | 92 | OK |
| `DSDT0000.bin` | `DSDT` | 2 | 77,645 | OK |
| `FACP0000.bin` | `FACP` | 6 | 276 | OK |
| `GTDT0000.bin` | `GTDT` | 3 | 132 | OK |
| `IORT0000.bin` | `IORT` | 5 | 2,776 | OK |
| `MCFG0000.bin` | `MCFG` | 1 | 76 | OK |
| `PCCT0000.bin` | `PCCT` | 2 | 138 | OK |
| `PPTT0000.bin` | `PPTT` | 2 | 396 | OK |
| `SDEI0000.bin` | `SDEI` | 1 | 36 | OK |
| `SSDT0000.bin` | `SSDT` | 2 | 14,411 | OK |
| `SSDT0001.bin` | `SSDT` | 2 | 5,120 | OK |

反编译输出：`DSDT0000.dsl`（670,592 B）、`SSDT0000.dsl`（110,565 B）、`SSDT0001.dsl`（77,251 B）。

### 6.2 USB xHCI 控制器（`DSDT0000.dsl`，OPI6P-M2）

> 注：`CIXH5010` 实为 `DPU0`–`DPU4` 显示控制器；10 个 USB xHCI 控制器均为标准 `_HID = "PNP0D10"`、`_CCA = 0`（非一致性 DMA，注意缓存维护）、`Memory32Fixed` 长度 `0x8000`、中断 `Level / ActiveHigh / Exclusive`。

| 设备 | `_UID` | MMIO 基址 | 长度 | GIC GSIV |
| --- | --- | --- | --- | --- |
| `XHC0` | 0 | `0x09018000` | `0x8000` | `0x126` (294) |
| `XHC1` | 1 | `0x09088000` | `0x8000` | `0x12C` (300) |
| `XHC2` | 2 | `0x090F8000` | `0x8000` | `0x132` (306) |
| `XHC3` | 3 | `0x09168000` | `0x8000` | `0x138` (312) |
| `XHC4` | 4 | `0x091D8000` | `0x8000` | `0x11C` (284) |
| `XHC5` | 5 | `0x091E8000` | `0x8000` | `0x121` (289) |
| `USB0` | 6 | `0x09268000` | `0x8000` | `0x110` (272) |
| `USB1` | 7 | `0x09298000` | `0x8000` | `0x113` (275) |
| `USB2` | 8 | `0x092C8000` | `0x8000` | `0x116` (278) |
| `USB3` | 9 | `0x092F8000` | `0x8000` | `0x119` (281) |

### 6.3 PCIe Root Bridge `_CRS` / `_PRT`（`DSDT0000.dsl`，OPI6P-M3）

共 5 个 `PNP0A08`（均 `_SEG = 0`、`_CCA = 1`）：

| 设备 | `_BBN` | Bus 范围 | MMIO32 (`DWordMemory`) | MMIO64 (`QWordMemory`) | `_PRT` GSIV (INT A–D) |
| --- | --- | --- | --- | --- | --- |
| `PCI0` | `0xC0` | `0xC0–0xFF` | `0x60000000–0x7FFFFFFF` | `0x1800000000–0x1BFFFFFFFF` | `0x1B7`–`0x1BA` |
| `PCI1` | `0x90` | `0x90–0xAF` | `0x50000000–0x5FFFFFFF` | `0x1400000000–0x17FFFFFFFF` | `0x1C1`–`0x1C4` |
| `PCI2` | `0x60` | `0x60–0x7F` | `0x40000000–0x4FFFFFFF` | `0x1000000000–0x13FFFFFFFF` | `0x1CB`–`0x1CE` |
| `PCI3` | `0x30` | `0x30–0x4F` | `0x38000000–0x3FFFFFFF` | `0x0C00000000–0x0FFFFFFFFF` | `0x1DD`–`0x1E0` |
| `PCI4` | `0x00` | `0x00–0x1F` | `0x30000000–0x37FFFFFF` | `0x0800000000–0x0BFFFFFFFF` | `0x1D4`–`0x1D7` |

其中 M1 实测 Link Up 的两路为 `PCI2`（`0:97:0.0`，`BAR3=0x40000000`/`BAR5=0x40010000`）与 `PCI3`（`0:49:0.0`，`BAR3=0x38000000`/`BAR5=0x38010000`），与 `_CRS` 完全一致。

### 6.4 温控与 EC（OPI6P-M4）

- `DSDT0000.dsl` 包含 13 个 `ThermalZone`：`TZVU`、`TZGB`、`TZBR`、`TZDB`、`TZDT`、`TZCT`、`TZNU`、`TZB0`、`TZB1`、`TZM0`、`TZM1`、`TZTR`、`TZGT`（均定义 `_TZP`）。
- `SSDT0000.dsl:459` 包含 `Device (EC0)`。

### 6.5 OPI6P-M1 真机串口验证补注（2026-12-30，`master` @ `c144e8a9`）

- 首轮验证命中 GICv4 分类问题：`gic.c` 中 `dtb_gic_version() == 3u` 将 `ver=4` 误判为 GICv2 而被 8 核上限拒绝；修复为 `>= 3u` 后通过（PR #130 已 rebase 合并）。
- 实测通过：`DBG2` PL011（`0x040d0000`）、`0xA8080000` 入口、16 GiB RAM（`M1 BSP PASS`）、GOP `1920x1080`、12 核 `BSP MPIDR=0xa00`、GICv4（`intids=544`, `gicr=0xe090000`）、ITS（`base=0xe050000`）、2 个非连续 ECAM root（`pci_devfs: published 28 attribute nodes for 4 PCI devices`）、`[boot-4] checkpoint=devices status=ok`。
- 预期停留点：`[boot-3] FATAL stage=fs component=root rc=-19`（`candidates=0`，待 M2 `sky1_xhci` 接入）；`boot_failure_stop()` 关中断后执行 `wfi`，非忙等。
- M3 线索：`0:49:0.0` 与 `0:97:0.0` 当前报 `BAR translate failed (rc=-2)`，需接入上述 `PCI2`/`PCI3` `_CRS` 窗口。
