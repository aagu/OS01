# GUI-6B: Window Manager 状态机、三形态布局、Material 3 SSD 与全局快捷键设计规格（Spec）

## 1. 范围与目标

`GUI-6B` 作为 M1（视觉底座 + 窗口管理升级）的第二半片，承接已合入的 `GUI-6A`（`libgfx` M3 Design Tokens / 抗锯齿圆角 / 无缓冲圆角裁剪 / 九宫格阴影 / 22 图标 Alpha Mask / 500 字 CJK 子集），将 `user/wm` 从最小浮动合成器升级为支持 **Desktop / Compact 7" / Mobile 三形态**、**完整正交窗口状态机**、**Material 3 + Fluent 8 dp 服务端窗口装饰（SSD）** 与 **全局快捷键引擎** 的单一真源窗口管理器，并为 `GUI-6C`（Shell 管理协议与特权 fd 注入）提供稳定清晰的服务端内部接口。

> **头文件路径说明**：`docs/gui6/GUI-6_MASTER_DESIGN.md` §2.3 记作 `libgfx/include/gfx_tokens.h`，仓库实文件按 `libgfx/Makefile` 采用扁平布局 `libgfx/gfx_tokens.h`、`libgfx/gfx_m3.h`、`libgfx/gfx_icon.h`、`libgfx/gfx_cjk_font.h` 并安装至 `$(SYSROOT)/usr/include/`。本规格统一采用实文件路径。

### 1.1 纳入范围
1. **窗口状态机（Single Source of Truth）**：`wm_win_mode_t`（`FLOATING / MAXIMIZED / TILED_LEFT / TILED_RIGHT / FULLSCREEN`）与正交标志 `minimized`、浮动几何还原快照 `saved_floating`、全屏前模式快照 `pre_fullscreen_mode`、状态转换与 `WM_EVT_CONFIGURE` 协同、MRU 焦点循环。
2. **三形态响应式布局引擎**：按逻辑宽度自动判定（或 CLI 显式指定）`Desktop (>= 1024 dp)`、`Compact 7" (600–1023 dp)`、`Mobile (< 600 dp)` 三形态；支持 Desktop 浮动/最大化/左右半屏平铺/边缘贴靠/拖离还原、Compact 单窗填充与双栏并排分屏（`compact_split`）、Mobile 单应用全屏无边框。
3. **Material 3 SSD 重构与 `libgfx` 桥接**：在保持 `gfx_handle_t` 不透明封装前提下提供 `libgfx` 受控 M3 表面绘制桥接；用 `libgfx`（`gfx_tokens.h` / `gfx_m3.h` / `gfx_icon.h` / `gfx_cjk_font.h`）重绘标题栏、8 dp 外圆角、无黑色描边焦点、Level-1/2 九宫格阴影、最小化/最大化/还原/关闭三颗胶囊图标按钮及 Hover/Pressed 交互态、标题栏双击最大化、圆角内容裁剪与阴影脏区/不透明遮挡修正。
4. **全局快捷键引擎**：扩展 `gui_modifier_t` 补齐 `GUI_MOD_LSUPER` / `GUI_MOD_RSUPER` 跟踪；在 `wm_scene_handle_key` 实现 `Ctrl+Alt+Esc`、`Alt+Tab` / `Alt+Shift+Tab`、`Alt+F4`、`Super+Up` / `Alt+F10`、`Super+Down`、`Super+Left/Right`、`Super+D`、`Super+F` / `Alt+F11`，并遵守 `WM_GRAB_KEYBOARD` 隔离、`gui_ps2_key_slot()` 抑制位图与 `GUI-6C` Shell 热键钩子预留。
5. **CLI、探针与视觉回归**：支持 `OS01_SCALE` / `--scale`、`--form-factor`、`--seed`、`--dark`、`--focus-ring`；向后兼容扩展 `--probe` 输出；新增 Host 单元测试与无头 PPM 黄金视觉测试。

### 1.2 明确不做（留给后续专题）
- 不引入 `wm_proto` Shell 管理特权通道或窗口列表推送协议（归属 `GUI-6C`）。
- 不修改 Layer V2 `input_rect` 或 Overlay 外部点击 dismiss 协议语义（归属 `GUI-6C`）。
- 不改造 `user/desktop` 壳层 UI（归属 `GUI-6D`）。
- 不向 `user/wm` 引入 `libgui` 控件/主题/平台运行时（严格遵守 `GUI-6_MASTER_DESIGN.md` §2.3 红线）；`user/wm` 仅保留现有的纯解码器 `gui_ps2_*`（`input_ps2.o`）与光标位图 `gui_cursor_icon_get()`（`font.o` / `cursor_icon.o`），SSD 渲染完全迁移至 `libgfx`（移除 `wm_render.c` 对 `gui_builtin_ascii_glyph` 的依赖）。
- 严禁运行时高斯模糊与浮点运算（全路径纯 C11 整数）。

---

## 2. 窗口状态机（Single Source of Truth）

### 2.1 数据模型（`user/wm/wm_scene.h`）

```c
typedef enum wm_win_mode {
    WM_WIN_MODE_FLOATING    = 0,
    WM_WIN_MODE_MAXIMIZED   = 1,
    WM_WIN_MODE_TILED_LEFT  = 2,
    WM_WIN_MODE_TILED_RIGHT = 3,
    WM_WIN_MODE_FULLSCREEN  = 4,
} wm_win_mode_t;

typedef struct wm_saved_geom {
    bool     valid;
    int32_t  frame_x;
    int32_t  frame_y;
    uint32_t content_w;
    uint32_t content_h;
} wm_saved_geom_t;

typedef struct wm_ssd_metrics {
    int32_t border_px;      /* gui_hairline_px(scale_pct); 0 when undecorated/borderless */
    int32_t title_h_px;     /* gui_dp_to_px(42, scale_pct); 0 when undecorated/borderless */
    int32_t radius_px;      /* gui_dp_to_px(8, scale_pct) when decorated & rounded, else 0 */
    int32_t btn_size_px;    /* gui_dp_to_px(28 or 30, scale_pct) */
    int32_t btn_gap_px;     /* gui_dp_to_px(6, scale_pct) */
    int32_t btn_pad_r_px;   /* gui_dp_to_px(10, scale_pct) */
    int32_t resize_grip_px; /* gui_dp_to_px(14, scale_pct) when resizable floating */
} wm_ssd_metrics_t;
```

在 `wm_window_t` 中新增字段：
- `wm_win_mode_t mode`（默认 `WM_WIN_MODE_FLOATING`）
- `wm_win_mode_t pre_fullscreen_mode`（默认 `WM_WIN_MODE_FLOATING`；进入 `FULLSCREEN` 时记录进入前的 `mode`，退出 `FULLSCREEN` 时恢复之）
- `bool minimized`（正交标志，默认 `false`）
- `wm_saved_geom_t saved_floating`（离开 `FLOATING` 前保存原始几何；回到 `FLOATING` 时恢复）
- `wm_ssd_metrics_t ssd`（由 `wm_scene_refresh_window_ssd()` 同步计算；无装饰窗口 `(w->flags & WM_SURFACE_FLAG_DECORATED) == 0u` 恒有 `border_px = 0, title_h_px = 0, radius_px = 0`，保证无装饰窗口走原 `gfx_sprite_blit()` 零开销路径；`wm_window_frame_rect(w)` / `wm_window_content_rect(w)` / `wm_window_titlebar_rect(w)` 等 1 参数几何查询 API 保持签名不变）

> **最小工作区与高度夹取兼容性**：
> - `libwm/proto/wm.ipc` 中的协议层工作区下限常量 `WM_MIN_WORK_AREA_H = 90` 与 `WM_MIN_WORK_AREA_W = 100` 保持不变，确保 `test_wm_layer_limits`、`test_wm_layer_v2_validate`（`test_wm_suite.c:2192`）与 `user/desktop` 零破坏。
> - 移除 `user/wm/wm_scene.h` 中将 `WM_MIN_WORK_AREA_H` 绑定到旧硬编码 `24px` 标题栏的 `_Static_assert`，将 `WM_SSD_TITLE_H` 保留为 100% 默认回退常量 `GFX_CHROME_TITLEBAR_H`（`42`），所有运行时几何与夹取统一读取 `w->ssd.title_h_px` / `w->ssd.border_px`。
> - **窄工作区安全夹取**：当 `wa.h < WM_MIN_CONTENT_H + w->ssd.title_h_px + w->ssd.border_px`（例如高缩放 `150%/200%` 或极限 `work_area = 90px`）时：
>   - 位置夹取 `max_y = wa.y + wa.h - w->ssd.title_h_px`，若 `max_y < wa.y` 则夹取至 `wa.y`；
>   - 目标内容尺寸计算 `avail_content_h = wa.h - w->ssd.title_h_px - w->ssd.border_px`：若 `avail_content_h >= WM_MIN_CONTENT_H` 则按 `WM_MIN_CONTENT_H` 为下限，否则退化为 `max(1, avail_content_h)`，严禁下溢或产生超出 `wa.h` 的负高度。
> - **需同步更新的既有测试断言**：`hosttests/cases/test_wm_suite.c:1150,3123`（原依赖 `24px` `WM_SSD_TITLE_H` 的 `frame_y` 夹取边界改用动态 `w->ssd.title_h_px`）、`hosttests/cases/wm_render_fixture.c`（背景色断言与移除已废除的 `gui_builtin_ascii_glyph` 桩）、`qemutests/wm_e2e_test.py:553` 及 `qemutests/terminal_wm_e2e.py:546,803-804`（核对 42px 标题栏与 28px 关闭按钮点击坐标，确保命中准确）。

### 2.2 协议 `wm_state_flags` 增量扩展（`libwm/proto/wm.ipc`）

现有 `wm_evt_configure_t.state_flags` 为无 mask 限制的 `u32` 位图，向后兼容追加 3 个状态位（通过 `scripts/gen_ipc.py` 重新生成 `libwm` IDL 产物，保持 `sizeof(wm_evt_configure_t) == 24u` 不变）：

```
WM_STATE_ACTIVATED   = 1 << 0  (已有)
WM_STATE_RESIZING    = 1 << 1  (已有)
WM_STATE_MAXIMIZED   = 1 << 2  (已有)
WM_STATE_FULLSCREEN  = 1 << 3  (新增)
WM_STATE_TILED_LEFT  = 1 << 4  (新增)
WM_STATE_TILED_RIGHT = 1 << 5  (新增)
```

发射约定：常规浮动拖拽缩放仍仅置 `WM_STATE_ACTIVATED | WM_STATE_RESIZING`（释放时仅 `WM_STATE_ACTIVATED`），确保既有 `test_wm_suite.c` 精确等值断言零破坏；仅在对应模式激活时附加 `WM_STATE_MAXIMIZED` / `WM_STATE_FULLSCREEN` / `WM_STATE_TILED_LEFT` / `WM_STATE_TILED_RIGHT`。旧客户端忽略未知位，`WM_REQ_HELLO` 能力位无需变更。

### 2.3 正交状态转换与约束规则

1. **适用范围**：仅 `layer == WM_LAYER_NORMAL` 窗口参与 `mode` / `minimized` 切换；`BACKGROUND` / `TOP` / `OVERLAY` 层窗口始终保持 `FLOATING` 且不可最小化（相关 API 返回 `-1`）。
2. **固定尺寸保护**：`w->fixed_size == true` 或未设置 `WM_SURFACE_FLAG_RESIZABLE` 的 `NORMAL` 窗口禁止进入 `MAXIMIZED` / `TILED_LEFT` / `TILED_RIGHT` / `FULLSCREEN`（返回 `-1`，保证与 `wm-shell-split` 固定尺寸内容窗口完全兼容）；但允许 `minimized` 切换。
3. **浮动几何快照（`saved_floating`）与全屏前模式（`pre_fullscreen_mode`）**：
   - 当窗口从 `FLOATING` 首次进入 `MAXIMIZED` / `TILED_*` / `FULLSCREEN` 时，记录当前 `(frame_x, frame_y, content_w, content_h)` 且 `saved_floating.valid = true`。
   - 在 `MAXIMIZED` / `TILED_*` / `FULLSCREEN` 之间直接互切时，**不覆盖** `saved_floating`。
   - 当窗口从非 `FULLSCREEN` 模式进入 `WM_WIN_MODE_FULLSCREEN` 时，保存 `w->pre_fullscreen_mode = w->mode`；通过 `wm_scene_toggle_fullscreen(scene, h)` 退出 `FULLSCREEN` 时，恢复至 `w->pre_fullscreen_mode`（若无效则回退 `WM_WIN_MODE_FLOATING`）。
   - 切回 `FLOATING` 时，若 `saved_floating.valid`，恢复其位置与内容宽高（按当前 `work_area` 夹取保证标题栏可见），并下发 `WM_EVT_CONFIGURE`；若无有效快照（例如在 Compact 模式创建的窗口切到 Desktop 还原），使用工作区居中 70% 合理默认尺寸。
4. **正交 `minimized` 语义**：
   - `wm_scene_set_minimized(scene, h, true)`：**不修改 `w->mode`、`w->pre_fullscreen_mode` 与 `saved_floating`**；撤销该窗口的 pointer/keyboard grab 与进行中的 SSD 拖拽交互；若该窗口当前持有焦点，自动回退焦点到下一个可见可聚焦窗口（`top_mapped_window` 跳过 `minimized == true`）；损伤原 `shadow_bounds`（含阴影外扩区）。
   - 渲染器（`wm_render_frame`）、命中测试（`wm_scene_hit_test`）、焦点候选（`window_is_focusable`）均将 `w->minimized == true` 视为不可见、不可命中、不可聚焦，但窗口仍保持 `mapped == true` 且留在 `z_order` 与槽位中。
   - `wm_scene_restore_window(scene, h)`：清除 `minimized`，按原 `mode`（含 `FULLSCREEN` / `MAXIMIZED` / `TILED_*`）触发重新布局（若工作区在最小化期间发生变化则补发 `WM_EVT_CONFIGURE`），调用 `wm_scene_raise` + `wm_scene_set_focus`，并损伤 `shadow_bounds`。
5. **Z-order 与 `FULLSCREEN` 叠放规则（解决 `WM_LAYER_TOP` 遮挡问题）**：
   - 将 `window_stack_group(w)` 细化为 6 级（自底向上）：
     - `0`: 被动 `BACKGROUND`
     - `1`: 主动（旧式）`BACKGROUND`
     - `2`: 常规 `NORMAL`（非 `FULLSCREEN`）
     - `3`: `TOP`（TopBar / Dock / Rail）
     - `4`: 处于 `WM_WIN_MODE_FULLSCREEN` 且 `!minimized` 的 `NORMAL` 窗口
     - `5`: `OVERLAY`（模态弹窗 / 紧急覆盖层，仍可覆盖全屏应用）
   - 进入或退出 `WM_WIN_MODE_FULLSCREEN`（以及最小化/恢复全屏窗口）时，将该窗口在 `z_order` 中重新按新 `stack_group` 归位并损伤全屏。由此，活跃 `FULLSCREEN` 窗口在渲染、遮挡剔除与命中测试中均自然盖过 `WM_LAYER_TOP`（不会出现 TopBar/Dock 盖住全屏应用），同时保持 `WM_LAYER_OVERLAY` 在最顶层。
6. **`WM_EVT_CONFIGURE` 与原子尺寸应用**：
   - 任何模式切换导致目标 `(target_frame_x, target_frame_y, target_content_w, target_content_h)` 变化时：
     - 立即更新 `w->mode`、`w->ssd`、`w->frame_x`、`w->frame_y`；
     - 若目标 `content_w / content_h` 与当前 `w->content_w / w->content_h` 不同，递增 `w->pending_cfg_serial` 并发射 `WM_EVT_CONFIGURE(serial, target_content_w, target_content_h, state_flags)`，沿用既有协议语义待客户端 `commit` 新缓冲后由 `wm_scene_apply_commit_size()` 原子更新 `w->content_w / w->content_h`。
     - 若在客户端尚未 `commit` 前发生销毁/再次切换，新 serial 覆盖 `pending_cfg_serial`，旧尺寸不会破坏布局不变量。
7. **公共状态机 API（供内部快捷键、SSD 与 `GUI-6C` 复用）**：
   - `int wm_scene_set_window_mode(wm_scene_t *scene, wm_win_handle_t h, wm_win_mode_t mode)`
   - `int wm_scene_toggle_maximize(wm_scene_t *scene, wm_win_handle_t h)`
   - `int wm_scene_toggle_fullscreen(wm_scene_t *scene, wm_win_handle_t h)`
   - `int wm_scene_set_minimized(wm_scene_t *scene, wm_win_handle_t h, bool minimized)`
   - `int wm_scene_restore_window(wm_scene_t *scene, wm_win_handle_t h)`
   - `void wm_scene_toggle_show_desktop(wm_scene_t *scene)`（若存在任意未最小化 `NORMAL` 窗口则全部最小化并记录批次标记，再次触发则恢复该批次窗口）
   - `wm_win_handle_t wm_scene_cycle_focus(wm_scene_t *scene, bool reverse)`（在所有 `mapped && !minimized && layer == WM_LAYER_NORMAL && window_is_focusable` 窗口间按 Z-order 循环切换焦点并置顶；0 个候选窗口时安全 no-op 返回 `0`；仅 1 个候选窗口时直接返回该句柄不重排）

---

## 3. 三形态响应式布局引擎

### 3.1 形态判定与纯整数逻辑宽度

```c
typedef enum wm_form_factor {
    WM_FORM_DESKTOP = 0, /* logical_w >= 1024 dp */
    WM_FORM_COMPACT = 1, /* 600 <= logical_w < 1024 dp (e.g., RPi 5 1280x720@150% = 853 dp) */
    WM_FORM_MOBILE  = 2, /* logical_w < 600 dp (e.g., 390x844@100%) */
} wm_form_factor_t;
```

- **逻辑宽度公式（纯整数）**：
  ```c
  uint32_t scale = gui_clamp_scale_pct(scene->scale_pct); /* [100, 300] */
  int32_t logical_w = (int32_t)(((int64_t)scene->screen_w * 100) / (int64_t)scale);
  ```
  校验：`1280 @ 150% -> 853 dp`（`WM_FORM_COMPACT`）；`1024 @ 100% -> 1024 dp`（`WM_FORM_DESKTOP`）；`390 @ 100% -> 390 dp`（`WM_FORM_MOBILE`）。
- **显式覆盖**：支持 `wm_scene_set_form_factor_override(scene, bool enabled, wm_form_factor_t ff)`（对应 CLI `--form-factor <auto|desktop|compact|mobile>`），便于在任意分辨率 QEMU 下测试全部三形态。

### 3.2 三形态窗口布局契约（与 Shell 03 对齐）

记当前有效工作区为 `wa = wm_scene_work_area(scene)`，外边距 `pad_px = gui_dp_to_px(6, scale_pct)`，间距 `gap_px = gui_dp_to_px(6, scale_pct)`：

| 维度 | Desktop (`>= 1024 dp`) | Compact 7" (`600–1023 dp`) | Mobile (`< 600 dp`) |
|---|---|---|---|
| **新窗口默认模式** | `FLOATING`（工作区内级联定位） | 自动填充工作区（单窗带 `6 dp` 边距）或进入 `compact_split` 空槽 | 自动占满工作区（无边框全屏） |
| **窗口外圆角** | `FLOATING`（装饰窗）：`8 dp`；`MAXIMIZED`/`TILED_*`/`FULLSCREEN`/无装饰窗：`0 px` | 装饰窗 `8 dp`（带 `6 dp` 边距，与 Shell 03 一致）；`FULLSCREEN`/无装饰窗：`0 px` | `0 px`（全屏无边框） |
| **标题栏与按钮** | `42 dp` 标题栏 + `min` / `max(restore)` / `close`（`28 dp` 圆形按钮）；`FULLSCREEN` 隐藏 | `42 dp` 标题栏 + `min` / `split` / `close`（`30 dp` 圆形按钮）；`FULLSCREEN` 隐藏 | 隐藏 SSD（`title_h_px = 0, border_px = 0`） |
| **阴影** | 焦点浮动 `Level-2`，非焦点浮动 `Level-1`；最大化/平铺/全屏无阴影 | 焦点窗口 `Level-1`（轻量景深）；全屏无阴影 | 无阴影 |
| **拖拽与缩放** | `FLOATING` 支持标题栏移动 + 右下角 `14 dp` grip 缩放；支持边缘贴靠；拖离最大化/平铺标题栏（位移 `> 8 dp`）自动还原浮动 | 禁止自由拖拽与右下角缩放；允许标题栏双击或按钮切换分屏 | 禁止拖拽与缩放 |
| **多窗可见性** | 所有非最小化窗口按 Z-order 叠放可见 | 单窗模式仅显示最顶层非最小化 `NORMAL` 窗口；`compact_split == true` 时最多显示 `compact_slots[0..1]` 两个并排窗口（各宽 `(wa.w - 2*pad - gap)/2`，高 `wa.h - 2*pad`） | 仅显示最顶层非最小化 `NORMAL` 窗口（其余隐藏但保留状态） |

> **隐藏后台窗口（Compact / Mobile）**：在 Compact 单窗/双栏或 Mobile 模式下，未进入当前可见槽位的非最小化 `NORMAL` 窗口由统一判定函数 `wm_scene_window_is_visible(const wm_scene_t *scene, const wm_window_t *win)` 返回 `false`（跳过渲染与命中测试），但 `w->minimized` 仍保持 `false`，切回 Desktop 或聚焦该窗口时立即重新出现。

### 3.3 Desktop 边缘贴靠（Edge Snap）与拖离还原

1. **拖离还原（Tear-off）**：在 Desktop 模式下，左键按住 `MAXIMIZED` / `TILED_LEFT` / `TILED_RIGHT` 窗口的标题栏并拖拽，累计曼哈顿距离超过 `gui_dp_to_px(8, scale_pct)` 时，自动将其还原为 `FLOATING`（恢复 `saved_floating` 宽高，水平按指针在标题栏中的比例锚定），随后无缝进入常规 `WM_INTERACT_MOVE`。
2. **边缘贴靠（Edge Snap）**：在 Desktop 模式下，`WM_INTERACT_MOVE` 左键释放时，若窗口可调整大小（`WM_SURFACE_FLAG_RESIZABLE && !fixed_size`）：
   - 释放点满足 `px <= wa.x + snap_edge_px`（`snap_edge_px = gui_dp_to_px(12, scale_pct)`）→ 自动切入 `WM_WIN_MODE_TILED_LEFT`；
   - 释放点满足 `px >= wa.x + wa.w - 1 - snap_edge_px` → 自动切入 `WM_WIN_MODE_TILED_RIGHT`；
   - 释放点满足 `py <= wa.y + snap_top_px`（`snap_top_px = gui_dp_to_px(8, scale_pct)`）→ 自动切入 `WM_WIN_MODE_MAXIMIZED`。
   - 释放点在工作区内部时保持 `FLOATING`（完全兼容现有 `test_wm_scene_layout_ssd_and_interactions` 在 `(500, 500)` 释放的断言）。

### 3.4 Compact 双栏分屏槽位算法（与 Shell 03 一致）

在 `wm_scene_t` 中维护：
- `bool compact_split`（默认 `false`）
- `wm_win_handle_t compact_slots[2]`（`0` 表示空槽）
- `wm_scene_toggle_compact_split(wm_scene_t *scene)`：翻转 `compact_split` 并立即运行 `wm_scene_relayout(scene)`。
- 槽位维护规则（纯确定性）：
  1. 清理 `compact_slots[0..1]` 中已销毁、未映射或已最小化的窗口句柄。
  2. 若当前聚焦的 `NORMAL` 窗口不在 `compact_slots` 中，优先填入空槽；若两槽均满，替换非最近活跃的槽位（`compact_slots[1]`）。
  3. 若当前可见非最小化 `NORMAL` 窗口数 `< 2`（例如双栏模式下最小化或关闭其中一个窗口），`compact_split` 保留开关状态，但**剩余单窗立即自动扩展填满工作区**（避免半屏空白）；一旦出现第 2 个可见 `NORMAL` 窗口立即自动恢复双栏并排显示。

### 3.5 `work_area` / `scale_pct` / `form_factor` 变更重排

当 `scene_update_work_area()`、`wm_scene_set_scale()` 或 `wm_scene_set_form_factor_override()` 触发时：
1. 重算 `scene->form_factor`（若未 override）；
2. 对所有 `in_use` 的 `NORMAL` 窗口重算 `w->ssd`；
3. 运行 `wm_scene_relayout(scene)`：对 `FLOATING` 窗口执行 `scene_clamp_normal()`，对 `MAXIMIZED` / `TILED_*` / `FULLSCREEN` 以及 Compact / Mobile 下的活跃窗口重新计算目标帧位置和内容尺寸并下发 `WM_EVT_CONFIGURE`；
4. 取消进行中的拖拽/缩放交互，全屏损伤并刷新悬停态。

---

## 4. Material 3 服务端窗口装饰（SSD）与 `libgfx` 桥接

### 4.1 `libgfx` 受控 M3 绘制桥接（保持 `gfx_handle_t` 不透明）

`libgfx/gfx.h` 的不变量是“零像素指针泄漏”。为此，在 `libgfx/gfx_m3.h` 新增受控回调桥接与无缓冲圆角裁剪像素 blit：

```c
/* 在 libgfx 内部借用 gfx_handle_t 的离屏缓冲与当前 clip_rect 构造栈上
 * gfx_surface_t 并执行绘制回调，返回后不暴露任何内部指针。 */
typedef void (*gfx_m3_draw_cb_t)(gfx_surface_t *surface, void *ctx);
int gfx_handle_draw_m3(gfx_handle_t *h, gfx_m3_draw_cb_t cb, void *ctx);

/* 将客户端 XRGB8888 缓冲按 gfx_surface_t 当前 clip（含圆角裁剪）逐扫描线
 * 混合/拷贝到目标表面；完全位于内部直角区走 memcpy/word 快速路径，
 * 仅圆角边缘行逐像素应用 gfx_clip_alpha_at() 抗锯齿覆盖。 */
void gfx_m3_blit_xrgb(gfx_surface_t *dst, int32_t dx, int32_t dy,
                      const uint32_t *src, uint32_t src_stride_bytes,
                      uint32_t src_w, uint32_t src_h);
```

- `gfx_handle_draw_m3()` 实现在 `libgfx/gfx_m3_bridge.c`（包含 `internal.h`），检查 `h && cb && h->pixels`，设置 `surface.clip = {h->clip_x, h->clip_y, (int32_t)h->clip_w, (int32_t)h->clip_h, 0}` 后调用 `cb(&surface, ctx)`。
- 如此既 100% 遵守 `gfx.h` 不透明封装，又让 `user/wm/wm_render.c` 直接复用 `GUI-6A` 的全部 M3 原语、图标与 CJK 字体，且不引入任何 `libgui` 控件或运行时依赖。

### 4.2 SSD 视觉与交互规范

通过 `const gfx_color_scheme_t *scheme = gfx_palette_get(scene->theme_seed, scene->dark_mode ? 1 : 0)` 读取色板（零硬编码颜色）：

1. **整体容器**：
   - 外框：`wm_window_frame_rect(w)`，圆角 `r = w->ssd.radius_px`（装饰浮动 / Compact 窗 8 dp，Desktop 最大化/平铺/全屏及无装饰窗 0 px）。
   - 底色填充：`scheme->surface_container_low`（圆角矩形，填充标题栏与客户区过渡底色，避免客户区未提交或缩放过渡帧露黑）。
   - 外描边：宽度 `w->ssd.border_px`（`gui_hairline_px(scale_pct)`），颜色 `scheme->outline_variant`（活动与非活动一致，**绝不绘制黑色焦点边框**）。
   - 无障碍高对比焦点环：仅当 `scene->focus_ring_dp > 0` 且 `is_focused` 时，额外调用 `gfx_m3_stroke_rrect` 绘制 `gui_dp_to_px(scene->focus_ring_dp, scale_pct)` 宽的 `scheme->primary` 圆角描边。
2. **九宫格阴影（Elevation）**：
   - Desktop 焦点浮动窗口：`GFX_ELEVATION_2`（`spread=14px, dy=6px`）；
   - Desktop 非焦点浮动窗口与 Compact 焦点窗口：`GFX_ELEVATION_1`（`spread=6px, dy=2px`）；
   - 最大化 / 平铺 / 全屏 / Mobile / 无装饰窗口：不绘制阴影（`GFX_ELEVATION_0`）。
   - 阴影在窗口本体绘制前提交，利用 `gfx_m3_draw_shadow` 跳过中心区特性，零重叠叠黑。
3. **标题栏（`title_h_px = gui_dp_to_px(42, scale_pct)`）**：
   - 背景色：焦点窗口 `scheme->surface_container_high`，非焦点窗口 `scheme->surface_container`（通过圆角裁剪限定在标题栏区域内）。
   - 底部分隔线：`w->ssd.border_px` 高，颜色 `scheme->outline_variant`。
   - 左侧标题文字：起点 `fr.x + gui_dp_to_px(14, scale_pct)`，垂直居中，使用 `gfx_cjk_draw_text()` 渲染 UTF-8（中英混排），颜色：焦点 `scheme->on_surface`，非焦点 `scheme->on_surface_variant`；裁剪右边界为最左侧按钮 `x - gui_dp_to_px(8, scale_pct)`，空标题回退 `"Craton Window"`。
4. **右侧三颗胶囊圆形控制按钮（从右到左：Close、Max/Restore 或 Compact Split、Minimize）**：
   - 尺寸：`btn_size_px`（Desktop `28 dp`，Compact `30 dp`），间距 `btn_gap_px = 6 dp`，右边距 `btn_pad_r_px = 10 dp`，在标题栏内垂直居中。
   - 默认底色：`scheme->surface_container_highest`，图标尺寸 `gui_dp_to_px(14, scale_pct)`，图标着色 `scheme->on_surface_variant`。
   - 图标映射（全部复用 `GUI-6A` `libgfx/gfx_icon.h`）：
     - Minimize：`GFX_ICON_MINIMIZE`
     - Maximize / Restore：`WM_WIN_MODE_MAXIMIZED` 时 `GFX_ICON_RESTORE`，否则 `GFX_ICON_MAXIMIZE`（Compact 模式显示 `GFX_ICON_SPLIT`，分屏激活时底色高亮为 `scheme->primary_container` + `scheme->on_primary_container`）
     - Close：`GFX_ICON_CLOSE`
   - Hover / Pressed 态：
     - 普通按钮 Hover：`scheme->secondary_container` 底色 + `scheme->on_secondary_container` 图标；Pressed 叠 `GFX_STATE_ALPHA_PRESSED` State Layer；
     - 关闭按钮 Hover / Pressed：`scheme->error` 底色 + `scheme->on_error` 图标（Pressed 叠 `GFX_STATE_ALPHA_PRESSED`）。
     - 指针在按钮间移入/移出/按下/释放时，仅损伤对应按钮矩形（`wm_scene_damage_screen`），不触发整窗重绘。
5. **标题栏双击与缩放手柄**：
   - 标题栏双击：在 `wm_scene_t` 记录 `last_title_click_ms`、`last_title_click_win`、`last_title_click_x/y`；两次左键按下间隔 `<= 400 ms` 且 `|dx| + |dy| <= gui_dp_to_px(4, scale_pct)` 时，在 Desktop 模式触发 `wm_scene_toggle_maximize`，在 Compact 模式触发 `wm_scene_toggle_compact_split`（时间戳由 `wm_scene_handle_pointer_at(..., uint64_t now_ms)` 传入；保留原 `wm_scene_handle_pointer()` 包装传入 `0` 以兼容现有测试）。
   - 右下角缩放手柄（仅 Desktop + `FLOATING` + `WM_SURFACE_FLAG_RESIZABLE && !fixed_size`）：命中区 `14 dp × 14 dp`，绘制两条 `outline` 色的简洁斜角指示短线。

### 4.3 合成器阴影脏区与圆角遮挡剔除修正（核心正确性约束）

1. **阴影包围盒 `wm_window_shadow_bounds(const wm_scene_t *scene, const wm_window_t *win)`**：
   - 若窗口无阴影（`GFX_ELEVATION_0`），返回 `wm_scene_visible_frame(scene, win)`；
   - 若 `Level-1`：`frame` 向左/右/上各扩 `6 px`，向下扩 `6 + 2 = 8 px`，再与裁剪边界求交；
   - 若 `Level-2`：`frame` 向左/右/上各扩 `14 px`，向下扩 `14 + 6 = 20 px`，再与裁剪边界求交。
   - 窗口移动、销毁、焦点变更（Level-1 ↔ Level-2 阴影尺寸变化）、最小化/恢复、模式切换时，统一对旧/新 `shadow_bounds` 调用 `wm_scene_damage_screen`，彻底消除残影。
2. **圆角窗口的不透明遮挡收缩 `wm_window_opaque_rect(const wm_scene_t *scene, const wm_window_t *win)`**：
   - 当 `win->ssd.radius_px == 0`：返回 `wm_scene_visible_frame(scene, win)`（与原行为完全一致，零性能回退）；
   - 当 `win->ssd.radius_px > 0`：将不透明遮挡矩形在上下两端各内缩 `radius_px`（即 `[vf.x, vf.y + r, vf.w, vf.h - 2*r]`，若 `vf.h <= 2*r` 则退化为空矩形）。
   - 原因：圆角矩形的四个 `r × r` 角区包含半透明抗锯齿边缘和窗口外透明像素，不能遮挡下层壁纸或下层窗口；内缩后的主体矩形仍覆盖 95%+ 面积，保持高速遮挡剔除的同时保证四个 8 dp 圆角完美融合下层像素。
3. **客户端像素圆角裁剪**：
   - 无装饰窗口（`ssd.radius_px == 0`，含 `wm_render_fixture.c` 的测试窗口）与无圆角模式（Desktop 最大化/平铺/全屏、Mobile）直接走原 `gfx_sprite_blit()` 快速路径；
   - 仅当 `win->ssd.radius_px > 0` 时，客户端内容通过 `gfx_handle_draw_m3` + `gfx_set_rounded_clip(s, fr.x + border, fr.y + border, fr.w - 2*border, fr.h - 2*border, inner_r)` + `gfx_m3_blit_xrgb()` 绘制，使底部圆角严格抗锯齿裁剪。
4. **默认壁纸底色**：
   - 无被动 `BACKGROUND` 窗口时的合成器兜底背景色从硬编码 `0x001B2838u` 改为 `scheme->surface`（`0x00F4F7F2` Sage Light / `0x00111511` Sage Dark），并同步更新 `hosttests/cases/wm_render_fixture.c` 的背景色期望值与移除已废除的 `gui_builtin_ascii_glyph` 桩。

---

## 5. 全局快捷键引擎

### 5.1 修饰键补齐（`libgui` PS/2 解码器）

在 `libgui/include/gui/gui_input.h` 中向后兼容追加（不改变 bit 0..6 顺序）：
```c
GUI_MOD_LSUPER = 1 << 7,  /* 左 Super / Win 键 (Set 1 E0 5B) */
GUI_MOD_RSUPER = 1 << 8,  /* 右 Super / Win 键 (Set 1 E0 5C) */
```
在 `libgui/src/input_ps2.c` 的 `ps2_modifier_bit()` 补充 `GUI_PS2_KEY_LSUPER -> GUI_MOD_LSUPER`、`GUI_PS2_KEY_RSUPER -> GUI_MOD_RSUPER`；同步在 `user/wm/wm_scene.h` 定义 `WM_MOD_LSHIFT_BIT (1u << 0)`、`WM_MOD_RSHIFT_BIT (1u << 1)`、`WM_MOD_LSUPER_BIT (1u << 7)`、`WM_MOD_RSUPER_BIT (1u << 8)`。

### 5.2 全局快捷键分派表（`wm_scene_handle_key`）

- **抑制位图索引安全**：在 `wm_scene_t` 中维护 256-bit `uint8_t suppressed_keys[32]`，**必须通过与 `gui_ps2_key_slot(uint16_t physical_key)` 等价的槽位映射函数**（`0x000..0x07F -> 0..127`，`0x100..0x17F -> 128..255`，越界安全忽略）进行置位与查询，避免 E0 扩展键（如 `0x148` / `0x150` / `0x14B` / `0x14D`）越界。
- **对称清理规则**：仅在 `WM_KEY_DOWN` 边沿触发快捷键并置位对应 `suppressed_keys` 槽位（跳过 `WM_KEY_REPEAT` 防止状态抖动，且不透传给客户端）；在 `WM_KEY_UP` 时，**无论焦点窗口或 `keyboard_grab_win` 是否已变化**，只要该槽位已置位即无条件清零并吞掉该孤立 `UP` 事件，不向任何客户端发送孤立 `UP`。

| 快捷键 | Set 1 `physical_key` / `codepoint` | 触发条件 | 动作 |
|---|---|---|---|
| `Ctrl+Alt+Esc` | `0x01` / `0x1B` | **最高优先级**（绕过 `keyboard_grab_win`） | `wm_scene_release_all_grabs(scene)`（保持既有逃生舱契约） |
| `Alt+Tab` | `0x0F` / `'\t'` | 无 `keyboard_grab_win` | `wm_scene_cycle_focus(scene, false)` |
| `Alt+Shift+Tab` | `0x0F` / `'\t'` | 无 `keyboard_grab_win` | `wm_scene_cycle_focus(scene, true)` |
| `Alt+F4` | `0x3E` | 无 `keyboard_grab_win`，焦点为 `NORMAL` 窗 | 发射 `WM_EVT_CLOSE` |
| `Super+Up` / `Alt+F10` | `0x148` / `0x44` | 无 `keyboard_grab_win`，焦点为 `NORMAL` 窗 | `wm_scene_toggle_maximize(scene, focused)` |
| `Super+Down` | `0x150` | 无 `keyboard_grab_win`，焦点为 `NORMAL` 窗 | 若非 `FLOATING` 则恢复 `FLOATING`，否则 `set_minimized(true)` |
| `Super+Left` | `0x14B` | 无 `keyboard_grab_win`，焦点为 `NORMAL` 窗 | Desktop：`TILED_LEFT`；Compact：开启 `compact_split` 并置左槽 |
| `Super+Right` | `0x14D` | 无 `keyboard_grab_win`，焦点为 `NORMAL` 窗 | Desktop：`TILED_RIGHT`；Compact：开启 `compact_split` 并置右槽 |
| `Super+D` | `0x20` / `'d'/'D'` | 无 `keyboard_grab_win` | `wm_scene_toggle_show_desktop(scene)` |
| `Super+F` / `Alt+F11` | `0x21` / `0x57` | 无 `keyboard_grab_win`，焦点为 `NORMAL` 窗 | `wm_scene_toggle_fullscreen(scene, focused)`（切换 `FULLSCREEN` ↔ `pre_fullscreen_mode`） |
| `Super+Space` / `Super+Tab` | `0x39` / `0x0F` | 无 `keyboard_grab_win`（钩子预留给 `GUI-6C`） | 若 `ops.on_shell_hotkey` 非空则通知 `WM_SHELL_HOTKEY_LAUNCHER` / `WM_SHELL_HOTKEY_OVERVIEW` 并抑制，否则不消费 |

> **QEMU 宿主机兼容性**：提供 `Alt+F10`（最大化）与 `Alt+F11`（全屏）作为 `Super+Up` / `Super+F` 的等价别名，确保在 GNOME/Wayland 宿主机拦截 Super 键时仍可通过键盘验证全套窗口状态切换。

---

## 6. CLI 参数、环境变量、构建适配与探针扩展

### 6.1 启动配置（`user/wm/wm_main.c`）
- 读取环境变量 `OS01_SCALE`（若设置且合法整数 `100..300`），可被命令行 `--scale <100..300>` 覆盖；默认 `100`。
- 新增可选 CLI 参数（非法值报错退出 `1`）：
  - `--scale <100..300>`
  - `--form-factor <auto|desktop|compact|mobile>`（默认 `auto`）
  - `--seed <sage|slate|orchid|clay>`（默认 `sage`）
  - `--dark <0|1>`（默认 `0`）
  - `--focus-ring <0|2>`（默认 `0`）

### 6.2 `--probe` 探针向后兼容扩展
在现有 `/tmp/wm-probe-<nonce>.state` 中：
- 顶层追加字段：`scale_pct=%u`、`form_factor=%u`、`compact_split=%d`、`theme_seed=%u`、`dark_mode=%d`（纳入 FNV-1a 变化哈希）。
- 每个 `win_%u=` 条目中追加 `mode:%u,minimized:%d`（位于 `title:` 之前），现有 `_parse_win_entry()` 按 `,` 与 `:` 解析，100% 向后兼容 `qemutests/wm_e2e_test.py`、`qemutests/terminal_wm_e2e.py`、`qemutests/gui_desktop_test.py`。

### 6.3 宿主构建配置同步（`hosttests/mk/wm.mk`）
- `WM_COMP_CFLAGS` 追加 `-I$(TESTS_DIR)/libgfx`，供 `wm_scene.h` / `wm_scene.c` 包含 `gfx_tokens.h`。
- `LINK_GROUP_wm-suite` 追加编译并链接 `libgfx` M3 对象：`gfx_tokens.o`、`gfx_m3_primitives.o`、`gfx_m3_shadow.o`、`gfx_m3_bridge.o`、`gfx_icon.o`、`gfx_cjk_font.o`，支持 `wm_render.o` 宿主测试直连真实 `libgfx` M3 渲染路径。

---

## 7. 验证矩阵与工程门禁

### 7.1 宿主单元测试（纳入 `check-test-catalog` 与 `test-host`）
1. **`test_wm_state_machine`（新增）**：
   - 覆盖 `FLOATING ↔ MAXIMIZED ↔ TILED_LEFT ↔ TILED_RIGHT ↔ FULLSCREEN` 全部状态迁移、`saved_floating` 保留/还原、以及 `pre_fullscreen_mode` 恢复（例如 `TILED_LEFT -> FULLSCREEN -> TILED_LEFT`）；
   - 验证 `FULLSCREEN` 窗口在 `z_order` 位于 `WM_LAYER_TOP` 之上且位于 `WM_LAYER_OVERLAY` 之下；
   - 验证 `minimized` 正交性（最小化最大化/平铺/全屏窗口后恢复保持原模式，焦点回退，grab 撤销，命中与渲染跳过）；
   - 验证 `fixed_size` / 非 `RESIZABLE` 窗口及 `TOP/BACKGROUND/OVERLAY` 层拒绝模式切换；
   - 验证 `wm_scene_cycle_focus` 在 0 / 1 / N 窗口下的正反向循环与 `toggle_show_desktop` 批量最小化/还原。
2. **`test_wm_form_factor_layout`（新增）**：
   - 验证 `1280×720@150%` -> `853 dp` (`COMPACT`)、`1024×768@100%` -> `DESKTOP`、`390×844@100%` -> `MOBILE` 判定边界；
   - 验证窄工作区（如 `wa.h = 90` @ `100%/150%`）下无整数下溢与安全夹取；
   - 验证 Desktop 边缘贴靠（左/右/上）与拖离最大化标题栏自动还原；
   - 验证 Compact 单窗填充、`compact_split` 双栏 50/50 槽位稳定分配、第 3 窗隐藏，以及最小化一窗后剩余单窗立即扩展填满工作区；
   - 验证 Mobile 无边框单窗全屏与形态动态切换时的 `WM_EVT_CONFIGURE` 下发。
3. **`test_wm_hotkeys`（新增）**：
   - 验证 `GUI_MOD_LSUPER` / `GUI_MOD_RSUPER` 在 `gui_ps2_feed` 中的精确跟踪；
   - 验证全部全局快捷键（`Ctrl+Alt+Esc`、`Alt+Tab`/`Alt+Shift+Tab`、`Alt+F4`、`Super+Up`/`Alt+F10`、`Super+Down`、`Super+Left/Right`、`Super+D`、`Super+F`/`Alt+F11`）；
   - 验证 E0 键（`0x148`/`0x150`/`0x14B`/`0x14D`）与普通键的 `suppressed_keys` 槽位映射无越界，焦点切换后 `WM_KEY_UP` 仍被无条件清理且不向客户端泄漏孤立 `UP`；
   - 验证 `WM_GRAB_KEYBOARD` 激活时仅 `Ctrl+Alt+Esc` 生效，其余快捷键透传客户端。
4. **`test_wm_m3_ssd_render`（新增 + 更新 `wm_render_fixture.c`）**：
   - 验证 `gfx_handle_draw_m3` 与 `gfx_m3_blit_xrgb` 圆角裁剪（同时验证无装饰窗口走 `gfx_sprite_blit` 快速路径）；
   - 验证 M3 SSD 标题栏色板（焦点 `surface_container_high` vs 非焦点 `surface_container`）、无黑色焦点描边（`focus_ring_dp = 0`）与高对比模式（`focus_ring_dp = 2`）、三颗图标按钮命中与 Hover/Pressed 局部脏区、标题栏双击切换最大化；
   - 验证焦点切换/移动/最小化后 `shadow_bounds` 脏区完全清除阴影残影，且圆角窗口四角正确融合下层背景色（不黑角）；验证 `FULLSCREEN` 窗口完整盖过 `WM_LAYER_TOP` 且被 `WM_LAYER_OVERLAY` 覆盖。
5. **既有回归**：`test_wm_suite`（同步更新 `1150`/`3123` 行断言）、`test_wm_tcp`、`test_gui_input_suite` 全量通过。

### 7.2 视觉黄金回归（无头 PPM）
- 新增 `tools/tests/test_wm_m3_golden.sh` 与 `tests/golden/gui6b/manifest.sha256`（延续 `GUI-6A` `test_gui_gallery_golden.sh` 的宿主直编模式，零外部依赖）：
  - 场景 1：Desktop `1280×720 @ 100%`（Sage Light，双浮动窗口叠放含焦点 Level-2 / 非焦点 Level-1 阴影、8 dp 圆角、CJK+ASCII 标题、关闭按钮 Hover 态）；
  - 场景 2：Compact 7" `1280×720 @ 150%`（Sage Dark，双栏分屏 `compact_split=1`，30 dp 标题栏按钮）；
  - 场景 3：Mobile `390×844 @ 100%`（Slate Light，无边框全屏单应用）。

### 7.3 统一工程门禁
1. `python3 scripts/audit_libc_api.py --audit`
2. `python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server --include-prefix wm/ --source-label libwm/proto/wm.ipc --check`
3. `make PROFILE=x86_64-clang check-test-catalog test-host`
4. 双架构完整构建：`PROFILE=x86_64-clang` 与 `PROFILE=aarch64-clang`（含 `user/wm`、`libgfx`、`libwm`、`libgui`）
5. `python3 tools/tests/audit_user_pie.py --machine aarch64` 校验 `/bin/wm` 零非法重定位
6. `tools/tests/test_wm_m3_golden.sh` 通过
7. `/bin/wm` 链接审计：`nm` / 归档成员审计确认 `/bin/wm` 仅允许引用 `libgui` 的纯解码器与光标位图（`input_ps2.o`、`font.o` / `cursor_icon.o`），严禁链接 `widget.o`、`layout.o`、`theme*.o`、`platform.o`、`gui_m3_*.o` 或任何 `lv_*.o` 运行时符号。
