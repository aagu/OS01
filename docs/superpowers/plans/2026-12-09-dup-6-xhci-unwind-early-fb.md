# DUP-6 xHCI、DMA、Unwind 与 Early-FB 实施计划

> **For agentic workers:** Use superpowers:subagent-driven-development or superpowers:executing-plans for the implementation. Track steps with the checkboxes.

**目标**　收敛 RP1/Q8B 的附着与非一致 DMA cache 操作，抽取双架构的公共异常回溯与早期 `Pos` 初始化。

**架构**　在现有 platform bus 上复用 xHCI 前端。两板保留固件发现、检测顺序和 DMA 策略。公共 unwind 只接管帧遍历，早期日志与 framebuffer 映射继续通过各自现有入口。

**Spec**　[已评审的 DUP-6 spec](../specs/2026-12-09-dup-6-xhci-unwind-early-fb-design.md)。

## 全局约束

- 两批各自通过完整对应验收后可独立提交。宿主测试从仓库顶层运行。新鲜工作树按仓库约定初始化本地 submodule，先运行 `make PROFILE=x86_64-clang lib`。
- 保留已有测试 ID、metadata 和 scenario selector。仅调整受影响测试的现有 scenario 证据说明，运行 catalog 检查。旧归档 `docs/superpowers/` 和 `docs/archive/` 只读。
- 保留 STORAGE/OPTIONAL、`device-boot` 依赖、板级 DMA/boot route 和 x86 PCI xHCI 路径。硬件不明且可能继续 DMA 时保留所有权。
- 保留异常回溯深度 4（包含当前 PC）、输出文案、异常入口、架构 fixup 及 framebuffer 的映射与发布步骤。

## 评审重点

- 声明 aperture 短于实际 backing 的 DWC3 候选必须在读 MMIO 前拒绝。Q8B 同址取已映射并集，分址只使用 DWC3 窗口。
- reset 与环编程失败的 halt 证据不同。发布失败后须 stop，测试分别见证释放与保留。
- 非一致缓存方向、整行范围、尾行闭区间及溢出检查。宿主运行验证调度与窗口，生产对象用于检查硬件指令。
- 返回帧合法且 next FP 无效时仍打印当前帧，异常帧读取失败时立即停止。
- 无 framebuffer 也初始化锁，x86 和 aarch64 各自保留 stride 和映射时机。

## 第一批　xHCI 附着与 DMA

### 任务 1　共用 DWC3 和 platform xHCI 前端

**文件**　新增 `kernel/driver/xhci_platform.c`、`kernel/include/driver/xhci_platform.h`。修改 `kernel/Makefile`、`kernel/arch/aarch64/driver/{rp1,q8b}_xhci.c`、`hosttests/mk/drivers.mk`、`hosttests/mock/arch9/xhci_runtime.h`、`hosttests/cases/test_aarch64_rp1_xhci.c`、`hosttests/cases/test_q8b_xhci_attach.c`、`config/test-scenarios.json`、`docs/driver/driver.md`。

**接口**

```c
int xhci_dwc3_check_host(volatile uint8_t *base, uint64_t span,
                         uint32_t globals_offset);
int xhci_platform_prepare(volatile uint8_t *mmio, uint64_t phys, uint64_t len,
                           struct device *parent, const char *loc,
                           struct xhci_controller **out);
int xhci_platform_start(struct xhci_controller *ctrl);
int xhci_platform_register_bind(struct platform_device *pdev,
                                 const char *name, const char *compatible,
                                 uint64_t phys, uint64_t span, void *probe_data);
```

- [ ] **增加短窗与分址用例。** 在 RP1 正常双设备用例把声明跨度改为 `sizeof(fake_mmio[i]) == 0x10000`。另用相同 backing 配 `0x8000`，调用 `rp1_xhci_attach_mmio()` 应得 `-EINVAL`，且 alloc/capability/发布计数为 0。Q8B 同址继续用 xHCI `0x10000` 与 DWC3 `0x1000` fixture，验证合并窗口。新增独立的 DWC3 backing，设置 ID 于 `+0x20`、HW0 于 `+0x40`、GCTL 于 `+0x10`，用 `0x33310000`、HW0=1、GCTL=`1U << 12` 验证 Host fallback。再令该窗口跨度为 `0x43`，要求 `-EINVAL` 且未进入能力探测或 DMA 分配。RP1 fixture 本地声明已有 `int rp1_xhci_attach_mmio(uint32_t, volatile uint8_t *, uint64_t, uint64_t)`。两处短窗的 backing 都保留可读，便于旧实现运行 RED。共享对象接入后，两例再断言 MMIO 读取次数为 0。
- [ ] **增加 RP1 发布回滚用例。** 让 publish 桩返回 `-ENOSPC`，以计数记录 stop、free DMA、kfree、probe ports 和 fatal。stop 确认 halt 时直接 attach 返回 `-ENOSPC`，stop/free DMA/kfree 各一次，ports/fatal 为零。stop 返回 `-ETIMEDOUT` 且 `halted_confirmed=false` 时返回 `DEVICE_UNSAFE`，fatal 一次，free DMA/kfree/ports 为零，检查捕获的控制器被 poison 并标记 DMA retained。用已准备的两槽再测 init，第二槽无登记与 probe。夹具断言后回收自己持有的堆对象，对 `device_find_by_name` 的成功返回调用 `device_put`。继续使用 Q8B 现有 reset/run/publish/poison 测试。另添加 Q8B ring 编程的写入前失败用例，令 reset 成功且维持 `halted_confirmed=false`，DMA 分配成功，program 返回 `-EINVAL`。在 free DMA 桩记录当时 `halted_confirmed` 为真，断言分配归零、控制器释放一次，run/publish/ports/fatal 调用计数均为 0。使该注入只作用于本用例。
- [ ] **运行 RED。** `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_rp1_xhci test_q8b_xhci_attach'`。短窗和 RP1 发布失败用例在旧路径应失败。
- [ ] **实现共用前端。** 在新文件实现接口并加入 `NEUTRAL_KERNEL_C_SOURCES`。DWC3 在任何 MMIO 访问前检查基址、`globals_offset <= span`、`span - globals_offset >= 0x44` 及实际地址加法可表示，使用 `xhci_read32` 做 ID 和 Host 校验。prepare 分配并初始化锁、MMIO、parent、位置字符串及 capability；失败时 `*out=NULL`，已分配对象释放。register_bind 用现有 device/资源初始化及 platform bus，传播添加/注册/绑定错误。两板调用者仍只将单设备的 `DEVICE_UNSAFE` 提升为枚举错误。
- [ ] **迁入启动与回滚。** start 消费堆控制器。初始命令和状态只决定固件 takeover，不能预设 `halted_confirmed`。固件还在运行则 stop 后按确认结果释放对象或保留，始终调用 `device_fail_unsafe(NULL, reason)`。reset、alloc、program、run 顺序沿用，program 的写入前失败分支单独置 `halted_confirmed=true` 才回收。run、publish 的清理依据各自最新的 halt 证据，publish 失败显式 stop。publish 成功才 probe ports，poison 保留已发布对象与 DMA。所有 fatal 路径在宿主桩返回时也返回 `DEVICE_UNSAFE`，诊断包含板标识和出错阶段。
- [ ] **接回板级入口。** RP1 用 prepared span 检查 DWC3，prepare 时传 xHCI `0x8000`，绑定原 DMA ops/context。Q8B 按同址/分址计算 DWC3 范围，检测通过后验证 SMMU，调用 prepare 再按 AC64 裁剪窗口，填好路由后调用 start。安全的板策略失败释放尚未运行的 ctrl。保留原 compatibility、设备名、parent、`regs` 资源、初始化顺序和板诊断。用 `XHCI_HOST_CFLAGS` 编译 `xhci_platform_production.o`，链接进 `LINK_GROUP_rp1-xhci` 和 `LINK_GROUP_q8b-xhci-attach`，两个夹具继续提供原 xHCI 硬件桩。只给该 host 对象加 `-DOS01_XHCI_PLATFORM_READ_SPY`。在强制包含的 `hosttests/mock/arch9/xhci_runtime.h` 中受该宏控制地定义 `#define xhci_read32 xhci_test_platform_read32` 并声明 `uint32_t xhci_test_platform_read32(volatile const void *addr)`。真实 `driver/xhci.h` 的同名 inline 有宏保护。两夹具各自实现计数后读取原 volatile 地址，读取前清零用例计数。这样短窗断言可识别先读后拒绝。
- [ ] **运行 GREEN。** 重跑 RED 的两例，并加入 `test_q8b_xhci_resources`。三例均应通过，更新现行驱动文档的 Platform xHCI 小节及既有 `drivers.usb.aarch64.rp1`、`driver.aarch64.q8b_xhci_attach` 场景说明。

### 任务 2　下沉 cache 指令与验收第一批

**文件**　修改 `kernel/include/arch/cache.h`、`kernel/arch/aarch64/driver/xhci_dma.c`、`hosttests/mk/drivers.mk` 的 aarch64 DMA 对象依赖。现有 `kernel/driver/xhci_dma.c` 的 coherent fallback 已是 `arch_dma_mb()`。

- [ ] **实现 cache helper。** 保留 `arch_flush_dcache(void *, size_t)` 和 `arch_inval_dcache(void *, size_t)`，新增 `void arch_flush_inval_dcache(void *, size_t)`。aarch64 将操作码分派留在 cache 头里的内联实现，范围 math 共用。空指针、size=0 或 `size - 1 > UINTPTR_MAX - start` 直接返回。DminLine 为 CTR_EL0[19:16]，line bytes 为 `4U << DminLine`。floor 对齐 start 与 `start + size - 1`，执行当前行操作、相等时退出、否则前进一行；每次有效调用结束仅一次 `arch_dma_mb()`。x86 保持三种 coherent no-op。接口注释写明部分行也需遵守整行 DMA 所有权与同步。
- [ ] **切换 aarch64 DMA 后端。** 移除旧的本地 line size 与汇编循环。对三种合法 sync op 分别调用 clean、clean+invalidate、invalidate。宿主分支始终以 `arch_dma_mb()` 代替 cache 指令，保留范围分配及上下文。将 `arch/cache.h`、`arch/barrier.h` 加入现有宿主对象 prerequisites。
- [ ] **完成本批验收。** 三个板测试加 `test_xhci_dma` 全通过。aarch64 USB HID direct 应在 QEMU 上通过。检查 aarch64 生产对象的 `rp1_dma_sync` 路径可见 CTR_EL0、`dc cvac`、`dc civac`、`dc ivac` 及 `dsb sy`，按方向审查各分支只走一种 cache op；检查中立 DMA 源无架构条件和内联汇编。宿主不会执行实际 DC 系列指令。保存命令和结果后可提交第一批。

  ```bash
  make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_rp1_xhci test_q8b_xhci_attach test_q8b_xhci_resources test_xhci_dma'
  make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt test-aarch64-usb-hid
  llvm-objdump -d build/aarch64-clang/kernel/arch/aarch64/driver/xhci_dma.o
  make check-test-catalog check-scenarios
  git diff --check
  ```

## 第二批　异常回溯与早期 framebuffer

### 任务 3　公共帧遍历与架构边界

**文件**　新增 `kernel/core/unwind.c`、`kernel/include/core/unwind.h`。修改 `kernel/core/trace.c`、`kernel/include/arch/unwind.h`、`kernel/arch/{x86_64,aarch64}/intr/unwind.c`、`kernel/Makefile`、`hosttests/mk/intr.mk`、`hosttests/cases/test_exception_trace.c`、`config/test-scenarios.json`。

- [ ] **固定遍历行为。** 复用 `test_trace_rejects_bad_fp_and_out_of_text_return_pc` 已有的自身、反向和重叠 FP 用例，补充这些分支也打印尾标记。加首次架构 read 返回 false，断言只打印第 0 帧、读取一次且有尾标记。更新既有 `intr.exception_trace.unit`，写明 PC-only 和用户态来源均零帧读取，fault 与非法 next FP 正常截断。旧实现预期通过，这组测试固定已有行为。
- [ ] **提取共享 walk。** 新接口为 `void unwind_walk(const struct unwind_cursor *cursor, unsigned int depth, bool (*visit)(unsigned int level, uintptr_t display_pc, uintptr_t query_pc))`。depth 包含第 0 帧。walker 从 level 1 开始，负责来源、栈和帧范围、read、query、next 验证。visit 拒绝时停止。`trace_exception` 在 `TRACE_FULL` 时调用，共用现有 `trace_kernel_text_contains()` 过滤的回调打印帧。第 0 帧继续由 `trace_exception` 打印，传入 `cursor.kernel_origin` 控制符号化。不改变故障栈调用约定，walker 使用 `no_stack_protector`。
- [ ] **共享结构检查并接上构建。** `arch/unwind.h` 加 `static inline bool unwind_frame_readable(uintptr_t fp, const struct unwind_frame *out)`，共用既有空指针、指针尺寸对齐与不会超出 `UINTPTR_MAX - sizeof(struct unwind_frame)` 顺序，架构仍负责地址合法性和 fixup。给 `NEUTRAL_KERNEL_C_SOURCES` 加 `core/unwind.c`，在 `hosttests/mk/intr.mk` 用 `TRACE_WALKER_HOST_CFLAGS` 编译、链接 `unwind_production.o` 至 `test_exception_trace.elf`。维护相关头依赖。
- [ ] **执行 trace 验收。** 下列宿主测试及 x86 bp/nmi/read/bad-fp、aarch64 read/bad-fp/task 均应通过，串口证据应保留原头尾、当前/返回地址和架构 fixup 结果。

  ```bash
  make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_exception_trace test_unwind_fixup_x86 test_unwind_x86_stack test_unwind_aarch64'
  make PROFILE=x86_64-clang test-qemu SUITE=intr-x86
  make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt test-aarch64 MODE=exception-trace
  ```

### 任务 4　复用 Pos 初始化与验收第二批

**文件**　修改 `kernel/core/printk.c`、`kernel/include/core/printk.h`、`kernel/arch/x86_64/platform/boot.c`、`kernel/arch/aarch64/boot/main.c`、`hosttests/mk/libc.mk`、`hosttests/cases/test_aarch64_color_printk_abi.c`、`config/test-scenarios.json`。

- [ ] **添加启动几何与 headless 夹具。** 在已链接真实 printk 的 ABI 用例加 `test_printk_boot_fb_init`。以 base=`0x80000000`、size=`0x400000`、宽高 1024×768、PixelsPerScanLine=1056 初始化，断言 `Pos` 物理信息、分辨率、光标原点、`FB_addr == NULL`。再以 NULL 调用，断言几何和地址全清，且可继续调用 `color_printk` 向串口输出。两次调用前均将 `Pos.lock.lock` 设为 0，调用后断言为 1，利用 `test_platform.h` 中可观测的 `spin_init` stub。生产 QEMU 的 no-fb 用例核对无屏启动及日志。
- [ ] **运行 RED。** `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_aarch64_color_printk_abi`，新入口编译或链接前应不存在。
- [ ] **添加并接入 helper。** 声明 `void printk_boot_fb_init(const struct GRAPHICS_INFO *gfx)`，头文件用前置声明，`printk.c` 从共享 bootinfo 读字段。显式初始化锁、原点、地址和尺寸，映射指针先清空。x86 在原位置无条件传 `&bootctx->graphics`，保留原 fb coordinator bootstrap 和 stride 算式。aarch64 用 framebuffer flag 选择 handoff graphics 或 NULL，保留映射成功才 bootstrap/publish、串口以及 logo 顺序。更新 printk 宿主对象的 bootinfo 头依赖及该用例的现有 scenario 证据。
- [ ] **跑验收并提交第二批。** 宿主输出预期 0 失败，x86 gfx 通过，aarch64 boot-logo 的 fb-visible、logo、no-fb 都通过。已知基线失败需用同配置的改动前版本核验，验收记录保留实际结果。

  ```bash
  make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_color_printk_abi test_fb_state test_fb_writers'
  make PROFILE=x86_64-clang test-qemu SUITE=gfx
  make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt test-aarch64-boot-logo
  make check-test-catalog check-scenarios
  git diff --check
  ```
