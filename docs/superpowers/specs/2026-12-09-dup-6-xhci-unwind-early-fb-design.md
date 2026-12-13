# DUP-6 板级 xHCI、DMA、异常回溯与早期 framebuffer

[DUP-6](../../../docs/roadmap.md) 分两批实施。第一批收敛 RP1 和 Dragon Q8B 的 DWC3/xHCI 附着与 DMA cache 操作。第二批收敛双架构异常回溯的公共帧逻辑和启动期 `Pos` 初始化。ABS-S5 已将中立 `kernel/driver/xhci_dma.c` 的架构分支替换为 `arch_dma_mb()`。本次处理仍在 aarch64 xHCI 后端内联的 cache 维护。

## 第一批　板级 xHCI 和 DMA

### 落位与边界

将共用的 DWC3 探测、启动附着和 platform 设备登记放在 `kernel/driver/xhci_platform.c`，公用接口随 xHCI 驱动头。板级代码保有原有 `platform_driver`、板级资源准备、静态 `platform_device` 及子系统注册入口。直接用 `platform_device_register()` 和 `bus_bind_device()`，沿用 STORAGE、OPTIONAL 和 `device-boot` 依赖。把 RP1 与 Q8B 合并成一个板驱动会将 PCIe/BAR、ACPI、SMMU 和启动路由塞进共同探测流程。将共用逻辑收进现有 xHCI 层也允许两套宿主夹具链接同一个真实 helper，继续控制硬件原语。

- 共享 DWC3 校验使用板级提供的 aperture 基址、长度和全局寄存器偏移。RP1 使用已准备的 MMIO 长度和偏移 `0xc100`。Q8B 的 DWC3 与 xHCI 共址时使用 `0xc100`，分址时使用 0。共址时以两份声明窗口的并集作为已映射窗口，仅在两者基址相同且两份窗口均被启动映射接纳时可使用较长者。读取前确认完整覆盖至 `base_off + 0x40 + sizeof(uint32_t)`，采用减法边界检查。接受 core ID 高半字 `0x5533` 或 `0x3331`。GHWPARAMS0 低三位为 0 表示 Host，否则仅 GCTL.PRTCAP 为 1 时接受。坏地址/长度返回 `-EINVAL`，合法寄存器窗口但非 Host 返回 `-ENODEV`。这是对原有短窗口探测的收紧，越界时须在首次读取前返回。平台外部直接调用 attach 时同样必须提供已映射的窗口。RP1 的 xHCI capability aperture 仍为 `0x8000`。
- RP1 保留 pre-SMP 的 RC/PCIe 和 BAR1 检查、每控制器选择及板级 DMA window。Q8B 保留 DWC3 校验先于 SMMU 筛查、capability 解析先于 AC64 限制，以及非一致 DMA window 和 boot route。Q8B DMA 上界仅在 profile 或硬件不支持 AC64 时裁到 4 GiB，裁剪后空窗口拒绝。共享 controller 初始化写入锁、MMIO 和 UDM parent，解析 capability 后把控制器交还板级 probe，板级补完 DMA 和路由再调用共用启动函数。
- 每板发布相同的 compatible、设备名、`regs` resource 和 probe context。共享登记 helper 只完成单设备注册和绑定，返回该设备的原始错误。板级 init 保持注册驱动失败传播及单设备普通错误跳过，`DEVICE_UNSAFE` 立即停止；RP1 后继控制器不再探测。共用启动函数依次检查固件已停机、reset、alloc DMA、program rings、run、publish、probe ports。保留板名/位置诊断和 Q8B DMA 窗口日志，PCI xHCI 入口不迁移。

### 附着所有权与失败语义

- capability 解析或板级策略失败时尚未启动控制器，直接释放堆对象。共用启动函数接管已解析且配置完成的堆控制器。成功发布后，xHCI 管理表持有对象并继续探测端口；板级代码可以报告成功结果。
- 固件仍运行时尝试 stop，但即使停住也按现有行为上报 `DEVICE_UNSAFE`。固件的初始 USBCMD/USBSTS 读值仅用于 takeover 检查，不写 `halted_confirmed`。reset 返回失败时只认 reset 路径本身确认的 halt，未确认即保留对象并按 `DEVICE_UNSAFE` 处理。alloc DMA 失败清理部分分配。现有 `xhci_program_rings()` 只在首次写寄存器前失败，且此前 reset 已成功，因此仅在这条失败分支将 `halted_confirmed` 置真并回收。run 失败以该调用后的 halt 与 `dma_retained` 为准，确认安全时清理 DMA 后释放对象，未确认 halt 或标记 DMA 保留时留下对象和页。端口探测 poison 后留下已发布控制器与页，并触发 `device_fail_unsafe(NULL, …)`。该调用在生产形态会 panic，宿主桩返回时仍须传播 `DEVICE_UNSAFE`。
- 附着失败的所有权处理有一项有意收紧，即 RP1 的 publish 失败。采用 Q8B 的停机与回滚路径，防止未登记的控制器在返回后继续运行。确认停机后释放并返回 publish errno，未确认则标记 poison/DMA retained 并 fail unsafe。普通发布错误仍由板级枚举策略决定是否探测下一设备。

### Cache 操作

`kernel/include/arch/cache.h` 提供 clean、clean+invalidate、invalidate 三种按范围到 PoC 的操作，aarch64 基于 CTR_EL0.DminLine 计算步长，处理首尾未对齐缓存行，每个有效非空范围末尾执行一次 `arch_dma_mb()`。实现使用闭区间最后一行，检查 `size - 1` 的加法溢出，避免对齐上取整及最后一轮迭代回绕。空、无效或溢出范围不发出 cache 指令。调用者须满足整条 cache line 的 DMA 所有权和同步约束，首尾部分行也在此范围。设备写入前按 PREPARE clean+invalidate 并移交，COMPLETE 只 invalidate，以免 CPU 的旧内容覆盖设备已写数据。x86 cache 操作保留 coherent no-op。aarch64 非一致性 xHCI 后端按方向映射 `TO_DEVICE → cvac`、`PREPARE_FROM_DEVICE → civac`、`COMPLETE_FROM_DEVICE → ivac`，宿主构建仍提供原有内存屏障。PMM 范围分配、CPU/物理/总线地址和每板 coherency 策略沿用现状。

## 第二批　异常回溯与早期 framebuffer

### 异常回溯

现有 `kernel/core/trace.c` 已拥有唯一的遍历和符号打印。把遍历从输出中提取到 `kernel/core/unwind.c`，由 `trace_exception()` 继续提供同一个调用入口与输出格式。新公共 walker 接收已初始化的 cursor 和帧访问回调，调用现有的 `arch_unwind_read_frame()` 与 `arch_unwind_return_query_pc()`；这对接口已表达路线图的 arch step 职责。核心将校验过的显示地址和符号查询地址传给回调。回调可在打印前拒绝不属于 kernel text 的查询地址。第 0 帧仍由 trace 打印当前 PC，且用户态地址不查 kernel 符号。

双架构读取函数共同使用 `arch/unwind.h` 中的结构校验（输出指针、指针宽度对齐、两字帧整数边界），分别保留 x86 canonical 与 aarch64 高半区校验。walker 保留允许遍历的模式、kernel origin、可信栈范围、SP/FP 边界、完整帧尺寸、单调上升和深度限制。先验证和打印当前返回地址，再按 next FP 判断是否结束。保留 x86 ret−1、aarch64 对齐的 ret−4、各自栈来源和汇编 fault fixup。在异常路径使用既有 early 输出方式与 `no_stack_protector` 约定，禁止引入锁、分配或新 fault recovery 协议。

### 启动期 framebuffer

共同字段的重复写入实际位于 x86 `platform/boot.c` 和 aarch64 `boot/main.c`，两架构的 `runtime/printk_fb.c` 负责硬件映射。共用 `core/printk` helper 接收可空的 `GRAPHICS_INFO`，初始化 `Pos.lock` 和光标坐标，填写物理地址、长度和分辨率，并让映射指针初始为空。aarch64 在任何 handoff 路径都初始化锁，无 framebuffer flag 时传空，继续走 PL011。x86 保留早期调用时点与对 handoff geometry 的既有使用，尤其 firmware stride 计算和 coordinator bootstrap。aarch64 保留 vmm 后 TTBR1 映射、当前 stride、发布、logo 与 headless 行为。x86 的 early/permanent alias、TLB 与先发布后撤销顺序仍由现有架构路径负责。

## 验收

1. 第一批使用 RP1、Q8B 和 xHCI DMA hosttests 覆盖实际共享 helper，至少包括 DWC3 同址/分址与短窗口（RP1 正常 fixture 按实际 backing 声明 `0x10000`）、正常绑定、发布失败且已确认 halt、发布失败且 halt 不明。aarch64 QEMU USB HID 为产品路径回归，板级逻辑以宿主 fixture 取证。aarch64 生产对象保有三种 cache 指令和末尾屏障，中立 xHCI DMA 无架构分支或汇编。
2. 第二批共享 trace hosttests 和双架构 unwind/fixup hosttests 通过。x86 QEMU 执行 `intr-x86` 的 fault/trace variants，aarch64 执行 `exception-trace` 的 read、bad-fp、task variants。核对输出头尾、符号查询边界和跨页故障恢复。
3. x86 QEMU gfx 和 aarch64 boot-logo 显示/无 ramfb 用例通过，确认 framebuffer 映射、启动日志和无屏路径。测试沿用现有目录与入口。
