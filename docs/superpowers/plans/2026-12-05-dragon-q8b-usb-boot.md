# Dragon Q8B USB 根盘 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal** 让 Radxa Dragon Q8B 在一个经验证的 Type-A 口，从同一支 U 盘加载 EFI 应用和内核、挂载 ext2 根分区与 FAT32 ESP，并由用户态读回两个分区的标记。

**Architecture** 保留 ACPI 启动。先验证固件身份、当前设备路径和 EBS 后的硬件状态，再通过 Q8B storage provider 接管 SC8280XP 已就绪的 DWC3 host。共用 xHCI/BOT 在 fs 前发布指定路由的物理块盘，GPT 根据来源、ESP 类型和 GUID 选择磁盘。

**Tech Stack** AArch64 UEFI、ACPI/SMBIOS、SC8280XP MMU-500、OS01 xHCI/BOT、GPT/ext2/FAT32、宿主 C 测试和现有 QEMU harness。

**Spec** [Dragon Q8B 真机 USB 根盘启动设计](../specs/2026-12-05-dragon-q8b-usb-boot-design.md)

## 全局约束

- 生产资格仅覆盖一个实测板卡/原厂固件/Type-A 路由和 USB 2.0 High-Speed、SCSI transparent BOT、单 LUN、512 字节逻辑扇区。DMA 采用已证 aperture 中的 CPU PA 恒等总线地址及 non-coherent 同步。
- 保持旧 v3/v4 handoff 的 wire size、字段偏移和行为。通过架构启动接点及 storage provider 接入，设备初始化归属板级驱动。
- 第 1 项只读取证先于生产固件条目启用；为 Q8B、RPi5、QEMU 和诊断产物分别使用独立的绝对 `AARCH64_BUILD_ROOT`。证据缺口必须记录首个未证条件，此时保持生产条目禁用。
- 宿主命令从仓库根目录执行。新增用例使用 `@os01-test`，沿用宿主链接分组，运行 `make PROFILE=x86_64-clang regen-test-catalog` 并提交生成物。各项验证后单独提交对应文件。内核日志使用日志门面。

## 重点反例

| 反例 | 可观察结果 | 用例归属 |
| --- | --- | --- |
| USB port 相同但 UEFI controller 前缀不同，或 device path 多实例 | 无 Q8B USB 资格 | 第 2 项 |
| 合格介质消失，另一接口仍有相同 ESP GUID | `-ENODEV`，无首盘回退 | 第 3 项 |
| 固件只暴露部分 SMMU 组，未读组仍可能匹配 | 无 DMA 授权，未访问未知组 | 第 4 项 |
| DMA backing 跨 aperture，或发布后停止超时 | 前者在编程前失败，后者隔离并保留 | 第 4、5 项 |
| BOT 超时恢复从 slot 故障升级为控制器 poison | 停止进一步探测并触发 unsafe 停机 | 第 5 项 |

## 1. 建立真机取证记录

**文件** 私有诊断补丁以 `boot/uefi/main.c`、`boot/uefi/arch/aarch64/boot.c`、`kernel/arch/aarch64/boot/main.c` 为接入点。结果归档到 `test-results/dragon-q8b-usb-boot/` 或等价目录，下游只使用经核对的实测值。

- [ ] **采集 EBS 前证据。** 用当前可启动 OS01 的 Q8B 原厂固件，从同一 Type-A 口重复启动并以另一个插口作对照。保存板卡/固件设置、SMBIOS 0/1/2 固件及板型字段、完整 Loaded Image DeviceHandle device path、ESP GUID 和实际控制器资源（ACPI `_CRS` 离线反编译或 UEFI 控制器资源）。用同一支试验 U 盘的厂商型号识别与诊断系统 BOT GET_MAX_LUN 回应验证 LUN；保存最大 LUN 为 0 的记录（BOT 单 LUN 设备对 GET_MAX_LUN 返回 STALL 时，记录控制端点恢复及唯一可枚举 LUN 0），并保存 512 字节逻辑扇区和 High-Speed 证据。拆分 controller 前缀、有序物理 USB 节点和最终 GPT HD 节点。用同板诊断系统枚举该 USB2 介质，对照 xHCI MMIO、root port 和 Hub 下游端口。
- [ ] **限定诊断窗口。** 私有构建仅对已识别的实物、固件及已证安全资源放行，校验实际 2 MiB 映射包络及每个窄寄存器窗口。使用固件资源和平台资料确认地址、读取宽度和可访问性，再读取。诊断不写 DWC3、xHCI 或 SMMU，不分配或启动 DMA rings，不授予生产资格。
- [ ] **采集 EBS 后证据。** 保存 DWC3 核标识、host/USB2 前置状态、xHCI R/S、HCH、capabilities、IRQ 屏蔽及目标 PORTSC。用经核定的只读 NS SMMU 视图记录 IDR、模式、有效 SMR/S2CR、SID、可见组和适用默认策略。核对 interconnect 位宽及 identity aperture、固件 DMA 停机和旧 backing 保留条件、xHCI 64 位寄存器访问方式。不得读取未证安全的组。
- [ ] **交付证据。** 记录唯一稳定的固件身份 tuple、UEFI 路径到 OS01 `root_port/depth/route` 的对应、MMIO 区间、访问方式、SMMU 判定和 DMA aperture。若不符合 spec，归档首个反例并修订设计，再决定硬件接入。第 2、3 项可用合成夹具推进，真实条目须等待取证通过。

## 2. 绑定固件、当前 USB 路由和 boot context

**文件** 修改 `boot/uefi/boot_device.{c,h}`、`boot/uefi/main.c`、`boot/uefi/arch/arch.h`、`boot/uefi/arch/{aarch64,x86_64}/boot.c`、`boot/uefi/Makefile`、`kernel/include/core/bootinfo.h`、`kernel/arch/aarch64/boot/early_mmu.c` 及 `kernel/core/main.c` 中的布局断言。新建 `kernel/include/arch/aarch64/q8b_usb_profile.h`。宿主用例放 `hosttests/cases/test_boot_devpath.c`、`hosttests/cases/test_bootinfo_abi.c` 和 `hosttests/cases/test_aarch64_boot_layout.c`。

**接口** `struct uefi_boot_devpath_view { const uint8_t *bytes; size_t size; };` 由共用 loader 传给 `arch_fill_firmware()`，仅 AArch64 资格路径消费。 `struct boot_q8b_usb_info { uint32_t profile_id; uint32_t reserved; };` 紧随 v4 末尾的偏移 240，v5 wire size 为 248，flag 为 `BOOT_CONTEXT_HAS_Q8B_USB = 1u << 10`。 `const struct boot_q8b_usb_info *boot_context_q8b_usb(const struct boot_context *ctx)` 读取合法扩展。 `const struct q8b_usb_profile *q8b_usb_profile_lookup(uint32_t profile_id)` 查只读条目，ID 0 或未知返回 NULL。条目含已验证的 SMBIOS/固件身份、UEFI controller 前缀及完整 USB 路由、内核 root port/depth/route、MMIO 资源和 DMA 契约。使用 `BOOT_CONTEXT_V4_SIZE = 240u` 固定 RP1 构造及验证，`BOOT_CONTEXT_VERSION_Q8B_USB = 5u` 和 `BOOT_CONTEXT_V5_SIZE = 248u` 固定新扩展。

- [ ] **写失败用例。** `q8b_context_wire_compat` 保留 v3/200、v4/240，验证 v5/248 的 ACPI、Q8B flag 和 boot-device，并拒绝混用扩展、坏尺寸、零 ID、非零 reserved 和无效 ESP 字段。 `q8b_devpath_boot_source` 断言完整匹配有资格，设备 path 换前缀、换 Hub、畸形、多实例均无资格；确认目标 USB 路由且缺 GPT 身份时拒绝进入 EBS。 `q8b_handoff_v5_span` 覆盖 v3 前缀可读但 248 字节超出 M0 末端或侵入 Boot Block 的定位；两种都在读扩展前拒绝。用 RP1 v4 构造 helper 的输出覆盖 240 字节写端与读端，迁移 `test_aarch64_boot_layout.c` 中旧 v4 fixture 的 `ctx.size = sizeof(ctx)`，使它直接验证 helper 的 240 字节输出。
- [ ] **验证红灯。** `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_bootinfo_abi test_boot_devpath test_aarch64_boot_layout test_aarch64_uefi_rp1_pci'` 应暴露接口缺失或断言失败。
- [ ] **实现。** 复用对 DeviceHandle 的有界读取，将该次 view 连同当前 boot config 传到 `arch_fill_firmware()`。按第 1 项证据选择 SMBIOS 入口格式，校验入口签名、长度、校验和及表边界，在有界结构和字符串表中匹配 Type 0/1/2 字段。匹配完整有序的 controller+USB 路由，从同一实例取 GPT HD；已识别目标路由且 GPT 身份不合法时在 EBS 前返回 `EFI_LOAD_ERROR`。v3 仍是默认；RP1 使用 `void boot_context_set_rp1_pci(struct boot_context *ctx, const struct boot_rp1_pci_info *info)` 统一复制字段及设置 flag、版本和 240 字节尺寸，替换现有 producer 的 `sizeof(*ctx)`，验证端使用同样的常量。同步 `boot/uefi/main.c`、`kernel/core/main.c` 的硬编码 240 字节断言，使其固定 v4 前缀和完整 v5 各自的尺寸。M0 先校验 v3 前缀、从前缀读取并校验完整 `ctx->size` 包络、再调用 `boot_context_valid()` 读取扩展；检查 handoff 分配、缓存维护和汇编消费。合成条目仅供宿主测试。
- [ ] **验证绿灯并提交。** 重跑聚焦测试和 `make PROFILE=x86_64-clang test-host`，记录基线差异，分别构建 Q8B 和 RPi5 镜像。提交 wire 布局、解析和资格选择。

## 3. 将已核定的 USB 块盘作为根盘候选

**文件** 修改 `kernel/include/driver/xhci.h`、`kernel/driver/xhci_msc.c`、`kernel/include/driver/usb_msc.h`、`kernel/driver/usb_msc.c`、`kernel/include/block/blockdev.h`、`kernel/block/blockdev.c`、`kernel/fs/boot.c`。扩展 `hosttests/cases/test_gpt_bootdev.c`、`hosttests/cases/test_xhci_dma.c` 和 `hosttests/cases/test_usb_msc.c`。前两者分别测试 GPT 及实际链接的 `xhci_msc.c`，后一项只测试 transport 到 block 的传播。

**接口** `struct xhci_boot_route { uint32_t profile_id; uint32_t route; uint8_t root_port; uint8_t depth; };` 由第 5 项固定于发布的 controller。 `uint32_t boot_source_id` 由 `struct usb_msc_transport` 传入 `block_device_desc`，注册后存于 `block_device_t`。0 表示通用来源。

- [ ] **写失败用例。** `boot_guid_filters_wrong_source_before_io` 断言相同 ESP GUID 的错误来源盘既不会被 GPT 读取，也不能被选中。 `boot_guid_q8b_failures` 断言无合格盘 `-ENODEV`、合格盘无匹配 `-ENOENT`、重复合格匹配 `-EINVAL`。 `xhci_msc_boot_route_marks_matching_slot_only` 用 `test_xhci_dma` 中的真实 adapter 断言仅匹配 controller、root port/depth/route 及 high-speed 的 slot 才取得来源 ID（包括自定义 PSI speed ID）。 `usb_msc_publishes_boot_source` 用 `test_usb_msc` 断言 transport 的 ID 在块盘注册时可见，默认来源为 0。旧 GPT fixture 按原规则选盘。
- [ ] **验证红灯。** `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_gpt_bootdev test_xhci_dma test_usb_msc'`。
- [ ] **实现。** 比对所属 controller 的资格数据和实际 slot 的 `loc.{root_port,depth,route}` 和经 `loc.speed_class` 确认的 High-Speed。单 LUN 是第 1 项的介质资格条件，共用 BOT 继续对 LUN 0 工作。匹配的 BOT 盘才带 ID。合法 v5 的 `BLOCK_DISK` 候选在 GPT 读取前按 ID 限定。测试直接调用 fs 入口时，缺有效身份的 Q8B handoff 也不能进入首盘回退。复用 GPT 类型/GUID、歧义、几何及挂载逻辑，真机验收另核对 /boot 成功。
- [ ] **验证绿灯并提交。** 重跑聚焦测试，加跑 `make PROFILE=x86_64-clang test-arch9-host CASE=block`。提交来源传递和 fs 筛选。

## 4. 验证 Q8B 资源和 DMA 可达性

**文件** 新建 `kernel/arch/aarch64/driver/q8b_xhci_resources.c`、`kernel/include/arch/aarch64/q8b_xhci.h`，复用 `kernel/arch/aarch64/memory/boot_mmio.c` 安装 Device 映射，并用 `kernel/include/arch/aarch64/uefi_memory_map.h` 的 descriptor decoder 实现 Q8B 所需的额外预检。由 `kernel/arch/aarch64/driver/xhci_dma.c` 和新头 `kernel/include/arch/aarch64/xhci_dma.h` 提供有界 non-coherent 后端。新增 `hosttests/cases/test_q8b_xhci_resources.c`、扩展 `hosttests/cases/test_xhci_dma.c` 及 `hosttests/mk/drivers.mk`。

**接口** `int aarch64_q8b_xhci_prepare(const struct boot_context *boot)` 仅做手递资格的资源检查和映射。 `int q8b_xhci_validate_dma(const struct q8b_usb_profile *profile, const struct q8b_smmu_io *io, struct aarch64_xhci_dma_window *out)` 在时钟就绪后使用只读、有界回调 `int read32(void *ctx, uint32_t offset, uint32_t *out)`，输出 `uint64_t min_pa, limit_pa` 半开窗口。 `const struct xhci_dma_ops *aarch64_xhci_noncoherent_dma_ops(void)` 接收独立且固定的窗口上下文，第 5 项消费。

- [ ] **写失败用例。** `q8b_resources_map_limits` 断言未知 ID、资源溢出、真实 2 MiB 包络接触 Boot Block、RAM、固件保留区（包含非 WB 的 EFI Reserved）、与其他不明类型描述符重叠、既有 Normal 映射冲突均无 MMIO 访问。 `q8b_smmu_explicit_bypass_only` 覆盖唯一匹配、mask 重叠、高组未知、扩展模式、翻译、fault、global/unmatched bypass 和读取失败；记录访问序列以证明未读禁止组。 `q8b_dma_backing_ranges` 覆盖 aperture 右边界、AC64 关闭时 4 GiB、4 KiB 与 64 KiB staging backing、两控制器不同窗口，断言失败不发布且页被正确回收。
- [ ] **验证红灯。** 生成目录后运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_q8b_xhci_resources test_xhci_dma'`。
- [ ] **实现。** 先用真实 2 MiB 包络预检 UEFI 描述符、Boot Block、实测保留区和已有映射属性。拒绝 RAM、所有 EFI Reserved、固件运行时资源及相交的未知类型，只允许声明的 MMIO 或经第 1 项证明的 MMIO hole。既有同 PA 同属性的 Device 映射可重用；Normal 或访问属性不一致则拒绝。现有 boot MMIO mapper 只提供通用 RAM 和页表校验，Q8B 预检通过后才调用它安装。分开验证 xHCI `[0,0x8000)`、DWC3 globals 及 SMMU 资源。按实测实现视图证明目标 SID 的有效唯一显式 bypass，拒绝未知状态。DMA aperture 和可分配 RAM、AC64 能力取交集，关闭 AC64 时上界不超过 `0x100000000`；复用 AArch64 分配、缓存同步和共用 xHCI 对齐/边界校验。RP1 和 Q8B 分别持有各自固定窗口。
- [ ] **验证绿灯并提交。** 重跑聚焦测试及 `test_aarch64_rp1_xhci`。构建 Q8B 与 RPi5，检查未资格启动无 Q8B MMIO 探测。提交资源、DMA 及测试。

## 5. 在 storage 阶段接管 xHCI 并发布 USB MSC

**文件** 新建 `kernel/arch/aarch64/driver/q8b_xhci.c`。修改 `kernel/arch/aarch64/boot/main.c` 的 arch 控制器准备接点、`kernel/driver/xhci_msc.c` 和 `kernel/include/driver/xhci.h`。第 1 项证实访问宽度差异时才调整 `kernel/driver/xhci.c` 的访问策略。新增 `hosttests/cases/test_q8b_xhci_attach.c`，配置 `hosttests/mk/drivers.mk` 的生产链接与 fake MMIO，将实际 Q8B provider、`xhci_msc.c` 与 `subsys.c` 接入同一测试。

**接口** `int q8b_xhci_attach(const struct q8b_usb_profile *profile)` 使用第 4 项准备的资源。 `q8b-xhci` 注册于 `SUBSYS_PHASE_STORAGE` 并依赖 `device-boot`。 `int xhci_msc_probe_controller(struct xhci_controller *ctrl, uint8_t *next_disk)` 对 Q8B 启动期控制器级不安全状态返回 `DEVICE_UNSAFE`，storage init 使用现有 fatal 门面。 在 `xhci_msc.c` 统一用内部 `int xhci_msc_register_for_arch(bool use_aarch64_deps)` 从两张固定依赖表注册同一个生产 init。真实入口按编译目标决定布尔值。 `OS01_HOST_TEST` 包装 `int q8b_xhci__test_register(void)` 与 `int xhci_msc__test_register(bool use_aarch64_deps)` 复用生产逻辑。x86 宿主测试用 `true` 选 AArch64 依赖表，用 `false` 选 x86 依赖表。

- [ ] **写失败用例。** `q8b_takeover_halt_required` 覆盖 bad core ID、非 host、固件运行与 reset 超时，断言未发布 DMA 和正确的 stop/fatal。 `q8b_unpublished_host_dma_lifetime` 用 publish-`ENOSPC`、halt 成功/超时和端口枚举 poison 检查撤销、回收、保留。 `q8b_bot_poison_stops_storage` 在测试注册表内执行生产 storage init，用 fake BOT 恢复触发控制器 poison。用 `device_fail_unsafe` 的 longjmp spy 验证实际进入 fatal，断言没有第二盘探测，storage 返回后模拟的 fs 接点从未到达，且未证实停机的 DMA 未释放。 `q8b_xhci_orders_msc` 先以 AArch64 表注册生产 MSC，再建 Q8B provider，按真实名称和阶段注册 `device-boot`、`rp1-xhci`、`virtio-blk` 的成功 fixture（均为 `SUBSYS_PHASE_STORAGE`，其中 `rp1-xhci` 依赖 `device-boot`）。完成预检并推进 controllers/time/device-irq 后执行 storage，trace 断言所有前置节点先于 MSC。另测无 Q8B 设备时 provider 返回空成功且旧控制器仍进入 MSC，并以仅注册 `device-boot` 的 fixture 验证 x86 单依赖。独立 slot 隔离且控制器安全时允许继续。
- [ ] **验证红灯。** 生成目录后执行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_q8b_xhci_attach test_xhci_dma test_usb_msc'`。
- [ ] **实现。** 验证 DWC3 host、有界 xHCI capabilities、R/S 与 HCH、DMA，再 reset、分配、编程、run、枚举和发布。轮询期间保持 INTE/IMAN.IE 禁用。若需 split MMIO，使用每控制器有效的实现并测试 dword 顺序和高位保持。设置第 3 项来源路由；启动、枚举及每次 MSC probe 后检查 controller 状态，不安全立即有界 stop 并走 fatal，未证实停机安排所有权保留。provider 安全缺席或拒绝时返回空成功。AArch64 `usb-msc` 在现有 RP1、virtio-blk、device-boot 依赖之外等待 Q8B。
- [ ] **验证绿灯并提交。** 重跑上述宿主用例及 `test_aarch64_rp1_xhci test_xhci_init test_xhci_phase2 test_xhci_phase3`，运行第 6 项 QEMU USB 启动。仅第 1 项证据与本项测试都满足要求后纳入真实记录，再进入板上闭环。提交接管和 storage 接线。

## 6. 冷启动验收与回归

**文件** 使用 `qemutests/aarch64_usb_boot.py`、`qemutests/usb_boot.py` 和现有 Q8B 产品镜像构建。证据齐全后更新 `docs/driver/aarch64-usb-boot-qualification.md` 与 `docs/roadmap.md` 的 Q8B 状态。

- [ ] **运行自动回归和分板构建。** 每条命令单独返回 0。QEMU USB 的 `usb-only`、`dual`、`wrong-esp-type`，PCIe 的 `ecam-virt`、`ahci-virt`、`no-ecam`，及 `usb-devfs`，以及 x86_64 USB boot/HID 均须通过。检查 QEMU 串口无 Q8B 硬件探测。

  ```bash
  make PROFILE=x86_64-clang check-test-catalog test-header-object-audit test-driver-model-boundary
  make PROFILE=x86_64-clang test-qemu SUITE=usb-boot
  make PROFILE=x86_64-clang test-qemu SUITE=usb-hid
  make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt AARCH64_BUILD_ROOT=/tmp/os01-q8b-check-virt test-aarch64-usb-boot test-aarch64-pcie
  make PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 AARCH64_BUILD_ROOT=/tmp/os01-q8b-check-rpi5 aarch64-uefi
  make PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b AARCH64_BUILD_ROOT=/tmp/os01-q8b-check-board aarch64-uefi
  ```

- [ ] **准备私有验收盘。** 用 `qemutests.usb_boot.prepare_image(Path(source), Path(destination), root_marker, esp_marker)` 分别构建两份含唯一 ROOT/ESP 标记的私有副本。仅在私有副本提取 GPT 的 root offset/size 对应的 ext2 区间，用 `debugfs` 写入 /etc/usb-boot-check.sh 及下列 inittab，对脚本和标记回读后原位回填 ext2 区间。两份脚本各自填入构建时使用的两个标记，限定为字母、数字及连字符。先给独立 QEMU virt 镜像注入相同脚本和对应标记，复用 `qemutests/aarch64_usb_boot.py` 中 `_run_one_case()` 对 `generate_diagnostic_dtb`、`build_qemu_aarch64` 和 `ProcessSession` 的调用与 USB-only 拓扑，在私有 harness 以串口两个输出值和 PASS 作为完成条件。产品 QEMU suite 使用原镜像及其既有 ash 提示符。保存源及每份验收镜像哈希和 ESP GUID。写盘前核对测试 U 盘的设备名、型号、容量和专用用途。

  ```text
  tty1:once:/bin/sh /etc/usb-boot-check.sh
  ```

  ```sh
  #!/bin/sh
  exec </dev/tty >/dev/tty 2>&1
  root=$(/bin/busybox cat /usb-root.txt) || exit 1
  esp=$(/bin/busybox cat /boot/USBESP.TXT) || exit 1
  [ "$root" = 'Q8B-ROOT-RUN-ID' ] || exit 1
  [ "$esp" = 'Q8B-ESP-RUN-ID' ] || exit 1
  printf 'Q8B root=%s\nQ8B esp=%s\nQ8B-USB-BOOT-PASS\n' "$root" "$esp"
  ```

- [ ] **真机正向。** 选固件中的该 U 盘启动项，断电冷启两次，每次使用对应唯一标记的验收镜像。每次由同一 U 盘提供 loader、kernel 和两个分区，保留完整串口。依次核对 ESP GUID、资格与 halt、aperture、BOT 发布、`fs: boot disk selected by GUID`、`/boot ok`、PID 1、两个匹配标记和 PASS。保存第 1 项身份以及 VID:PID、速度和路由。
- [ ] **真机阴性。** 移除目标 U 盘再冷启，记录固件无法从该介质进入本次 OS01；NVRAM 中旧启动项显示与否不作为判据。另建私有 loader，在真实设备路径、ESP 身份验证之后及 EBS 重试循环之前，只以有效但不匹配的 GUID 覆盖交接 GUID 并日志记录两个值。放入另一份私有镜像的 ESP，保持原 GPT。预期 USB 块盘发布后出现 `fs: no disk matched firmware boot ESP GUID`、fs/root `rc=-2`，无 PASS。诊断和阴性 loader 保存在独立产物。
- [ ] **归档及提交。** 汇总命令、基线差异、串口、板卡/固件、插口、镜像哈希、ESP GUID 和正阴性结论。若满足设计验收，更新当前资格文档和路线图并提交证据说明。证据不足记录最后通过阶段和下一次需补的条件。
