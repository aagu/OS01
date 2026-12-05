# Dragon Q8B 真机 USB 根盘启动设计

## 1. 目标与验收范围

Radxa Dragon Q8B（Qualcomm SC8280XP）从一个经验证的板载 USB Type-A 数据口冷启动。原厂 UEFI 从 GPT U 盘的 FAT32 ESP 加载 `EFI/BOOT/BOOTAA64.EFI`、`config.txt` 和 `kernel.elf`。`ExitBootServices()` 后，OS01 自己驱动同一支 U 盘，从同盘 ext2 分区挂载 `/`，从对应 ESP 挂载 `/boot`，越过 fs 阶段并进入用户态。用户态从两个实际挂载点读回本次写入的不同标记。

首期资格限定为一组经记录的板卡修订、原厂固件版本及设置、一个 Type-A 插口和一支冷启动前插入的 U 盘。介质使用 USB 2.0 High-Speed、SCSI transparent/Bulk-Only Transport（BOT）、单 LUN、512 字节逻辑扇区。物理直插路径允许经已确认且现有枚举器能处理的板载 Hub。外置 Hub、Type-C 角色切换、SuperSpeed 专项、UAS、热拔插、USB HID 和 USB 写入持久化留作后续资格。参见 [Radxa 接口图](https://docs.radxa.com/dragon/q8b)和 [Radxa UEFI USB 启动入口](https://docs.radxa.com/en/dragon/q8b/other-system/windows-11)。

## 2. 现状与设计选择

现有 Dragon Q8B loader 路径打包 ACPI 启动信息，内核可通过 ACPI 启动到 `[boot-3] stage=fs component=root rc=-19`。QEMU virt PCI xHCI 和 RPi5 RP1 xHCI 已复用共用 xHCI、USB MSC 和块设备。当前两种 provider 均无法为 Q8B Type-A 提供 U 盘。参见 [AArch64 USB 引导复验](../../driver/aarch64-usb-boot-qualification.md)。

| 方案 | 取舍 |
| --- | --- |
| 接管固件已准备好的 SC8280XP DWC3 host | 采用。沿用 ACPI 启动路径，增加 Q8B 板级 provider，复用 xHCI 轮询、USB MSC/BOT、GPT 和挂载路径。支持范围由真机证明的固件资源和 DMA 契约决定。 |
| 原生初始化 Qualcomm USB 平台全栈 | 可覆盖更多固件状态，涉及电源域、GCC 时钟、PHY、供电、互联和 SMMU。若证据表明第一种方案缺少必需接管能力，保留故障证据，用单独设计闭合缺口。 |
| UEFI 预读 RAM 根盘或改用板载存储 | 可用于其他启动介质，无法验证退出固件后从这支 U 盘持续访问根文件系统。 |

## 3. 固件与控制器资格

- 保留 `AARCH64_PLATFORM=dragon-q8b` 的 ACPI、GIC、计时器和串口路径。首选候选为 SC8280XP multiport DWC3，公开 SoC DTSI 描述 core `0x0a400000`、范围 `0xcd00`、wrapper `0x0a4f8800` 和 Apps SMMU stream `0x800`。板级 DTS 补丁描述该控制器的板载 Hub 连接到 M.2 WLAN，并另列 Type-C 路径。Type-A 插口及 root port 或板载 Hub 路由必须用实际固件、USB device path 和板上枚举交叉确认。DTS 是取证线索。参见 [Radxa 板级 DTS 补丁](https://lkml.rescloud.iu.edu/2610.3/11725.html)及 [SC8280XP SoC DTSI](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/sc8280xp.dtsi)。
- 首轮采集分前后两段。EBS 前记录现有可启动固件的 SMBIOS Type 0 BIOS 厂商/版本、Type 1 系统厂商/型号和 Type 2 主板型号/版本，以及当前设置和端口位置。保存 Loaded Image 的完整 DeviceHandle device path，并从实际 ACPI `_CRS`（离线反编译）或 UEFI 控制器资源确认 MMIO，再与 SoC 资料核对。若 SMBIOS 字段不够区分实物，使用已记录且稳定的额外 ACPI 固件身份字段，证据不足则停止。固件设置是人工复验的资格条件，运行时重新检查其影响的资源、安全读窗口、host 和 DMA 前置条件。通用 AML 解释器、通用 PCI/MCFG 和全套 DWC3 初始化留到各自的工作。
- EBS 后使用默认关闭的专用诊断镜像。用 EBS 前已核对的板卡、固件身份和实际资源限制可访问的地址、宽度及寄存器集合，先证明可安全读取，再采集经核定的 DWC3 标识、host 状态、xHCI HCH/RS、USB2 端口状态、以及下节所需的有效 SMMU 状态和地址位宽。没有该证据时停止于对应取证项，禁止扫地址或依赖捕获异步 SError 后继续。诊断不写 SMMU、不启动内核 rings、不发布控制器或授予生产资格。固件原有 DMA 必须在 EBS 时停止，从 EBS 到接管检查之间内核不得回收已知固件 DMA backing。若取证表明时钟、PHY、VBUS 或 SMMU 需要额外接管，记录复现和缺失的能力，以修订设计继续；保持生产条目禁用。
- 生产入口要求 `platform dragon-q8b`、经取证固化的板型/固件身份、以及本次 Loaded Image device path 均命中同一资格条目。设备路径使用有界的单实例解析，匹配记录的 controller 前缀、物理 USB 节点及其 Hub 路由，验证顺序和长度，以同一设备路径实例提交 ESP 身份；不把 UEFI 端口编号直接当作 xHCI port。条目固定该路径和已验证的 xHCI root-port、Hub 深度与 route tuple 的对应关系，也固定资源和 DMA 策略。非 USB 启动或可确认的其他路径继续既有 ACPI 启动且不访问 Q8B USB MMIO；畸形或无法判定的路径拒绝授予 USB 资格并说明原因；识别出目标 USB 路由但没有有效 GPT 身份时在 EBS 前停止。
- loader 只为判定通过的启动写入独立、带版本/长度/flag 的 Q8B handoff 扩展。扩展仅传递资格条目标识，loader 与内核共用条目 ID；显式访问器验证扩展，旧 v3/v4 的尺寸、偏移和有效组合保持兼容。内核在任何 Q8B MMIO 访问前拒绝未知条目或畸形扩展。ESP 配置文本只负责选择平台，固件协议指针不越过 EBS。
- 外部参照有一例 SC8280XP UEFI USB 到持久根文件系统的实测，驱动中采用恒等 DMA。其代码也将 `0x0a400000` 标为固定 Type-A host。可据此优先取证，生产资格仍以实际 OS01 启动的板卡、固件、路径与读回为准。[EwokOS 真机记录](https://github.com/MisaZhu/ewokos.hardwares/blob/843266fad708814cf33d942c9b8a5913c54b7390/qcom/8gen3/docs/usb-boot-performance.md) · [控制器拓扑](https://github.com/MisaZhu/ewokos.hardwares/blob/843266fad708814cf33d942c9b8a5913c54b7390/qcom/8gen3/system/libs/bsp/src/bsp_usb.c#L28-L39) · [DMA 地址说明](https://github.com/MisaZhu/ewokos.hardwares/blob/843266fad708814cf33d942c9b8a5913c54b7390/qcom/8gen3/system/libs/bsp/src/xhci.c#L8-L29)。

## 4. 内核接管与 DMA

1. M1 页表建立后，借用 AArch64 boot MMIO 资源检查和 Device 映射策略。校验算术溢出、RAM、固件保留区、Boot Block 和既有映射冲突，检查实际映射的 2 MiB 包络及精确寄存器子窗口；包络冲突时拒绝映射。校验控制器支持的 64 位寄存器访问宽度及顺序，有差异时使用经证据确认的控制器局部实现。仅访问白名单资源和证据确认安全的寄存器，区分 xHCI `[0,0x8000)` 与 DWC3 全局寄存器，独立校验各访问窗口。读回 DWC3 核标识及当前 host 状态后再解析有界的 xHCI capabilities。采用时钟就绪后的有界 polling；不接管 USB IRQ。参见 [上游 DWC3 寄存器分区](https://github.com/torvalds/linux/blob/master/drivers/usb/dwc3/core.h)。
2. 确认 `USBCMD.R/S=0` 且 `USBSTS.HCH=1` 后执行 xHCI reset。若读回固件控制器仍运行，有界尝试停止并走 `device_fail_unsafe()`。仅在前置条件满足后编程内核 rings。控制器级失败覆盖 ring 发布、运行、控制器注册、端口枚举及挂载前的每次 MSC 探测。在进入下一阶段或发布成功前检查控制器状态，若已 poisoned 或 DMA 所有权不明，则停止继续探测，尝试有界停机。由不安全故障进入的路径走 `device_fail_unsafe()`，未证明停止时保留并隔离所有设备仍可能引用的资源，已证明停止时可以回收。普通可恢复失败按停止、撤销发布、回收的顺序退出。slot 级故障沿用现有停止、保留和隔离语义。块层遇到已隔离 transport 的后续 I/O 按既有错误语义返回，无法证明停止时继续保留 DMA。
3. 对所选控制器的实际 stream 验证 post-EBS DMA 形态。首期仅接受在已知 aperture 内的 device address = CPU PA，以及 Apps SMMU 对该 SID 已有显式唯一、有效的直通路径：即 S2CR `TYPE=1`（bypass），或 S2CR `TYPE=0`（translation）且对应 Context Bank 的 `SCTLR.M == 0`（Stage-1 MMU 关闭的恒等直通，如实机观测到的 `CB6 @ 0x15086000 sctlr=0xe0`）。只读检查使用已证可访问的 NS aperture，按已证的硬件/固件有效视图校验 IDR、模式、适用的 `CLIENTPD/USFCFG`、SMR 的 SID/mask/valid 及命中的 S2CR/CB `SCTLR`，结合 interconnect 的地址视图确定 aperture。必须能排除任何其他有效匹配；声明组数与经证实可读的组范围不一致时，若无法证明其他组不可能参与，则拒绝。全局 bypass、unmatched bypass、启用阶段翻译（`SCTLR.M == 1`）、fault、不支持的扩展 SID 模式、trap/模拟导致读回含义不确定均拒绝；不扫描未证实可读的组，不改变任何 SMMU 配置。UEFI I/O 成功和公开 DTS 只用来定位取证，禁止用地址试写或一次 DMA 成功证明契约。[Arm SMMUv2 规范](https://documentation-service.arm.com/static/5f900d34f86e16515cdc08fb#page=47) · [SC8280XP SMMU 固件行为](https://lkml.iu.edu/2302.0/00181.html)。
4. 使用已验证 aperture 与 OS01 可分配且可映射的 RAM 交集，保守按 non-coherent DMA 执行。若 AC64 不支持，将设备地址限制在 4 GiB 以下。复用 AArch64 cache 同步和有界页分配机制，每控制器使用独立、发布后不变的 DMA 上下文。全部 DMA 对象覆盖 backing allocation、范围、对齐、无 64 KiB 越界约束和 CPU PA/设备地址区分，包括 scratchpads、全部 rings 和 contexts、EP0、bulk staging。复用共用 xHCI 的发布/消费、维护和完成事件校验语义。
5. `q8b-xhci` 在 AArch64 注册为 storage provider，依赖 `device-boot`。缺席以及安全拒绝作为有日志的空成功，使可选 provider 不切断其他平台的存储。共用 `usb-msc` 在 AArch64 显式等待 Q8B、RP1、virtio-blk 和 device-boot，枚举及块盘发布完成后才进入 fs；x86_64 依赖链沿用现状。`kernel_main` 继续使用通用启动流程。Q8B 盘经既有 block/devfs 路径发布，USB devfs、HID 服务和中断资格无需扩展。

## 5. 启动盘身份与可观察结果

沿用 UEFI Loaded Image 的 DeviceHandle 和 GPT Hard Drive device path 摘取 ESP GUID 以及分区几何。内核验证 Q8B handoff 的必需字段，错误交接不得进入首盘回退。Q8B xHCI 块盘只在实际枚举位置命中资格条目的控制器、root-port、Hub 深度和 route 时携带该条目的启动来源标识。由共用 xHCI/MSC 到 block 层传递来源标识，共用文件系统只应用候选筛选，无需访问板级硬件或按 `usba` 名称猜测。资格模式下在 GPT 读取前将候选限制为带指定来源的物理盘，合格来源无介质报 `-ENODEV`；存在可扫描的合格盘但无 ESP 匹配报 `-ENOENT`。沿用现有 ESP 类型/GUID 匹配、歧义拒绝及几何告警语义，包括匹配多盘时报 `-EINVAL`。唯一匹配时在同盘选择 ext2 根分区与对应 ESP；其他平台和非资格启动沿用既有候选集合和首盘兼容策略。

日志至少能串联资格条目/拒绝原因、物理控制器、固件 halt 核验、DMA aperture 与状态、协商速度和 USB 路由、MSC 磁盘名、UEFI ESP GUID、按 GUID 选盘日志与两个挂载点。所有新增内核日志使用日志门面。root-ready 仅表示根已挂载，真机验收还需确证 `/boot` 已挂载及用户态读回。

## 6. 验收

| 层级 | 证据 |
| --- | --- |
| 宿主和静态 | 覆盖旧/新 ABI 及畸形组合、身份错配、资源越界/重叠、host/停机失败、SMMU stream 的 bypass/translation/fault/不可证、DMA 边界和不安全资源保留，验证 storage 依赖、MSC 恢复超时导致的控制器级 poison，以及同 GUID 的其他来源磁盘无法触发回退。新增宿主用例使用 `@os01-test` 和生成目录。 |
| QEMU 和构建 | 运行 AArch64 USB-only、双盘、错误 ESP 类型和 PCIe/非 USB 回归，确认其他平台不接触 Q8B MMIO；运行 x86_64 USB boot/HID 回归。构建 Dragon Q8B 和 RPi5 镜像。QEMU 覆盖共享路径。 |
| Q8B 正向 | 用 `make PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b aarch64-uefi` 构建，使用含每次验收唯一标记的私有镜像。两次断电冷启动，OS01 loader、kernel、ESP 和 root 均由同一 U 盘提供。每次保存完整串口日志，证明上述链路、通过 fs、PID 1 运行及用户态读回 `/usb-root.txt` 和 `/boot/USBESP.TXT`，并出现验收完成标记或已确认读回的 shell 提示符。记录板卡、固件、插口、VID:PID、速度、路由、镜像哈希和 ESP GUID。 |
| Q8B 阴性 | 移除目标 U 盘后冷启动，固件不再从该介质进入本次 OS01。另用隔离的验收 loader 在固件从相同 U 盘读完文件且捕获真实设备路径与 ESP 身份后，只将交接 GUID 换成一个无匹配的非零 GUID。日志保留实际 GUID 和注入 GUID，以及目标路由对应的 USB 块盘发布。预期在 fs 以 `-ENOENT` 停止且无验收标记，源 GPT 保持完整。验收 loader 不进入生产镜像。 |

只有真机正向及阴性证据闭合后，才更新路线图和当前资格文档中的 Q8B 支持状态。镜像构建、宿主与 QEMU 结果分别记录。
