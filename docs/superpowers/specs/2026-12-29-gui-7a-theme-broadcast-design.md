# GUI-7A 设计规格：MD3 Theme Token 单一真源、`wm.ipc` 主题广播与 WM SSD 策略解耦

- **状态**：Approved（Subagent 评审通过）
- **日期**：2026-12-29
- **基线提交**：`44dfb63`（`master`）
- **关联路线图**：`docs/roadmap.md` → `GUI-7`（M1：`GUI-7A`）

---

## 1. 背景与目标

`GUI-6A`–`GUI-6G` 完成了 Material Design 3 视觉底座、三形态 Shell（`/bin/wm_shell`）和原生系统应用（`terminal`、`monitor`、`files`、`packages`、`settings`），但在进入 `GUI-7`（新一代声明式 UI 框架 `libui.so`）前，现有图形栈存在三处架构债务：

1. **库职责与命名边界模糊**：`libgui` 同时混杂了 GUI-2b/3/4 遗留句柄式控件、GUI-6A 无状态 MD3 控件辅助以及 `user/wm` 借用的底层工具；`libgfx` 既承担 2D 光栅化又硬编码了 MD3 色板（`gfx_tokens.h`）；`libgui/include/gui/gui_theme.h` 与 `libgfx/gfx_tokens.h` 存在双份主题定义。
2. **WM 合成器与 MD3 视觉策略耦合**：`user/wm/wm_render.c` 直接调用 `gfx_palette_get()` 查 MD3 色板绘制 SSD（标题栏、圆角、按钮、焦点环），合成器被迫绑定具体设计语言。
3. **缺少运行时主题广播通道**：当前主题/深浅色通过环境变量（`OS01_THEME_SEED`/`OS01_THEME_DARK`）在启动时静态透传，或由 `/bin/settings` 与 `/bin/wm_shell` 轮询 `/etc/os01-desktop.conf`；普通 WM 客户端（如 `terminal` 及未来所有 `libui` 应用）无法在不重启的情况下响应动态换肤与形态切换。

### 1.1 已锁定的 OS01 图形栈长期架构边界

从 `GUI-7A` 起，OS01 用户态图形栈收敛为严格单向、无环的四库架构（外加冻结中的 `libgui` 过渡层）：

| 库 | `DT_NEEDED` | 长期职责边界 | 演进状态 |
| :--- | :--- | :--- | :--- |
| **`libgfx`** | `libc`, `libm` | 纯 2D 光栅化引擎、通用几何原语（AA 圆角/胶囊/九宫格阴影算法）、TTF/CJK 字体、图标与光标资产 —— **零设计语言硬编码** | 保留并净化 |
| **`libinput`** | `libc` | 独立物理输入解码层（`/dev/keyboard` PS/2 Set 1、`/dev/mouse`、输入租约）—— 供 `user/wm`、直绘 `terminal`、裸机程序使用 | 独立前置/并行小专题拆分（不在 GUI-7A 范围内） |
| **`libwm`** | `libc` | 窗口与桌面协议传输层（`wm.ipc` 编解码、AF_UNIX/TCP+LZ4、SHM Surface、Layer V2、Shell 协议、缩放与主题标量广播），产 `libwm.so` + `libwm_server.a` | 保留并扩展 `WM_CAP_THEME` |
| **`libui`** | `libwm`, `libgfx`, `libc`（**零依赖 `libgui`**） | 单目录双产物：① **`libui_theme.a`**（零依赖 MD3 Design Token 单一真源，仅依赖 `<stdint.h>`）；② **`libui.so`**（GUI-7B 起交付的声明式 UI 内核、Flexbox 布局、MD3 控件、WM 桥接与 Offscreen 测试后端） | GUI-7A 建立目录与 `libui_theme.a` |
| **`libgui`** | `libwm`, `libgfx`, `libc` | GUI-2~6 历史兼容层 | **冻结（Legacy）**，不再新增功能，待应用迁移至 `libui` 后整体退役 |

### 1.2 GUI-7A 核心目标

1. 建立 `libui/` 顶层组件，产出零依赖静态库 **`libui_theme.a`** 与公共头 **`<ui/theme.h>`**，作为全系统唯一的 MD3 + Fluent 8dp Design Token 真源。
2. 在 `libwm/proto/wm.ipc` 中新增：
   - 能力位 `WM_CAP_THEME = 1 << 8`；
   - 广播事件 `evt 0x0110 theme_changed [obj=root, cap=WM_CAP_THEME]`（纯标量，保持 `libwm.so` 仅依赖 `libc.so`）；
   - 特权请求 `req 0x0018 shell_set_theme [obj=root, transport=unix, cap=WM_CAP_SHELL_MGMT]`（携带主题标量 + 已解析的 SSD 视觉参数）。
3. 实现 `user/wm` 的 **SSD 机制与策略解耦**：`wm_render.c` 仅读取主题无关的 `wm_ssd_style_t`（内置与现有 Sage Light 完全等价的中性默认值以保证既有 Golden PPM 零退化），彻底移除 `user/wm` 对 `<gfx_tokens.h>` 与 `gfx_palette_get()` 的直接依赖。
4. 打通端到端热换肤闭环：`/bin/wm_shell` 消费 `libui_theme.a` 计算 SSD 样式并在具备特权时经 `wm_shell_set_theme()` 下发给 `user/wm`；`/bin/terminal` 作为首个原生客户端订阅 `WM_EVT_THEME_CHANGED` 实现零重启实时换肤。

### 1.3 明确非目标（Out of Scope）

- 不在 GUI-7A 引入 `libui.so` 声明式内核、Flexbox 布局或控件（属 GUI-7B/7C）。
- 不在 GUI-7A 拆分 `libinput` 或退役 `libgui`（`libgui` 仅保持兼容编译，待后续迁移完成后退役）。
- 不改变 `libgfx/gfx_m3_primitives.c` 与 `gfx_m3_shadow.c` 的通用光栅化算法，不修改既有 GUI-6B/6D/6F/6G Golden PPM 像素输出。
- 不破坏现有 `WM_REQ_SHELL_SET_CONFIG`（`0x0015`）与 `WM_EVT_OUTPUT_SCALE`（`0x010F`）的线级兼容性。

---

## 2. `libui` 目录骨架与 `libui_theme.a` 设计

### 2.1 目录结构、构建与审计接入

```text
libui/
├── Makefile
├── include/
│   └── ui/
│       └── theme.h          # 公共头：MD3 Design Tokens + SSD 样式解析 + 环境变量解析
└── src/
    └── ui_theme.c           # 唯一 TU 定义：8 套预设色板、查表、SSD 解析、seed 字符串解析
```

- **双架构构建与 Staging 接入**（必须同步修改以下 4 处）：
  1. `mk/profiles/x86_64-clang.mk` 与 `mk/profiles/aarch64-clang.mk`：新增 `LIBUI_BUILD_DIR := $(BUILD_DIR)/libui`。
  2. `mk/components/sysroot.mk`：`SYSROOT_STAGES ?=` 新增 `libui`（位于 `libwm` 之后、`gui` 之前），新增 `$(STAMPS_DIR)/libui-install.stamp`（依赖 `$(STAMPS_DIR)/libc-install.stamp`），安装 `usr/include/ui/theme.h` 与 `usr/lib/libui_theme.a`。
  3. **`mk/profiles/aarch64-clang.mk`（第 344 行）**：其使用 `:=` 覆盖 `SYSROOT_STAGES`，必须同步加入 `libui`，否则 AArch64 构建将静默跳过 `libui` staging。
  4. **`mk/components/test-static.mk`（归档审计）**：在 `test-archive-audit` 依赖中加入 `$(STAMPS_DIR)/libui-install.stamp`，并为 `$(LIBUI_BUILD_DIR)/lib/libui_theme.a` 与 `$(STAGING_DIR)/libui/usr/lib/libui_theme.a` 注册 `scripts/audit_archive_members.py` 校验（对应 `$(LIBUI_BUILD_DIR)/.libui_theme_objlist.stamp`）。
- **编译器约束**：与 `libwm` 保持完全一致的双架构 PIE 标志（`x86_64-none-elf`: `-fPIE -mcmodel=small -mno-red-zone`；`aarch64-none-elf`: `-fPIE`），纯 C11、零浮点、4/8 字节自然对齐，仅依赖 `<stdbool.h>` / `<stddef.h>` / `<stdint.h>` / `<string.h>`（不依赖 `libgfx`、`libwm`、`libm`、`libgui`）。
- **Hosttests 接线**：
  - `hosttests/mk/terminal.mk`：`terminal_wm_theme.o`、`terminal-suite` 与 `gui6e-terminal-monitor` 加入 `-I$(TESTS_DIR)/libui/include` 并链接 `ui_theme.o`。
  - `hosttests/mk/gui.mk`：`$(GUI_WM_SHELL_DIR)/%.o` 规则与 `desktop-wm-e2e` 加入 `-I$(TESTS_DIR)/libui/include` 并链接 `ui_theme.o`。

### 2.2 `<ui/theme.h>` 公共契约

1. **枚举与常量**：
   - `ui_seed_t`：`UI_SEED_SAGE = 0`、`UI_SEED_SLATE = 1`、`UI_SEED_ORCHID = 2`、`UI_SEED_CLAY = 3`、`UI_SEED_COUNT = 4`（与 `gfx_seed_t` 数值一一对应）。
   - `ui_color_scheme_t`：19 个 `uint32_t` 角色（`0xAARRGGBB` straight-alpha，与现有 `gfx_color_scheme_t` 字段名与取值完全一致，保证零视觉漂移）：`primary`, `on_primary`, `primary_container`, `on_primary_container`, `secondary`, `on_secondary`, `secondary_container`, `on_secondary_container`, `surface`, `surface_container_low`, `surface_container`, `surface_container_high`, `surface_container_highest`, `on_surface`, `on_surface_variant`, `outline`, `outline_variant`, `error`, `on_error`。
   - **圆角阶梯（integer dp）**：`UI_RADIUS_NONE (0)`、`UI_RADIUS_XS (4)`、`UI_RADIUS_WINDOW (8)`（Fluent 8dp 窗口外圆角）、`UI_RADIUS_MD (12)`、`UI_RADIUS_LG (16)`、`UI_RADIUS_XL (28)`、`UI_RADIUS_FULL (9999)`。
   - **4dp 间距网格（integer dp）**：`UI_SPACE_1 (4)`、`UI_SPACE_2 (8)`、`UI_SPACE_3 (12)`、`UI_SPACE_4 (16)`、`UI_SPACE_5 (20)`、`UI_SPACE_6 (24)`、`UI_SPACE_8 (32)`、`UI_SPACE_10 (40)`、`UI_SPACE_12 (48)`。
   - **字号阶梯（integer sp）**：`UI_TEXT_DISPLAY (42)`、`UI_TEXT_HEADLINE (20)`、`UI_TEXT_TITLE (15)`、`UI_TEXT_BODY (13)`、`UI_TEXT_LABEL (11)`。
   - **State Layer Alpha（0..255）**：`UI_STATE_ALPHA_HOVER (20u)`、`UI_STATE_ALPHA_FOCUS (26u)`、`UI_STATE_ALPHA_PRESSED (31u)`、`UI_STATE_ALPHA_DISABLED_CONTENT (97u)`、`UI_STATE_ALPHA_DISABLED_CONTAINER (31u)`。
   - **窗口 Chrome 几何常量（integer dp）**：`UI_CHROME_TITLEBAR_H (42)`、`UI_CHROME_WIN_BTN_SIZE (28)`、`UI_CHROME_WIN_BTN_COMPACT (30)`、`UI_FOCUS_RING_DP_DEFAULT (0)`、`UI_FOCUS_RING_DP_MAX (2)`。
   - **纯整数 HiDPI 换算内联函数**：`ui_clamp_scale_pct()`、`ui_dp_to_px()`、`ui_hairline_px()`（与原 `gui_dp_to_px()` 数学完全一致：钳位 `[100, 300]`，四舍五入 `(dp * scale + 50) / 100`）。

2. **SSD 视觉参数解析结构体与函数**：
   ```c
   typedef struct ui_ssd_style {
       uint32_t bg_surface;            /* 桌面兜底背景 */
       uint32_t frame_bg;              /* 窗口圆角底板 */
       uint32_t titlebar_active_bg;    /* 激活标题栏底色 */
       uint32_t titlebar_inactive_bg;  /* 非激活标题栏底色 */
       uint32_t titlebar_active_fg;    /* 激活标题文字 */
       uint32_t titlebar_inactive_fg;  /* 非激活标题文字 */
       uint32_t border_color;          /* 外框与标题栏底部分隔线 */
       uint32_t resize_grip_color;     /* 右下角拖拽指示线 */
       uint32_t focus_ring_color;      /* 高对比度焦点环颜色 */
       uint32_t btn_bg;                /* 标题栏按钮常态底色 */
       uint32_t btn_fg;                /* 标题栏按钮常态图标 */
       uint32_t btn_hover_bg;          /* 最小化/最大化悬停底色 */
       uint32_t btn_hover_fg;          /* 最小化/最大化悬停图标 */
       uint32_t btn_active_bg;         /* 分屏/激活高亮按钮底色 */
       uint32_t btn_active_fg;         /* 分屏/激活高亮按钮图标 */
       uint32_t btn_close_hover_bg;    /* 关闭按钮悬停/按下底色 */
       uint32_t btn_close_hover_fg;    /* 关闭按钮悬停/按下图标 */
       uint32_t corner_radius_dp;      /* Fluent 窗口外圆角 (8) */
       uint32_t titlebar_h_dp;         /* 标题栏高度 (42) */
       uint32_t btn_size_dp;           /* Desktop 按钮直径 (28) */
       uint32_t btn_size_compact_dp;   /* Compact 按钮直径 (30) */
       uint32_t focus_ring_dp;         /* 0..2 */
       uint32_t pressed_alpha;         /* 31 */
       uint32_t dark_shadow;           /* 0=light shadow, 1=dark shadow */
   } ui_ssd_style_t;
   ```
   - `const ui_color_scheme_t *ui_theme_palette_get(ui_seed_t seed, int dark);`（越界 `seed` 回退 `UI_SEED_SAGE`）
   - `void ui_theme_resolve_ssd_style(ui_seed_t seed, int dark, uint32_t focus_ring_dp, ui_ssd_style_t *out);`（`focus_ring_dp > 2` 钳位到 2）
   - `bool ui_theme_parse_seed(const char *name, ui_seed_t *out);`（大小写不敏感匹配 `sage`/`slate`/`orchid`/`clay`）
   - `const char *ui_theme_seed_name(ui_seed_t seed);`

3. **与 `libgfx/gfx_tokens.h` 的过渡兼容策略**：
   - `libgfx/gfx_tokens.h` 在 GUI-7A 阶段保持向后兼容（确保冻结中的 `libgui` 与尚未迁移的 `files`/`packages`/`settings`/`monitor`/`gui_gallery` 零改动通过编译），但明确注释其色板部分为 legacy 兼容壳、单一真源已迁至 `<ui/theme.h>`；在宿主单测 `test_ui_theme` 中断言 `ui_theme_palette_get()` 与 `gfx_palette_get()` 的全部 8×19 项色值 100% 逐字段相等，防止过渡期漂移。

---

## 3. `libwm` 协议与缩放工具扩展设计

### 3.1 `libwm/include/wm/wm_scale.h` 补齐 dp→px 辅助

为使 `user/wm` 彻底移除 `#include <gfx_tokens.h>`，在 `libwm/include/wm/wm_scale.h` 中新增 3 个纯整数内联函数（与 `gui_clamp_scale_pct`/`gui_dp_to_px`/`gui_hairline_px` 数学完全一致，明确区分 `[100, 300]` 连续钳位与 `wm_scale_normalize()` 的 `{100, 125, 150, 200}` 离散归一化）：
- `wm_scale_clamp_pct(uint32_t scale_pct)`：`0` 或 `<100` → `100`，`>300` → `300`，否则原值。
- `wm_scale_dp_to_px(int32_t dp, uint32_t scale_pct)`：`(dp * clamped_scale ± 50) / 100` 饱和截断至 `int32_t`。
- `wm_scale_hairline_px(uint32_t scale_pct)`：`clamped_scale >= 200 ? 2 : 1`。

### 3.2 `libwm/proto/wm.ipc` 新增能力位与消息

1. **能力位**：
   ```ipc
   flags wm_cap_flags : u32 {
       ...
       WM_CAP_SCALE         = 1 << 7,
       WM_CAP_THEME         = 1 << 8,
   }
   ```
   - 协商规则（与 `WM_CAP_SCALE` 完全对称）：
     - `libwm` 客户端在 `wm_client_connect()` 握手时，若 `client->callbacks.on_theme_changed != NULL`，自动置位 `WM_CAP_THEME`。
     - `user/wm` 在 `srv_on_hello()`（`user/wm/wm_server.c:977-993`）中将 `WM_CAP_THEME` 的协商判断放在 `c->is_tcp` 三目分支**之外**（与 `WM_CAP_SCALE` 并列），确保 AF_UNIX 与 TCP 远程 viewer 均可协商，并在发送 `WM_EVT_WELCOME` 后**立即下发一条初始 `WM_EVT_THEME_CHANGED` 快照**。
     - 未声明 `WM_CAP_THEME` 的旧客户端或历史测试不会收到任何意外事件帧。

2. **广播事件：`evt 0x0110 theme_changed`**（24 字节定长，无 padding，跨 UNIX/TCP）：
   ```ipc
   evt 0x0110 theme_changed [obj=root, cap=WM_CAP_THEME] {
       u32 generation;
       u32 theme_seed;
       u32 dark_mode;
       u32 scale_pct;
       u32 form_factor [range=0..2];
       u32 focus_ring_dp [range=0..2];
   }
   ```
   - `generation` 从 `1` 开始单调递增（每次主题/深浅色/焦点环/缩放/形态变化时 `+1`；握手初始快照携带当前 `srv->theme_generation`）。
   - 触发源：① 握手初始快照；② `srv_on_shell_set_theme`；③ `srv_on_shell_set_config`（未走 `WM_SHELL_CFG_SCALE` 时，避免与 `wm_server_set_scale` 双重广播）；④ `wm_server_set_scale`；⑤ `wm_scene_set_form_factor_override`。

3. **特权请求：`req 0x0018 shell_set_theme`**（112 字节定长，仅特权 UNIX Shell）：
   ```ipc
   req 0x0018 shell_set_theme [obj=root, transport=unix, cap=WM_CAP_SHELL_MGMT] {
       u32 theme_seed [range=0..255];
       u32 dark_mode [range=0..1];
       u32 focus_ring_dp [range=0..2];
       u32 flags [range=0..0];
       u32 bg_surface;
       u32 frame_bg;
       u32 titlebar_active_bg;
       u32 titlebar_inactive_bg;
       u32 titlebar_active_fg;
       u32 titlebar_inactive_fg;
       u32 border_color;
       u32 resize_grip_color;
       u32 focus_ring_color;
       u32 btn_bg;
       u32 btn_fg;
       u32 btn_hover_bg;
       u32 btn_hover_fg;
       u32 btn_active_bg;
       u32 btn_active_fg;
       u32 btn_close_hover_bg;
       u32 btn_close_hover_fg;
       u32 corner_radius_dp [range=0..32];
       u32 titlebar_h_dp [range=24..72];
       u32 btn_size_dp [range=16..48];
       u32 btn_size_compact_dp [range=16..48];
       u32 pressed_alpha [range=0..255];
       u32 dark_shadow [range=0..1];
       zero u32 reserved;
   }
   ```
   - 范围约束（`theme_seed [range=0..255]`、`flags [range=0..0]` 等）直接交由 `gen_ipc.py` 自动生成线级校验；非 UNIX 或未获 `WM_CAP_SHELL_MGMT` 的客户端由生成分发器返回 `WM_ERR_PERMISSION`。

4. **客户端 API（`libwm/include/wm/wm.h`）**：
   - `wm_callbacks_t` 尾部追加 `on_theme_changed` 回调；
   - 新增导出函数 `int wm_shell_set_theme(wm_client_t *client, const wm_req_shell_set_theme_t *req);`。

---

## 4. `user/wm` SSD 机制与策略解耦设计

将 `user/wm/` 彻底从 `<gfx_tokens.h>` 解耦（涉及 `wm_scene.h`、`wm_scene.c`、`wm_render.c`、`wm_server.c`、`wm_main.c`）：

1. **`user/wm/wm_scene.h`**：
   - 移除 `#include <gfx_tokens.h>`。
   - 默认几何常量（原 `GFX_CHROME_TITLEBAR_H` / `GFX_CHROME_WIN_BTN_SIZE`）改为 WM 内部中性默认值 `WM_SSD_DEFAULT_TITLEBAR_H_DP (42)`、`WM_SSD_DEFAULT_BTN_SIZE_DP (28)`、`WM_SSD_DEFAULT_BTN_SIZE_COMPACT_DP (30)`、`WM_SSD_DEFAULT_CORNER_RADIUS_DP (8)`。
   - 新增 `wm_ssd_style_t` 结构体，并加入 `wm_scene_t.ssd_style`；`wm_scene_t.theme_seed` 类型由 `gfx_seed_t` 改为 `uint32_t`。
   - 新增声明：`void wm_ssd_style_init_default(wm_ssd_style_t *style);` 与 `void wm_scene_apply_ssd_style(wm_scene_t *scene, const wm_ssd_style_t *style);`。

2. **`user/wm/wm_scene.c`**：
   - `wm_ssd_style_init_default()` 写入与 Sage Light 完全等价的 17 色 + 几何默认值（确保无 `wm_shell` 的 `test_gui6b_golden` 像素 100% 一致）。
   - `wm_scene_refresh_window_ssd()` 及所有 dp 换算改用 `wm_scale_clamp_pct()` / `wm_scale_dp_to_px()` / `wm_scale_hairline_px()` 与 `scene->ssd_style.{titlebar_h_dp, corner_radius_dp, btn_size_dp, btn_size_compact_dp}`。
   - `wm_scene_apply_ssd_style()`：若几何字段有变化则对所有窗口调用 `wm_scene_refresh_window_ssd()` 并触发 `wm_scene_relayout()`；无论是否改几何均标记全屏脏区。

3. **`user/wm/wm_render.c`**：
   - 移除 `#include <gfx_tokens.h>`。
   - `ssd_draw_ctx_t` 的 `const gfx_color_scheme_t *scheme` 改为 `const wm_ssd_style_t *style`；`wm_render_frame()` 直接使用 `&scene->ssd_style`，彻底移除 `gfx_palette_get()`。
   - `GFX_STATE_ALPHA_PRESSED` 改为 `(uint8_t)ctx->style->pressed_alpha`，`ctx->scene->dark_mode` 阴影判断改为 `ctx->style->dark_shadow ? 1 : 0`，dp 换算改用 `wm_scale_*`。

4. **`user/wm/wm_server.c` & `user/wm/wm_main.c`**：
   - `wm_main.c:326` 的 `gfx_seed_t opt_seed = GFX_SEED_SAGE;` 改为 `uint32_t opt_seed = 0u;`。
   - `wm_server.c:1982,2001` 的 `GFX_SEED_CLAY` 改为 `255u`（或保留 `<= 3u` 兼容旧 `shell_set_config` 契约，以不破坏现有越界单测！注：保留 `req->theme_seed > 3u` 校验可 100% 兼容已有 `shell_set_config` 越界测试，而新接口 `shell_set_theme` 允许 `0..255`）。
   - `wm_server_t` 新增 `uint32_t theme_generation`（初始 `1u`）；实现 `send_theme_changed_to_client()`、`broadcast_theme_changed()` 与 `srv_on_shell_set_theme()`，并在 `srv_on_hello()`、`srv_on_shell_set_config()`、`wm_server_set_scale()` 中正确接线。

---

## 5. `user/wm_shell` 与 `user/terminal` 端到端集成

### 5.1 `user/wm_shell`（策略下发方）
- `user/wm_shell/app.mk` 链接 `-lui_theme`。
- 在 `user/wm_shell/shell_wm_bridge.c` 中新增 `push_wm_theme(shell_wm_bridge_t *br)`：
  - **特权门禁**：仅当 `br->state.privileged == true` 时调用 `wm_shell_set_theme()`，保留无特权降级模式（`test_desktop_wm_e2e` 覆盖）。
  - 使用 `ui_theme_resolve_ssd_style((ui_seed_t)br->state.seed, br->state.dark_mode ? 1 : 0, br->last_desktop_cfg.focus_ring_dp, &ssd)` 填充 `wm_req_shell_set_theme_t` 并发送。
  - 调用点：① `shell_wm_bridge_init()` 握手完成后（受 `br->state.privileged` 保护）；② `SHELL_INTENT_WM_SET_CONFIG` 携带 `THEME_SEED`/`DARK_MODE`/`FOCUS_RING` 时同步调用 `push_wm_theme()`；③ `desktop_config_watch` 检测到主题/深浅色/焦点环变更时调用 `push_wm_theme()`。

### 5.2 `user/terminal`（首个原生热换肤客户端）
- `user/terminal/app.mk` 链接 `-lui_theme`。
- `user/terminal/terminal_wm_theme.{h,c}` 切换为 `#include <ui/theme.h>`（使用 `ui_seed_t`、`ui_theme_palette_get()`、`ui_theme_parse_seed()`、`ui_theme_seed_name()`），同步更新 `hosttests/cases/test_gui6e_terminal_monitor.c` 使用 `ui_seed_t` / `UI_SEED_*`。
- `user/terminal/terminal_wm.h` 的 `terminal_wm_config_t` 新增 `bool theme_pinned_by_cli;`：
  - 在 `user/terminal/terminal.c` 参数解析中：`--dark`、`--light` 置位 `theme_pinned_by_cli = true`；`--seed <name>` 仅当 `term_wm_theme_parse_seed()` 返回 `true` 时置位 `theme_pinned_by_cli = true`（修复当前丢弃返回值的问题）。
- `user/terminal/terminal_wm.c`：
  - 注册 `.on_theme_changed = on_wm_theme_changed`。
  - 收到 `WM_EVT_THEME_CHANGED` 时：若 `!app->theme_pinned_by_cli`，检查 `(seed, dark)` 变化，调用 `term_wm_theme_resolve()` 更新 `app->theme`，标记全屏脏区并在当前循环内重绘提交。

---

## 6. 验证与工程门禁矩阵

| 门禁 | 检查内容 | 验收标准 |
| :--- | :--- | :--- |
| **IDL 与归档静态审计** | `make PROFILE=x86_64-clang check-wm-proto`、`test-archive-audit`、`python3 scripts/audit_libc_api.py --audit`、`check-test-catalog` | 全部退出码 0 |
| **新增宿主单测 1** | `test_ui_theme`（ASan+UBSan） | 8×19 色板与 `gfx_tokens` 逐字段等价、越界 seed 回退、`ui_theme_resolve_ssd_style` 全字段校验与 `focus_ring_dp` 钳位、seed 解析、dp→px 边界值 |
| **新增宿主单测 2** | `test_wm_theme_broadcast`（ASan+UBSan） | `WM_CAP_THEME` 协商与握手初始快照、非特权/TCP 调 `shell_set_theme` 拒返 `WM_ERR_PERMISSION`、特权 Shell 更新 `scene->ssd_style` 并广播、未协商客户端不收多余帧、`scale_pct` 变更联动广播 `theme_changed`、旧 `shell_set_config` 兼容广播 |
| **既有宿主回归** | `test_wm_proto_idl`、`test_desktop_suite`、`test_desktop_wm_e2e`、`test_shell_layout_and_apps`、`test_gui6e_terminal_monitor`、`test_gui6g_settings`、`test_terminal_suite` | 全部 PASS |
| **双架构构建与 PIE 审计** | `x86_64-clang` & `aarch64-clang` 构建 `lib` + `wm` / `wm_shell` / `terminal` / `settings` / `files` / `packages` + `audit_user_pie.py` | 零错误；`libwm.so` 仅 `DT_NEEDED: /lib/libc.so`；`user/wm` 不链接 `libui_theme.a` |
| **文档同步** | `docs/gui/gui.md`、`docs/roadmap.md` | 固化 4 库架构边界与 GUI-7A 闭环记录 |
