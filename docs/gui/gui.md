# GUI 与图形子系统

> 本文档归集图形/终端/游戏相关工作的实施总结与后续计划。
> 范围：fb 像素渲染、VT100 终端、alt-screen 协议、Tetris 游戏（已完成），P3 GUI「2D 图形 API」闭环（2026-09-30），以及后续路线图。
> **2027-01-01 状态**：`libgui` 库、全部 `libgui` 宿主/QEMU 测试、专用探针（`test_lvgl`/`test_gui_fault`/`test_gui_input`）与遗留 M3/控件实现已彻底退役删除；现行图形栈为 `libgfx` + `libinput` + `libwm` + `libui`，运行时库由 `gui-libs` 包发布。下文保留各阶段实现记录（GUI-2/3/4/6/7 等）作为历史；涉及 `libgui/` 路径、测试目标或 `/bin/gui_gallery` 的段落不再对应当前源码。

---

## 2D 图形 API（libgfx + /dev/gfx0，2026-09-30 闭环）

> 状态：**已完成**。提交 `f81f092`（per-file ioctl lifecycle）、`fa062aa`（bounded present 设备）、`1d74245`（libgfx 客户端生命周期）、`93a870b`（clipped 2D primitives）、`b555be9`（QEMU ring-3 E2E suite）、`feat(gfx): migrate Tetris and document API`（Task 6，Tetris 迁移 + 文档）。

### 目标

在用户态提供 `libgfx.a` 静态库，封装点 / 线 / 矩形 / 填充矩形 / 位图 blit；内核提供 `/dev/gfx0`，把用户像素缓冲按受控矩形拷贝到帧缓冲——应用不直接 mmap fb（避免暴露同页区外像素），由内核保证每个 handle 只能写到自己的视图矩形。

**Tetris 是首个用户**：从 `/dev/fb` mmap 改为 `gfx_open(0,0,w,h)`，分配私有像素缓冲 + 受限 present。

### 架构决策（已确认）

| # | 决策 | 选择 | 理由 |
|---|------|------|------|
| 1 | 公开 ABI 位置 | `kernel/include/uapi/gfx.h` 唯一一份 | libgfx 与 kernel build 同一头；无副本分歧 |
| 2 | 部署 | x86_64 上的 `libgfx.a` + `/dev/gfx0`；aarch64 暂无 fb 驱动，本阶段不出 | 隔离 aarch64 风险 |
| 3 | 绘制时机 | 用户私有缓冲绘制；`GFX_PRESENT` 才交给内核 | 页表按 4 KiB 授权，直接 mmap 任意 fb 矩形会暴露同页区外像素 |
| 4 | 坐标 | 创建视图用全屏坐标 `(x,y,w,h)`；primitive / clip / buffer 索引用视图局部坐标，左上为 `(0,0)` | 与 fb 设备坐标系解耦，窗口语义预留 |
| 5 | 格式 | 仅现有 32 bpp `GFX_FORMAT_RGB32=0`；行跨度 `w*4` 字节 | host-endian RGB32，与现有 fb 一致 |
| 6 | 呈现 | 每视图逐行拷贝 `w*h` 像素到 fb 对应矩形；不接受 partial present | QEMU stdvga 同步返回；不实现 vsync / page-flip / 硬件双缓冲 |
| 7 | 隔离 | 每视图只允许写到内核保存的矩形；本阶段任何进程仍可打开 `/dev/fb` 或创建重叠视图 | 不提供跨进程图形权限隔离（spec §2 明示） |
| 8 | 视图表 | 16 项全局表（`g_gfx_table`），spinlock 保护分配/释放；`dup`/`fork` 共享 `file_t` 引用计数 | 简单；超出需动态扩表 |
| 9 | 用户堆上限 | `USER_PAGE_SIZE` 从 2 MiB 升到 16 MiB（注：2026-10-02/04 进一步更名为 `USER_ENVELOPE_SIZE` 并扩至 512 MiB；像素缓冲分配已迁至匿名 mmap） | 1440×900 RGB32 = 5.18 MiB 像素缓冲超过旧上限 |
| 10 | heap VMA | `spawn_user_task` / `sys_exec` 初始插入 heap VMA（注：2026-10-02 用户堆与 ELF 隔离落地后，改由 `mm_init_user_heap` 插入零长度 `VM_HEAP`，由 `mm_set_brk` 动态管理已提交 4KB 页） | 之前没有 heap VMA，brk 扩展遇到页缺失直接 SIGSEGV |
| 11 | 用户栈位置 | `USER_STACK_BASE = 0x1400000`（受 `mm_user_range_protected` 保护） | 紧贴 heap 上限之上；stack guard 隐含在 `end_brk ≤ 0x13FF000` 与 stack base 之间 |
| 12 | Tetris 输入 | `/dev/keyboard` 原始扫描码（沿用） | tty TCSETS 是 no-op，raw 模式改造不值 |
| 13 | Tetris 渲染 | libgfx 全屏视图 `gfx_open(0,0,w,h)` + `gfx_fill_rect` + 每视觉事件一次 `gfx_present`（不按 cell 多次 present） | 与 spec §6 / plan §6 Task 6 契约一致；闪屏时只 present 一次 |
| 14 | FBIOSURRENDER 保留 | Tetris 在 `gfx_open` 之前 issue | 与迁移前一致；保持 kernel console 不踩像素 |

### 公有 ABI（`libgfx/gfx.h`）

```c
/* 视图创建 / 销毁 */
gfx_handle_t *gfx_open(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void          gfx_close(gfx_handle_t *h);

/* 信息 / 裁剪（库本地，不走 ioctl） */
gfx_info_t    gfx_get_info(const gfx_handle_t *h);    /* 快照；不会失败 */
int           gfx_set_clip(gfx_handle_t *h, int32_t x, int32_t y,
                            uint32_t w, uint32_t h_);

/* 呈现（每逻辑帧一次 ioctl） */
int gfx_present(gfx_handle_t *h);                       /* 0 成功；-1 + errno */
/* 损伤区域批量 present（2026-11-19 spec）：一次 ioctl 提交 ≤64 个
 * view-local 矩形；completed_out 失败时收内核报告的 k（已完成矩形数，
 * 写回未落地折算 0），可传 NULL。rects 越界/计数 0 或 >64 →
 * -1/EINVAL 不发 ioctl；批内任一矩形非法由内核整批拒绝（零 fb 写入）。
 * 全 view 矩形不路由 gfx_present（与 gfx_present_rect 不同）。 */
int gfx_present_rects(gfx_handle_t *h, const gfx_rect_t *rects,
                      uint32_t count, uint32_t *completed_out);

/* primitive（static inline 转发到 libgfx.a 内部函数；不暴露像素指针） */
void gfx_pixel       (gfx_handle_t *h, int32_t x, int32_t y, uint32_t color);
void gfx_hline       (gfx_handle_t *h, int32_t x, int32_t y, uint32_t w, uint32_t color);
void gfx_vline       (gfx_handle_t *h, int32_t x, int32_t y, uint32_t h_, uint32_t color);
void gfx_rect        (gfx_handle_t *h, int32_t x, int32_t y, uint32_t w, uint32_t h_, uint32_t color);
void gfx_fill_rect   (gfx_handle_t *h, int32_t x, int32_t y, uint32_t w, uint32_t h_, uint32_t color);

/* Bresenham + sprite blit（库函数，签名见 `libgfx/gfx.h`） */
void gfx_line            (gfx_handle_t *h, int32_t x0, int32_t y0,
                         int32_t x1, int32_t y1, uint32_t color);
void gfx_sprite_blit     (gfx_handle_t *h, int32_t dx, int32_t dy,
                         const uint32_t *src, uint32_t src_stride,
                         uint32_t src_w, uint32_t src_h,
                         bool use_color_key, uint32_t color_key);
void gfx_sprite_blit_mask(gfx_handle_t *h, int32_t dx, int32_t dy,
                         const uint32_t *src, uint32_t src_stride,
                         const uint8_t *mask, uint32_t mask_stride,
                         uint32_t src_w, uint32_t src_h);
```

**错误约定**：

| 情况 | 结果 |
|------|------|
| `/dev/gfx0` 不存在 | `gfx_open` 返回 NULL，`errno=ENODEV` |
| 零尺寸 / 越界 / 尺寸溢出 | `gfx_open` 返回 NULL，`errno=EINVAL` |
| 16 视图已满 | `gfx_open` 返回 NULL，`errno=EMFILE` |
| `mmap`/heap 失败 | `gfx_open` 返回 NULL，`errno=ENOMEM` |
| ioctl 失败（如 invalid pointer） | `gfx_present` 返回 -1，`errno=EFAULT` |
| NULL handle | `gfx_get_info` 返回全零 + `errno=EINVAL`；`gfx_present` / `gfx_set_clip` 返回 -1 + `errno=EINVAL`，不触发 ioctl |

### UAPI（`kernel/include/uapi/gfx.h`，由 sysroot `usr/include/uapi/gfx.h` 发布）

```c
#define GFX_FORMAT_RGB32 0u
#define GFX_CREATE_VIEW  0x4701
#define GFX_GET_INFO     0x4702
#define GFX_PRESENT      0x4703
#define GFX_PRESENT_RECT 0x4709   /* 单矩形（terminal partial-present spec） */
#define GFX_PRESENT_RECTS 0x470D  /* 批量矩形，≤64（2026-11-19 spec §4） */

typedef struct { uint32_t x, y, w, h; } gfx_view_desc_t;     /* 16 B，全字段定宽 */
typedef struct { uint32_t width, height, stride, format; } gfx_info_t;
typedef struct { uint64_t pixels; uint32_t stride; uint32_t reserved; } gfx_present_req_t;
typedef struct { uint32_t x, y, w, h; } gfx_rect_t;          /* 16 B */
typedef struct {            /* 32 B；completed_rects 入 0 / 出 k */
    uint64_t pixels; uint32_t stride; uint32_t reserved;
    uint64_t rects; uint32_t count; uint32_t completed_rects;
} gfx_present_rects_req_t;
```

### `/dev/gfx0` 实现（`kernel/driver/gfx.c`）

- `gfx_init()`：`x86_64_boot_device_nodes()` 在 devfs_init 之后注册 `/dev/gfx0`（不早于 devfs）
- `gfx_ops.open`：分配未配置视图（不占视图表），返回 `file_t` + `dev_private = gfx_view_t`
- `gfx_ops.ioctl_file` 处理视图与 present 族 ioctl，校验参数后：
  - `GFX_CREATE_VIEW`：在视图表分配一个槽，写入矩形；减法形式溢出检查 `x <= fb_w && w <= fb_w - x`
  - `GFX_GET_INFO`：返回视图的 `gfx_info_t`（width/height/stride/format）
  - `GFX_PRESENT`：快照视图矩形（持锁）→ 释放锁 → 逐行 `syscall_check_user_range` + `copy_from_user_ft` → `fb_write_row`；中途中断返回 `-EFAULT`，前面行可能已更新
- `gfx_ops.release_file`：从视图表清槽，释放视图结构
- **无 mmap 回调**：用户像素缓冲始终由用户提供，不通过 mmap

### 限制（spec §2 / §4 明示）

- **没有 owner / 委托 / compositor**：任何进程可打开 `/dev/gfx0`，任何进程可继续打开 `/dev/fb`，视图矩形重叠时由 present 顺序覆盖；不提供跨进程权限隔离
- **无 vsync / page-flip（2026-09-30 基线）**：present 同步返回，QEMU stdvga 行为；2026-12-29 `DISP-1A` 起 `virtio-gpu-pci` 后端可通过 `/dev/fb`/`/dev/gfx0` 扩展能力接口启用双缓冲翻页与硬件光标，线性后端仍走同步呈现（见 [`../driver/driver.md`](../driver/driver.md)）
- **无 alpha blend**：仅 RGB32 host-endian
- **无多 fb 格式**：仅 `format=0` (32 bpp)；行跨度固定为 `width*4`
- **视图表大小固定 16**：超出需动态扩表（本阶段不做）

### 损伤区域与批量 present（2026-11-19 闭环）

roadmap P3「脏矩形与批量提交」交付（spec：`docs/superpowers/specs/2026-11-19-gfx-damage-batch-present-design.md`）：

- **`GFX_PRESENT_RECTS=0x470D`**：一次 ioctl 携带 ≤`GFX_PRESENT_RECTS_MAX`=64 个 view-local 矩形（`gfx_rect_t` 数组用户指针 + `count`），逐矩形减法式校验；任一矩形非法（或 `count==0`/`>MAX`/`reserved!=0`/`completed_rects!=0` 入向非零/rects 数组不可读）→ 整批拒绝、**零 framebuffer 写入**。批内矩形按数组顺序执行、允许重叠（后者覆盖）。单租约、单 setjmp、整批共用一个 `max_w*4` bounce。`completed_rects` IN/OUT：入 0，成功写回 `count`，失败写回失败点前完整写成的矩形数 k（best-effort，写回 fault 不改变返回值）。`gfx_present_stats` 追加 `batch=/batch_avg_ns=` 字段。
- **一次逻辑刷新最多一次提交**：terminal `display_submit` 列表路径从「每矩形一次 `GFX_PRESENT_RECT`」（≤64 次 ioctl）改为一次批量 ioctl（NULL hook 保留旧逐矩形路径做注入测试兼容）；原生 `libgui` 后端在渲染 flush 点累积本次刷新的 flush area（容量 64，满则 overflow → 整帧回退），present 点一次批量替代原整视图 present（`libgui/src/platform.c:682` 的 `gfx_present_rects()`）。静态界面两侧均为零提交。
- **复制评估（只评估不实现）**：present 路径每行两次拷贝（user→bounce memcpy + bounce→fb 宽写）。去掉 bounce、user 直写 fb 被否决：模糊 uaccess/fb 层边界、绕过 `fb_write_row_leased` 目的端校验，而收益上限小（bounce 源为 WB 内存，历史实测 fb 宽写 ≈33 ns/pixel 主导；`GFX_TEST_PRESENT_AB` 的 `copy_ns/fb_ns` 可实测占比）。批量路径已把 bounce 从每矩形一个降为整批一个。进一步降复制的正确方向是 page flip/双缓冲（另列 roadmap）。
- **验收**：hosttests（kernel 48 例含批中 fault/整批拒绝零写入/`completed_rects` 协议；libgfx 31；terminal 598；gui 15）+ QEMU 像素级（`fb_pixel_test` FRAME_BATCH 两矩形一次 ioctl，`fb_pixel_verify.py` 逐像素比对 1440×900 三步全 0 mismatch）+ `SUITE=gfx`/`terminal-present` 门禁不回归。

### Tetris 绘制流程

1. [Tetris](../../user/tetris/) 使用 `libgfx` 绘图
2. `gfx_open(0, 0, fb_info.width, fb_info.height)` 创建全屏视图（`USER_PAGE_SIZE=16 MiB` 后 5.18 MiB 缓冲能放进用户堆）
3. `gfx_fill_rect` 绘制矩形（局部坐标，从视图 (0,0) 起算）
4. 保留脏矩形 diff + clear-line flash 行为；present 一次每视觉事件（视觉更新后 / flash 后 / pause 前），不按 cell 多次 present
5. 退出时调用 `gfx_close`
6. 在 `gfx_open` 前调用 `FBIOSURRENDER`

### 构建与测试

```sh
make IMAGE_SET=games run
make IMAGE_SET=desktop run
make test-qemu SUITE=gfx
make test-qemu SUITE=gui
```

## P3 GUI 后续（规划中）

> 本节是 roadmap P3 的**技术底账**——现状、缺口与完成条件。roadmap 只保留状态指针。
> 基座（已完成）：fb ✅、fb mmap ✅、terminal 双缓冲 + alt-screen ✅、键盘扫描码 ✅、PS/2 鼠标 ✅、**libgfx + /dev/gfx0 ✅**、`libinput` ✅、Window Server（GUI-5a/5b/5c）✅、`libui` 声明式 UI ✅、terminal 窗口化（GUI-6）✅（`libgui` 已于 2027-01-01 退役）

### 功能任务（按依赖推进）

当前无剩余功能任务（GUI-4 / GUI-5a / GUI-5b / GUI-5c / GUI-6 / GUI-7 均已闭环，DISP-1 呈现加速与光栅化 SIMD 亦已闭环，详见 [`changelog.md`](../changelog.md)）。

**Craton Desktop Environment（GUI-6 专题）**按 [`GUI-6_MASTER_DESIGN.md`](GUI-6_MASTER_DESIGN.md) 推进：`GUI-6A`–`GUI-6H` 已全部闭环；`GUI-6H` 双架构 QEMU/Golden/PIE 已于 2026-12-29 验收，2026-12-31 使用 OPI6 Plus 接 7 寸屏完成真机回归与性能验收。其中 `GUI-6E` Terminal/Monitor 主题化与多实例、`GUI-6F` `/bin/files` 与 `/bin/packages`、`GUI-6G` `/bin/settings` 与 Control Center 桥接均已接入 `desktop` 软件包，实现记录见下文各节与 [`changelog.md`](../changelog.md)。

**现代化 MD3 控件与声明式 UI 框架（GUI-7 专题）**：`GUI-7A`–`GUI-7D` 已全部闭环；`libui_theme.a` 与 `libui.so` 声明式内核、MD3 黄金控件集与 `/bin/ui_gallery`、`/bin/wm_shell`/`/bin/settings`/`/bin/packages`/`/bin/files` 原生应用迁移均已完成，实现记录见下文 GUI-7A–GUI-7D 各节与 [`changelog.md`](../changelog.md)。

#### `libgui` 退役状态（2027-01-01）

- `libgui/` 源码、公共头、内部头、构建脚本与 sysroot staging 已删除；`libgui.so` 不再构建或随镜像发布。
- 依赖它的原生应用已迁移：`user/wm` 使用 `libgfx` 光标资产，`/bin/pulse` 与 `/bin/wm_gui_app` 使用 `libui.so`，`/bin/files`、`/bin/settings`、`/bin/packages`、`/bin/wm_shell`、`/bin/ui_gallery` 本来就基于 `libui.so`。
- 光标图标资产保留在 `libgfx/gfx_cursor_icon.{h,c}`（由 `tools/gen_cursor_icon.py` 从 `libgfx/assets/cursor-arrow.png` 生成）。
- 运行时库聚合包由 `config/packages/libgui/` 更名为 `config/packages/gui-libs/`（只含 `libgfx.so`、`libwm.so`、`libui.so` 与 FreeType 许可证）。
- 已删除的 `libgui` 测试：宿主 `test_gui_platform`/`test_gui_integration_suite`/`test_gui_widget_suite`/`test_gui_input_suite`/`test_gui_lifecycle`/`test_gui_windowed`/`test_gui_m3_widgets` 及 `gui-widget-public-types`/`gui_build_audit.py`/`test-gui-incremental`；QEMU `SUITE=gui`、`gui_input_test.py`、`test_gui_runner.py`；陷阱探针 `test_lvgl`/`test_gui_fault`/`test_gui_input`。分辨率/租约回归改用 `user/test_display_owner watch` / `hold`（纯 `libgfx`）。
- 仍保留 `test_gui_theme_tokens`（验证 `libgfx/gfx_tokens`）以及所有 `libgfx`/`libui`/`libwm`/`libinput` 测试。

#### terminal 窗口化的既有支撑

SIGWINCH 已闭环：PTY master `TIOCSWINSZ` 尺寸变化时派发到前台进程组（`kernel/tty/pty.c:149`）；`qemutests/test_resolution_switcher.py` 的 `pty-watch` 场景已验证前台进程收到信号并读到四个 winsize 字段。`user/terminal` 现以登录 shell（`ash -l`）启动并加载 `/etc/profile`，直写与 WM 双渲染器均已支持多参数 CSI/SGR/OSC/UTF-8、SGR 16/256/RGB 真彩、粗体、反显及独立的 alt-screen 光标保存（`5925821`..`ea6f4c2`），可直接流畅运行 `/bin/dte` 等 TUI 编辑器。`/bin/terminal` 与 `/bin/console` 在选项之后接受位置参数作为直接 `exec` 的目标程序及其参数（如 `/bin/terminal /bin/dte file.txt`、`/bin/console /bin/dte file.txt`），无位置参数时仍启动交互式 shell；`/bin/terminal --exec <cmd>` 保留经 `/bin/sh -c` 执行命令串的语义。GUI 应用描述可用 `Exec=/bin/terminal` 配合 `Arg=` 打开只支持 TUI 的程序。

### 优化与验证项

| 项 | 当前边界 / 后续工作 | 验收依据 |
|----|---------------------|----------|
| 可选能力 | 图片解码库（PNG / JPEG / ThorVG 等；随 LVGL 移除后全树无 vendored 源码，需重新引入并逐项审计；`lseek` 声明已归位到 `libc/include/unistd.h`，`pthread` v1 后端已闭环，详见 [`../libc/libc.md`](../libc/libc.md)。`FONT-2` 已引入裁剪 FreeType2 2.15.0 作为 `libgfx` TTF hinting 后端，但不提供图片解码） | 每次配置扩展重新验证构建、符号和运行时；不让可选依赖阻塞基础桌面 |

#### 帧耗时的现状边界（`WB-4` 已闭环，随 `libgui` 退役）

`WB-4` 曾为 `libgui` 提供 `gui_timing_*` 帧时序子系统；`libgui` 于 2027-01-01 退役后该接口与 `test_gui_lifecycle` 一并删除。当前时序/性能由各应用与 `libgfx`/`libwm` 层自行度量；内核侧 vsync / page flip 仍不在 P3 范围。

#### 内存池的现状边界（`WB-4` 已闭环，随 `libgui` 退役）

`libgui` 的 1 MiB 原生池、`gui_surface_t`/`gui_layer_t` 生命周期与 `test_gui_lifecycle` 已随库删除。当前 `libui` 的 16 MiB 双缓冲表面预算由 `ui/wm_bridge.h` 的 `UI_SURFACE_BUDGET_BYTES` 约束并在 `test_ui_core` 中验证；图片解码器（PNG/JPEG）仍不在本项范围。

#### 构建与版本维护的现状边界

`make test-gui-incremental` 与 `qemutests/gui_build_audit.py` 随 `libgui` 退役删除；现行保留 `make test-archive-audit`（`scripts/audit_archive_members.py`，校验 `libc/libinput/libgfx/libwm/libui` 构建目录与 staging 共 10 份归档）、`test-libc-api-audit`、`qemutests/test_build_incremental.py` 以及双架构增量/generation 测试。版本固定仍走 `thirdpart/*.manifest`（`busybox` / `doomgeneric` / `dropbear` / `dte` / `lz4` / `musl-libc-algorithms` / `posix-uefi` / `sqlite3` / `tinycc` / `zstd`——**mbedtls 与 lwip 无 manifest**，分别走 `config/mbedtls-sources.mk` 与内核网络配置；LVGL 已随 GUI-4 移除）。

### aarch64 GUI 栈

**显示基础已就绪**（2026-11-28，`DISP-1A` 2026-12-29 补齐呈现加速）：`kernel/arch/aarch64/driver/bga.c`（Bochs Display PCIe MMIO，`BAR2 DISPI +0x500`）使 `setres` / `FBIOGET_MODES` / `FBIOSET_MODE` 在 aarch64 生效，`mk/components/run.mk` 的 `AARCH64_QEMU_DISPLAY ?= bochs-display` 成为 aarch64 默认 QEMU 显示后端，`AARCH64_QEMU_DISPLAY=virtio-gpu-pci` 可切换至双架构 `virtio-gpu-pci` 驱动（批量脏区/双缓冲翻页/硬件光标）；`kernel/arch/aarch64/boot/main.c:951-958` 在 `Pos.FB_addr` 有效时注册 `/dev/fb` 与 `/dev/gfx0` 并 `gfx_init()`。

**仍缺**：

- `gfx` / `gui` / `gui-desktop` E2E 套件仍是 **x86-only**（`mk/generated/test-dispatch.mk`）；aarch64 侧已有 `aarch64-wm` / `aarch64-terminal-wm` QEMU E2E（含双架构 WM/窗口化终端 Stage 7a/7b/7c，见 [`../changelog.md`](../changelog.md#2026-12-19)）。
- 真机显示模式取证已闭环：**VideoCore 属性 mailbox 路径已落地**（2026-12-10，架构中立 `kernel/driver/vc_mbox_fb.c` + BCM2712 mailbox 传输 + `kernel/arch/aarch64/driver/rpi5_fb.c` 板级附着，见 [`../driver/driver.md`](../driver/driver.md#帧缓冲后端解耦与-rpi5-videocore-mailbox2026-12-10)），RPi5 实机 `setres -l` 已枚举 9 种模式（当前 `1920x1080 bpp=32 stride=7680`，2026-12-13）。

### 依赖链

```
P3 剩余：可选图片解码库与 aarch64 GUI 栈（gfx / gui / gui-desktop E2E 套件解禁）；
     aarch64 显示驱动 ✅（2026-11-28）、DISP-1 双架构 virtio-gpu-pci + SIMD 光栅化 ✅（2026-12-29），aarch64-wm / aarch64-terminal-wm ✅，其余基座（fb / 2D API / libgfx / libinput / libwm / libui / Window Server / terminal 窗口化）均已闭环；`libgui` 已退役
```

---

## 显示所有权协调协议（Display Ownership Protocol，2026-10-11）

> 状态：**已完成**。提供排他性前台显示控制权协调、崩溃恢复与 libgfx 接口封装。

### 架构与核心概念

1. **排他性前台（Exclusive Foreground Owner）**：
   - 同一时刻内核只允许一个活跃前台所有者（`g_owner`）。
   - 只有持有前台所有权的句柄才能通过 `GFX_PRESENT` 向物理帧缓冲提交像素，非所有者 present 立即返回 `-EACCES`。
   - 所有权在协调器中记录为打开视图的非所有权 cookie（`const void *cookie`，对应 `f->dev_private`，而非裸 PID 或 `file_t *`），支持 `dup`/`fork` 共享引用，并在最终关闭（final close，由 `gfx_release_file` 调用 `fb_owner_detach`）时触发自动清理。

2. **恢复目标（Fallback Owner）**：
   - 桌面虚拟终端（`terminal.elf`）初始化时注册为系统级 fallback 所有者（`GFX_REGISTER_FALLBACK`）。
   - 当没有前台 GUI 启动时，fallback 兼任前台所有者。
   - 当全屏应用（如 `test_gfx`、`tetris`、`fb_pixel_test`）通过 `GFX_ACQUIRE` 抢占前台时，fallback 降为后台等待态。
   - 当全屏应用主动调用 `GFX_RELEASE`、正常关闭或异常退出（SIGKILL/崩溃）由内核执行最终关闭时，前台所有权自动回退到 fallback（若无 fallback 则退回内核 console），触发终端完整重绘。

3. **libgfx 用户态封装（`libgfx/gfx.h`）**：
   - `int gfx_acquire(gfx_handle_t *h)`：前台抢占（`GFX_ACQUIRE`），成功后可调用 `gfx_present`。
   - `int gfx_release(gfx_handle_t *h)`：主动归还所有权（`GFX_RELEASE`），前台恢复至 fallback。
   - `int gfx_register_fallback(gfx_handle_t *h)`：注册为全屏 fallback 恢复目标。
   - `int gfx_get_display_state(gfx_handle_t *h, gfx_display_state_t *out)`：查询当前所有权代数及前台/fallback 状态标志。
   - `int gfx_replace_fallback(gfx_handle_t *old_h, gfx_handle_t *new_h)`：在分辨率切换等场景下原子换绑 fallback。

---

## GUI-2 输入与焦点（Input & Focus，2026-10-22 闭环）

> 状态：**已完成**。把 `/dev/keyboard` 扫描码与 `/dev/mouse` 事件接入 LVGL indev，实现光标、修饰键、按下/释放、重复、Tab 导航与控件焦点，并用**独占物理输入租约**保证同一时刻只有一个读取者。
> 设计见 [spec](../superpowers/specs/2026-10-20-gui-2-input-focus-design.md)，实施见 [plan](../superpowers/plans/2026-10-20-gui-2-input-focus.md)，验证证据见 [验证报告](../superpowers/reports/2026-10-22-gui-2-validation.md)。

### 1. 架构：输入路由与独占租约（the input lease）

`kernel/driver/input_route.c` 是 PS/2 驱动与**所有**输入字节读者之间的唯一通道，位于 `/dev/keyboard`、`/dev/mouse` 的读路径之上。它持有三样东西：

| 职责 | 说明 |
|------|------|
| **物理键状态** | 「哪些键真的按住了」的唯一权威；Caps Lock 锁存也只在这里翻转一次，NORMAL 路径的翻译器绝不二次翻转 Caps |
| **租约（lease）** | 同一时刻至多一个活跃租约，绑定一个 display view；租约存活期间所有其他文件被挡在设备外（读返回 `EBUSY`，`poll` 报 `POLLERR`） |
| **路由决定** | 一个**完整**的扫描序列（绝不半个）被发布到 NORMAL 路径或租约的 ACTIVE 路径之一 |

**两条路径**：

- **NORMAL 路径**：租约之外的普通读者（控制台 TTY 之前的历史行为），驱动把帧发布到注册的 sink。
- **ACTIVE 路径**：租约持有者的文件；队列、错误与授权全部由 route 裁决。

**锁序**：`route → NORMAL queue/poll`。route 从不取 i8042 锁、显示状态锁或显示互斥锁；NORMAL 的 read/poll 在 route 自己的临界区里完成授权、出队与 waiter 登记，因此与 publish 的竞态不会丢事件。`input_route_lease_live()` 只取 route 锁，可在显示锁下调用（锁序 `display → route`），所以「有没有租约」的两个答案永远不会分叉。

**租约与显示所有权同生共死**：`GFX_BIND_INPUT` 把调用者的 keyboard/mouse fd 绑定到调用者的 **display view**，租约因此随显示所有权一起获得与释放；绑定文件的最终关闭（final close）在内核内部撤销租约。

### 2. UAPI 布局（`kernel/include/uapi/gfx.h`）

```c
#define GFX_BIND_INPUT   0x470A   /* INOUT：绑定物理输入租约到调用者的 view */
#define GFX_UNBIND_INPUT 0x470B   /* 释放调用者自己的租约 */

typedef struct {
    int32_t  keyboard_fd;       /* +0  必需的 /dev/keyboard fd */
    int32_t  mouse_fd;          /* +4  /dev/mouse fd；-1 = 只租键盘 */
    uint32_t flags;             /* +8  v1 必须为 0 */
    uint32_t reserved;          /* +12 必须为 0 */
    uint64_t generation;        /* +16 in: 0；out: 租约代数（非零、单调递增） */
    uint32_t initial_modifiers; /* +24 in: 0；out: bit0 = Caps Lock，其余为 0 */
    uint32_t reserved2;         /* +28 in: 0；out: 0 */
} gfx_bind_input_t;              /* sizeof == 32，字段偏移由 _Static_assert 固定 */
```

- 整个结构体必须**可读且可写**，否则 `EFAULT`；结果字段（`generation` / `initial_modifiers`）进入时必须为 0。
- `mouse_fd` 只有 `-1` 表示「只租键盘」；其他负值一律 `EBADF`。
- 保留的 ABI 不动：`mouse_event_t` 仍是 **8 字节**（`kernel/include/uapi/mouse.h` 的 `_Static_assert` 固定），键盘仍是 **Set 1 原始扫描码负载**（E0 前缀键在用户态记为 `0x100 | 扫描码`）。
- 租约不靠 termios 实现：TTY 的 `ISIG` 保持开启，隔离由内核的路由层完成。

### 3. 原生 API（`libgui/include/gui/gui_input.h`）

公开 sysroot 的 GUI 树仍然**只有** `gui.h`、`gui_input.h`、`gui_platform.h` 三个头，不暴露任何 `lv_*` 类型、私有桥接头或测试注入接口。

```c
gui_input_t *gui_input_create(gui_platform_t *platform, const gui_input_config_t *cfg);
void         gui_input_destroy(gui_input_t *input);
int          gui_input_get_pollfds(gui_input_t *input, struct pollfd out[2]);
bool         gui_input_has_mouse(const gui_input_t *input);
int          gui_input_dispatch(gui_input_t *input, const struct pollfd *fds, unsigned count);
void         gui_input_set_key_handler(gui_input_t *input, gui_key_handler_t handler, void *userdata);
void         gui_input_set_pointer_handler(gui_input_t *input, gui_pointer_handler_t handler, void *userdata);
```

- `gui_input_config_t.mode`：`GUI_INPUT_DEVICES`（真实设备，**独占物理输入租约**，读 `/dev/keyboard` 与 `/dev/mouse`）或 `GUI_INPUT_SYNTHETIC`（合成输入，不打开设备、不占租约）。真实设备只允许屏幕平台，合成输入只允许离屏平台。
- `gui_input_get_pollfds()` 顺序固定为 keyboard、mouse；fd 只可借用，不得 read/close。
- `gui_input_dispatch()` 只读取与入队，不渲染；应用持有主循环。
- 所有权：输入对象挂接在平台上，`gui_platform_destroy()` 会自动销毁它；要自己掌控生命周期必须**先**销毁输入再销毁平台。
- 事件类型：`gui_key_event_t`（`physical_key` / `modifiers` / `codepoint` / `action`）与 `gui_pointer_event_t`（`x` / `y` / `buttons` / `changed_buttons` / `wheel`）。`codepoint` 只可能是 ASCII 字符或 0，绝不会是 LVGL 的按键常量。
- **回调先于控件路径**：`gui_key_handler_t` 返回 false 的事件才会继续送进 LVGL keypad。因此存在一处应用可见 / 控件可见的分歧——当 LVGL 侧的重新就绪协议尚未完成时，控件路径**不会**收到该键，但回调已经看到了它的 DOWN。需要「键一定到达控件」的应用必须等重新就绪后再让用户重新按下。
- 焦点组（`gui_input_focus_*`）是 **libgui 私有**的：应用不直接登记可聚焦控件，焦点由 libgui 内部的焦点组维护（容量 64，focus outline 宽 2 像素）。

### 4. errno 表面

**内核绑定（`GFX_BIND_INPUT`）**：

| errno | 含义 |
|-------|------|
| `EFAULT` | 结构体不可读且可写 |
| `EBADF` | 描述符越界、未打开，或 `mouse_fd` 是 -1 以外的负值 |
| `EINVAL` | 描述符不可读 / 不是输入设备，保留字段或结果字段非 0，或 view 未配置 |
| `EACCES` | 调用者不是显示所有者 |
| `ESTALE` | view 已失效（显示已易主） |
| `EBUSY` | 已经存在一个租约 |
| `EAGAIN` | 显示尚未初始化 |
| `EIO` | 显示后端失败 |
| `ENODEV` | 本内核没有输入路由（无 PS/2 链路） |

**ACTIVE 路径的带外错误**（字节流本身保持原始 Set 1 负载）：

| errno | 语义 | 粘性 |
|-------|------|------|
| `EOVERFLOW` | ACTIVE 流不可信：要么一个序列没能装进 ACTIVE 队列（**数据流有丢失**），要么一个序列跨越了 epoch 边界被吞掉（消费者的**键状态**可能已与物理状态分叉） | 整个租约生命周期内粘住：read 与 poll 都持续报告它，直到应用交还租约并重新绑定（新租约从已知一致状态开始） |

**libgui 用户态 API**：

| errno | 出现位置 |
|-------|----------|
| `EINVAL` | `gui_input_create()`：平台为空 / 平台已死 / 已挂接输入 / mode 非法 / 模式与平台不匹配；`gui_input_dispatch()`：fd 不属于本对象、`count > 2`、`(fds == NULL && count != 0)`；`gui_input_get_pollfds()`：参数为空；`gui_input_set_*_handler()`：input 为 NULL |
| `EBUSY` | `gui_input_create()`：该平台已挂接一个输入对象 |
| `EBADF` | 已停止的输入对象上的 `gui_input_dispatch()` / `gui_input_get_pollfds()` |
| `EOVERFLOW` | libgui 自己的 512 项 FIFO 满时入队 |
| `EIO` | 鼠标记录长度不是 `sizeof(mouse_event_t)` 的整数倍；绑定失败且内核未给出 errno 时的兜底 |
| `ESTALE` | dispatch 时设备出现 `POLLHUP` |
| `EAGAIN` | 内核返回 `EAGAIN`：本轮读完了，不是错误 |

`gui_input_create()` 失败时会**回滚**已做的步骤（关 fd、摘除显示绑定）并把最初失败的 errno 原样带回。

### 5. 恢复路径

| 事件 | 表现 | 恢复 |
|------|------|------|
| 显示所有权丢失（非前台） | `gfx_get_display_state()` 报 `EACCES`，`GUI_STATUS_LOST_OWNERSHIP` | 应用应交还租约并退出输入循环 |
| 租约被内核撤销（owner 进程死亡 / 文件最终关闭） | 内核在 route 内部撤销租约；租约随显示 view 一起释放 | 键盘立刻回到 NORMAL 路径，控制台 TTY 恢复；下一个客户端可以重新绑定 |
| 租约被抢占（新 owner 绑定） | 旧 owner 的租约代数不再匹配 | 旧 owner 的后续操作得到 `ESTALE` / `EACCES`，非零退出 |
| 队列溢出 | `EOVERFLOW` | 数据流已丢失，**不可恢复**；消费者必须重新同步键状态 |
| 跨 epoch 的序列 | `EOVERFLOW`（与队列溢出同一个 errno） | **不可恢复**：租约必须交还并重新绑定；新租约从已知一致状态开始 |
| owner 崩溃（SIGKILL / LVGL fatal / Ctrl-Q） | 内核 final-close 回收租约 | 终端与键盘一并回到正常状态（不留幽灵点击） |

### 6. 固定容量与限制（明示边界）

- **FIFO 固定 512 项**；每轮 dispatch 最多读 **256 个键盘字节**、**64 个鼠标事件**；每步最多投递 **256 项**。
- 软件重复：**首次延迟 400 ms、之后 40 ms**；每步最多产生一个到期重复，无补发风暴。
- Ctrl/Alt 从无到有会**取消旧活动键**，释放后不恢复。
- 指针 **1 计数 = 1 像素**；光标是程序绘制的固定 **12×18** 箭头，热点 **(0,0)**，不引入图片 / 字体依赖；**垂直滚轮每刻度 32 px**，到边界时余量传播给父滚动容器，无可用目标则完全不动作。
- **单活动键（single active key）**：LVGL 控件路径一次只跟踪**一个**活动键。新键的 DOWN 会先取消旧活动键（`gui_input_lvgl_cancel_key()`），此后**迟到的不匹配释放被拒绝**，不会误释放别的键。因此同时按住两个普通键时，只有最后一个能作用于控件；这不是丢事件，而是「一个活动键」语义的直接后果。
- 每进程单 platform、每 platform 至多一个 input；单 UI 线程，应用持有主循环。
- 合成输入（`GUI_INPUT_SYNTHETIC`）只用于离屏平台，不接触设备、不占租约。

### 7. 构建/测试入口

```sh
# 聚焦的宿主 CASE（单一列表 GUI_HOST_REGISTERED_CASES）
make PROFILE=x86_64-clang test-gui-host CASE=input-decode
make PROFILE=x86_64-clang test-gui-host CASE=all

# QEMU E2E：12 个场景 × SMP 1/2 = 24 个结果
make PROFILE=x86_64-clang test-qemu SUITE=gui
```

`CASE` 的合法取值（`libgui` 退役后保留项）：`devfs-input`、`input-frame`、`input-route`、`desktop-state`、`desktop-shell`、`desktop-audit`（全部从仓库根 make 入口运行，不使用 `make -C hosttests`）。`desktop-*` 落到 `test_desktop_suite`；其余 GUI/输入测试通过 `test_gfx_*`、`test_ui_*`、`test_wm_*`、`test_libinput`、`test_terminal_suite` 等独立目标运行。

## GUI-3 Material 风格桌面（2026-10-24 闭环）

### 1. 范围与边界

用 LVGL 重写 `user/desktop`，把「Material 风格」从**画出来的像素**变成**可核验的设计系统**：

| 做 | 不做 |
|----|------|
| 单一令牌表驱动颜色 / 字号 / 间距 / 圆角 / elevation / 六类交互状态 | 深色主题、主题切换（色彩**角色**结构已做对，将来加一套角色表即可） |
| 状态栏、启动器、应用抽屉、基本设置 | 窗口系统：没有最小化 / 最大化 / 关闭，没有标题栏边框，没有 Z-order |
| 四个**壳内应用**（文件 / 终端 / 系统 / 设置） | fork/exec 子进程应用、显示所有权与输入租约交接 |
| 键鼠一律走 GUI-2 的输入通道 | 直接 `open("/dev/keyboard")` / `open("/dev/mouse")` |

**应用语义**（§6 明确写入 spec 并由断言钉住）：

- **启动** = `HOME → APP(id)` 的**整屏替换**：旧表面的控件树销毁，新表面从零构建。
- **退出** = 销毁应用表面，回到 `HOME`。
- **全屏切换** = 整屏替换，**不存在窗口化中间态**。
- 应用状态（终端命令行与历史、文件浏览器当前目录）存在**外壳持有的 C 变量**里，不寄居在会被销毁的控件树中。

### 2. 设计系统与原生控件体系（libgui）

`libgui` 提供了无 LVGL 符号暴露的原生控件系统、布局树、外观样式与统一焦点引擎。所有已发布公共头均位于 `libgui/include/gui/`，内部私有头与实现位于 `libgui/internal/` 和 `libgui/src/`。

| 文件 | 作用 | 对外可见性 |
|------|------|------------|
| `libgui/include/gui/gui.h` | 统一聚合头（包含平台、输入、主题、控件、布局、事件、焦点） | **公共**（纯 C，无 LVGL 符号） |
| `libgui/include/gui/gui_platform.h` | 平台生命周期与主循环（创建/销毁/tick/step/像素读取） | **公共**（纯 C，无 LVGL 符号） |
| `libgui/include/gui/gui_input.h` | 物理输入与合成事件分发 | **公共**（纯 C，无 LVGL 符号） |
| `libgui/include/gui/gui_theme.h` | 设计系统令牌表（32 色彩角色、5 级字号、5 档间距/圆角、elevation） | **公共**（纯 C，无 LVGL 符号） |
| `libgui/include/gui/gui_widget.h` | 原生控件句柄与种类声明（容器、标签、按钮） | **公共**（纯 C，无 LVGL 符号） |
| `libgui/include/gui/gui_layout.h` | 盒模型与流式布局声明（横向/纵向/无排布，尺寸模式，内边距与间距） | **公共**（纯 C，无 LVGL 符号） |
| `libgui/include/gui/gui_event.h` | 业务事件回调模型（处理 `GUI_EVENT_ACTIVATE` 按钮激活） | **公共**（纯 C，无 LVGL 符号） |
| `libgui/include/gui/gui_focus.h` | 统一焦点引擎 API（焦点登记、注销、移动、设置、查询、初始策略） | **公共**（纯 C，无 LVGL 符号） |
| `libgui/internal/gui_widget_private.h` | 控件树私有结构、LVGL 对接绑定及生命周期管理 | libgui 内部 |
| `libgui/internal/gui_platform_private.h` | 平台私有状态、显示驱动与定时器链表 | libgui 内部 |
| `libgui/internal/gui_input_private.h` | 输入设备私有状态与 PS/2 队列 | libgui 内部 |
| `libgui/src/widget.c` | 原生控件创建、生命周期与父子关系维护 | libgui 内部 |
| `libgui/src/layout.c` | 流式排布与尺寸对齐算法及计算 | libgui 内部 |
| `libgui/src/appearance.c` | 主题令牌向原生控件样式的映射与应用 | libgui 内部 |
| `libgui/src/event.c` | 事件队列与回调分发 | libgui 内部 |
| `libgui/src/focus.c` | 统一焦点公共接口包装与模式锁定校验 | libgui 内部 |
| `libgui/src/input_focus.c` | 统一焦点引擎实现（单一登记表、选择提交、双向移动、自动摘除） | libgui 内部 |
| `libgui/src/platform.c` | 平台初始化/销毁、主题装载与帧呈现 | libgui 内部 |
| `libgui/src/tick.c` | 高精度时间戳与 tick 推进 | libgui 内部 |
| `libgui/src/input.c` / `input_*.c` | 输入路由驱动、按键状态与 LVGL 输入桥接 | libgui 内部 |
| `libgui/src/theme.c` / `theme_apply.c` | 令牌表实现与 LVGL 主题套用 | libgui 内部 |
| `libgui/src/cursor_icon.c` | 硬件/软件光标像素图标渲染 | libgui 内部 |

**容量与对象所有权约束**：
- **容量上限**：单一平台实例最大支持 **1024 个活动控件**（`GUI_WIDGET_MAX_COUNT = 1024`）与 **128 个可聚焦项**（`GUI_FOCUS_MAX_ITEMS = 128`）。超出时返回错误并设置 `ENOSPC`，不触发内核 panic 或越界写。
- **对象所有权**：采用严格树形层级 `Platform -> Root Widget Tree -> Child Widgets`。父控件销毁时自动级联销毁所有子控件。
- **自动摘除**：控件销毁（`gui_widget_destroy()`）时若已登记焦点，统一焦点引擎会自动将其从焦点登记表中安全摘除并更新活跃焦点，绝不残留野指针。

**公共 API 刻意保持 LVGL 无关**：sysroot 的已发布头有一条硬约束（`qemutests/gui_build_audit.py`）——**任何**已发布头不得出现 LVGL 符号。控件句柄采用**值类型结构体**（`typedef struct { uint64_t id; } gui_widget_t;`，仅封装一个 64 位进程全局单调递增的身份号），非指针，调用方无法伪造或强转底层指针；焦点管理直接针对 `gui_widget_t` 原生控件句柄进行登记（不存在 `gui_focus_target_t` 间接类型）。原生控件仅支持三种基础种类（`GUI_WIDGET_CONTAINER`、`GUI_WIDGET_LABEL`、`GUI_WIDGET_BUTTON`），布局仅支持三种流式排布（`GUI_FLOW_NONE`、`GUI_FLOW_ROW`、`GUI_FLOW_COLUMN`）。

主题必须与平台**同生共死**：`gui_platform_destroy()` 的顺序固定为「先清空控件树与焦点表 → 再删 display → 拆主题 → 最后 `lv_deinit()`」（反序会 use-after-free）。

### 3. 外壳结构

```
user/desktop/
  desktop_state.{c,h}    纯 C 状态机（HOME / DRAWER / SETTINGS / APP），与 LVGL 无关
  desktop_registry.{c,h} 应用注册表（纯 C 数据；accent 用角色，不写死颜色）
  desktop_shell.{c,h}    外壳：表面、状态栏 / 启动器 / 抽屉 / 设置、焦点模型
  desktop_apps.{c,h}     四个壳内应用
  desktop.c              主入口：libgui 平台 + GUI-2 输入 + 主循环
```

- **迁移只发生在主循环**：UI 回调只**投递意图**（`desktop_shell_request()`），由外壳在主循环里串行执行。LVGL 回调期间销毁控件树是未定义行为，因此设置项变更也走同一条投递通道。
- **状态机不携带 app id**：四个表面状态是纯函数可穷举的；「哪个应用在跑」由外壳记在 `shell->current_app`。
- **表面恒为全屏**，应用表面根对象覆盖整个显示区。

### 4. 键盘契约与统一焦点模型（GUI-2b）

| 键 | 行为 |
|----|------|
| `Tab` / `Shift+Tab` | 在当前表面的原生焦点项之间循环前进 / 后退（由 `gui_focus_move(input, GUI_FOCUS_FORWARD / BACKWARD)` 统一驱动） |
| `Enter` | 激活当前焦点项（派发 `GUI_EVENT_ACTIVATE`） |
| `ESC` | 返回上一级目录（Files 应用）或退出应用返回主屏 |
| 方向键 / 快捷键 | 交由当前获得焦点的控件或当前应用分发处理 |
| 可打印字符 | 交给当前应用（终端消费并回显） |

**统一由 libgui 公共焦点引擎承载**：
在 GUI-2b 之前，桌面外壳曾临时自建过一套第二焦点模型（`desktop_shell_focus_*`）。随着 GUI-2b 原生控件与统一焦点引擎闭环，该重复模型已**彻底删除**：
1. **单一事实来源**：所有界面焦点（状态栏快捷项、启动器网格按钮、应用抽屉按钮、设置选项、壳内应用操作按钮）均通过 `gui_focus_register(input, widget, policy)` 注册到 `libgui` 的统一焦点引擎中。
2. **生命周期与防悬挂**：当表面切换或应用退出时，旧表面的控件树整体销毁；`gui_widget_destroy()` 会自动安全地注销其所有子控件的焦点登记，并在当前焦点项被销毁时按后继规则重新建立有效焦点或置空，绝无野指针残留。
3. **视觉一致性**：获得焦点的原生控件进入 focus 交互状态，由 Material 风格引擎统一绘制 2px primary 轮廓焦点环；失焦恢复默认外观。桌面外壳与应用业务无需手绘焦点环。

### 5. 界面文案用 ASCII（不是中文）

GUI-3 只启用 Montserrat（12/14/16/20/24），**没有汉字字形**——中文文案会整片渲染成方框。spec 已把「中文字体」划归 **GUI-4 字体与资源**，因此 GUI-3 的界面文案一律用 ASCII（`Files` / `Terminal` / `System` / `Settings`）。这是**已知边界**，不是遗漏。

### 6. 验证

| 层次 | 手段 | 覆盖 |
|------|------|------|
| 令牌 / 主题 | `hosttests/cases/test_gui_integration_suite.c`（theme / theme-apply 组） | 令牌取值、非法枚举、五类交互状态 |
| 状态机 | `hosttests/cases/test_desktop_suite.c`（状态机组） | 迁移集合穷举 |
| 外壳与像素 | `hosttests/cases/test_desktop_suite.c`（外壳与像素组） | 表面像素、四个应用逐一启动 / 全屏 / 退出、终端消费字符、退出后焦点仍可导航 |
| 光标与壁纸 | `tools/tests/test_cursor_icon.py`、`hosttests/cases/test_desktop_suite.c`、`qemutests/gui_desktop_test.py` | 生成物与生成器一致（`--check`）、五种壁纸映射逐一钉住、QEMU 截图里壁纸是 `#D8D2E4` 且屏幕中心能看到深色箭头光标 |
| 静态审计 | `hosttests/cases/test_desktop_suite.c`（静态审计组） | 禁颜色字面量、禁裸字号、禁手绘 primitive、禁直开设备、禁私有头、禁窗口装饰标识 |
| QEMU 端到端 | `qemutests/gui_desktop_test.py`（`SUITE=gui-desktop`） | 冒烟、桌面接管显示、真实 PS/2 按键启动应用并返回、杀掉桌面后 guest 仍存活；SMP 1/2 |
| 门禁收尾 | `qemutests/test_gui_desktop_runner.py` | 收尾必须真的杀掉 QEMU；信号路径必须杀掉进程组；子进程随父进程而死（PDEATHSIG） |

```sh
make PROFILE=x86_64-clang test-gui-host CASE=theme
make PROFILE=x86_64-clang test-gui-host CASE=theme-apply
make PROFILE=x86_64-clang test-gui-host CASE=desktop-state
make PROFILE=x86_64-clang test-gui-host CASE=desktop-shell
make PROFILE=x86_64-clang test-gui-host CASE=desktop-audit
make PROFILE=x86_64-clang test-qemu SUITE=gui-desktop
```

**门禁收尾有防孤儿契约。** QEMU 持有磁盘镜像的**写锁**（`-snapshot` 模式也一样），一个活着的孤儿 QEMU 会让后续的 `make run` 报 `Failed to get "write" lock / Is another process using the image [...]/disk.img`。因此门禁的三层保障缺一不可：

1. **正常收尾**：`DesktopCaseRunner.close()` 调真实的 `ProcessSession.close()`（不是别的方法名），收尾失败只记录不抛出，但记录必须显眼。
2. **信号路径**：SIGINT / SIGTERM 触发时**无锁硬杀**在跑的 QEMU 进程组（`SIGKILL` 不可捕获），再退出。
3. **内核兜底**：`ProcessSession` 的 `preexec_fn` 装上 `PR_SET_PDEATHSIG`，父进程被 SIGKILL 或崩溃时由内核杀掉 QEMU。

对应回归在 `qemutests/test_gui_desktop_runner.py`，其中一条用的假 session **只有 `close()`、故意没有 `cleanup()`**，把当初那个方法名笔误钉死。

### 7. 指针光标与壁纸

- 光标是一张 16×24 的 ARGB8888 **图像资源**（`libgfx/gfx_cursor_icon.c`），
  由 `tools/gen_cursor_icon.py` 从 `libgfx/assets/cursor-arrow.png` 离线
  生成；运行时用 `lv_draw_image` 1:1 绘制，不引入图片解码器。
- 光标颜色（填充 `#1A1C1E` + 描边 `#FDFCFF`）**烘焙在像素里**，不在令牌
  表里：光标是系统级控件，且「深主体 + 浅描边」是它在任意底色上都可见
  的前提。将来换主题若要改光标颜色，出路是把资源拆成填充 / 描边两张遮罩
  分别上色。
- 壁纸由新增的色彩角色 `surface_dim`（`#D8D2E4`）承载；`surface` 的值不变。
  壁纸设置项的标签按明度排成 `Standard / Light grey / Grey / Dark grey /
  Deepest`。

---

## 原生开发者工作台闭环（WB-2，2026-12-19）

> 状态：**实现与宿主/双架构 ELF/目录门禁已落地**（双架构 QEMU E2E 待 Clang 16+ + 完整子模块环境补跑闭环）。设计文档见 `docs/superpowers/specs/2026-12-19-wb2-dev-workbench-design.md`。

### 1. 跨窗口文本剪贴板 IPC（`wm_proto` v1 `WM_CAP_CLIPBOARD`）

- 保持 `WM_PROTO_VERSION = 1` 不变，在 `HELLO_ACK.caps` 中通过 `WM_CAP_CLIPBOARD`（`1u << 1`）协商剪贴板能力，未支持客户端静默忽略。
- 新增 4 条协议消息：`WM_MSG_CLIPBOARD_SET`（C→S）、`WM_MSG_CLIPBOARD_GET`（C→S）、`WM_MSG_CLIPBOARD_DATA`（S→C，含 `generation` 与 UTF-8 文本 payload，上限 `WM_CLIPBOARD_MAX_BYTES = 65536`）、`WM_MSG_CLIPBOARD_CHANGED`（S→C 广播通知）。
- 剪贴板数据由 `user/wm` 合成器统一持有，源客户端断开连接后内容仍保留；`--probe` 额外导出 `clip_gen` 与 `clip_len`。

### 2. 窗口化终端剪贴板、鼠标拖拽选区与 OSC 52（`user/terminal`）

- **快捷键与选区**：`Ctrl+Shift+C` 复制当前鼠标拖拽选区，`Ctrl+Shift+V` 从合成器剪贴板粘贴至 PTY（`PTY_TX_CAP = 8192`），普通 `Ctrl+C` 保持 SIGINT 语义不变；选区提取自动裁剪行尾空格并按 UTF-8 码点边界安全截断。
- **OSC 52**：支持 `ESC ] 52 ; c ; <base64> BEL/ST` 写入剪贴板（惰性堆分配 `osc_buf`、严格 RFC 4648 Base64 校验、拒绝 `?` 读查询以防未授权窃取）。
- **`--probe` 观测**：新增 `clipboard_copies` 与 `clipboard_pastes` 计数。

### 3. 工作台虚拟控制节点（`/dev/wm/resize`、`/dev/wm/clipboard` 与 `/bin/wmclip`）

- 双架构内核在 `gfx_init()` 中发布 `/dev/wm/resize` 与 `/dev/wm/clipboard`；未绑定合成器服务时打开返回 `ENODEV`，服务换代后旧描述返回 `ENODEV`。
- `/dev/wm/resize`：读取返回当前焦点本机窗口（`NORMAL`、`DECORATED`、`RESIZABLE`）的已提交内容宽高 `W H\n`；写入最多 32 字节、两个无前导零 ASCII 十进制正整数（单空格分隔，允许末尾一个 LF）。最小 96×64，上限取工作区与 `WM_MAX_SURFACE_DIM` 较小值及单槽 64 MiB。写入成功表示 `WM_EVT_CONFIGURE` 已入队目标连接，实际尺寸由客户端提交缓冲决定。
- `/dev/wm/clipboard`：单次 `write` 独立原子替换剪贴板（上限 3840 字节，MIME 0，不附加 NUL，超长返回 `E2BIG`）；清空通过写端 `WM_CTL_CLEAR`（`0x5701`）ioctl。
- `/bin/wmclip`：无参数时从 stdin 聚合至 EOF（上限 3840 字节，超长或读错误时不提交），空输入或 `--clear` 执行清空；随 `desktop` 包发布。
- 在 `dte` 中通过 ash 文件重定向调用：`exec -s /bin/ash -c '/bin/wmclip < /tmp/notes.txt'`、`exec -s /bin/ash -c 'cat /dev/wm/clipboard > /tmp/from-clip.txt'`、`exec -s /bin/ash -c 'echo 640 400 > /dev/wm/resize'`。

### 3. 窗口化系统监控面板（`/bin/pulse`）

- `/proc/stat` 采集上限扩展为 `MONITOR_MAX_CPU = 64`、`MONITOR_STAT_CAP = 8320`（`uint64_t seen_cpu` + 堆分配缓冲），兼容 `aarch64` / `x86_64` 多核拓扑。
- `user/monitor/` 的两个入口共用 `collect.c` 和 `model.c`。桌面包提供 `/bin/pulse`，由桌面启动器直接运行。应用包提供 `/bin/monitor`，支持 TTY 和 `--samples N` 纯文本输出。
- `pulse` 使用 `libui.so` 和 `libwm`，每秒按 `CLOCK_MONOTONIC` 采样一次。总览显示 CPU、内存最近 60 次采样、温度和前 12 个进程。图表右侧为最新值，缺失数据留空。窗口宽度低于 540 dp 时两张图上下排列。CPU 页显示全部核心及利用率，进程页按 CPU 占用排序并按可见范围绘制列表。
- 用 `1/2/3` 或 `Tab` 切换页面，`t` 切换明暗主题，`q`、关闭按钮、`SIGINT` 或 `SIGTERM` 退出。支持 `--socket`、`--width`、`--height`、`--title`、`--instance`、`--seed`、`--dark 0|1`、`--light`、`--tab overview|cpu|procs` 和 `--samples N`。用 `--probe PATH` 写出采样轮次、CPU 和进程数量、窗口尺寸、主题、标签页及实例编号。

### 4. 双架构 E2E 门禁入口

- `qemutests/wm_e2e_test.py` 与 `qemutests/terminal_wm_e2e.py` 均支持 `--arch {x86_64,aarch64}` 与 `--qemu`（`aarch64` 使用 `bochs-display` + `usb_input="direct"` + `modern_virtio_mmio=True`）。
- `terminal_wm_e2e.py` 新增 Stage 7a（跨窗口复制/粘贴 + 源客户端断连持久化）、7b（`/bin/dte -V` + OSC 52 粘贴 C 源码并 `/bin/tcc` 编译运行）与 7c（`/bin/pulse --probe` 实时采样与退出）。
- Make 入口：`make PROFILE=x86_64-clang test-qemu SUITE=wm`、`make PROFILE=x86_64-clang test-qemu SUITE=terminal-wm`、`make PROFILE=aarch64-clang test-aarch64-wm`、`make PROFILE=aarch64-clang test-aarch64-terminal-wm`。

---

## 网络透明 `wm_proto` v2 与主力机原生 SDL2 Viewer（WB-3，2026-12-19）

> 状态：**实现与宿主双套件集成测试 / 双架构 ELF / 目录门禁已落地**。设计文档见 `docs/superpowers/specs/2026-12-19-wb3-wm-proto-network-transport-design.md`，实施计划见 `docs/superpowers/plans/2026-12-19-wb3-wm-proto-network-transport.md`。

### 1. 传输抽象与无显示器远程工作流

- `libwm` 的 `wm_connect()` 同时支持本地 `AF_UNIX`（`NULL` / `/path` / `unix://...`，沿用 v1 零拷贝 SHM 路径零退化）与 TCP 端点（`tcp://<ipv4|localhost>:<port>`，自动协商 `WM_PROTO_VERSION_V2 = 2` 及 `WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS | WM_CAP_CLIPBOARD`）。
- 当 RPi 5 等目标板未接显示器（`/dev/fb` 未注册、无需运行板端 `user/wm`）时，主力机只需运行原生 `tools/wm-viewer` 并通过 Dropbear SSH 反向端口转发（`ssh -R 127.0.0.1:7100:127.0.0.1:7100 root@<rpi5>`，已开启 `DROPBEAR_SVR_LOCALTCPFWD=1` / `DROPBEAR_SVR_REMOTETCPFWD=1`），在目标板执行 `WM_SOCKET=tcp://127.0.0.1:7100 /bin/terminal --windowed` 或 `/bin/pulse` 即可在主力机直接以原生窗口渲染并交互操作。
- 若目标板同时运行本地 `user/wm`，可通过 `wm --listen-tcp 127.0.0.1:7100` 开启可选 TCP 监听，与本地 `AF_UNIX` 客户端并发共存；TCP 客户端严禁 SHM 挂载（统一返回 `WM_ERR_PERMISSION`）并受每客户端 64 MiB inline 像素预算约束。

### 2. LZ4 脏矩形增量帧与双缓冲防残影

- `libwm` 内嵌单 TU `libwm/src/wm_lz4.c`（封装 `$(STAGING_DIR)/lz4/usr/include/lz4/lz4.c` 并隐藏全部 `LZ4_*` 符号，仅导出 `wm_proto_lz4_compress` / `wm_proto_lz4_decompress`，`libwm.so` 保持仅依赖 `/lib/libc.so`）。
- Inline 模式下 `wm_surface_damage()` 将脏矩形**双槽位同步记录**到 slot 0 与 slot 1，消除双缓冲交替提交时的陈旧像素残影；`wm_surface_commit()` 按最大 60 KiB 水平条带切分，LZ4 压缩严格缩小时发 `WM_PIXEL_ENC_LZ4`，不可压缩噪声自动回退 `WM_PIXEL_ENC_RAW`。

### 3. 主力机原生 Viewer（`tools/wm-viewer/`）构建与运行

- **完整 SDL2 模式**（主力机安装 `libsdl2-dev` / `sdl2`）：
  ```bash
  make wm-viewer
  ./build/tools/wm-viewer/wm-viewer --listen 127.0.0.1:7100
  ```
- **Headless / CI 冒烟模式**（无需 SDL2，支持 `--dump-ppm <dir>` 与 `--max-frames <n>`）：
  ```bash
  make wm-viewer-headless
  ./build/tools/wm-viewer/wm-viewer-headless --listen 127.0.0.1:7100 --headless --dump-ppm /tmp/frames --max-frames 1
  ```
- **端到端宿主机集成测试**：`hosttests/cases/test_wm_tcp.c`（`gui.wm.tcp_transport`）同时覆盖 `libwm <-> user/wm`（Sub-suite A）与 `libwm <-> wm_viewer_core`（Sub-suite B）。
- **客户端自绘装饰**：SDL2 窗口统一使用无边框窗口，`WM_SURFACE_FLAG_DECORATED` 的 surface 由 `wm_viewer_chrome` 布局并绘制 24px 标题栏 + 2px 边框（四角统一直角，配色对齐 `user/wm` SSD；标题栏文字/关闭按钮使用 FreeType LCD 次像素抗锯齿字形）；支持标题栏拖动、关闭按钮、右下角 `RESIZABLE` 握柄、焦点状态刷新与内容坐标换算。`wm_viewer_core`、`wm_proto` 与 headless PPM 输出不变。Linux 同时存在 `DISPLAY` 与 `WAYLAND_DISPLAY` 且未显式设置 `SDL_VIDEODRIVER` 时优先使用 X11/XWayland（SDL2 Wayland 不允许客户端移动无边框窗口，否则标题栏拖动无效）。

---

## 分层表面、工作区与独立壁纸（OSREF-2 ②）

### 1. 协议与能力协商

- **`WM_CAP_LAYERS = 1u << 4`**：`libwm` 在 `AF_UNIX` v1 与 TCP v2 `HELLO` 中请求该能力位，`user/wm` 仅在客户端请求时回送。原生 `tools/wm-viewer` 不宣告该能力位，客户端对其调用 `wm_surface_create_layer()` 在本地直接返回 `NULL` / `errno = ENOTSUP`，不发帧、不分配对象，可回退到旧 `wm_surface_create()`。
- **`WM_REQ_CREATE_LAYER_SURFACE = 0x0010`**：沿用 88 字节定长小端布局（`surface_id`, `width`, `height`, `flags`, `layer`, `exclusive_zone`, `title[64]`），头部 `object_id` 必须为 0。旧 `WM_REQ_CREATE_SURFACE` 的 88 字节布局与零保留字段保持不变。
- **角色与静态约束**（`wm_proto_validate_layer()`）：

| `layer` | 允许 `flags` | 尺寸与位置 | `exclusive_zone` | 输入资格 |
| --- | --- | --- | --- | --- |
| `WM_LAYER_BACKGROUND` (0) | `0` | 屏幕尺寸，原点 | `0` | 仅绘制（被动） |
| `WM_LAYER_NORMAL` (1) | `DECORATED` / `RESIZABLE` 任意组合 | 级联与 SSD 规则 | `0` | 指针 + 键盘 + grab |
| `WM_LAYER_TOP` (2) | `0` | 全屏宽，高 `1..H`，顶边 | `0` 或等于高度（且 `H >= 90`、`zone <= H - 90`） | 仅指针（不抢焦点、不可 grab） |
| `WM_LAYER_OVERLAY` (3) | `0` | 宽高 ≤ 屏幕，居中向下取整 | `0` | 指针 + 键盘 + grab |

- 全场景同时最多允许一个正 `exclusive_zone` 对象；创建时占用名额，首次成功 `COMMIT` 时更新 `work_top`，销毁或断连释放名额。
- 维数上限 8192，单槽及 TCP 每连接 inline 上限 64 MiB；非 `NORMAL` 角色创建后尺寸固定，本地 `wm_surface_resize()` 返回 `EINVAL`，服务端在所有 `ATTACH` 路径拒绝尺寸不符的缓冲并关闭随帧收到的 `fd`。
- 完整帧错误沿用 `WM_EVT_ERROR`：长度错误、非零头 `object_id`、重复 `surface_id` 返回 `PROTOCOL`；未协商能力返回 `PERMISSION`；字段或名额冲突返回 `INVALID_ARG`；场景容量或 TCP 预算不足返回 `NO_MEMORY`。

### 2. 场景层叠、工作区与裁剪

- 单一 `z_order` 数组从底到顶依次为：被动 `BACKGROUND`、旧 `WM_SURFACE_FLAG_BACKGROUND` 桌面、`NORMAL`、`TOP`、`OVERLAY`。`wm_scene_raise()` 仅允许 `NORMAL` 与 `OVERLAY` 在本组内提升。
- `work_top` 变化时夹取所有 `NORMAL` 窗口的 `frame_y` 到 `[work_top, max(work_top, H - 24)]`，取消进行中的 SSD 交互并标记全屏损伤。
- 渲染、遮挡裁剪、命中与内容损伤统一经 `wm_scene_visible_frame()` 与工作区相交，源像素偏移仍相对未裁剪内容原点计算。

### 3. 独立壁纸客户端（`/bin/wm_wallpaper`）与 shell 启动

- 图像解码与缩放（JPEG / BMP / PPM，`cover` / `contain` / `stretch` / `center`）位于 `user/wm_wallpaper/`，不链接进 `user/wm`。
- 命令接口：`/bin/wm_wallpaper --socket PATH --wallpaper PATH --wallpaper-mode MODE [--explicit] [--parent-fd N]`（默认 `/tmp/wm.sock`、`/usr/share/wallpapers/default.jpg`、`cover`）。禁止 TCP 端点；`--parent-fd` 读端在父进程退出/管道关闭（EOF/HUP）时触发客户端清理退出。
- `user/wm` 是纯合成器，不再 fork 任何子进程、不自动启动壁纸，也不再接受 `--wallpaper`/`--wallpaper-mode`/`--no-wallpaper`/`--exec`。
- `/bin/desktop` 是受信任的单进程 shell（wm 客户端），内部模块化（2026-12-27 起由 `GUI-6D` 的 `/bin/wm_shell` 取代，以下为当版历史记录）：
  - 顶栏 `TopBar`：TOP 层，`W×32`，贴顶，`exclusive_zone=32`，`on_demand`；
  - 底部任务栏 `TaskBar`：TOP 层，`W×96`，贴底，`exclusive_zone=96`，`on_demand`；
  - 内容窗口 `Drawer` / `App: <Name>`：NORMAL 层无装饰固定窗口，四边锚点，margin 上 32/下 96，占据工作区 `W×(H-128)`；
  - 所有模块共享同一 shell 进程内的状态/设置/应用状态，每个模块使用独立的 libgui windowed 平台与 wm 连接。
- `/bin/desktop` CLI 仅接受 `--socket PATH`、`--wallpaper PATH`、`--wallpaper-mode MODE`、`--no-wallpaper`；socket 取非空 `--socket` > 非空 `WM_SOCKET` > `/tmp/wm.sock`（只接受 Unix 路径/`unix://`，拒绝 TCP 与显式空 socket）。两条面板首帧确认后由 shell 拉起 `/bin/wm_wallpaper`，并通过 `--parent-fd` 管道约束壁纸生命周期；退出/断连时关闭写端、`SIGTERM` 限时等待再 `SIGKILL` 回收。
- 壁纸异常退出经正常断连清理露出纯色底 `0x001B2838`，不自动重启。

### 4. 探针与回归入口

- `user/wm --probe` 输出 `wallpaper`（存在已映射被动 BACKGROUND）与 `wallpaper_pid`（其客户端 `peer_pid`）、`work_left/work_top/work_right/work_bottom`，并在紧凑编号的 `win_N` 中包含 `layer`、`zone`、`passive`、`pid`、`title`。
- `user/wm_demo` 新增 `--layer top|overlay`、`--exclusive-zone N`、`--viewer-check`，探针输出 `buttons` 与 `viewer_check`。

## 分层表面 v2 与 shell 拆分（2026-12-26）

- **能力与请求**：`WM_CAP_LAYER_V2 = 1u << 5`、`WM_REQ_CREATE_LAYER_SURFACE_V2 = 0x0011`，载荷 116 字节 = 旧 88 字节前缀 + `anchor`/`margin_top`/`margin_left`/`margin_bottom`/`margin_right`/`zone_edge`/`keyboard_interactivity`。`libwm` 的 `wm_layer_params_t`/`wm_surface_create_layer_ex()` 走同步确认（CREATE→PING→ATTACH×2→PING），`wm_surface_destroy_confirmed()` 确认销毁。
- **锚点与工作区**：`anchor` 位 top/left/bottom/right = bit0..3；顶/底/左/右 anchor 决定放在屏幕对应边（双边锚定要求尺寸+margin 等于屏幕尺寸），未锚定轴沿用 TOP 原点/OVERLAY 居中/NORMAL 工作区级联。正 `exclusive_zone` 仅允许 TOP，固定在单个锚定边的 surface 上；不同边可并存（如顶栏 + 底部任务栏），工作区为 `[left, W-right) × [top, H-bottom)`，合并后至少 100×90；`work_left/right/bottom` 由 wm 探针输出。
- **键盘策略**：`keyboard_interactivity` none=0/on_demand=1/exclusive=2；`on_demand` TOP 仅点击聚焦、不抢 NORMAL 映射焦点；销毁/点击空白回退到可交互 TOP 面板。
- **libgui 公共扩展**：`gui_window_role_t`（中性 layer/anchor/margin/zone/keyboard）、`gui_window_layer_t`、`gui_window_keyboard_t`、`gui_screen_info_t`、`gui_query_screen()`、`gui_platform_create_windowed()`（含 expected 校验与 `out_remote_uncertain`）、`gui_platform_confirm_first_frame()`、`gui_platform_destroy_confirmed()`；ONSCREEN/OFFSCREEN 仍独占进程，windowed 平台可同进程多实例。
- **桌面控制器**（历史版 `/bin/desktop`，`GUI-6D` 起由 `/bin/wm_shell` 三形态状态机取代）：状态为 HOME / DRAWER / APP；任务栏/抽屉/应用在任意状态可切换（同一时刻仅一个内容窗口，重复打开当前应用不重建）；Settings 为普通应用；设置项保留时钟格式和密度，删除壁纸配色。
- **验证命令**：
  ```bash
  make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_wm_suite test_wm_tcp"
  make PROFILE=x86_64-clang test-qemu SUITE=wm-all PACKAGES_DIR=<os01-packages>
  make PROFILE=x86_64-clang test-qemu SUITE=gui-desktop PACKAGES_DIR=<os01-packages>
  make PROFILE=aarch64-clang test-aarch64-wm PACKAGES_DIR=<os01-packages>
  make PROFILE=aarch64-clang test-aarch64-terminal-wm PACKAGES_DIR=<os01-packages>
  ```
  追加 `KERNEL_LOCKDEP=1 IMAGE_SUBDIR=testd-lockdep` 可运行对应 lockdep 变体。

### 5. 声明式 `.ipc` IDL（`libwm/proto/wm.ipc`）

- `wm_proto` v1/v2 全部 35 条消息（20 条客户端请求 + 15 条服务端事件）以 `libwm/proto/wm.ipc` 为单一事实源（SSOT），由协议无关编译器 `scripts/gen_ipc.py`（仅依赖 Python 3 标准库）生成并提交入仓：
  - 头文件拆分：`libwm/include/wm/wm_proto_{wire,client,server}_gen.h`（`wm_proto.h` 保持对外兼容入口）。
  - 实现与库隔离：`libwm/src/wm_proto_{common,client}_gen.c` 编入 `libwm.a`/`libwm.so`；`libwm/server/wm_proto_server_gen.c` 编入独立静态库 `libwm_server.a`，确保客户端库零服务端分发符号。
- 三个消费端（`libwm`、`user/wm`、`tools/wm-viewer`）均已迁移至生成的 `wm_proto_dispatch_req()` / `wm_proto_dispatch_evt()` 回调表分发，统一错误码策略（未知 opcode、握手阶段、传输/版本/能力门禁、ancillary fd 违规、`object_id` 作用域错误返回 `WM_ERR_PROTOCOL`；已知消息长度/字段/保留位/NUL 终止/越界返回 `WM_ERR_INVALID_ARG`）。
- 一致性与符号隔离门禁：
  ```bash
  make check-wm-proto
  make PROFILE=x86_64-clang test-wm-proto-idl
  make PROFILE=aarch64-clang test-wm-proto-idl
  ```

## GUI-6A：Material 3 视觉底座与 `/bin/gui_gallery`（2026-12-27）

- **设计令牌（`libgfx/gfx_tokens.h/.c`）**：8 套预生成 Material You 色板（`0xFFRRGGBB`）、`gui_dp_to_px` / `gui_hairline_px`、圆角/间距/Chrome 与全整数排版阶梯、State Layer 常量；配套 `test_gui_theme_tokens`。
- **抗锯齿原语与阴影（`libgfx/gfx_m3.h`）**：`gfx_clip_t` 圆角裁剪（零全窗口 scratch）、圆角/圆/胶囊填充与描边、Level-1/2 九宫格阴影；配套 `test_gfx_m3_primitives`。
- **图标与 CJK 子集**：22 图标 Alpha Mask（`gfx_icon.c`）与 500 字 CJK UI 子集（`gfx_cjk_font.c`，生成物入库）；配套 `test_gfx_atlas_and_cjk`。
- **`libgui` Material 3 组件（已退役）**：`gui_m3_*` 组件及 `test_gui_m3_widgets` 已于 2027-01-01 随 `libgui` 删除；现行 MD3 控件由 `libui` `<ui/widgets.h>` 提供。
- **`/bin/gui_gallery` 与黄金回归（已退役）**：历史实现展示 13 组件、22 图标、排版阶梯、8 色板与缩放；`/bin/gui_gallery`、其黄金脚本与 `tests/golden/gui6a/` 已于 2026-12-31 退役删除，展厅职责由纯 `libui.so` 的 `/bin/ui_gallery` 承担。
- **验证入口**：
  ```bash
  make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_gui_theme_tokens test_gfx_m3_primitives test_gfx_atlas_and_cjk test_gui_m3_widgets" test-host-case
  ```

## GUI-6B：WM 状态机、三形态布局、Material 3 SSD 与全局快捷键（2026-12-27）

- **正交窗口状态机**：`wm_proto` `WM_STATE_*` 扩展 `FULLSCREEN`/`TILED_LEFT`/`TILED_RIGHT`；`user/wm` 支持 `FLOATING / MAXIMIZED / TILED_LEFT / TILED_RIGHT / FULLSCREEN` 与正交 `minimized`，保留 `saved_floating` 与 `pre_fullscreen_mode` 快照，`FULLSCREEN` 位于 `TOP` 之上、`OVERLAY` 之下。
- **三形态响应式布局**：按逻辑宽度判定 Desktop（`>= 1024 dp`）、Compact 7"（`600–1023 dp`，如 RPi 5 `1280×720 @ 150%`）与 Mobile（`< 600 dp`）；支持 Desktop 边缘贴靠/拖离还原、Compact 单窗铺满与双栏分屏、Mobile 无边框全屏与动态重排。
- **Material 3 + Fluent 8 dp SSD**：`user/wm/wm_render.c` 移除 `libgui` 字体桩，改为通过 `gfx_handle_draw_m3()` 受控桥接使用 `libgfx` 令牌、圆角裁剪、九宫格阴影、图标与 CJK 字体；标题栏 42 dp、圆角 8 dp、三颗胶囊图标按钮与 Hover/Pressed State Layer、标题栏双击最大化。
- **全局快捷键引擎**：`libgui` 补齐 `GUI_MOD_LSUPER`/`GUI_MOD_RSUPER`；`user/wm` 实现 `Ctrl+Alt+Esc`、`Alt+Tab`/`Alt+Shift+Tab`、`Alt+F4`、`Super+Up`/`Alt+F10`、`Super+Down`、`Super+Left/Right`、`Super+D`、`Super+F`/`Alt+F11` 与 `Super+Space`/`Super+Tab` Shell 热键钩子，遵守 `WM_GRAB_KEYBOARD` 隔离与 suppressed 键位图。
- **CLI / 探针 / 视觉回归**：`--scale`、`--form-factor`、`--seed`、`--dark`、`--focus-ring` 与 `--probe` 扩展；`tools/tests/test_wm_m3_golden.sh` 校验 `tests/golden/gui6b/manifest.sha256`（Desktop 100%、Compact 150% 双栏分屏、Mobile 100% 3 场景）。
- **验证入口**：
  ```bash
  make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_wm_state_machine test_wm_form_factor_layout test_wm_m3_ssd_render test_wm_hotkeys" test-host-case
  bash tools/tests/test_wm_m3_golden.sh
  ```

## GUI-6C：Shell 管理协议、特权 FD 注入与 Layer V2 交互增强（2026-12-27）

- **能力与协议消息（`libwm/proto/wm.ipc`）**：
  - 新增能力位 `WM_CAP_SHELL_MGMT = 1u << 6` 与表面标志 `WM_SURFACE_FLAG_AUTO_DISMISS = 1u << 3`（仅限 `WM_LAYER_OVERLAY` 在 `0x0011` 中使用；`0x0010` 保持零标志严格校验）。
  - 新增 4 条客户端请求：`WM_REQ_SET_INPUT_RECT (0x0012)`、`WM_REQ_SHELL_LIST_WINDOWS (0x0013)`、`WM_REQ_SHELL_WINDOW_ACTION (0x0014)`（11 种单窗与全局动作）、`WM_REQ_SHELL_SET_CONFIG (0x0015)`（原子预校验后应用缩放/主题种子/深色模式/焦点环）。
  - 新增 3 条服务端事件：`WM_EVT_SHELL_WINDOW_LIST (0x010C)`（头 20B + 至多 `WM_SHELL_MAX_WINDOWS = 32` 条 100B `wm_shell_window_info` 尾载荷，按 MRU Z-order 排序）、`WM_EVT_SHELL_HOTKEY (0x010D)`（转发 `Super+Space` / `Super+Tab`）、`WM_EVT_DISMISS (0x010E)`（`WM_DISMISS_OUTSIDE_CLICK = 1`）。
  - `scripts/gen_ipc.py` 扩展支持尾载荷结构体数组的受约束字段（`enum`/`cstr`/`mask`/`zero`）逐元素编解码校验。
- **特权 Shell FD 注入与防提权（`user/wm`）**：
  - `wm_server_attach_privileged_fd()` 提供单槽位（重复注入返回 `EBUSY`）特权通道；仅该槽位可协商 `WM_CAP_SHELL_MGMT`，普通 `AF_UNIX` `accept()` 与 TCP 连接请求该能力位一律被静默剥离，发送任意 `WM_REQ_SHELL_*` 返回 `WM_ERR_PROTOCOL`。
  - `user/wm` 新增互斥 CLI 参数 `--shell-fd <N>`（外部注入已连接 `socketpair`）与 `--shell <path>`（WM 内部创建 `socketpair`、以 `WM_SHELL_FD` + `WM_SOCKET` `fork`/`execv` 派生子进程，通过 `EVFILT_SIGNAL` `SIGCHLD` 非阻塞回收，退出时限时 `SIGTERM` 后 `SIGKILL`）。
  - `user/wm --probe` 向后兼容追加 `shell_connected`、`shell_pid`、`shell_list_gen` 并纳入 FNV-1a 状态哈希。
- **Layer V2 `input_rect` 与 Overlay 外部点击 `AUTO_DISMISS`**：
  - `WM_REQ_SET_INPUT_RECT` 支持局部点击命中与 `0×0` 完全点击穿透（`BACKGROUND` 与带 SSD 装饰的 `NORMAL` 窗口拒绝），动态更新时即时同步 `ENTER`/`LEAVE`，窗口缩放自动夹取 `input_rect`。
  - 带 `WM_SURFACE_FLAG_AUTO_DISMISS` 的 `OVERLAY` 在无 pointer grab 时收到表面外部按键按下，立即向其发送 `WM_EVT_DISMISS(WM_DISMISS_OUTSIDE_CLICK)` 并通过 `suppressed_buttons` 成对吞掉按下与配对释放事件，防止向底层面板泄漏孤儿 release。
- **`libwm` 与 `libgui` 客户端接口**：
  - `libwm/include/wm/wm.h` 新增 `wm_connect_fd()`、`wm_surface_set_input_rect()`、`wm_shell_list_windows()`、`wm_shell_window_action()`、`wm_shell_set_config()`，并在 `wm_callbacks_t` 尾部追加 `on_dismiss`、`on_shell_window_list`、`on_shell_hotkey`。
  - `libgui/include/gui/gui_platform.h` 在 `gui_window_role_t` 尾部追加 `bool auto_dismiss;`（非 Overlay 返回 `EINVAL`），并新增 `gui_platform_set_input_rect()` 与 `gui_platform_set_dismiss_callback()`。
- **验证入口**：
  ```bash
  make check-wm-proto
  python3 -m unittest discover -s tools/tests -p test_gen_ipc.py
  make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_wm_suite test_wm_layer_v2_input test_wm_shell_protocol test_wm_tcp test_wm_hotkeys test_gui_windowed" test-host-case
  ```

## GUI-6D：三形态 M3 Shell（`/bin/wm_shell`）与统一 Launcher / Overview / Control Center（2026-12-27）

- **进程与二进制更名**：新建 `user/wm_shell/` 构建 `/bin/wm_shell`（`wm_shell.elf`），整体退役旧 `user/desktop/`（`desktop.elf`）。打包配方 `config/packages/desktop/recipe.json` 保留包名 `desktop` 以兼容镜像集配置，产物改为安装 `wm_shell.elf` 到 `/bin/wm_shell`。
- **单连接 + 单线程 `poll()` 架构**：全进程仅维护单个 `wm_client_t` 连接（优先消费 `--shell-fd` / `WM_SHELL_FD` 特权 `socketpair` 获取 `WM_CAP_SHELL_MGMT`，回退 `--socket` / `WM_SOCKET` / `/tmp/wm.sock` 降级运行），所有回调严格非重入（仅写状态机与意图队列，表面创建/销毁与 WM 请求在主循环外统一排空）。
- **三形态 Chrome 布局（`shell_layout.c`）**：
  - **Desktop（逻辑宽 `>= 1024dp`）**：`wm_shell.topbar`（TOP 锚顶，`32dp`）、`wm_shell.dock`（TOP 锚底居中，含 `8dp` 底部缓冲、`exclusive_zone=62dp`、`input_rect=54dp`）、`wm_shell.status_pill`（TOP 右下独立悬浮，`exclusive_zone=0`）。
  - **Compact（`600..1023dp`，含 RPi 5 7" `1280×720 @ 150%`）**：`wm_shell.topbar`（`32dp`）+ 左侧 `wm_shell.rail`（`68dp`），浮层安全区严格满足 `left>=76dp, top>=40dp, right>=8dp, bottom>=8dp`。
  - **Mobile（`< 600dp`）**：顶部 `wm_shell.status_bar`（`24dp`）、底部 `wm_shell.nav_bar`（`54dp`）、按需映射的纯 Widget 主屏 `wm_shell.mobile_home`（仅在 `visible_normal_count == 0` 时创建，Home 键仅在 `visible_normal_count > 0` 时发送 `SHOW_DESKTOP`）。
- **统一浮层与 16 MiB SHM 预算**：单槽位互斥浮层（`wm_shell.launcher` / `wm_shell.overview` / `wm_shell.control`）全部启用 `WM_SURFACE_FLAG_AUTO_DISMISS`；严格受 `SHELL_BUDGET_MAX_BYTES`（16 MiB 双缓冲上限）约束，超限时回滚浮层并弹出 Snackbar 提示而不影响常驻 Chrome；桌面态 6 场景 M3 渲染已锁定黄金 PPM SHA-256 回归（（旧 gui6d 黄金已删除））。
- **Shell 03 视觉对齐与收尾**：Desktop shell / dock 与 Control Center 对齐 Shell 03 原型；状态胶囊与 Control Center 图标吸附原生 16px 图集；圆角壳层改用直通 alpha 合成（同时修正 `OS01` `getsockopt` 回退与 `wm_wallpaper` flags）；默认壁纸替换为 Material You sage 素材。
- **验证入口**：
  ```bash
  make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_shell_layout_and_apps test_desktop_suite test_desktop_wm_e2e" test-host-case
  ```

## GUI-6E：Terminal & Monitor 多实例与 M3 主题化（2026-12-27 ~ 2026-12-29）

- **Terminal**：`user/terminal` 接入 M3 四色种子（sage/slate/orchid/clay）与 Dark/Light 主题，新增 `--seed`/`--dark`/`--light`/`--instance` CLI 与多实例窗口标题区分；`user/wm_shell` 启动应用时透传 `OS01_THEME_SEED`/`OS01_THEME_DARK` 环境变量。
- **Monitor**：`user/monitor` 接入同一 M3 主题解析与 Dark/Light 配色，新增 3-Tab 视图切换与对应热键，并支持多实例窗口。
- **验证**：`test_gui6e_terminal_monitor`（ASan+UBSan）、`test_monitor_wm_format`、`audit_libc_api` 与 `check-test-catalog`；完整 `test-host`/双架构链接/PIE 审计/QEMU 复跑随 `GUI-6H` 2026-12-29 验收完成。

## GUI-6F：独立进程版 `/bin/files` 与 `/bin/packages`（2026-12-28）

- **`/bin/files`（`user/files/`）**：纯整数 M3 零浮点渲染与 Wide / Compact / Mobile 三形态响应式布局（Mobile `>= 44 dp` 触控目标）；目录浏览/排序/搜索、`mkdir`/`rename`/`unlink`/`rmdir` 确认对话框、常规文件临时文件原子复制与跨文件系统 `EXDEV` 移动回退、`/proc/mounts` 动态侧栏与 `/mnt/*` 一键 `umount2` 弹出、32 KiB 只读文本预览与二进制嗅探、WM 剪贴板路径复制及「在终端打开」（`fork` + `chdir` + `execv("/bin/terminal")`）。
- **`/bin/packages`（`user/packages/`）**：基于独立非阻塞 `stdout`/`stderr` 双管道 + `poll()` 的 `/bin/ospkg` 异步封装（空闲零 CPU 占用、运行中 100 ms 动画刷新）；All / Installed / Upgradable / Available 状态筛选与搜索、`Update`/`Install`/`Upgrade`/`Remove`/`Rollback`/`Upgrade All`/`Verify`、`ospkg files` 文件清单详情与 64 KiB / 512 行环形日志抽屉。
- **接线与验证**：接入 `user/Makefile`（`USER_DYNAMIC_PROGRAMS`）与 `config/packages/desktop/recipe.json`；`test_gui6f_files`、`test_gui6f_packages`、双架构动态 PIE + `audit_user_pie.py --machine aarch64 --allow-dynamic`、6 场景黄金回归 （旧 `gui6f` 黄金回归已随 libgui 退役删除）通过。

## GUI-6G：系统设置（`/bin/settings`）、系统服务桥接与 `/bin/setscale` 联动（2026-12-28）

- **共享配置与系统服务模块（`user/common/`）**：
  - `desktop_config.{h,c}`：提供 `/etc/os01-desktop.conf` 原子读写（`<path>.tmp.<pid>` + `fflush` + `fsync` + `rename`）、`(st_ino, st_mtime, st_size)` + 内容等价性监听与 `desktop_config_watch_mark_saved()` 自写抑制防反馈环。
  - `app_cli.{h,c}`：共享桌面应用 CLI/环境解析（`--socket`/`--probe`/`--width`/`--height`/`--scale`/`--seed`/`--dark`/`--light`、严格无符号整数校验、大小写无关主题种子名与数字别名、socket 端点规范化与 `WM_DEFAULT_SOCKET_PATH` 默认值统一、`WM_SOCKET`/`OS01_SCALE`/`OS01_THEME_SEED`/`OS01_THEME_DARK` 读取）；`/bin/files`、`/bin/settings`、`/bin/packages`、`/bin/wm_shell` 仅保留自身专有选项。
  - `sys_service.{h,c}`：零浮点纯 C11 桥接模块，支持 OS01 `procfs`（`/proc/<pid>/status` `Name:` + `/proc/<pid>/cmdline` 回退）探测与启停 `dropbear` SSH、`CLOCK_MONOTONIC` 运行时间、`SYS_getifaddr` IPv4 查询、`/proc/mounts` `/mnt/*` 外部挂载枚举、`/proc/meminfo` 内存统计、`/usr/share/wallpapers` 壁纸枚举及 `setres -l` 分辨率列表解析。
- **独立 `/bin/settings` M3 应用（`user/settings/`）**：
  - 遵循 `GUI_SURFACE_BUDGET_BYTES = 16 MiB` 单窗口预算，不突破 `GUI-6C` `WM_CAP_SHELL_MGMT` 权限边界（无需变更 `wm.ipc`）。
  - 4 大功能板块：**Appearance**（4 主题种子 `sage`/`slate`/`orchid`/`clay`、Dark/Light、焦点环 `0/1/2 dp`、壁纸选择含 `none`）、**Display & Scale**（`100/125/150/200%` 缩放、仅 GUI vs. `setscale --all` TTY 联动、`/bin/setres` 分辨率切换）、**Network & Services**（IPv4、SSH `dropbear` 真实启停、`/mnt/*` 挂载列表、Wi-Fi 诚实标注不可用）、**System & About**（`uname`、运行时间、内存、异步 `/bin/bugreport`、二次确认门控 `/bin/reboot` 与 `/bin/poweroff`）。
  - 窗口本地三形态自适应布局：Wide（`>= 600 dp` 侧边栏）、Compact（`420–599 dp` 导航轨）、Mobile（`< 420 dp` 底部导航栏，触控目标 `>= 44 dp`）。
- **`/bin/wm_shell` 实时联动与 Control Center 桥接**：
  - `shell_state.{h,c}` 保持纯状态机（新增 `SHELL_INTENT_TOGGLE_SSH` / `SHELL_INTENT_REFRESH_SERVICES`），`shell_wm_bridge.{h,c}` 负责监听 `/etc/os01-desktop.conf`、通过 `WM_REQ_SHELL_SET_CONFIG` 广播至 `wm`、带粘性 `--no-wallpaper` 与 200 ms 有界回收的 `/bin/wm_wallpaper` 热重启，以及 Control Center SSH/USB 真实状态联动；旧 `shell_m3` 黄金回归已随 libgui 退役删除。
- **验证入口**：
  ```bash
  make PROFILE=x86_64-clang check-test-catalog check-scenarios
  make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_gui6g_sys_service test_gui6g_settings test_shell_layout_and_apps test_desktop_suite test_desktop_wm_e2e" test-host-case
  ```

## GUI-6H：双架构 QEMU 端到端与 7 寸屏真机验收（2026-12-29 ~ 2026-12-31）

- **验收范围**：`audit_libc_api.py --audit`、`check-test-catalog`、5 套 23 场景黄金 PPM（`gui6a`/`gui6b`/`gui6d`/`gui6f`/`gui6g`）、双架构 13 ELF `--allow-dynamic` PIE 审计、x86_64 `wm`/`terminal-wm`/`gui-desktop` 与 aarch64 `test-aarch64-wm`/`test-aarch64-terminal-wm` SMP=1/2 全绿。
- **修复**：`qemutests/gui_desktop_test.py` 陈旧 `windows==4`/`work_top==32` 断言已对齐当前桌面窗口布局；`test-host` 246/247，仅非 GUI `test_unwind_aarch64` 失败。
- **真机验收（2026-12-31）**：使用 Orange Pi 6 Plus 接 7 寸屏完成 `GUI-6H` 真机回归与性能验收；GUI-6 专题（`GUI-6A`–`GUI-6H`）全部闭环。

## GUI-7A：四库架构边界锁定、MD3 Theme Token 单一真源与 `wm.ipc` 主题广播（2026-12-29）

- **四库演进边界（锁定）**：
  - **`libgfx`**（`libc`、`libm`）：纯 2D 光栅化引擎、通用圆角/阴影/混合原语、TTF/CJK 字体、图标与光标；**零设计语言（MD3）硬编码**（过渡期保留 `gfx_tokens.h` 兼容旧消费者）。
  - **`libinput`**（`libc` + 内核 UAPI `<uapi/mouse.h>`，已独立拆分）：零浮点/零 SIMD 物理输入解码静态库（`libinput.a`，`<input/{input,ps2,mouse,device}.h>`），承接 `libgui` 退役后的物理输入能力。
  - **`libwm`**（`libc`）：纯窗口与桌面协议/传输层（`wm.ipc`、SHM 表面、Layer V2、Shell 协议、缩放与主题标量广播；产出 `libwm.so` + `libwm_server.a`）。`libwm.so` 的 `DT_NEEDED` 严格仅含 `/lib/libc.so`。
  - **`libui`**（`libwm`、`libgfx`、`libc`；**零依赖 `libgui`**）：单目录多产物组件（参照 `libwm`）——`GUI-7A` 交付零依赖静态库 `libui_theme.a`（`<ui/theme.h>`）作为 MD3 Design Token 单一真源；`GUI-7B+` 交付 `libui.so` 声明式 UI 内核、纯整数 Flexbox 布局、MD3 控件与 WM 事件/表面桥接。
  - **`libgui`**：已于 2027-01-01 彻底退役并删除代码、公开头、构建目标与全部专用测试；运行时库由 `gui-libs` 包发布。
- **WM SSD 机制与策略分离（`user/wm`）**：
  - `user/wm` 保留 SSD 渲染（标题栏、8dp 圆角、焦点环）作为主题无关的合成器机制，内置中性默认值（与 Sage Light 逐像素等价，保证无 `wm_shell` 时黄金 PPM 零漂移），**不链接 `libui_theme.a`**。
  - 新增 `wm_ssd_style_t` 与 `wm_scene_apply_ssd_style()`；`user/wm` 全面移除 `<gfx_tokens.h>` 与 `gui_*` 缩放辅助调用，改用 `libwm` 提供的 `wm_scale_clamp_pct()` / `wm_scale_dp_to_px()` / `wm_scale_hairline_px()`。
- **主题广播与 SSD 策略下发协议（`libwm/proto/wm.ipc`）**：
  - 新增能力位 `WM_CAP_THEME = 1u << 8`（`wm_connect()` 在注册 `on_theme_changed` 时自动请求），握手成功后立即发送 `generation = 1` 的初始 `WM_EVT_THEME_CHANGED (0x0110)` 快照（携带 `generation`、`theme_seed`、`dark_mode`、`scale_pct`、`form_factor`、`focus_ring_dp`）。
  - 新增特权请求 `WM_REQ_SHELL_SET_THEME (0x0018)`（`transport=unix, cap=WM_CAP_SHELL_MGMT`），由 `wm_shell` 通过 `libui_theme.a` 的 `ui_theme_resolve_ssd_style()` 解析 17 个色槽与几何参数并推送至 `user/wm`，几何变更自动刷新所有窗口 SSD 并触发 `wm_scene_relayout()`，同时递增 `theme_generation` 广播 `WM_EVT_THEME_CHANGED`。
  - 缩放变更（`wm_server_set_scale`）与旧 `WM_REQ_SHELL_SET_CONFIG` 主题字段变更同步触发 `WM_EVT_THEME_CHANGED` 广播，保持向后兼容。
- **首批接入客户端**：
  - `user/wm_shell` 链接 `libui_theme.a`，在握手后、Control Center 主题操作与 `/etc/os01-desktop.conf` 热更新时（门控 `privileged`）通过 `wm_shell_set_theme()` 推送 MD3 SSD 参数。
  - `user/terminal` 链接 `libui_theme.a` 并注册 `on_theme_changed`，无 `--seed`/`--dark`/`--light` 锁定（`theme_pinned_by_cli == false`）时自动响应全桌面主题切换并触发全屏脏区重绘。
- **验证入口**：
  ```bash
  python3 scripts/audit_libc_api.py --audit
  make PROFILE=x86_64-clang check-wm-proto check-test-catalog test-archive-audit test-wm-proto-idl
  make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_ui_theme test_wm_theme_broadcast test_wm_suite test_gui6e_terminal_monitor test_terminal_suite test_desktop_suite test_desktop_wm_e2e test_shell_layout_and_apps" test-host-case
  ```

## `libinput`：独立物理输入解码静态库拆分（2026-12-29）

- **库边界与编译契约（`libinput/`）**：
  - 独立产出纯 C11 静态库 `libinput.a`（`-fPIC`，可同时链接至 PIE 可执行文件），公开头文件位于 `libinput/include/input/`：`input.h`（统一聚合头）、`ps2.h`（PS/2 Set 1 扫描码解码器、修饰键位掩码、扩展键与截断前缀超时状态机）、`mouse.h`（`mouse_event_t` 绝对坐标积分与边界夹取）、`device.h`（`/dev/keyboard` 与 `/dev/mouse` 非阻塞打开/排空与事件合并辅助）。
  - 严格仅依赖 `libc` 与内核 UAPI `<uapi/mouse.h>`，零 `libgfx`/`libwm` 依赖；编译强制启用 `-mno-sse -mno-sse2 -mno-mmx`（`x86_64`）与 `-mgeneral-regs-only`（`aarch64`），确保双架构 `libinput.a` 零浮点与零 SIMD 指令，并接入双架构 sysroot 与 `test-archive-audit`。
- **`libgui` 兼容层委托与构建审计（已随 `libgui` 退役删除）**：原 `libgui` 包装层曾委托 `<input/ps2.h>`；相关审计与 10 个遗留 `-lgui` 应用链接清单已移除。
- **原生消费者迁移**：
  - `user/wm`（`wm_main.c`）：以 `<input/device.h>`、`input_mouse_t` 与 `input_ps2_*` 替代手写 `/dev/keyboard`、`/dev/mouse` 排空循环与 `gui_ps2_*` 调用。
  - `user/terminal`（`terminal_key.{h,c}`）：迁移至 `<input/ps2.h>`。
  - `user/doom`（`doom_input.{h,c}`、`user/doom/app.mk`）：迁移至 `<input/ps2.h>` 并彻底移除 `-lgui` 链接依赖。
- **验证入口**：
  ```bash
  make PROFILE=x86_64-clang lib test-archive-audit
  make PROFILE=aarch64-clang lib test-archive-audit user
  make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_libinput test_terminal_suite test_doom_input_suite test_doom_runtime_suite test_wm_suite test_wm_hotkeys test_wm_theme_broadcast" test-host-case
  ```

## FONT-2：`libgfx` TTF 后端切换至 FreeType2 2.15.0 hinting（2026-12-29）

- **后端替换**：以内存-only 裁剪 FreeType2 2.15.0 替换 `stb_truetype`（移除 `libgfx/gfx_ttf_stb.c` 与 `libgfx/thirdparty/stb_truetype.h`）；新增 `libgfx/gfx_ttf_ft.c`，支持 Unicode SFNT TrueType / OpenType CFF / TTC（仅索引 0），统一使用 `FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL | FT_LOAD_NO_BITMAP`，对缺提示表的轮廓启用 `FT_LOAD_FORCE_AUTOHINT` 回退。
- **构建与符号隔离**：`libgfx/Makefile` 通过 `ld.lld -r --whole-archive` 合并后端与 FreeType 归档，再用 `llvm-objcopy --keep-global-symbols=libgfx/gfx_ttf_backend.syms` 仅保留 6 个隐藏 `gfx_ttf_backend_*` 入口；`libgfx.a`/`libgfx.so` 零 `FT_*`/`ft_*` 符号泄漏，静态消费者无需 `-lfreetype`。
- **终端与验收**：终端启动时扫描 `mono.ttf` 可打印 ASCII 生成单格墨迹边界；5 套 23 场景黄金 PPM 重基线；`test_gfx_font_ttf`（含 hinting 与跨字号缓存）、`test_gfx_atlas_and_cjk`、`test_terminal_suite`、`test_gui6e_terminal_monitor`、`test_gui6f_files`/`packages`、`test_gui6g_*` 等 9 个宿主单测及双架构静态/动态 PIE 探针通过（[报告](../superpowers/reports/2026-12-29-font-2-freetype-report.md)）。

## DISP-1A：双架构 `virtio-gpu-pci` 2D 呈现链路加速（2026-12-28 ~ 2026-12-29）

- **驱动与 UAPI**：`kernel/driver/virtio_gpu_pci.c` 与 `fb_backend_ops`/`fb_state` 扩展批量脏矩形 `flush_rects`、双缓冲翻页 `present_page`（`can_pageflip`）、`cursorq` 硬件光标（`cursor_set_image`/`cursor_move`）与动态分辨率事件 `poll_display_event`；`/dev/fb` 与 `/dev/gfx0` 新增 `FB_CAP_*`/`GFX_CAP_*` 能力查询、批量提交、翻页、光标与事件轮询 ioctl；无 GOP 启动时自举 `fb_state`，aarch64 支持 `AARCH64_QEMU_DISPLAY=virtio-gpu-pci`。
- **用户态接入**：`libgfx` 暴露对应能力接口；`user/wm` 在 `FB_CAP_HW_CURSOR` 下鼠标移动零底图重绘、零 `GFX_PRESENT_RECTS`，`bochs-display` / RPi 5 VideoCore mailbox / x86 UEFI GOP / 无头 `wm-viewer` 自动降级软件光标；`GTK` 显示包装器默认 `show-cursor=on` 避免宿主窗口隐藏指针。
- **验证**：宿主 `test_virtio_gpu_pci`、`test_fb_state` 等回归、双架构构建与 PIE 审计；既有 GUI-6B/6D 等黄金 PPM 哈希零回归（[spec](../superpowers/specs/2026-12-28-disp-1a-virtio-gpu-accel-design.md)）。

## DISP-1B：`libgfx` 双架构 SIMD 2D 光栅化快路径（2026-12-29）

- **架构边界与编译约束（`libgfx/gfx_simd.{h,c}`）**：
  - `gfx_simd.h` 为 `libgfx` 严格内部私有头，**不安装至 sysroot**，公有 ABI（`<gfx.h>` / `<gfx_font.h>` / `<gfx_m3.h>`）零变更。
  - 纯整数、零浮点实现：`x86_64` 严格限定基线 SSE2（`<emmintrin.h>`，零 SSSE3/SSE4/AVX/FP 指令）；`aarch64` 严格限定基线 ARMv8-A NEON（`<arm_neon.h>`，零 FP 指令）；未定义对应向量扩展时自动回退至同源标量参考实现。
  - 保留全部 `gfx_simd_*_scalar` 符号随库编译，供宿主等价性测试与微基准同进程直拍对照。
- **精确 `/ 255` 恒等式与五大热路径**：
  - 对全部 `(sr, dr, a) ∈ [0..255]³`，利用恒等式 `x = sr * a + dr * (255 - a) + 128; (x + (x >> 8)) >> 8` 实现与标量 `(sr * a + dr * (255 - a) + 127) / 255` 100% 逐位等价；严格保持 `a == 0` 目标像素（含高字节）原样不写，以及 `blit_argb` / `draw_glyph_alpha`（高字节 `0x00`）与 M3 原语（高字节 `0xFF`）的既有 alpha 字节约定。
  - 接入五大 2D 光栅化热路径：
    1. `fill_rect` / `gfx_hline_raw`（`libgfx/line.c`）→ `gfx_simd_fill_u32`；
    2. `blit_opaque`（`libgfx/sprite.c` 无 color-key 路径，支持任意字节对齐 `src`）→ `gfx_simd_blit_opaque`；
    3. `blit_argb_alpha`（`libgfx/sprite.c` Porter-Duff `src-over` 非预乘 ARGB8888）→ `gfx_simd_blit_argb_over`；
    4. `draw_glyph_alpha`（`libgfx/gfx_font.c` 8-bpp 抗锯齿字形混合）→ `gfx_simd_draw_glyph_alpha`；
    5. 圆角/直角矩形内部填充（`libgfx/gfx_m3_primitives.c` 与 `libgfx/gfx_m3_bridge.c`，含不透明与半透明内芯）→ `gfx_simd_fill_u32` / `gfx_simd_blend_const_u32`。
  - 同步 `hosttests/mk/{display,gui,wm,terminal}.mk`、`tools/tests/test_wm_m3_golden.sh`（GUI-7 黄金套件）与 `tools/wm-viewer/Makefile` 编译接线。
- **验证与宿主微基准（`x86_64` SSE2，Clang `-O2`，`1280×800 × 60` 帧）**：
  - `test_gfx_simd`：9 用例 `133,441` 断言全绿（含全 `[0..255]³` 边界、非对齐偏移 `0..15`、宽度 `0..67`、标量 vs SIMD 逐像素比对）；微基准实测 `blit_argb` `3.56x`（`272.6 → 969.5 MPix/s`）、`draw_glyph_alpha` `3.15x`（`300.2 → 946.5 MPix/s`）、`blend_const` `2.50x`（`855.8 → 2135.8 MPix/s`）、`fill_u32` `1.03x`（内存带宽受限 ~23 GB/s）。
  - 当时 5 套 23 场景无头黄金 PPM SHA-256 100% 一致（其中 libgui 时代的 `gui6a/gui6d/gui6f/gui6g` 已随退役删除，现保留 `gui6b/gui7b/gui7c` 共 3 套 10 场景）；双架构 `lib` / `test-archive-audit` / `audit_user_pie.py` / `llvm-objdump` 指令审计与双架构 QEMU `wm` & `terminal-wm`（`SMP=1/2`）E2E 通过。
  ```bash
  make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_gfx_simd test_gfx_libgfx_suite test_gfx_m3_primitives test_gfx_font_ttf test_gfx_atlas_and_cjk" test-host-case
  make PROFILE=x86_64-clang lib test-archive-audit
  make PROFILE=aarch64-clang lib test-archive-audit
  ```

## GUI-7B：`libui.so` 声明式 UI 内核、纯整数 Flexbox 布局与脏区 Diff（2026-12-30）

- **库产物与依赖契约（`libui/`）**：
  - 在既有零依赖 `libui_theme.a`（GUI-7A，ABI 不变）之上，同目录产出 `libui.a` 与 `libui.so`（`SONAME /lib/libui.so`），公开头文件位于 `libui/include/ui/{theme,layout,state,canvas,wm_bridge,ui}.h`。
  - 双架构（`x86_64-clang` / `aarch64-clang`）`libui.so` 的 `DT_NEEDED` 严格仅含 `/lib/libwm.so`、`/lib/libgfx.so`、`/lib/libc.so`（**零 `libgui.so`、零 `libinput.a`、零 `libm.so`**）；编译启用 `-mno-sse -mno-sse2 -mno-mmx`（`x86_64`）与 `-mgeneral-regs-only`（`aarch64`），`llvm-objdump` 审计零浮点指令。
  - 接入双架构 sysroot、`user/Makefile`（`libui` 别名）、`config/rootfs.mk`、`config/packages/gui-libs/recipe.json`（含 `/lib/libui.so`）与 `test-archive-audit`。
- **核心引擎架构（`libui/src/`）**：
  - **帧级 Arena 分配器（`ui_arena.c`）**：固定预分配（默认 256 KiB，上下限 `[16 KiB, 4 MiB]`），每帧 O(1) 复位实现零逐帧 `malloc`/`free`；OOM 时安全降级并由 `ui_end_frame()` 返回 `-1`，下一帧自动恢复；提供 NUL 终止 `ui_arena_strndup()`。
  - **C11 作用域宏声明式 DSL（`ui.h`、`ui_core.c`）**：提供 `UI_BOX`/`UI_ROW`/`UI_COLUMN`/`UI_STACK`/`UI_SCROLL`/`UI_ID_SCOPE`/`UI_ID_INDEX`（`__COUNTER__` 唯一化并带 `__LINE__` 回退），叶原语 `ui_spacer`/`ui_rect`/`ui_text`/`ui_icon` 与自定义画布逃生舱 `UI_CUSTOM_CANVAS`；`ui_end_frame()` 自动检测并恢复未闭合栈（`stack_unbalanced`）。
  - **纯整数三趟 Flexbox 布局（`ui_layout.c`）**：支持 `Fixed`/`Fit`/`Grow`（权重 + 余数确定性分配 + `min`/`max` 迭代冻结）/`Percent`/`BPS`（含 `Fit` 父容器回退）、负余数确定性收缩、6 种 `justify`、4 种 `align`、`wrap` 多行折行与 `UI_DIR_STACK` 叠放；集成 O(N) `gfx_font` UTF-8/CJK 文本折行（`max_lines` + `"..."` 截断）及与 `user/wm/wm_scene.c` 逐像素一致的三形态响应式断点（Desktop `>= 1024dp` / Compact `600..1023dp` / Mobile `< 600dp`）。
  - **ID 索引持久化状态池（`ui_state.c`）**：64-bit FNV-1a 层级哈希、2 的幂开放寻址（`i < cap` 探测上界）、逆绘制序命中测试 + 祖先裁剪遮罩、指针捕获与失焦复位、`Tab`/`Shift+Tab` 焦点环、`Enter`/`Space` 激活、滚轮 `inner_h` 夹取、2 帧 GC 及 `tombstones > cap / 4` 零分配原地重哈希。
  - **Command List 脏矩形 Diff（`ui_render.c`）**：每条命令 64-bit FNV-1a 内容哈希对比，首帧全屏脏区、空闲帧严格 `0` 脏区、L1（6/6/6/8 px）与 L2+（14/14/14/20 px）阴影外扩、最多 16 脏区合并、`CLIP_PUSH`/`CLIP_POP` 永不裁剪与圆角裁剪安全处理、`UI_CUSTOM_CANVAS` `content_version` 空闲跳过。
  - **事件驱动 `poll()` WM 桥接（`ui_wm_bridge.c`）**：零 60fps 空转，自动同步 `WM_EVT_THEME_CHANGED` 与 `WM_EVT_OUTPUT_SCALE`，双缓冲 `curr_dirty ∪ prev_frame_dirty` 跨空闲帧保留与缩放重置，强制 `16 MiB` 双缓冲表面预算，零 `/dev/fb` 直绘。
- **验证入口**：
  ```bash
  make PROFILE=x86_64-clang lib test-archive-audit
  make PROFILE=aarch64-clang lib test-archive-audit
  make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_ui_core test_ui_theme" test-host-case
  bash tools/tests/test_ui_core_golden.sh
  ```

## GUI-7C：MD3 黄金控件集、虚拟列表、UTF-8 TextField 与 `/bin/ui_gallery`（2026-12-30）

- **内核与事件扩展（`libui/include/ui/{state,layout,ui}.h`、`libui/src/`）**：
  - 扩展键码常量（方向键、Home/End、Backspace/Delete、PageUp/PageDown、Escape、A/C/V/X）与帧级键值/剪贴板事件缓冲（`UI_MAX_FRAME_KEYS=32`，`ui_frame_key_at`/`ui_consume_frame_key`、`ui_clipboard_copy`/`ui_clipboard_request_paste`/`ui_frame_clipboard_text`、`ui_wm_bridge` 自动挂载 `WM_CAP_CLIPBOARD` 回调，单帧纯整数零堆分配）。
  - 扩展 `UI_FLAG_MODAL_SCOPE`（模态焦点陷阱：存在活动模态层时 `Tab`/`Shift+Tab` 焦点环与指针命中严格限制在模态子树内，防止穿透至背景控件）与 `ui_begin_overlay_box()`（直接挂载至 `ctx->root` 且 `is_overlay=true`，末序绘制并支持绝对视口定位，不影响父 Flexbox 尺寸与滚动容器 `content_h`）。
- **MD3 黄金控件集（`libui/include/ui/widgets.h`、`libui/src/ui_widgets_{basic,nav,input,overlay}.c`）**：
  - **基础交互控件（`ui_widgets_basic.c`）**：`ui_button`（Filled/Tonal/Outlined/Text 四变体 + 可选图标 + 禁用态）、`ui_icon_button`（Standard/Filled/Tonal/Outlined + 选中态）、`ui_switch`、`ui_checkbox`、`ui_radio`、`ui_slider`（指针拖拽 + 左右方向键步进夹取）、`ui_chip`（Assist/Filter/Input）。
  - **容器、导航与虚拟列表（`ui_widgets_nav.c`）**：`UI_CARD`（Elevated/Filled/Outlined）、`ui_list_item`（1/2 行 + 前导图标 + 尾随文本）、`UI_TOP_APP_BAR`、`ui_nav_rail`（桌面/紧凑态 + 上下方向键）、`ui_nav_bar`（移动态 + 左右方向键）、`ui_tabs`（左右方向键）、`UI_SCROLL_VIEW`（自动 6dp 滚动条覆盖层）、`UI_VIRTUAL_LIST`（`O(visible_items)` 帧级 Arena 分配，支持 10,000+ 行恒定内存与精确虚拟总高 `total_count * item_h_dp`）。
  - **单行 UTF-8 文本输入（`ui_widgets_input.c`）**：`ui_textfield`（UTF-8 多字节码点安全插入/删除、光标移动与 `Shift+方向键`/`Ctrl+A` 选区、`Ctrl+C`/`Ctrl+X`/`Ctrl+V` 剪贴板、`Home`/`End`、水平滚动跟随与占位文本）。
  - **模态与浮层（`ui_widgets_overlay.c`）**：`UI_DIALOG`（全视口半透明遮罩 + L2 阴影 28dp 卡片 + 模态焦点陷阱 + `Escape`/背景点击关闭）与 `UI_POPOVER`（锚点相对定位 + 视口自动翻转/边界夹取 + `Escape`/外部点击关闭）。
- **原生声明式展厅应用（`user/ui_gallery/`）**：
  - 纯 `libui.so` 声明式实现 `/bin/ui_gallery`（动态 PIE，`DT_NEEDED` 严格仅含 `/lib/libui.so`、`/lib/libwm.so`、`/lib/libgfx.so`、`/lib/libc.so`，零 `libgui.so` / `libinput.a`），涵盖 Controls、10,000 行 Virtual List、UTF-8 TextField & Dialog、Responsive & Theme 四个分区，随 `desktop` 包（revision 2）发布。
- **验证与回归**：
  - 新增 `hosttests/cases/test_ui_widgets.c`（5 用例 105 断言，注册 `gui.gui7c.md3_widgets`）与 4 场景无头黄金 PPM 套件 `tools/tests/test_ui_gallery_golden.sh`（`tests/golden/gui7c/manifest.sha256`：Desktop Sage Light、Compact 150% Slate Dark Virtual List、Desktop Orchid Light Input+Dialog、Mobile 390×844 Clay Light Popover；连续两次 SHA-256 100% 一致 + 空闲帧 0 脏区）。
  - `libui.so` 双架构 `DT_NEEDED` 与零浮点指令审计、`ui_gallery.elf` 双架构构建与 `audit_user_pie.py --allow-dynamic`、`test_ui_widgets`/`test_ui_core`/`test_ui_theme`、`test_user_build.py`（9/9）、既有 6 套 26 场景黄金 PPM（总计 7 套 30 场景零漂移）全绿。

## GUI-7D：原生应用迁移至 `libui.so` 与 GUI-7 闭环（2026-12-31）

- **`libui` WM 桥接扩展（`libui/include/ui/wm_bridge.h`、`libui/src/ui_wm_bridge.c`）**：
  - 新增 `ui_wm_app_mark_dirty()`（外部事件触发重绘）、`ui_wm_app_set_extra_fd()`（把应用额外 fd 并入 `poll()` 事件循环）与 `ui_wm_app_wm_client()`（暴露底层 `wm_client_t *` 供应用查询屏幕/主题与生命周期状态）；`ui_wm_app_config_t` 相应支持初始额外 fd 与回调。
- **原生应用迁移（四个应用与 Shell 均改为纯 C11 零浮点 `libui.so` 声明式实现，链接 `-lui -lwm -lgfx`，零 `libgui`/`libinput` 依赖）**：
  - **`/bin/wm_shell`（`user/wm_shell/`）**：删除 `shell_render.c`（857 行），新增 `shell_ui_render.c` 以 `libui` 帧管线 + `UI_CUSTOM_CANVAS` 渲染三形态 Chrome、互斥浮层与动态 Launcher 网格；`shell_layout.c`/`shell_state.c`/`shell_cli.c` 适配 `libui` 布局与帧状态。
  - **`/bin/settings`（`user/settings/`）**：`settings_ui.c` 替代 `settings_layout.{c,h}`/`settings_render.{c,h}`，四板块（Appearance / Display & Scale / Network & Services / System & About）改由 `<ui/widgets.h>` 的 Chip / ListItem / Switch / Slider / Button 等声明式构建；确认对话框遵守「覆盖层后置」约定。
  - **`/bin/packages`（`user/packages/`）**：`pkg_ui.c` 替代 `pkg_layout.{c,h}`/`pkg_render.{c,h}`，继续以非阻塞双管道驱动 `/bin/ospkg`，通过 `ui_wm_app_set_extra_fd()` 将管道事件并入 `libui` `poll()` 循环并渲染状态筛选、列表与日志抽屉。
  - **`/bin/files`（`user/files/`）**：`files_ui.c` 替代 `files_layout.{c,h}`/`files_render.{c,h}`，以最小 M3 顶栏 + 声明式目录/侧栏/预览/确认对话框呈现文件管理界面。
- **图标字库与导航图标**：`assets/fonts/icons.ttf` 更新为 Material Symbols Outlined 子集（约 977 KiB，随 `fonts` 包双架构发布），`libgfx/gfx_icon.{h,c}` 增加导航与状态图标；相关 GUI 黄金 PPM 哈希已随字形切换刷新（2026-12-30 `774b845eb`）。
- **覆盖层声明顺序契约（现行有效）**：`ui_begin_overlay_box()` 将 `UI_DIALOG` / `UI_POPOVER` 节点挂到 `ctx->root` 末尾，模态焦点与命中屏障按 paint/focus order 工作；应用必须在页面内容**之后**声明覆盖层（`settings_ui.c` 等已遵循），否则后续流式节点可能盖住覆盖层并绕过模态焦点陷阱。当前不改为独立 overlay 收集层。
- **测试与验收入口**：
  - 宿主测试：`hosttests/cases/test_gui6f_files.c`、`test_gui6f_packages.c`、`test_gui6g_settings.c` 移除旧 layout/render 布局子用例；`hosttests/mk/gui.mk` 改为链接 `libui` 核心宿主对象与 `wm` 宿主对象（`test_desktop_suite`、`test_desktop_wm_e2e`、`shell` 核心套件同步）。
  - QEMU E2E：`qemutests/gui_desktop_test.py` 新增 `desktop_libui_apps` 场景，依次启动 `/bin/settings`、`/bin/packages`、`/bin/files`，核验 probe、WM 窗口注册、截屏变化与进程回收；`wm_shell` 动态 Launcher 网格由既有 `gui-desktop` / `shell_m3` 黄金覆盖。
  - 验证命令：
    ```bash
    make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_ui_widgets test_ui_core test_ui_theme test_desktop_suite test_desktop_wm_e2e test_shell_layout_and_apps" test-host-case
    make PROFILE=x86_64-clang test-qemu SUITE=gui-desktop
    ```

## 遗留 `libgui` 用户程序迁移（2026-12-31）

- **光标资产下沉 `libgfx`**：`tools/gen_cursor_icon.py` 改为从 `libgfx/assets/cursor-arrow.png` 生成 `libgfx/gfx_cursor_icon.c` 与黄金图 `libgfx/assets/cursor-arrow-16x24.txt`，公开头 `<gfx_cursor_icon.h>` 提供 `gfx_cursor_icon_get{,_scaled}()`；`user/wm` 改用 `libgfx` API 并移除 `-lgui`；`libgui` 的 `gui_bitmap_argb8888_t` 改为 `gfx_bitmap_argb8888_t` 别名，`gui_cursor_icon_get*` 委托 `libgfx`（单份像素数据）。
- **`/bin/wm_gui_app` 迁移至 `libui.so`**：改为 `ui_wm_app_*` + `UI_COLUMN`/`ui_button` 声明式实现，保留 `--socket/--title/--width/--height/--probe` 与 `ready/clicks/keys/width/height` probe 字段，链接改为 `-lui -lwm -lgfx -lm`。
- **`/bin/pulse` 使用 `libui.so`**：`monitor_wm.c` 改用 `ui_wm_app_*`、`ui_tabs`、`UI_SCROLL_VIEW` 与 `ui_text` 声明式渲染，保留 1 秒采样周期、`1/2/3/Tab/t/q` 热键、`--samples/--seed/--dark/--title/--instance/--probe` 与 probe 字段；`libui` 新增 `ui_get_viewport()` 供窗口尺寸同步。
- **`/bin/gui_gallery` 退役**：由 `/bin/ui_gallery` 取代，删除 `user/gui_gallery/`、`tools/tests/test_gui_gallery_golden.sh`、`tests/golden/gui6a/`，`desktop` 包 recipe revision 2 → 3。
- **剩余 `libgui` 消费者**：`user/test_lvgl`、`user/test_gui_fault`、`user/test_gui_input` 三个 libgui 专用探针已在 2027-01-01 的完整退役中删除（见下节）。
- **验证**：
  ```bash
  python3 tools/tests/test_cursor_icon.py
  make PROFILE=x86_64-clang lib user test-archive-audit
  make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_ui_core test_ui_widgets test_wm_suite test_gui6e_terminal_monitor test_monitor_user_suite test_monitor_wm_format test_wm_m3_ssd_render" test-host-case
  bash tools/tests/test_wm_m3_golden.sh
  ```

## `libgui` 彻底退役（2027-01-01）

- 删除 `libgui/` 全部源码、公共/内部头与 Makefile；删除 `mk/profiles`、`mk/components/sysroot.mk`、`mk/components/user.mk`、`config/rootfs.mk`、`mk/components/test-static.mk` 中的 libgui 构建/staging/发行审计接线；`mk/components/test-static.mk` 移除 `test-gui-incremental`，`gui_build_audit.py` 与 `test-gui-build-audit` 删除。
- 删除 libgui 专用宿主测试（`test_gui_platform`、`test_gui_integration_suite`、`test_gui_widget_suite`、`test_gui_input_suite`、`test_gui_lifecycle`、`test_gui_windowed`、`test_gui_m3_widgets`、`gui-widget-public-types` 及其 mock/fixture）与 QEMU 套件（`SUITE=gui`、`gui_input_test.py`、`test_gui_runner.py`）；删除 `user/test_lvgl`、`user/test_gui_fault`、`user/test_gui_input`。
- 删除依赖 libgui M3 控件/旧 renderer 的失效黄金脚本：`test_gui6f_golden.sh`、`test_gui6g_golden.sh`、`test_shell_m3_golden.sh` 及其 runner/manifest；保留 `test_wm_m3_golden.sh`、`test_ui_core_golden.sh`、`test_ui_gallery_golden.sh`。
- 分辨率/回退测试改用纯 `libgfx` 的 `user/test_display_owner watch`（`WATCH_READY` + `ESTALE/EAGAIN` 策略，沿用 `gfx_client_policy`）；WM 租约检查改用 `test_display_owner hold 1`。
- 公共 QMP/截图 helper 移至 `qemutests/harness/{gfx_display,qmp_input}.py`，保留的 `wm` / `terminal-wm` / `gui-desktop` 套件不再依赖 libgui 测试模块。
- `config/packages/libgui/` 更名 `config/packages/gui-libs/`（仅发布 `libgfx.so`/`libwm.so`/`libui.so` + FreeType 许可证），`desktop`/`apps`/`games`/`tests` 依赖同步更新并递增 recipe revision；`tests` 包移除三个退役探针。
- 宿主测试 `test_gui_theme_tokens`（`libgfx/gfx_tokens`）保留；其余 `libgfx`/`libinput`/`libwm`/`libui`/`wm`/`desktop`/`terminal`/`monitor` 测试保留并通过。

## GUI 应用目录与窗口关联（2027-01-01）

- **应用描述**：每个 GUI 应用随包提供 UTF-8 描述文件 `/usr/share/applications/<id>.app`（`Version=1` 必填；`Id`、`Name`、`Exec` 必填，`Keywords`、`Icon`、`Role` 可选，`Arg` 可重复且保留原文空格/空参数；首个 `=` 分隔键值，空行与 `#` 注释跳过，除 `Arg` 外重复键报错）。`Id` 匹配 `[a-z0-9][a-z0-9_-]{0,22}` 且必须与文件名一致；解析限制单文件 4096 字节、名称 96、关键词 256、路径 255、最多 15 个 `Arg`（每个 255），嵌入 NUL、非法 UTF-8、截断或超限输入会被拒绝并跳过该项。`Exec` 必须为绝对路径并通过 `stat()` 普通文件 + 执行位检查。
- **图标**：`Icon` 名称由 `libgfx` 映射到 Material Symbols 字形（`terminal`/`monitor`/`files`/`packages`/`settings`/`apps` 等，支持 `-`/`_` 互换）；也可在 `/usr/share/applications/icons/<id>.argb` 提供 32×32 自定义位图（逐行小端、直通 alpha ARGB8888，恰好 4096 字节）。渲染优先有效自定义位图，其次命名图标，最后通用 `GFX_ICON_APPS`；无效位图不会影响条目可用性。
- **发现与默认策略**：`/bin/wm_shell` 启动及每次打开 Launcher 前刷新目录，在内存中解析排序后原子替换；目录缺失视为空目录，读目录或分配失败保留上次成功结果，无效条目单独跳过。`defaults.conf` 与 `$HOME/.config/applications.conf`（仅绝对 `HOME`）支持 `PinDesktop`/`PinCompact`/`PinMobile` 与 `Default.<role>`（角色：`terminal`、`system-monitor`、`file-manager`、`settings`）；缺失项跳过、重复项保留首次，用户配置按键覆盖。无有效默认项时使用唯一候选，多候选打开按角色过滤的 Launcher，零候选提示“应用不可用”。
- **窗口关联**：客户端创建窗口后调用 `wm_surface_set_app_id(surface, id)`（或 `libui` 的 `ui_wm_app_set_app_id(app, id)`）；UNIX HELLO 协商 `WM_CAP_APP_ID`，未协商时返回 `ENOTSUP` 且不发包。WM 按窗口保存 ID、标题变化保留 ID、销毁/复用清零；新 `WM_EVT_SHELL_WINDOW_LIST_V2` 在旧 100 字节窗口信息后追加 24 字节 `app_id`（32 窗口最大负载 3992 字节），仅发送给协商了 `WM_CAP_APP_ID` 的特权 Shell；旧客户端 HELLO 与旧快照路径保持原版布局，旧版回调只收到降级列表且到达时清空 ID。固定入口按 ID 选择 MRU 窗口（已聚焦时保持原状），Launcher 始终启动独立实例。
- **打包与运行**：`desktop` 包（revision 7）安装五个内置应用的 `.app`、`defaults.conf` 与 `gui-libs>=0.2.0` 依赖；第三方或测试包按相同约定安装 `/usr/share/applications/<id>.app` 与可选 `icons/<id>.argb`，应用自身仍通过 `Exec`/`Arg` 直接 `execv()` 启动，子进程隔离 `WM_SHELL_FD` 与额外 FD 并继承 `WM_SOCKET`/`OS01_SCALE`/`OS01_THEME_SEED`/`OS01_THEME_DARK`。`gui-desktop` QEMU 套件执行 `desktop_app_catalog` 覆盖安装、搜索、位图图标、参数启动、固定入口 MRU 与卸载验收；`ospkg` v2 套件覆盖测试包的 owner/移除路径。
