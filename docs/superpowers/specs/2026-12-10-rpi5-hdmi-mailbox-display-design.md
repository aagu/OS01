# Raspberry Pi 5 板载 HDMI（VideoCore Mailbox 方案 A）显示后端设计方案

**状态**：已批准（v1.2；第 3 轮评审 `APPROVE`）
**日期**：2026-12-10
**适用架构与目标仓库**：AArch64（`AARCH64_PLATFORM=rpi5`，OS01 内核）；显示后端抽象与 VideoCore Property 帧缓冲核心保持架构中立，x86_64 与宿主测试承担编译覆盖与逻辑回归
**关联文档**：[aarch64 树莓派 5 bring-up handoff](../../aarch64-rpi5-bringup-handoff-2026-11-25.md) · [Display Ownership 计划](../plans/2026-10-07-display-ownership.md) · [RPi 5 RP1 有线网卡设计方案](2026-12-09-rpi5-rp1-macb-nic-design.md) · [测试规范](../../testing/testing-policy.md)

## 1. 目标、非目标与设计原则

### 1.1 目标

1. **在 Raspberry Pi 5 物理硬件上实现与 BGA 同等的运行时分辨率控制能力**：接入 OS01 现有 `/dev/fb0` 控制面（`FBIOGET_MODES`、`FBIOSET_MODE`、`FBIOGET_CURR_MODE`、`FBIOGET_STATE`），使 `user/setres`、`user/terminal`、`user/doom_testctl` 与显示所有权/输入租约机制在 RPi 5 真机上完整闭环，不再因缺少显示后端而返回 `-ENODEV`。
2. **闭合 AArch64 帧缓冲写入租约与高半区 SMP TLB 失效前置缺口**：
   - 在 AArch64 上开启 `OS01_HAS_FB_WRITER_LEASE=1`，并使 `arch_fb_write_begin/end` 与 `color_printk` 统一走 `fb_writer_begin/end` 租约与 `snap->state.info.stride`，消除切分辨率与重映射期间的并发 UAF/Data Abort 与行步幅错位。
   - 修正 `kernel/arch/aarch64/memory/page_table.c` 高半区 `TTBR1_EL1` TLB 失效指令为带 44 位 `VA[55:12]` 掩码的 Inner Shareable 广播 `tlbi vaae1is`，满足四核 SMP 下的 ARMv8 Break-Before-Make（BBM）要求。
3. **解耦 `fb_state.c` 与 BGA 的硬编码绑定**：抽离架构中立的 `struct fb_backend_ops` 后端契约，统一承接 x86_64 PCI BGA、AArch64 `bochs-display` 与 RPi 5 VideoCore Mailbox 后端；同时扩展 `fb_state.c` 支持运行时 `stride != width * 4` 及显存物理基址/虚拟映射区间变更（含回滚路径的新 PA 提交）。
4. **严格分层、宿主机可测**：
   - 将 VideoCore Property Tag 编解码、模式过滤、事务切换与回读校验/回滚状态机收拢到架构中立的 `kernel/driver/vc_mbox_fb.c`，可在 `hosttests` 中脱离硬件完整单测。
   - 将 BCM2712 DTB 解析、Mailbox MMIO 早期映射、非一致 DMA D-cache 维护与 AArch64 帧缓冲双槽位（Ping-Pong）纯 4 KiB 安全重映射收拢在 `kernel/arch/aarch64/`。
5. **无设备静默跳过、失败安全回滚**：在 QEMU `virt`、Dragon Q8B 等无 `brcm,bcm2835-mbox` 节点的平台上零副作用跳过；在 RPi 5 上若固件回落 16bpp、拒绝分配或读回不匹配，严格执行回滚或 fail-closed，绝不破坏已运行的 UEFI GOP 帧缓冲。

### 1.2 非目标（本轮明确不做）

- **不实现原生 BCM2712 KMS 硬件直驱**（HVS6 DLIST、PixelValve0/1、BCM2712 HDMI0/1 + PHY、BCM2712 IOMMU、BSC I2C/EDID 物理时序重协商）。本方案属于「方案 A（VideoCore Mailbox 固件托管帧缓冲）」，HDMI 物理链路与刷新率上限由开机固件与 TF 卡 `config.txt` 决定。
- **不支持 16bpp/24bpp 像素格式**：OS01 显示栈统一使用 32bpp `FB_FORMAT_RGB32`（XRGB8888）；若固件未能提供 32bpp（例如 `config.txt` 未设 `framebuffer_depth=32`），后端必须 fail-closed 拒绝绑定或回滚，保留原有 GOP 状态。
- **不改变 `struct fb_info` / `struct fb_state` / `struct fb_modes_req` / `struct fb_set_mode_req` UAPI ABI**（见 `kernel/include/uapi/fb.h` 的 `_Static_assert` 契约）。
- **不修改 AArch64 `MAIR_EL1` 或支持 `raw_mmap` 之后的动态切分辨率**：沿用既有 `g_raw_mmap_seen` 粘滞规则（已有原始 `mmap` 时 `FBIOSET_MODE` 返回 `-EBUSY`）。
- **不支持多显示器（HDMI0 + HDMI1 同时输出）或运行时热插拔（HPD）重协商**。

### 1.3 设计原则

- **零伪造状态与显式硬件回读**：每次 Mailbox 切换后必须校验固件响应码（`0x80000000`）、各 Tag 响应标志位、实际 `width`、`height`、`depth == 32`、`pitch >= width * 4`、帧缓冲物理地址（4 KiB 对齐、落在有效低端物理内存且不与内核镜像重叠）与分配字节数 `size >= pitch * height`。
- **先建新映射、再提交、后撤旧映射（纯 4 KiB Ping-Pong VA）**：切模式导致显存物理地址或尺寸变化时，严禁先解映射旧 VA 再映射新 VA；两个 VA 槽位统一使用 4 KiB 页粒度，彻底消除 `aarch64_pt_unmap_4k` 不回收空 L3 表与 `aarch64_pt_map_2m_block` 之间的 `AARCH64_PT_EEXIST` 冲突。
- **严格遵守内核既有锁序与栈帧约束**：全局锁序为 **`display_mutex → Pos.lock → display_state_lock`**（与 `fb_state.c:406-407, 483-484`、`console.c:153`、`printk.c:494` 完全一致）。Mailbox 轮询与页表操作仅在持有 `display_mutex`（且未持有 `Pos.lock` / `display_state_lock`）时执行；`filter_modes()` 在 `display_state_lock` 内调用，必须为无锁、不可休眠的纯计算函数。严格遵守 `-Wframe-larger-than=512`，栈上组装缓冲不超过 40 个 `uint32_t`（160 B），DMA 传输使用预分配的独占 4 KiB 页。
- **日志合规**：所有运行日志使用 `log_info` / `log_warn` / `log_err`，不使用 `serial_printk` / `color_printk`。

## 2. 现状与约束（源码与硬件核实）

### 2.1 OS01 `master`（`9e46592`）显示子系统与前置缺口

1. **AArch64 帧缓冲写入租约缺口（前置必修复）**：
   - `kernel/include/arch/features.h:121-129` 中 `OS01_HAS_FB_WRITER_LEASE` 在 AArch64 上默认为 `0`，导致 `kernel/core/printk.c:52, 70-81, 388-476` 跳过 `fb_writer_begin/end` 并硬编码 `stride = width * 4u`；同时 `kernel/driver/arch_fb_write.c:33-55` 的弱实现也直接读写 `Pos.FB_addr`。
   - 若不修复，多核并发 `color_printk` 会在 `fb_transition_begin()` 排空窗口及 `aarch64_fb_remap_commit()` 解除旧 VA 后继续访问旧 `Pos.FB_addr` 触发 Data Abort/UAF，且在 `pitch > width * 4` 时控制台错行。
   - 修复方案：在 `kernel/include/arch/features.h` 将 AArch64 的 `OS01_HAS_FB_WRITER_LEASE` 设为 `1`，并将 `arch_fb_write_begin/end` 统一改为走 `fb_writer_begin/end`（与 `kernel/arch/x86_64/platform/fb_write.c` 保持一致；`fb_state.c:37` 的 `display_state_lock = SPINLOCK_INIT` 已保证 headless 启动安全返回 `-EAGAIN`）。
2. **AArch64 高半区 `TTBR1_EL1` TLB 失效缺口（前置必修复）**：
   - `kernel/arch/aarch64/memory/page_table.c:289-295` 的 `tlb_invalidate_local(va)` 对高半区 `va >= AARCH64_PT_VA_LIMIT_LO` 仅发出本地 `tlbi vae1, %0`（无 `is` 跨核广播，且未屏蔽 `[63:44]` 高位）。
   - 修复方案：改为与低半区对称的 Inner Shareable 广播序列，保留 `VA[55:12]`（对 `TTBR1_EL1` 地址包含 `VA[55:48]=0xff`）并屏蔽 RES0 高位：
     ```c
     "dsb ishst\n\t"
     "tlbi vaae1is, %0\n\t"
     "dsb ish\n\t"
     "isb"
     :: "r"((va >> AARCH64_PT_L3_SHIFT) & UINT64_C(0x00000fffffffffff))
     ```
3. **`fb_state.c` 与 BGA 的耦合点**（`kernel/driver/fb_state.c`、`kernel/include/driver/fb_state.h`）：
   - 第 99–120 行：`g_bga_caps`、`g_bga_modes[]` 与 weak 默认符号 `bga_filter_modes()`、`bga_apply_mode()` 直接写死在 `fb_state.c`。
   - 第 177–210 行：`fb_install_backend()` 仅接受 `bga_caps_t`，且未检查 `g_backend_ready` 重复注册；缺少 `fb_has_backend()` 查询接口。
   - 第 624–630 行：`fb_set_mode()` 用 `limit = min(g_vram_capacity, g_fb_mapped_size)` 做容量检查；支持动态重映射的后端应以 `g_vram_capacity` 为上限。
   - 第 653–685 行：`fb_set_mode()` 假设 `stride == req->width * 4`、旧缓冲大小为 `old_width * old_height * 4`、切换与回滚后 `Pos.FB_addr` 与 `Pos.Phy_addr` 均不变。需统一改为按 `stride * height` 清屏，并在成功与回滚两分支均支持更新 `phys_addr/mapped_addr/mapped_size/stride`。
4. **AArch64 页表与启动期 VMM Gate 约束**：
   - `AARCH64_FB_VIRT_BASE`（`0xffff900000000000ULL`，L0=288）与 `ARCH_PAGE_OFFSET`（L0=0..1）隔离，双 64 MiB 槽位落于 L0=288, L1=0, L2[0..63]。
   - `kernel/arch/aarch64/memory/page_table.c:609-610` 中 `aarch64_pt_unmap_4k()` 不回收 L2 中的 L3 TABLE 描述符，若与 `aarch64_pt_map_2m_block()` 混用将触发 `AARCH64_PT_EEXIST`；因此帧缓冲双槽位统一使用 4 KiB 映射（1920×1080×4 = 8 MiB 仅需 4 个 L3 页共 16 KiB；64 MiB 上限仅需 32 个 L3 页共 128 KiB），并将 `len` 向上对齐至 `PAGE_4K_SIZE`。
   - **VMM Gate 硬约束**（`kernel/arch/aarch64/boot/main.c:793`、`kernel/core/main.c:185`、`kernel/arch/aarch64/memory/vmm_gate.c:200-210`）：`arch_boot_percpu()` 进入 `smp_starting=1`，直到 `arch_boot_runtime()` 发布 `ipi_ready` 才放行；在此期间的 `SUBSYS_PHASE_STORAGE` 内**严禁调用任何 `aarch64_pt_*` / `aarch64_fb_remap_*`**。Mailbox MMIO 早映射（`aarch64_boot_mmio_map()`）必须在 `arch_boot_controllers()`（`smp_starting == 0`）内完成；`rpi5_fb_init()` 在 `SUBSYS_PHASE_STORAGE` 内仅做只读 Mailbox 查询并绑定既有 GOP Slot 0，绝不修改页表。运行期 `FBIOSET_MODE` 仅在 SMP 启动完成、VMM Gate 放行后的用户态阶段发生。

### 2.2 Raspberry Pi 5（BCM2712）VideoCore Mailbox 硬件与固件事实核实

1. **设备树节点**（`bcm2712-rpi-5-b.dtb`）：
   - `/soc/mailbox@7c013880`，`compatible = "brcm,bcm2835-mbox"`；经 `/soc` `ranges` 翻译至 CPU 物理地址 `0x10_7c01_3880`（span `>= 0x40`），由 `aarch64_boot_mmio_map()` 幂等映射到 `ARCH_PAGE_OFFSET + 0x10_7c00_0000`。
   - QEMU `virt` 与 Dragon Q8B 的 DTB 不含此节点。
2. **Mailbox 寄存器布局**（相对 `0x10_7c01_3880`）：
   - `MBOX0_READ`（`+0x00`）、`MBOX0_STATUS`（`+0x18`，bit 30 = `MBOX_EMPTY`）
   - `MBOX1_WRITE`（`+0x20`）、`MBOX1_STATUS`（`+0x38`，bit 31 = `MBOX_FULL`）
   - Property Tags 通道：`MBOX_CH_PROP = 8`。
3. **DMA 物理地址窗口与非一致缓存维护**：
   - 使用 `alloc_4k_page_in_range(0x100000ULL, 0x3F000000ULL)`（`kernel/memory/pmm.c:667-726`）分配 1 页独占 4 KiB 缓冲，保证 16 字节对齐且 `< 1 GiB`。
   - Bus 地址转换：请求地址为 `(uint32_t)(dma_pa | 0xC0000000ULL)`；固件返回帧缓冲地址转为 ARM PA `new_pa = (uint64_t)(alloc_bus & 0x3FFFFFFFU)`（与手头 RPi 5 实测日志 `FB0 ... base 0x3f400000` 一致）。
   - D-cache 维护：按 `CTR_EL0.DminLine` 向上对齐至缓存行整数倍，发送前执行 `dc civac` + `dsb sy`，收响应后执行 `dc ivac` + `dsb sy`。因该 4 KiB 页由 `bcm2835_mbox` 独占，不会误清相邻数据。
4. **`config.txt` 前置要求**（方案 A 固件边界）：
   - `framebuffer_depth=32`（必需；避免 RPi 5 固件回落 16bpp）
   - `framebuffer_ignore_alpha=1`（推荐；防止 X 通道 0x00 导致黑屏）
   - `disable_overscan=1`（推荐；消除默认黑边）
   - `hdmi_force_hotplug=1`（可选；无显示器冷启动保留输出时使用）

## 3. 总体架构与模块边界

### 3.1 分层结构

```
                  ┌──────────────────────────────────────────────────┐
                  │         /dev/fb0 与显示协调层 (架构中立)           │
                  │  kernel/driver/fb.c  ·  kernel/driver/fb_state.c │
                  │  • FBIOGET_MODES / FBIOSET_MODE / 租约排空 / 世代 │
                  │  • 通用后端契约: struct fb_backend_ops (新增)      │
                  └──────────────┬─────────────────────┬─────────────┘
                                 │                     │
             ┌───────────────────▼──────┐   ┌──────────▼──────────────────────┐
             │ kernel/driver/bga.c      │   │ kernel/driver/vc_mbox_fb.c (新增)│
             │ (x86_64 & aarch64 BGA)   │   │ • Property Tag 打包/解包与校验   │
             │ 适配 fb_backend_ops      │   │ • 候选模式过滤 (无锁纯计算)      │
             └──────────────────────────┘   │ • 事务切换 / 读回校验 / 回滚     │
                                            └──────────┬──────────────────────┘
                                                       │ struct vc_mbox_transport_ops
                                                       │ struct vc_fb_remap_ops
                                            ┌──────────▼──────────────────────┐
                                            │ kernel/arch/aarch64/driver/     │
                                            │ • bcm2835_mbox.c (新增)         │
                                            │   MMIO 轮询 + D-cache + 互斥锁   │
                                            │ • rpi5_fb.c (新增)              │
                                            │   早映射 + SUBSYS_INITCALL 接管  │
                                            └────┬──────────────────────┬─────┘
                                                 │                      │
                                ┌────────────────▼──────┐   ┌───────────▼──────────────┐
                                │ dtb_parse.c (扩展)     │   │ printk_fb.c & page_table │
                                │ 解析 brcm,bcm2835-mbox │   │ 纯 4 KiB Ping-Pong 槽位   │
                                │ (复用 enabled() 校验)  │   │ + 高半区 tlbi vaae1is     │
                                └───────────────────────┘   └──────────────────────────┘
```

### 3.2 模块清单与职责边界

| 文件 | 属性 | 职责 |
|---|---|---|
| `kernel/include/arch/features.h`、`kernel/driver/arch_fb_write.c` | 修改（前置） | AArch64 开启 `OS01_HAS_FB_WRITER_LEASE=1`，统一 `arch_fb_write_begin/end` 走 `fb_writer_begin/end` 租约与 `stride` |
| `kernel/arch/aarch64/memory/page_table.c` | 修改（前置） | 修复 `tlb_invalidate_local()` 高半区分支为 `dsb ishst; tlbi vaae1is; dsb ish; isb`（44 位 `VA[55:12]` 掩码） |
| `kernel/include/driver/fb_backend.h` | 新增（架构中立） | 定义 `struct fb_backend_caps`、`struct fb_mode_result`、`enum fb_backend_result`、`struct fb_backend_ops` |
| `kernel/include/driver/fb_state.h` & `kernel/driver/fb_state.c` | 修改（架构中立） | 新增 `fb_install_backend_ops()`、`fb_has_backend()`；保留 `fb_install_backend()` 兼容薄层；支持动态 `stride`/`phys_addr`/`mapped_addr`/`mapped_size` 提交与回滚提交；按 `stride * height` 清屏 |
| `kernel/driver/bga.c` | 修改（架构中立） | 提供 `g_bga_backend_ops` 适配 `fb_backend_ops`，保持既有 BGA 符号与宿主测试兼容 |
| `kernel/include/driver/vc_mbox_fb.h` & `kernel/driver/vc_mbox_fb.c` | 新增（架构中立） | VideoCore Property Tag 协议编解码、能力探测、无锁候选过滤、原子切换与回滚状态机；支持纯宿主测试 |
| `kernel/include/arch/aarch64/dtb.h`、`kernel/arch/aarch64/platform/dtb_parse.c` & `dtb.c` | 修改（AArch64） | 扩展 `mbox_base` / `mbox_size` 及 `dtb_mbox_base()` / `dtb_mbox_size()`，复用 `enabled()` 解析 `"brcm,bcm2835-mbox"` |
| `kernel/include/arch/aarch64/bcm2835_mbox.h` & `kernel/arch/aarch64/driver/bcm2835_mbox.c` | 新增（AArch64） | BCM2712 Mailbox 早映射（`aarch64_boot_mmio_map`）、4 KiB 低地址独占 DMA 页、D-cache 维护、互斥锁与 500 ms 超时轮询 |
| `kernel/include/arch/aarch64/fb_remap.h` & `kernel/arch/aarch64/runtime/printk_fb.c` | 修改（AArch64） | 统一 4 KiB 页映射与 4 KiB 长度对齐，提供 Ping-Pong 双槽位 `aarch64_fb_remap_prepare()` / `commit()` / `abort()` |
| `kernel/include/arch/aarch64/rpi5_fb.h` & `kernel/arch/aarch64/driver/rpi5_fb.c` | 新增（AArch64） | `aarch64_rpi5_fb_prepare(bootctx)` 早映射；`SUBSYS_INITCALL` + `register_subsys_deps(..., "device-boot", SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL)` 探测并注册后端 |
| `kernel/arch/aarch64/boot/main.c` | 修改（AArch64） | 在 `arch_boot_controllers()` 中调用 `(void)aarch64_rpi5_fb_prepare(bootctx)` |
| `kernel/Makefile` | 修改 | 将 `driver/vc_mbox_fb.c` 加入 `NEUTRAL_KERNEL_C_SOURCES` |
| `hosttests/cases/test_vc_mbox_fb.c` & `hosttests/cases/test_fb_backend_remap.c` | 新增（宿主测试） | 覆盖 Property Tag 编解码、16bpp 拒绝、PA/stride 变更、正常与回滚重映射提交、双故障熔断、DTB mailbox 解析 |

## 4. 详细设计

### 4.1 架构中立 `fb_backend_ops` 契约与 `fb_state.c` 演进

在 `kernel/include/driver/fb_backend.h` 中定义：

```c
#define FB_BACKEND_FLAG_DYNAMIC_REMAP (1U << 0) /* 切换或回滚可能改变 PA/VA/mapped_size */

typedef struct fb_backend_caps {
    uint64_t vram_bytes;
    uint32_t max_width;
    uint32_t max_height;
    uint32_t max_bpp;
    uint32_t flags;
} fb_backend_caps_t;

enum fb_backend_result {
    FB_BACKEND_APPLIED = 0,
    FB_BACKEND_ROLLED_BACK,
    FB_BACKEND_FAILED
};

struct fb_mode_result {
    struct fb_info info;   /* 硬件实际生效的 width/height/stride/bpp/format */
    uint64_t phys_addr;    /* 0 表示保持原物理基址不变 */
    uint32_t *mapped_addr; /* NULL 表示保持原虚拟基址不变 */
    uint64_t mapped_size;  /* 0 表示保持原映射长度不变 */
};

struct fb_backend_ops {
    const char *name;
    /* 在 display_state_lock 内调用：必须无锁、不可休眠、无 I/O */
    uint32_t (*filter_modes)(void *ctx, const fb_backend_caps_t *caps,
                             uint64_t mapped_size,
                             struct fb_info out[FB_MAX_MODES]);
    /* 在 display_mutex 内、排空所有写入租约后调用（不持有 spinlock） */
    enum fb_backend_result (*apply_mode)(void *ctx,
                                         const struct fb_info *target,
                                         struct fb_mode_result *out);
    /* 可选：在 fb_set_mode() 提交或放弃本次 res 之后调用；committed=true 表示
     * 已提交 res（后端晋升待提交状态并按需释放旧 VA 槽位），false 表示放弃本次 res
     * （后端丢弃待提交状态并按需撤销未提交的备选 VA 槽位） */
    void (*post_commit)(void *ctx, bool committed);
};
```

**`fb_state.h` / `fb_state.c` 关键接口与状态转换**：
1. **新增接口**：
   - `int fb_install_backend_ops(const struct fb_backend_ops *ops, void *ctx, const fb_backend_caps_t *caps, uint32_t *addr, uint64_t mapped_size);`
     - 若 `g_backend_ready` 已为 `true`，返回 `-EBUSY`（先到先得）。
     - 既有 `fb_install_backend(const struct bga_caps *caps, ...)` 作为薄包装转发至 `fb_install_backend_ops(&g_bga_backend_ops, NULL, ...)`，100% 兼容现有 BGA 与 `hosttests`。
   - `bool fb_has_backend(void);`：在 `display_state_lock` 下读取 `g_backend_ready`。
2. **`fb_commit_layout_locked()` 扩展**：
   - 严格维持既有锁序：**先取 `Pos.lock`，再取 `display_state_lock`**。
   - 接受可选的 `(const struct fb_info *info, uint64_t new_phys, uint32_t *new_va, uint64_t new_mapped_size, bool redraw_invalidated)`：
     - 当 `new_va != NULL && new_mapped_size > 0` 时，原子同步更新 `g_fb_mapped_addr = new_va`、`g_fb_mapped_size = new_mapped_size`、`Pos.FB_addr = new_va`、`Pos.FB_length = new_mapped_size`。
     - 当 `new_phys != 0` 时，同步更新 `g_fb_phys = new_phys`、`Pos.Phy_addr = (uint32_t *)(uintptr_t)new_phys`。
     - 当 `info != NULL` 时，更新 `g_fb_state.info = *info`、`Pos.XResolution`、`Pos.YResolution`。
     - 递增 `g_fb_state.generation++`，撤销旧 `input_lease`，并调用 `console_notify_resize_locked()`。
3. **`fb_set_mode()` 统一提交逻辑（消除回滚 UAF）**：
   - **容量检查**：无 `FB_BACKEND_FLAG_DYNAMIC_REMAP` 时取 `min(g_vram_capacity, g_fb_mapped_size)`；有该标志时检查 `target_size <= g_vram_capacity`。
   - **旧缓冲尺寸**：按 `old_stride = g_fb_state.info.stride ? g_fb_state.info.stride : g_fb_state.info.width * 4` 计算 `old_active_size = (uint64_t)old_stride * g_fb_state.info.height`。
   - **成功分支（`FB_BACKEND_APPLIED`）**：
     - 校验 `res.info.bpp == 32`、`res.info.stride >= res.info.width * 4` 且 `(uint64_t)res.info.stride * res.info.height <= eff_mapped_size`；非法则调用 `post_commit(ctx, false)` + `fb_mark_failed()` 返回 `-EIO`。
     - 向 `eff_va` 清屏 `(uint64_t)res.info.stride * res.info.height` 字节。
     - 调用 `fb_commit_layout_locked(&res.info, res.phys_addr, res.mapped_addr, res.mapped_size, false)`。
     - 固定调用 `post_commit(ctx, true)`（由后端晋升 `s_pending → s_cur`，并仅在内部标记 `s_pending_remap == true` 时解映射旧槽位），随后 `fb_transition_end()` 返回 `0`。
   - **回滚分支（`FB_BACKEND_ROLLED_BACK`）**：
     - 若后端回滚后拿到了新的 PA/VA（`res.mapped_addr != NULL`）：校验 `res.info` 与 `res.mapped_size` 合法性（非法则 `post_commit(ctx, false)` + `fb_mark_failed()`）；对 `res.mapped_addr` 清屏 `(uint64_t)res.info.stride * res.info.height` 字节；调用 `fb_commit_layout_locked(&res.info, res.phys_addr, res.mapped_addr, res.mapped_size, true)` 更新到回滚后的新映射；再调用 `post_commit(ctx, true)` 释放旧槽位，最后 `fb_transition_end()` 返回 `-EIO`。
     - 若后端回滚后仍停留在原 PA/VA（`res.mapped_addr == NULL`）：调用 `post_commit(ctx, false)` 清理未提交的新槽位；对旧 `g_fb_mapped_addr` 清屏 `old_active_size` 字节（不超过 `g_fb_mapped_size`）；调用 `fb_commit_layout_locked(NULL, 0, NULL, 0, true)`；`fb_transition_end()` 返回 `-EIO`。
   - **熔断分支（`FB_BACKEND_FAILED`）**：
     - 调用 `post_commit(ctx, false)` + `fb_mark_failed()` 返回 `-EIO`。

### 4.2 BCM2712 DTB 解析与 Mailbox 传输层（AArch64）

1. **DTB 解析**（`kernel/arch/aarch64/platform/dtb_parse.c`）：
   - 在任意深度匹配 `contains(b, n->compatible, "brcm,bcm2835-mbox") && enabled(b, n)`（复用现有 `enabled()`，同时接受 `"okay"`、`"ok"` 与缺省 `status`）。
   - 沿用现有逐级 `ranges` 翻译路径提取第一个 `reg` 的 `(base, size)`；若 `s->info->mbox_base == 0 && base != 0 && size >= 0x40U`，写入 `mbox_base` / `mbox_size`；节点畸形、禁用或重复均静默忽略，不导致 `aarch64_dtb_parse()` 失败。
2. **早期 MMIO 映射与传输实现**（`kernel/arch/aarch64/driver/bcm2835_mbox.c`）：
   - `aarch64_bcm2835_mbox_prepare(const struct boot_context *ctx)` 仅在 `arch_boot_controllers()`（`smp_starting == 0`）中调用：
     - `dtb_mbox_base() == 0` 时静默返回 `0`。
     - 调用 `aarch64_boot_mmio_map()` 映射 `[mbox_base, mbox_base + mbox_size)`，得到运行期高半区 MMIO 指针 `s_mbox_va`。
     - 调用 `alloc_4k_page_in_range(0x100000ULL, 0x3F000000ULL)` 分配 1 页独占 DMA 缓冲（`s_dma_pa`, `s_dma_va = Phy_To_Virt(s_dma_pa)`），校验 `s_dma_pa != 0 && (s_dma_pa & 0xFULL) == 0 && s_dma_pa + 4096ULL <= 0x40000000ULL`。
     - 调用 `mutex_init(&s_mbox_lock)`。
   - `bcm2835_mbox_property_call(uint32_t *words, uint32_t word_count)`：
     - 校验 `s_mbox_ready` 且 `word_count >= 4 && word_count <= 40`（`<= 160 B`，兼顾 `-Wframe-larger-than=512`）。
     - 锁保护：仅当 `arch_current_task() != NULL` 时执行 `mutex_lock(&s_mbox_lock)` / `mutex_unlock(&s_mbox_lock)`，防止早期启动或单线程探针阶段解引用空 `current`（`kernel/sync/mutex.c:16-17`）。
     - 拷贝 `words[0..word_count-1]` 到 `s_dma_va`，写入 `buf[0] = word_count * 4`、`buf[1] = 0`，校验尾字 `buf[word_count - 1] == 0`。
     - 计算按 `CTR_EL0.DminLine` 向上对齐的 `sync_bytes`，执行 `dc civac` + `dsb sy`。
     - 排空读队列残留（最多读 64 次直到 `MBOX0_STATUS & MBOX_EMPTY`）。
     - 轮询 `!(MBOX1_STATUS & MBOX_FULL)`（超时 500 ms，基于 `arch_clocksource_read_ns()`），写入 `req_val = ((uint32_t)(s_dma_pa | 0xC0000000ULL) & ~0xFU) | MBOX_CH_PROP`。
     - 轮询 `!(MBOX0_STATUS & MBOX_EMPTY)`（超时 500 ms）：读取 `resp = MBOX0_READ`；非 Channel 8 丢弃；匹配 Channel 8 且 `(resp & 0x3FFFFFF0U) == (uint32_t)(s_dma_pa & 0x3FFFFFF0U)` 时退出循环。
     - 执行 `dc ivac`（长度 `sync_bytes`）+ `dsb sy`，拷回 `words[]`，校验 `words[1] == 0x80000000U`。

### 4.3 架构中立 VideoCore Property 帧缓冲核心（`kernel/driver/vc_mbox_fb.c`）

1. **Property Tag 布局契约**（每个 Tag 头部 3 个 `uint32_t`：`[tag_id, value_buf_size, req_code_len]`，其后紧跟 `value_buf_size / 4` 个值字）：

| Tag 名称 | `tag_id` | `value_buf_size` (B) | `req_len` (B) | 请求值字 | 响应值字 |
|---|---|---|---|---|---|
| `GET_PHYSICAL_WH` | `0x00040003` | `8` | `0` | `0, 0` | `width, height` |
| `SET_PHYSICAL_WH` | `0x00048003` | `8` | `8` | `w, h` | `actual_w, actual_h` |
| `SET_VIRTUAL_WH` | `0x00048004` | `8` | `8` | `w, h` | `actual_vw, actual_vh` |
| `SET_VIRTUAL_OFFSET` | `0x00048009` | `8` | `8` | `0, 0` | `x_off, y_off` |
| `GET_DEPTH` / `SET_DEPTH` | `0x00040005` / `0x00048005` | `4` | `0` / `4` | `0` / `32` | `depth` |
| `GET_PIXEL_ORDER` / `SET_PIXEL_ORDER` | `0x00040006` / `0x00048006` | `4` | `0` / `4` | `0` / `0 (BGR)` | `order` |
| `SET_ALPHA_MODE` | `0x00048007` | `4` | `4` | `2 (ignored)` | `alpha_mode` |
| `ALLOCATE_BUFFER` | `0x00040001` | `8` | `4` | `4096, 0` | `base_bus, alloc_size` |
| `GET_PITCH` | `0x00040008` | `4` | `0` | `0` | `pitch` |

   单次原子切换请求共含上述 8 个设置/分配/查询 Tag（4 个 2-word 值 Tag 各占 5 字 + 4 个 1-word 值 Tag 各占 4 字 = 36 字），总长 `2 (头) + 36 (Tag) + 1 (尾 0) = 39` 个 `uint32_t`（**156 字节**），完全满足 `word_count <= 40` 与 `-Wframe-larger-than=512`。

2. **初始化探测（`vc_mbox_fb_probe()`）**：
   - 先检查 `fb_has_backend()`（已有后端则跳过）与 `fb_snapshot_read(&snap)`（无有效 GOP 则跳过）。
   - 发送只读查询（`GET_PHYSICAL_WH`、`GET_DEPTH`、`GET_PITCH`、`GET_PIXEL_ORDER`）。
   - 严格校验 `depth == 32`；否则打印 `log_warn("[rpi5-fb] firmware depth=%u != 32; set framebuffer_depth=32 in config.txt\n", depth)` 并返回 `-ENODEV`。
   - 记录开机物理上限 `max_width = phys_w`、`max_height = phys_h`、`vram_bytes = 64 MiB`（`0x4000000ULL`）、`flags = FB_BACKEND_FLAG_DYNAMIC_REMAP`，并保存初始有效状态 `s_cur`（取自当前 GOP `snap` 与实测 `pitch`、`Pos.Phy_addr`）。
   - **绝不调用 `remap_ops`**（遵守 VMM Gate 硬约束），直接 `fb_transition_begin(true)` + `fb_install_backend_ops()` 接管既有 GOP Slot 0。
3. **无锁候选过滤（`vc_mbox_fb_filter_modes()`）**：
   - 纯内存计算（无锁、无 Mailbox 调用）：在标准 32bpp 候选表（`640x480`..`1920x1080`）基础上，若开机原生分辨率 `(caps->max_width, caps->max_height)` 不在表中且 `max_w * 4 * max_h <= caps->vram_bytes`，自动将其加入结果，确保随时可切回原生分辨率。
4. **原子模式切换与安全回滚（`vc_mbox_fb_apply_mode()`）**：
   - 构造 39 字原子请求调用 `transport->property_call()`。
   - **完整回读与地址安全校验**：
     - 顶层 `words[1] == 0x80000000U`，每个关键 Tag 的 `resp_code_len` bit 31 为 1。
     - `actual_w == target->width`、`actual_h == target->height`、`actual_depth == 32`。
     - `actual_pitch >= target->width * 4` 且 `(actual_pitch & 3U) == 0`。
     - `alloc_bus != 0`、`new_pa = (uint64_t)(alloc_bus & 0x3FFFFFFFU)`、`new_pa != 0`、`(new_pa & 0xFFFULL) == 0`、`alloc_size >= (uint64_t)actual_pitch * actual_h`、`alloc_size <= AARCH64_FB_SLOT_SIZE`、`new_pa + alloc_size <= 0x40000000ULL`；若平台提供 `validate_fb_pa(ctx, new_pa, alloc_size)`（检查不与内核物理镜像重叠），必须返回 `true`。
   - **重映射准备（绝不在 `apply_mode` 内调用 `commit`）**：
     - 若 `new_pa == s_cur.phys_addr && alloc_size <= s_cur.mapped_size`，保持原映射（`out->mapped_addr = NULL`，`s_pending_remap = false`）。
     - 否则调用 `remap_ops->prepare(remap_ctx, new_pa, alloc_size, &new_va, &new_mapped_size)` 映射至空闲槽位，写入 `out->phys_addr = new_pa`、`out->mapped_addr = new_va`、`out->mapped_size = new_mapped_size`，置 `s_pending_remap = true`。
     - 无论是否发生重映射，均暂存 `s_pending`；在 `post_commit(ctx, true)` 时统一将 `s_pending` 晋升为 `s_cur` 并仅在 `s_pending_remap == true` 时调用 `remap_ops->commit()`；在 `post_commit(ctx, false)` 时丢弃 `s_pending` 并在 `s_pending_remap == true` 时调用 `remap_ops->abort()`，最后均清零 `s_pending_remap`。返回 `FB_BACKEND_APPLIED`。
   - **失败回滚**：
     - 若上述任意步骤失败，先 `remap_ops->abort()` 清理可能已映射的目标备选槽位（清零 `s_pending_remap`），再用 `s_cur` 的 `(width, height)` 重新发起一次 39 字原子请求尝试恢复旧模式并做完整回读校验：
       - 若恢复校验通过：
         - 若恢复后的 `rb_pa == s_cur.phys_addr && rb_size <= s_cur.mapped_size`：置 `out->mapped_addr = NULL`，返回 `FB_BACKEND_ROLLED_BACK`。
         - 若恢复后的 `rb_pa` 或 `rb_size` 发生变化：调用 `remap_ops->prepare(remap_ctx, rb_pa, rb_size, &rb_va, &rb_mapped_size)` 映射至空闲槽位，填写 `out->info` / `out->phys_addr` / `out->mapped_addr` / `out->mapped_size`，暂存 `s_pending` 并置 `s_pending_remap = true`，返回 `FB_BACKEND_ROLLED_BACK`（由 `fb_set_mode()` 统一提交布局并调用 `post_commit(ctx, true)` 晋升 `s_cur` 且释放旧槽位）。若连恢复重映射也失败，则 `remap_ops->abort()` 并返回 `FB_BACKEND_FAILED`。
       - 若恢复请求或读回校验失败：返回 `FB_BACKEND_FAILED`。

### 4.4 AArch64 纯 4 KiB Ping-Pong 双槽位帧缓冲重映射（`kernel/arch/aarch64/runtime/printk_fb.c`）

```
AARCH64_FB_VIRT_BASE (0xffff900000000000)   [L0=288, L1=0, L2[0..63]]
├── Slot 0: [0xffff900000000000, 0xffff900004000000)   64 MiB (开机 GOP 初始映射在此)
└── Slot 1: [0xffff900004000000, 0xffff900008000000)   64 MiB (PA/长度变更时映射至此)
```

1. **统一 4 KiB 粒度与长度对齐**：
   - `frame_buffer_init()` 与 `aarch64_fb_remap_prepare()` 统一将 `len` 按 `PAGE_4K_SIZE` 向上对齐，并统一调用 `aarch64_pt_map_4k_ext(root, cur_va, cur_pa, AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE, 0)` 逐页映射，彻底避免 2 MiB ↔ 4 KiB 粒度切换引发的 `AARCH64_PT_EEXIST`。
   - 静态记录 `s_active_slot`（`0` 或 `1`）及 `s_slots[2]` = `{ bool mapped; uint64_t va; uint64_t pa; uint64_t aligned_len; }`。
2. **`aarch64_fb_remap_prepare(new_pa, new_len, &out_va, &out_mapped_size)`**：
   - 取 `next = s_active_slot ^ 1`；若 `s_slots[next].mapped` 为真则返回 `-EBUSY`。
   - 校验 `new_pa != 0 && (new_pa & 0xFFFULL) == 0 && new_len > 0`、`aligned_len = align_up_4k(new_len) <= AARCH64_FB_SLOT_SIZE`（64 MiB）、`new_pa + aligned_len <= AARCH64_PT_PA_LIMIT`。
   - 逐页映射 `s_slots[next]`；若第 `k` 页失败，立即逐页 `aarch64_pt_unmap_4k()` 回滚前 `k` 页并返回错误码，**`s_slots[s_active_slot]` 全程不受影响**。
   - 成功后标记 `s_slots[next].mapped = true`，输出 `*out_va = (uint32_t *)s_slots[next].va`、`*out_mapped_size = aligned_len`。
3. **`aarch64_fb_remap_commit()`**：
   - 由 `fb_state.c` 通过 `post_commit(true)` 在 `fb_commit_layout_locked()` 之后调用（此时 `Pos.FB_addr` / `g_fb_mapped_addr` 已指向 `next` 槽位，且无任何并发写入租约）。
   - 逐页调用 `aarch64_pt_unmap_4k()` 解映射 `s_slots[old]`（结合 §2.1 修复后的高半区 `tlbi vaae1is`，自动在全部核心完成 TLB 失效），清零 `s_slots[old]`，置 `s_active_slot = next`。
4. **`aarch64_fb_remap_abort()`**：
   - 若 `s_slots[s_active_slot ^ 1].mapped` 为真，逐页 `aarch64_pt_unmap_4k()` 解映射并清零；`s_slots[s_active_slot]` 保持不变。

### 4.5 启动接线与多平台共存

1. **`arch_boot_controllers()`**（`kernel/arch/aarch64/boot/main.c`）：
   - 在 `dtb_init(bootctx)` 之后、`arch_boot_percpu()`（`smp_starting_enter()`）之前，调用 `(void)aarch64_rpi5_fb_prepare(bootctx)` 完成 Mailbox MMIO 早映射与 4 KiB DMA 页分配。
   - QEMU `virt` / Dragon Q8B 上 `dtb_mbox_base() == 0`，静默返回 `0`。
2. **显示后端子系统注册**（`kernel/arch/aarch64/driver/rpi5_fb.c`）：
   - 使用 OS01 真实的 `SUBSYS_INITCALL` + `register_subsys_deps()` 模式（参考 `kernel/arch/aarch64/driver/rp1_eth.c:583-590`）：
     ```c
     static const char *const s_rpi5_fb_deps[] = { "device-boot" };
     static int rpi5_fb_register(void) {
         return register_subsys_deps("rpi5-fb", rpi5_fb_init,
                                     SUBSYS_PHASE_STORAGE,
                                     SUBSYS_FLAG_OPTIONAL,
                                     s_rpi5_fb_deps, 1);
     }
     SUBSYS_INITCALL(rpi5_fb_register);
     ```
   - `rpi5_fb_init()` 在 `SUBSYS_PHASE_STORAGE` 运行（晚于 `"device-boot"` 内的 PCI `bochs-display` 绑定），仅执行只读 Mailbox 查询并绑定既有 GOP Slot 0，**严禁调用任何 `aarch64_pt_*` / `aarch64_fb_remap_*`**，满足 VMM Gate 约束。

## 5. 风险、边界条件与失败模式矩阵

| 场景 / 故障点 | 触发条件 | 预期行为与防护机制 |
|---|---|---|
| 非 RPi 5 平台（QEMU `virt` / Dragon Q8B / x86_64） | DTB 无 `brcm,bcm2835-mbox` | `dtb_mbox_base() == 0` → `prepare` 与 `rpi5_fb_init` 静默返回 `0`，零回归 |
| 无显示器冷启动（Headless RPi 5） | `BOOT_CONTEXT_HAS_FRAMEBUFFER` 未置位 | `fb_snapshot_read()` 返回 `-EAGAIN` → 跳过绑定；`color_printk` 走 `fb_writer_begin()` 安全返回 `-EAGAIN` |
| 多核并发 `color_printk` + `FBIOSET_MODE` | 切模式同时发生内核打印 | AArch64 开启 `OS01_HAS_FB_WRITER_LEASE=1`；`fb_transition_begin()` 排空所有写入租约；修复后的高半区 `tlbi vaae1is` 保证全核 TLB 一致 |
| `config.txt` 缺少 `framebuffer_depth=32` | 固件处于 16bpp/24bpp | 探测读回 `depth != 32` → `log_warn` 提示配置 `config.txt` 并返回 `-ENODEV` |
| 切模式或回滚时 PA/stride 变更 | `ALLOCATE_BUFFER` 返回新 PA 或 `pitch > w*4` | 纯 4 KiB Ping-Pong 槽位先映射新 PA，`fb_set_mode()` 统一提交 `Pos`/`fb_state` 后释放旧槽位，并按 `stride * height` 清屏 |
| 新槽位页表映射失败（OOM 等） | `aarch64_fb_remap_prepare()` 失败 | 旧槽位完好无损；通过 Mailbox 恢复旧模式并返回 `FB_BACKEND_ROLLED_BACK` |
| 已有用户态 `mmap(/dev/fb0)` | `g_raw_mmap_seen == true` | `fb_set_mode()` 直接返回 `-EBUSY`，绝不改变用户映射背后的物理页 |
| Mailbox 超时 / 固件挂死 | 轮询超过 500 ms | 返回 `-ETIMEDOUT`，走回滚或熔断路径，不永久卡死内核 |
| 切换失败且回滚也失败 | 固件状态不一致或恢复映射失败 | 返回 `FB_BACKEND_FAILED` → `fb_mark_failed()` 永久关闭准入并撤销 `input_lease` |
| `SUBSYS_PHASE_STORAGE` 误触 VMM Gate | 启动期 `smp_starting == 1` | `rpi5_fb_init()` 严禁调用页表修改 API；所有 MMIO 映射均在 `arch_boot_controllers()` 完成 |

## 6. 验证与验收标准

1. **静态审计与双架构编译**：
   - `python3 qemutests/driver_model_boundary_audit.py` 通过。
   - `x86_64-clang`：`kernel.bin`、`lib`、`validate-uefi`、`OS01_SYSTEST=1 user` 全量编过且零新增警告。
   - `aarch64-clang`：对 `qemu-virt`、`rpi5`、`dragon-q8b` 三个平台均编过 `aarch64-uefi-kernel` 与 `BOOTAA64.EFI`，满足 `-Wframe-larger-than=512`。
2. **宿主单元测试（`make PROFILE=x86_64-clang check-test-catalog test-host`）**：
   - 既有 `test_bga_resolution`、`test_bga_non_x86`、显示所有权与输入租约单测零回归。
   - 新增 `test_vc_mbox_fb`：覆盖 Property Tag 39 字布局与校验、16bpp 拒绝、非紧凑 `stride`、原生模式补入、正常切换、读回不匹配回滚（含回滚返回新 PA 与原 PA 两种场景）、重映射失败回滚、双失败熔断。
   - 新增 `test_fb_backend_remap`：覆盖 `fb_state.c` 经 `fb_backend_ops` 在成功与回滚两路径更新 `phys_addr`/`mapped_addr`/`mapped_size`/`stride`、`fb_has_backend()` 及 `post_commit` 时序。
   - 扩展 DTB 单测：验证 `brcm,bcm2835-mbox` 解析（含 `/soc` `ranges` 翻译、`"okay"`/`"ok"`/缺省）、`status="disabled"` 跳过、无节点返回 0。
3. **QEMU 端到端回归**：
   - `x86_64`：BGA 分辨率切换与 `SUITE=gfx` 回归全绿。
   - `aarch64`：`qemutests/aarch64_systest.py` 与 `bochs-display` 分辨率切换回归全绿，验证开启 `OS01_HAS_FB_WRITER_LEASE=1` 与高半区 `tlbi vaae1is` 后无回归。
4. **Raspberry Pi 5 物理真机验收**：
   - TF 卡 `config.txt` 配置 `framebuffer_depth=32`、`framebuffer_ignore_alpha=1`、`disable_overscan=1`。
   - 串口日志出现 `[rpi5-fb] bound ...`；运行 `setres --list` 列出合法 32bpp 候选模式；运行 `setres 1280x720`、`setres 800x600` 再切回原生 `1920x1080`，确认 HDMI 显示清晰无花屏、`/bin/terminal` 自动适配新尺寸、`FBIOGET_STATE` `generation` 单调递增、四核并发串口打印 + 切分辨率无异常与页表泄漏。
