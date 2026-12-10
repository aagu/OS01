# Raspberry Pi 5 板载 HDMI（VideoCore Mailbox 方案 A）显示后端实施计划

**状态**：已批准（v1.1；第 2 轮评审 APPROVE）
**日期**：2026-12-10
**关联设计文档**：[v1.2 已批准设计方案](../specs/2026-12-10-rpi5-hdmi-mailbox-display-design.md)
**适用架构与目标仓库**：AArch64（`AARCH64_PLATFORM=rpi5`，OS01 内核）；显示后端抽象与 VideoCore Property 核心保持架构中立，x86_64 承担编译覆盖与宿主测试

**Goal** 在 Raspberry Pi 5 物理硬件上落地 VideoCore Mailbox 显示后端（方案 A），先闭合 AArch64 帧缓冲写入租约与高半区 SMP TLB 失效前置缺口、解耦 `fb_state.c` 与 BGA 的硬编码绑定，再实现架构中立的 VideoCore Property 帧缓冲状态机、BCM2712 Mailbox 传输层与纯 4 KiB Ping-Pong 双槽位重映射，使 RPi 5 完整具备与 BGA 同等的 `FBIOGET_MODES` / `FBIOSET_MODE` / `setres` 能力，且在非 RPi 5 平台零副作用。

**Architecture** 严格遵循已批准设计方案 v1.2 的四层结构：
- **前置层**：`kernel/include/arch/features.h`（AArch64 开启 `OS01_HAS_FB_WRITER_LEASE=1`）、`kernel/driver/arch_fb_write.c`（保留 `__attribute__((weak))`，开启租约时走 `fb_writer_begin/end`）、`kernel/arch/aarch64/memory/page_table.c`（高半区 `tlbi vaae1is` 44 位 `VA[55:12]` 掩码）、`kernel/arch/aarch64/runtime/printk_fb.c`（纯 4 KiB Ping-Pong 双槽位重映射）。
- **协调抽象层**：`kernel/include/driver/fb_backend.h`、`kernel/driver/fb_state.c`（`struct fb_backend_ops`、`fb_install_backend_ops()`、`fb_has_backend()`、动态 `stride`/`phys_addr`/`mapped_addr` 提交与回滚提交、`post_commit(ctx, committed)`，并在 `fb_state.c` 内部保留弱 `bga_filter_modes`/`bga_apply_mode` 与默认兼容适配层，避免破坏不链接 `bga.c` 的宿主测试）。
- **协议核心层**：`kernel/include/driver/vc_mbox_fb.h`、`kernel/driver/vc_mbox_fb.c`（39 字原子 Property Tag 序列、16bpp fail-closed、无锁候选过滤、`max_fb_bytes` 与 PA 合法性校验、重映射协调与安全回滚）。
- **AArch64 平台层**：`kernel/arch/aarch64/platform/dtb_parse.c` & `dtb.c`（`brcm,bcm2835-mbox` 解析）、`kernel/arch/aarch64/driver/bcm2835_mbox.c`（早映射 + 4 KiB 低端独占 DMA 页 + D-cache + 500 ms 超时轮询）、`kernel/arch/aarch64/driver/rpi5_fb.c`（`aarch64_rpi5_fb_prepare` + `SUBSYS_INITCALL` 接管 GOP Slot 0）。

**Tech Stack** freestanding C11、AArch64 MMU/TLBI/D-cache、BCM2712 VideoCore Property Mailbox、OS01 `fb_state` 显示协调器、GNU Make、Clang/lld、hosttests、QEMU `x86_64`/`aarch64` 回归、RPi 5 真机验收。

## Global Constraints

- **锁序铁律**：全局锁序固定为 `display_mutex → Pos.lock → display_state_lock`。`apply_mode()`、`post_commit()`、Mailbox 轮询与页表操作仅在持有 `display_mutex`（且未持有任何自旋锁）时执行；`filter_modes()` 在 `display_state_lock` 内调用，必须为无锁、不可休眠的纯计算函数。
- **VMM Gate 硬约束**：`aarch64_bcm2835_mbox_prepare()` 必须在 `arch_boot_controllers()`（`smp_starting == 0`）运行；`SUBSYS_PHASE_STORAGE` 的 `rpi5_fb_init()` 严禁调用任何 `aarch64_pt_*` / `aarch64_fb_remap_*`，仅做只读 Mailbox 查询并接管既有 GOP Slot 0。
- **栈帧与边界规范**：严格遵守 `-Wframe-larger-than=512`（Property 栈上组装缓冲 `<= 40` 个 `uint32_t`，实际 39 字 = 156 B）；`kernel/driver/vc_mbox_fb.c` 与 `fb_state.c` 保持架构中立（不 `#include <arch/aarch64/...>`），通过 `qemutests/driver_model_boundary_audit.py`；日志统一使用 `log_info` / `log_warn` / `log_err`。
- **测试登记与构建路径**：新增宿主测试须带 `@os01-test` 头、在 `hosttests/mk/display.mk`、`mk/components/test-host.mk`（`test-resolution-host` 分组）与 `config/test-scenarios.json` 登记并通过 `make regen-test-catalog` 更新生成物；临时构建路径不得包含 `=` 字符；始终传入 `TMPDIR=/tmp`。

## 文件改动总览

| Task | 涉及文件 | 用途 |
|---|---|---|
| 1 | 修改 `kernel/include/arch/features.h`、`kernel/driver/arch_fb_write.c`、`kernel/arch/aarch64/memory/page_table.c`、`kernel/arch/aarch64/runtime/printk_fb.c`；新增 `kernel/include/arch/aarch64/fb_remap.h` | AArch64 开启 `OS01_HAS_FB_WRITER_LEASE=1`、保留 weak 统一 `arch_fb_write` 租约、修复高半区 `tlbi vaae1is`、实现纯 4 KiB Ping-Pong 双槽位帧缓冲重映射 |
| 2 | 新增 `kernel/include/driver/fb_backend.h`、`hosttests/cases/test_fb_backend_remap.c`；修改 `kernel/include/driver/fb_state.h`、`kernel/driver/fb_state.c`、`hosttests/mk/display.mk`、`mk/components/test-host.mk`、`config/test-scenarios.json`（及 `regen-test-catalog` 生成物） | 抽离 `fb_backend_ops`、新增 `fb_install_backend_ops()` / `fb_has_backend()`、支持动态 `stride`/PA/VA 提交与回滚提交、在 `fb_state.c` 内部保留 BGA 弱符号兼容适配层并补齐宿主测试 |
| 3 | 新增 `kernel/include/driver/vc_mbox_fb.h`、`kernel/driver/vc_mbox_fb.c`、`hosttests/cases/test_vc_mbox_fb.c`；修改 `kernel/Makefile`、`hosttests/mk/display.mk`、`mk/components/test-host.mk`、`config/test-scenarios.json`（及 `regen-test-catalog` 生成物） | 架构中立 VideoCore Property 帧缓冲核心（39 字原子切换、16bpp 拒绝、`max_fb_bytes`/PA/stride 校验、`s_pending_remap` 与 `post_commit` 状态机）与完整白盒宿主测试 |
| 4 | 修改 `kernel/include/arch/aarch64/dtb.h`、`kernel/arch/aarch64/platform/dtb_parse.c`、`kernel/arch/aarch64/platform/dtb.c`、`hosttests/cases/test_aarch64_topology_parse.c`；新增 `kernel/include/arch/aarch64/bcm2835_mbox.h`、`kernel/arch/aarch64/driver/bcm2835_mbox.c` | BCM2712 DTB `brcm,bcm2835-mbox` 解析、Mailbox MMIO 早映射、低端 4 KiB 独占 DMA 页、D-cache 维护与 500 ms 超时轮询传输层 |
| 5 | 新增 `kernel/include/arch/aarch64/rpi5_fb.h`、`kernel/arch/aarch64/driver/rpi5_fb.c`；修改 `kernel/arch/aarch64/boot/main.c` | RPi 5 平台接线（`arch_boot_controllers` 早映射 + `SUBSYS_INITCALL` 探测接管）、静态审计、三平台与 `KERNEL_SELFTEST=1` 编译、全量 `test-host` 与双架构 QEMU 回归 |
| 6 | 无代码改动（验收记录与补丁导出） | RPi 5 物理真机 `setres` / `terminal` / 并发打印验收清单与原子提交切分 |

## 任务顺序与构建会话准备

Task 1 与 Task 2 可顺序推进；Task 3 依赖 Task 2 的 `fb_backend.h`；Task 4 与 Task 3 彼此独立；Task 5 依赖 Task 1–4 全部完成；Task 6 在 Task 5 全绿后执行。

准备隔离构建目录（路径不含 `=`）：

```bash
export TMPDIR=/tmp
a64_virt_dir=$(mktemp -d /tmp/os01-rpi5-fb-virt.XXXXXX)
a64_rpi5_dir=$(mktemp -d /tmp/os01-rpi5-fb-rpi5.XXXXXX)
a64_q8b_dir=$(mktemp -d /tmp/os01-rpi5-fb-q8b.XXXXXX)
a64_st_dir=$(mktemp -d /tmp/os01-rpi5-fb-st.XXXXXX)
```

### Task 1 — AArch64 帧缓冲写入租约、高半区 SMP TLB 失效与纯 4 KiB Ping-Pong 重映射

**Files**
- 修改 `kernel/include/arch/features.h`
- 修改 `kernel/driver/arch_fb_write.c`
- 修改 `kernel/arch/aarch64/memory/page_table.c`
- 新增 `kernel/include/arch/aarch64/fb_remap.h`
- 修改 `kernel/arch/aarch64/runtime/printk_fb.c`

**Implementation Steps**
1. **开启 AArch64 写入租约**：
   - 在 `kernel/include/arch/features.h:121-129` 中将 `__aarch64__` 分支的 `OS01_HAS_FB_WRITER_LEASE` 改为 `1`（保留非 x86_64/aarch64 回退为 `0`）。
   - 在 `kernel/driver/arch_fb_write.c` 中补充 `#include <arch/features.h>`，**保留原有 `__attribute__((weak))`**（避免与 x86_64 的强实现 `kernel/arch/x86_64/platform/fb_write.c` 冲突）。当 `OS01_HAS_FB_WRITER_LEASE` 为 `1` 时，弱默认 `arch_fb_write_begin/end` 走 `fb_writer_begin(&view->lease, 0)` / `fb_writer_end(&view->lease)` 并填充 `view->snap`、`view->addr`、`view->xres`、`view->yres`（与 `x86_64/platform/fb_write.c` 一致），使 AArch64 `color_printk` 与 `arch_fb_write` 全部受 `fb_transition_begin()` 排空保护并消费 `snap->state.info.stride`。
2. **修复 AArch64 高半区 `TTBR1_EL1` TLB 失效**：
   - 在 `kernel/arch/aarch64/memory/page_table.c:289-295`，将 `tlb_invalidate_local(va)` 的高半区 `else` 分支修改为：
     ```c
     __asm__ __volatile__(
         "dsb ishst\n\t"
         "tlbi vaae1is, %0\n\t"
         "dsb ish\n\t"
         "isb"
         :: "r"((va >> AARCH64_PT_L3_SHIFT) & UINT64_C(0x00000fffffffffff))
         : "memory");
     ```
3. **实现纯 4 KiB Ping-Pong 双槽位重映射**：
   - 新增 `kernel/include/arch/aarch64/fb_remap.h`，定义 `AARCH64_FB_SLOT_SIZE (64ULL * 1024ULL * 1024ULL)` 并声明：
     - `int aarch64_fb_remap_prepare(uint64_t new_pa, uint64_t new_len, uint32_t **out_va, uint64_t *out_mapped_size);`
     - `void aarch64_fb_remap_commit(void);`
     - `void aarch64_fb_remap_abort(void);`
   - 改造 `kernel/arch/aarch64/runtime/printk_fb.c`：
     - 静态维护 `s_active_slot`（初值 `0`）与 `s_slots[2]`（`va = AARCH64_FB_VIRT_BASE + slot * AARCH64_FB_SLOT_SIZE`、`pa`、`aligned_len`、`mapped`）。
     - `frame_buffer_init()`（运行在 `pmm_init()` → `arch_vmm_init()` 之后、PMM 已就绪且 `smp_starting == 0`）：将 `Pos.FB_length` 向上对齐至 `PAGE_4K_SIZE`；若对齐后长度 `> AARCH64_FB_SLOT_SIZE` 或 `pa + aligned_len > AARCH64_PT_PA_LIMIT`，置 `Pos.FB_addr = NULL` 并返回；否则逐页调用 `aarch64_pt_map_4k_ext()` 映射至 Slot 0、同步更新 `Pos.FB_length = aligned_len`（确保 `aarch64_boot_fb_init()` 传给 `fb_publish_initial_mapping()` 的长度与 `s_slots[0].aligned_len` 严格一致）；中途失败则逐页 `aarch64_pt_unmap_4k()` 回滚并置 `Pos.FB_addr = NULL`。
     - `aarch64_fb_remap_prepare()` 校验对齐、范围与 `new_pa + aligned_len <= AARCH64_PT_PA_LIMIT`，映射空闲槽位 `next = s_active_slot ^ 1`；失败时精确回滚已映射页。
     - `aarch64_fb_remap_commit()` 逐页 `aarch64_pt_unmap_4k()` 解映射旧槽位并切换 `s_active_slot = next`。
     - `aarch64_fb_remap_abort()` 逐页解映射未提交的 `next` 槽位。

**Verification**
- 编译 `x86_64-clang` 内核与 `aarch64-clang`（`qemu-virt` / `rpi5` / `dragon-q8b`）内核，确认零新增警告。
- 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_fb_state test_fb_writers test_bga_resolution test_bga_non_x86"` 全绿。

### Task 2 — 架构中立 `fb_backend_ops` 抽象与 `fb_state.c` 重映射/回滚升级

**Files**
- 新增 `kernel/include/driver/fb_backend.h`
- 修改 `kernel/include/driver/fb_state.h`、`kernel/driver/fb_state.c`
- 新增 `hosttests/cases/test_fb_backend_remap.c`
- 修改 `hosttests/mk/display.mk`、`mk/components/test-host.mk`、`config/test-scenarios.json`（并执行 `make regen-test-catalog`）

**Implementation Steps**
1. 创建 `kernel/include/driver/fb_backend.h`，定义 `FB_BACKEND_FLAG_DYNAMIC_REMAP`、`fb_backend_caps_t`、`enum fb_backend_result`、`struct fb_mode_result`、`struct fb_backend_ops`（`name`、`filter_modes`、`apply_mode`、`post_commit(void *ctx, bool committed)`）。
2. 更新 `kernel/include/driver/fb_state.h` 与 `kernel/driver/fb_state.c`：
   - 新增 `fb_install_backend_ops()`（在 `display_state_lock` 下检查 `g_backend_ready`，已注册则返回 `-EBUSY`；支持可选的 `uint32_t initial_stride` 修正，或在 `fb_install_backend_ops` 内部保留既有 `info` 并允许调用方通过可选参数同步初始 `stride`）与 `fb_has_backend()`。
   - **保持既有宿主测试零链接破坏**：在 `fb_state.c` 内部**保留弱默认符号** `bga_filter_modes()` 与 `bga_apply_mode()`，并在 `fb_state.c` 内部定义 `static const struct fb_backend_ops s_legacy_bga_ops` 转发调用这两个符号；`fb_install_backend(const struct bga_caps *, ...)` 转发至 `fb_install_backend_ops(&s_legacy_bga_ops, NULL, ...)`。这样无论目标是否链接 `kernel/driver/bga.c`（如 `test_fb_state.elf`、`test_fb_writers.elf`、`test_display_owner.elf` 以及使用 `fb_mode_fixture.c` 覆盖强符号的用例），均可 100% 正常链接。
   - 扩展 `fb_commit_layout_locked()` 接收 `(info, new_phys, new_va, new_mapped_size, redraw_invalidated)`，严格按 `Pos.lock → display_state_lock` 顺序原子更新 `g_fb_state`、`g_fb_phys`、`g_fb_mapped_addr`、`g_fb_mapped_size`、`Pos.Phy_addr`、`Pos.FB_addr`、`Pos.FB_length`、`Pos.XResolution`、`Pos.YResolution`、`generation++`、`fb_input_revoke_locked(ESTALE)` 及 `console_notify_resize_locked()`。
   - 按设计 §4.1 完整实现 `fb_set_mode()` 的容量检查（区分 `FB_BACKEND_FLAG_DYNAMIC_REMAP`）、`FB_BACKEND_APPLIED`（固定调用 `post_commit(ctx, true)`）、`FB_BACKEND_ROLLED_BACK`（`res.mapped_addr != NULL` 时提交新映射并调用 `post_commit(ctx, true)`；`== NULL` 时清屏旧显存并调用 `post_commit(ctx, false)`）、`FB_BACKEND_FAILED`（调用 `post_commit(ctx, false)` + `fb_mark_failed()`）以及按 `stride * height` 清屏。
3. 编写 `hosttests/cases/test_fb_backend_remap.c`（带 `@os01-test` 元信息头），验证：
   - 重复注册后端返回 `-EBUSY` 与 `fb_has_backend()` 语义；
   - PA 未变成功切换时 `post_commit(ctx, true)` 仍被调用且非紧凑 `stride` 正确发布；
   - PA/VA 变更成功切换时 `Pos.Phy_addr`/`Pos.FB_addr`/`Pos.FB_length` 更新与 `post_commit(ctx, true)` 时序；
   - 回滚返回新 PA 时提交回滚新映射并调用 `post_commit(ctx, true)`，返回 `-EIO`；
   - 回滚保留原 PA 时按 `old_stride * old_height` 清屏并调用 `post_commit(ctx, false)`；
   - 后端返回非法 `stride`/`mapped_size` 或 `FB_BACKEND_FAILED` 时调用 `post_commit(ctx, false)` 并触发 `fb_mark_failed()` 熔断。
4. 在 `hosttests/mk/display.mk`、`mk/components/test-host.mk`（`test-resolution-host` 组）与 `config/test-scenarios.json` 登记 `test_fb_backend_remap`，执行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog`。

**Verification**
- `TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog test-host-case HOST_TEST_BINARIES="test_fb_state test_fb_writers test_display_owner test_bga_resolution test_bga_non_x86 test_fb_backend_remap"` 全绿。
- `python3 qemutests/driver_model_boundary_audit.py` 通过。

### Task 3 — 架构中立 VideoCore Property 帧缓冲核心与白盒宿主测试

**Files**
- 新增 `kernel/include/driver/vc_mbox_fb.h`、`kernel/driver/vc_mbox_fb.c`
- 修改 `kernel/Makefile`（将 `driver/vc_mbox_fb.c` 加入 `NEUTRAL_KERNEL_C_SOURCES`）
- 新增 `hosttests/cases/test_vc_mbox_fb.c`
- 修改 `hosttests/mk/display.mk`、`mk/components/test-host.mk`、`config/test-scenarios.json`（并执行 `make regen-test-catalog`）

**Implementation Steps**
1. 在 `kernel/include/driver/vc_mbox_fb.h` 定义：
   - Property Tag 常量（`VC_MBOX_TAG_ALLOCATE_BUFFER 0x00040001U` 等全部 11 个常量与响应标志 `0x80000000U`）；
   - `struct vc_mbox_transport_ops`（`property_call(void *ctx, uint32_t *words, uint32_t word_count)`）；
   - `struct vc_fb_remap_ops`（`prepare`、`commit`、`abort`）；
   - `struct vc_mbox_fb_config`（含 `max_fb_bytes` 与可选 `bool (*validate_fb_pa)(void *ctx, uint64_t pa, uint64_t size)`）；
   - `int vc_mbox_fb_probe(const struct vc_mbox_fb_config *cfg);` 及 `#ifdef OS01_HOST_TEST` 状态重置钩子 `vc_mbox_fb_reset_for_test()`。
2. 在 `kernel/driver/vc_mbox_fb.c` 实现（不引用任何 `<arch/aarch64/...>` 头）：
   - **只读探测 `vc_mbox_fb_probe()`**：
     - 检查 `cfg`、`cfg->max_fb_bytes > 0`、`!fb_has_backend()` 与 `fb_snapshot_read(&snap) == 0`。
     - 组装只读查询（`GET_PHYSICAL_WH`、`GET_DEPTH`、`GET_PITCH`、`GET_PIXEL_ORDER`），校验 `depth == 32`（否则 `log_warn` 提示 `framebuffer_depth=32` 并返回 `-ENODEV`）。
     - 初始化 `s_cur`（若固件 `GET_PITCH` 返回有效 `pitch >= snap.state.info.width * 4` 则同步记录实际 `stride`）、`caps`（`max_width = phys_w`, `max_height = phys_h`, `vram_bytes = cfg->max_fb_bytes`, `flags = FB_BACKEND_FLAG_DYNAMIC_REMAP`）。
     - 调用 `fb_transition_begin(true)` 后再调用 `fb_install_backend_ops()`；**若 `fb_install_backend_ops()` 返回非 0 错误，必须立即调用 `fb_transition_end()` 复位 `g_transitioning`**，绝不让显示写入准入永久锁死。全程不调用 `remap_ops`。
   - **无锁过滤 `vc_mbox_fb_filter_modes()`**：遍历标准 32bpp 候选表并自动补入不在表中的开机原生 `(max_width, max_height)`（受 `FB_MAX_MODES` 与 `vram_bytes` 约束）。
   - **39 字原子切换 `vc_mbox_fb_apply_mode()`**：
     - 栈上组装 39 个 `uint32_t`（156 B，严守 `-Wframe-larger-than=512`）包含设计 §4.3 表格的 8 个 Tag，注意 `ALLOCATE_BUFFER` 的 `value_buf_size = 8`、`req_len = 4`。
     - 完整校验：顶层响应码 `0x80000000U`、所有关键 Tag 响应位、`actual_w == target->width`、`actual_h == target->height`、`actual_depth == 32`、`actual_pitch >= w * 4` 且 4 字节对齐、`new_pa = alloc_bus & 0x3FFFFFFFU` 非零且 4 KiB 对齐、`alloc_size >= (uint64_t)pitch * h`、**`alloc_size <= cfg->max_fb_bytes`**、`new_pa + alloc_size <= 0x40000000ULL`、`validate_fb_pa()` 通过。
     - 维护 `s_pending` 与 `s_pending_remap`：PA 未变且旧映射足够时 `out->mapped_addr = NULL, s_pending_remap = false`；否则调用 `remap_ops->prepare()` 并置 `s_pending_remap = true`。
     - 失败时调用 `remap_ops->abort()`（清零 `s_pending_remap`），使用 `s_cur` 重新发起 39 字回滚请求并完整校验；根据回滚 PA 是否变化走原映射或 `remap_ops->prepare()` 返回 `FB_BACKEND_ROLLED_BACK`，回滚失败返回 `FB_BACKEND_FAILED`。
   - **`vc_mbox_fb_post_commit(void *ctx, bool committed)`**：`committed == true` 时晋升 `s_pending → s_cur` 并仅在 `s_pending_remap` 为真时调用 `remap_ops->commit()`；`committed == false` 时丢弃 `s_pending` 并在 `s_pending_remap` 为真时调用 `remap_ops->abort()`；最后清零 `s_pending_remap`。
3. 编写 `hosttests/cases/test_vc_mbox_fb.c`（覆盖 39 字报文断言、16bpp 拒绝、`fb_install_backend_ops` 失败正确调用 `fb_transition_end`、非紧凑 `stride`、原生分辨率补入、PA 不变成功切换更新 `s_cur`、PA 变更成功切换、超 `max_fb_bytes` 拒收、非法 PA/内核重叠拒收、读回不匹配回滚（原 PA 与新 PA 两种）、`prepare` 失败回滚、双失败熔断），在 `hosttests/mk/display.mk`、`mk/components/test-host.mk`（`test-resolution-host` 组）与 `config/test-scenarios.json` 登记并 `regen-test-catalog`。

**Verification**
- `TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog test-host-case HOST_TEST_BINARIES="test_vc_mbox_fb"` 与 `test-resolution-host` 全绿。
- `python3 qemutests/driver_model_boundary_audit.py` 通过。

### Task 4 — AArch64 BCM2712 DTB Mailbox 解析与传输驱动

**Files**
- 修改 `kernel/include/arch/aarch64/dtb.h`、`kernel/arch/aarch64/platform/dtb_parse.c`、`kernel/arch/aarch64/platform/dtb.c`
- 修改 `hosttests/cases/test_aarch64_topology_parse.c`（真正链接 `dtb_parse.c` 的宿主测试文件）
- 新增 `kernel/include/arch/aarch64/bcm2835_mbox.h`、`kernel/arch/aarch64/driver/bcm2835_mbox.c`

**Implementation Steps**
1. **DTB 解析扩展**：
   - 在 `struct aarch64_platform_info`（`kernel/include/arch/aarch64/dtb.h`）新增 `uint64_t mbox_base; uint64_t mbox_size;` 及访问器 `dtb_mbox_base()`、`dtb_mbox_size()`。
   - 在 `kernel/arch/aarch64/platform/dtb_parse.c` 中匹配 `contains(b, n->compatible, "brcm,bcm2835-mbox") && enabled(b, n)`；经既有 `ranges` 翻译解析 `reg`，仅当 `s->info->mbox_base == 0 && base != 0 && size >= 0x40ULL` 时记录；畸形、禁用或重复节点静默跳过。
   - 在 `kernel/arch/aarch64/platform/dtb.c` 实现 `dtb_mbox_base()` / `dtb_mbox_size()`。
2. **BCM2712 Mailbox 传输驱动**：
   - 新增 `kernel/include/arch/aarch64/bcm2835_mbox.h`，声明 `int aarch64_bcm2835_mbox_prepare(const struct boot_context *ctx);`、`bool aarch64_bcm2835_mbox_is_ready(void);` 与 `int aarch64_bcm2835_mbox_property_call(uint32_t *words, uint32_t word_count);`。
   - 新增 `kernel/arch/aarch64/driver/bcm2835_mbox.c`（不引用任何 `OS01_HAS_NET` 或用户态符号，确保 `KERNEL_SELFTEST=1` 干净链接）：
     - `aarch64_bcm2835_mbox_prepare(ctx)`：无 `dtb_mbox_base()` 静默返回 `0`；通过 `aarch64_boot_mmio_ctx_init()` + `aarch64_boot_mmio_map()` 映射 `[mbox_base, mbox_base + mbox_size)` 得到 `ARCH_PAGE_OFFSET + mbox_base`；通过 `alloc_4k_page_in_range(0x100000ULL, 0x3F000000ULL)` 分配 1 页独占 DMA 缓冲并校验对齐与 `< 1 GiB` 上界；调用 `mutex_init(&s_mbox_lock)` 并置 `s_mbox_ready = true`。
     - `aarch64_bcm2835_mbox_property_call()`：校验 `word_count >= 4 && word_count <= 40`；若 `arch_current_task() != NULL` 则取 `s_mbox_lock`；拷贝至 DMA 页，按 `CTR_EL0.DminLine` 向上对齐执行 `dc civac` + `dsb sy`；排空读队列（最多 64 次）；500 ms 超时轮询 `MBOX1_STATUS & MBOX_FULL` 并写入 `((dma_pa | 0xC0000000U) & ~0xFU) | 8U`；500 ms 超时轮询 `MBOX0_STATUS & MBOX_EMPTY`，过滤非 Channel 8 响应并匹配 `(resp & 0x3FFFFFF0U) == (dma_pa & 0x3FFFFFF0U)`；执行 `dc ivac` + `dsb sy` 拷回响应并校验 `words[1] == 0x80000000U`。
3. 在 `hosttests/cases/test_aarch64_topology_parse.c` 中补充用例：带 `/soc` `ranges` 的 `brcm,bcm2835-mbox`（`0x7c013880 → 0x107c013880`）、`status="ok"`/`"okay"`/缺省接受、`status="disabled"` 跳过、无节点返回 0。

**Verification**
- 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_topology_parse"` 通过。
- 编译 `aarch64-clang`（`rpi5` / `qemu-virt` / `dragon-q8b`）验证 `bcm2835_mbox.c` 零警告且满足 `-Wframe-larger-than=512`。

### Task 5 — RPi 5 平台接线、多平台构建与双架构 QEMU 全量回归

**Files**
- 新增 `kernel/include/arch/aarch64/rpi5_fb.h`、`kernel/arch/aarch64/driver/rpi5_fb.c`
- 修改 `kernel/arch/aarch64/boot/main.c`

**Implementation Steps**
1. 新增 `kernel/include/arch/aarch64/rpi5_fb.h`，声明 `int aarch64_rpi5_fb_prepare(const struct boot_context *ctx);`。
2. 新增 `kernel/arch/aarch64/driver/rpi5_fb.c`：
   - `aarch64_rpi5_fb_prepare(ctx)`：直接调用 `aarch64_bcm2835_mbox_prepare(ctx)`（失败仅 `log_warn`，返回错误码不 panic）。
   - 实现 `validate_fb_pa(void *ctx, uint64_t pa, uint64_t size)`：调用 `kernel/arch/aarch64/boot/boot_symbols.S:91-105` 提供的真实汇编读取器 `aarch64_boot_image_start_addr()` 与 `aarch64_kernel_lma_end_addr()`，拒绝 `[pa, pa + size)` 与内核物理镜像区间重叠。
   - 构造 `struct vc_mbox_fb_config`：绑定 `max_fb_bytes = AARCH64_FB_SLOT_SIZE`、`validate_fb_pa`、`vc_mbox_transport_ops` → `aarch64_bcm2835_mbox_property_call`、`vc_fb_remap_ops` → `aarch64_fb_remap_{prepare,commit,abort}`。
   - 按 `kernel/include/subsys/subsys.h:55-62, 95-97` 真实签名注册子系统：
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
   - `rpi5_fb_init()` 在 `aarch64_bcm2835_mbox_is_ready()` 为真且 `!fb_has_backend()` 时调用 `vc_mbox_fb_probe()`（严禁调用任何 `aarch64_pt_*` / `aarch64_fb_remap_*`）。
3. 在 `kernel/arch/aarch64/boot/main.c` 的 `arch_boot_controllers()` 中，于 `dtb_init(bootctx)` 之后调用 `(void)aarch64_rpi5_fb_prepare(bootctx)`。

**Verification Gate（全部必须退出码 0）**
```bash
python3 scripts/audit_libc_api.py --audit
python3 qemutests/driver_model_boundary_audit.py
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel validate-uefi
# AArch64 三平台（隔离 AARCH64_BUILD_ROOT）+ KERNEL_SELFTEST=1 变体编译与 UEFI 产物校验
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt AARCH64_BUILD_ROOT="$a64_virt_dir" kernel validate-uefi
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5      AARCH64_BUILD_ROOT="$a64_rpi5_dir" kernel validate-uefi
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b AARCH64_BUILD_ROOT="$a64_q8b_dir" kernel validate-uefi
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt AARCH64_BUILD_ROOT="$a64_st_dir"   KERNEL_SELFTEST=1 kernel
# 双架构 QEMU 回归（x86_64 BGA/gfx + aarch64 PCIe/bochs-display + systest）
TMPDIR=/tmp make PROFILE=x86_64-clang test-qemu SUITE=gfx
TMPDIR=/tmp make PROFILE=aarch64-clang test-aarch64-pcie
python3 qemutests/aarch64_systest.py --image build/aarch64-clang/image/disk.img --firmware build/aarch64-clang/firmware/QEMU_EFI.fd
```

### Task 6 — Raspberry Pi 5 物理真机验收与原子提交切分

**真机验收清单**（TF 卡 `config.txt` 配置 `framebuffer_depth=32`、`framebuffer_ignore_alpha=1`、`disable_overscan=1`）：
1. 上电串口出现 `[rpi5-fb] bound ...` 日志，无 `FATAL` / `Data Abort` / VMM Gate 异常。
2. 执行 `setres --list` 确认输出包含 `640x480`..`1920x1080` 及开机原生分辨率。
3. 依次执行 `setres 1280x720` → `setres 800x600` → `setres 1920x1080`，确认：
   - HDMI 画面清晰、无花屏/错行（验证 `stride` 与 `BGR` 像素序）；
   - `/bin/terminal` 自动重绘适配新尺寸；
   - `FBIOGET_STATE` 返回的 `generation` 每次严格递增；
   - 切分辨率期间同步触发串口/内核打印（四核并发），无 Data Abort 或死锁；
   - 已有 `mmap(/dev/fb0)` 进程存活时调用 `setres` 稳定返回 `-EBUSY`。
4. 负向验证：临时移除 `config.txt` 中 `framebuffer_depth=32`（若固件回落 16bpp），确认内核打印明确告警并安全跳过绑定，不崩溃。

**建议原子提交切分**（`user.name = aagu`, `user.email = aaguisme@gmail.com`）：
1. `docs(display): add RPi 5 HDMI Mailbox (Option A) design spec and plan`
2. `arch(aarch64): enable fb writer lease, fix high-half TLBI, and add 4K ping-pong fb remap`
3. `driver(fb): decouple fb_state backend via fb_backend_ops with dynamic remap support`
4. `driver(fb): add arch-neutral VideoCore property mailbox framebuffer core and hosttests`
5. `arch(aarch64): add BCM2712 mailbox transport and RPi 5 HDMI display backend`
