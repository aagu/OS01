# GUI-6B: Window Manager 状态机、三形态布局、Material 3 SSD 与全局快捷键实施计划（Plan）

## 1. 实施概览与分支约定
- **前置基准**：`master @ 6f97731`（已合入 `GUI-6A`）；已批准 Spec：`docs/gui6/GUI-6_MASTER_DESIGN.md`、`docs/superpowers/specs/2026-12-27-gui-6b-wm-upgrade-design.md`。
- **工作分支**：`feat/gui-6b-wm-upgrade`
- **Git 提交作者**：`user.name = aagu`，`user.email = aaguisme@gmail.com`
- **提交拆分原则**：按垂直切片拆分为 5 个原子阶段（Phase 1–5，对应 5 个独立可编译、可单测、可回滚 Commit）。每个阶段新增宿主测试文件均按 `hosttests/cases/test_wm_suite.c` 的元数据头格式声明 `link: wm-suite`（或相应 link group），并运行 `make regen-test-catalog` 同步 `mk/generated/test-*.mk`。

---

## 2. 分阶段实施计划（Phase 1–5）

### Phase 1（Commit 1）：`libwm` `WM_STATE_*` 协议增量扩展与正交窗口状态机

- **目标**：在不破坏既有 `wm_proto` ABI 与既有 `test_wm_suite` 精确断言的前提下，在 `user/wm/wm_scene.{h,c}` 建立完整正交窗口状态机（`FLOATING / MAXIMIZED / TILED_LEFT / TILED_RIGHT / FULLSCREEN` + `minimized` + `saved_floating` + `pre_fullscreen_mode` + 6 级 Z-order `FULLSCREEN` 叠放），并打通 `hosttests/mk/wm.mk` 的 `libgfx` 头路径配置。
- **修改/新增文件**：
  - `libwm/proto/wm.ipc`：在 `flags wm_state_flags : u32` 中追加：
    - `WM_STATE_FULLSCREEN  = 1 << 3`
    - `WM_STATE_TILED_LEFT  = 1 << 4`
    - `WM_STATE_TILED_RIGHT = 1 << 5`
  - 重新生成 IDL 产物：`python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server --include-prefix wm/ --source-label libwm/proto/wm.ipc`（更新 `libwm/include/wm/wm_proto_gen.h`、`libwm/src/wm_proto_*_gen.c`、`libwm/server/wm_proto_server_gen.c`，保持 `sizeof(wm_evt_configure_t) == 24u`）。
  - `user/wm/wm_scene.h`：
    - `#include <gfx_tokens.h>`；移除旧的 `WM_MIN_WORK_AREA_H >= WM_SSD_TITLE_H + ...` 静态断言（保持 `WM_MIN_WORK_AREA_H = 90` 协议常量不变），`WM_SSD_TITLE_H` 设为 `GFX_CHROME_TITLEBAR_H`（`42`）。
    - 新增 `wm_win_mode_t`、`wm_saved_geom_t`、`wm_ssd_metrics_t`；在 `wm_window_t` 新增 `mode`、`pre_fullscreen_mode`、`minimized`、`saved_floating`、`ssd`、`show_desktop_hidden`。
    - 声明公共状态机 API：`wm_scene_set_window_mode`、`wm_scene_toggle_maximize`、`wm_scene_toggle_fullscreen`、`wm_scene_set_minimized`、`wm_scene_restore_window`、`wm_scene_toggle_show_desktop`、`wm_scene_cycle_focus`、`wm_scene_refresh_window_ssd`。
  - `user/wm/wm_scene.c`：
    - 扩展 `window_stack_group(w)` 为 6 级（`0` 被动 `BACKGROUND`、`1` 主动 `BACKGROUND`、`2` 非全屏 `NORMAL`、`3` `TOP`、`4` 活跃非最小化 `FULLSCREEN`、`5` `OVERLAY`），并在模式切换 / 最小化 / 恢复时按新分组重新归位 `z_order` 并损伤全屏。
    - 更新 `wm_scene_visible_frame()`：当 `w->mode == WM_WIN_MODE_FULLSCREEN` 时返回 `[0, screen_w) × [0, screen_h)`（而非 `work_area`）。
    - 实现正交 `minimized` 过滤（`wm_scene_hit_test`、`window_is_focusable`、`top_mapped_window`、`wm_render_frame` 均跳过 `minimized == true`）、`saved_floating` 与 `pre_fullscreen_mode` 快照保护、窄工作区安全夹取（`wa.h < WM_MIN_CONTENT_H + title_h_px + border_px` 防下溢退化）、仅在非浮动模式附加新 `WM_STATE_*` 位的 `WM_EVT_CONFIGURE` 发射逻辑。
    - 实现 `wm_scene_cycle_focus(scene, reverse)`（含 0 窗返回 `0`、1 窗直接返回不重排边界）与 `wm_scene_toggle_show_desktop(scene)`。
  - `hosttests/mk/wm.mk`：`WM_COMP_CFLAGS` 追加 `-I$(TESTS_DIR)/libgfx`（注意：`wm_scene.c` 仅使用 `gfx_tokens.h` 内联函数与宏，不增加 `test_wm_tcp.elf` 链接依赖）。
  - `hosttests/cases/test_wm_suite.c`：同步更新第 `1150`、`3123` 行中依赖旧 `24px` 标题栏高度的 `frame_y` 夹取断言为基于 `w->ssd.title_h_px` / `WM_SSD_TITLE_H`。
  - 新增 `hosttests/cases/test_wm_state_machine.c`（`link: wm-suite`）并运行 `make regen-test-catalog`：覆盖全部模式迁移、`saved_floating`、`pre_fullscreen_mode`（如 `TILED_LEFT -> FULLSCREEN -> TILED_LEFT`）、`FULLSCREEN` 位于 `TOP` 之上且 `OVERLAY` 之下、`minimized` 正交性、`fixed_size`/非 `NORMAL` 拒绝、`cycle_focus` 0/1/N 窗、`toggle_show_desktop`。
- **阶段验收**：
  - `python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server --include-prefix wm/ --source-label libwm/proto/wm.ipc --check`
  - `make PROFILE=x86_64-clang check-test-catalog test-host`
  - `x86_64-clang` & `aarch64-clang` 编译 `libwm`、`user/wm` 通过。

---

### Phase 2（Commit 2）：三形态响应式布局引擎（Desktop / Compact 7" / Mobile）

- **目标**：实现纯整数逻辑宽度形态判定与三形态响应式布局（Desktop 边缘贴靠与拖离还原、Compact 单窗填充与 `compact_split` 双栏 50/50 槽位管理、Mobile 无边框全屏、动态 `work_area` / `scale_pct` / `form_factor` 重排）。
- **修改/新增文件**：
  - `user/wm/wm_scene.h`：
    - 新增 `wm_form_factor_t`（`WM_FORM_DESKTOP=0 / WM_FORM_COMPACT=1 / WM_FORM_MOBILE=2`）。
    - 在 `wm_scene_t` 新增：`uint32_t scale_pct`（默认 `100`）、`wm_form_factor_t form_factor`、`bool form_factor_override`、`wm_form_factor_t form_factor_override_val`、`bool compact_split`、`wm_win_handle_t compact_slots[2]`、以及拖离还原追踪字段（`tearoff_pending`、`tearoff_start_x/y`）。
    - 声明：`wm_scene_set_scale`、`wm_scene_set_form_factor_override`、`wm_scene_toggle_compact_split`、`wm_scene_relayout`、`wm_scene_window_is_visible`、`wm_scene_detect_form_factor`。
  - `user/wm/wm_scene.c`：
    - 实现纯整数逻辑宽度判定：`logical_w = (int32_t)(((int64_t)screen_w * 100) / (int64_t)gui_clamp_scale_pct(scale_pct))`（`>= 1024 -> DESKTOP`，`600..1023 -> COMPACT`，`< 600 -> MOBILE`）。
    - 实现 `wm_scene_refresh_window_ssd()`：按 `form_factor`、`scale_pct`、`mode`、`flags` 统一计算 `border_px / title_h_px / radius_px / btn_size_px / btn_gap_px / btn_pad_r_px / resize_grip_px`（无装饰窗与全屏/Mobile 恒 `radius_px = 0`）。
    - 实现 Desktop 拖离还原（位移 `> gui_dp_to_px(8, scale_pct)` 还原 `FLOATING` 并按水平比例锚定指针）与释放边缘贴靠（左/右 `12 dp` -> `TILED_LEFT/RIGHT`，顶 `8 dp` -> `MAXIMIZED`）。
    - 实现 Compact 双栏 `compact_slots[2]` 确定性槽位分配、剩余单窗自动扩展填满工作区（最小化/关闭一窗后无半屏空白）、第 3 窗通过 `wm_scene_window_is_visible()` 隐藏但保留状态。
    - 实现 Mobile 单窗无边框全屏；在 `scene_update_work_area()` / `wm_scene_set_scale()` / `wm_scene_set_form_factor_override()` 中统一调用 `wm_scene_relayout()` 并下发 `WM_EVT_CONFIGURE`。
  - 新增 `hosttests/cases/test_wm_form_factor_layout.c`（`link: wm-suite`）并运行 `make regen-test-catalog`：覆盖 `1280×720@150% -> 853 dp (COMPACT)`、`1024×768@100% -> DESKTOP`、`390×844@100% -> MOBILE`、窄工作区（`wa.h=90` @ `100%/150%`）防下溢、Desktop 边缘贴靠与拖离还原、Compact 双栏与单窗自动铺满、Mobile 全屏及动态切换重排。
- **阶段验收**：
  - `make PROFILE=x86_64-clang check-test-catalog test-host`
  - `x86_64-clang` & `aarch64-clang` 编译 `user/wm` 通过。

---

### Phase 3（Commit 3）：`libgfx` M3 受控桥接与 `user/wm` Material 3 SSD 重构

- **目标**：在不破坏 `gfx_handle_t` 不透明封装的前提下新增 `libgfx` M3 桥接与圆角裁剪 XRGB blit；全面重构 `user/wm/wm_render.{h,c}` 为 Material 3 + Fluent 8 dp 服务端窗口装饰，落地阴影脏区与圆角遮挡收缩修正，移除 `wm_render.c` 对 `libgui` 字体桩的依赖。
- **修改/新增文件**：
  - `libgfx/gfx_m3.h`：声明 `gfx_m3_draw_cb_t`、`gfx_handle_draw_m3(gfx_handle_t *h, gfx_m3_draw_cb_t cb, void *ctx)`、`gfx_m3_blit_xrgb(gfx_surface_t *dst, int32_t dx, int32_t dy, const uint32_t *src, uint32_t src_stride_bytes, uint32_t src_w, uint32_t src_h)`（在 `gfx_m3.h` 前置声明 `struct gfx_handle; typedef struct gfx_handle gfx_handle_t;` 或包含 `gfx.h` 避免循环依赖）。
  - 新增 `libgfx/gfx_m3_bridge.c`：包含 `internal.h` 实现 `gfx_handle_draw_m3()` 与 `gfx_m3_blit_xrgb()`（直角扫描线走 `memcpy`/字拷贝快路径，仅圆角边缘行逐像素按 `gfx_clip_alpha_at()` 做抗锯齿覆盖）。
  - `libgfx/Makefile`：将 `gfx_m3_bridge.c` 加入编译源列表。
  - `user/wm/wm_scene.{h,c}`：
    - 在 `wm_scene_t` 新增 `gfx_seed_t theme_seed`（默认 `GFX_SEED_SAGE`）、`bool dark_mode`（默认 `false`）、`uint8_t focus_ring_dp`（默认 `GFX_FOCUS_RING_DP_DEFAULT = 0`）、按钮悬停/按下状态（`hover_win / hover_btn / pressed_win / pressed_btn`）与标题栏双击追踪（`last_title_click_ms / win / x / y`）。
    - 新增按钮几何查询 `wm_window_min_btn_rect` / `wm_window_max_btn_rect` / `wm_window_close_btn_rect`（保留 `wm_window_close_btn_rect` 兼容签名）与阴影/不透明区辅助 `wm_window_shadow_bounds`、`wm_window_opaque_rect`；扩展 `wm_scene_handle_pointer_at(..., uint64_t now_ms)`（原 `wm_scene_handle_pointer()` 保留为传 `0` 的兼容包装），实现三按钮点击动作、Hover/Pressed 局部矩形脏区与标题栏 `<= 400 ms` 双击。
    - 移动、销毁、焦点变更、最小化/恢复、模式切换均按旧/新 `wm_window_shadow_bounds()` 损伤屏幕。
  - `user/wm/wm_render.{h,c}`：
    - 移除 `#include <gui/gui_font.h>` 与 `gui_builtin_ascii_glyph` 调用，全面改用 `gfx_tokens.h` / `gfx_m3.h` / `gfx_icon.h` / `gfx_cjk_font.h` + `gfx_handle_draw_m3()`。
    - 绘制流程：兜底壁纸用 `scheme->surface` -> 按 `wm_scene_window_is_visible()` 过滤 -> 按 `wm_window_opaque_rect()` 执行圆角内缩遮挡剔除 -> 先绘制 `GFX_ELEVATION_1/2` 缓存九宫格阴影 -> 绘制 8 dp 圆角容器底色（`surface_container_low`）与标题栏（焦点 `surface_container_high` / 非焦点 `surface_container` + 底部分隔线 `outline_variant`）-> 绘制 `gfx_cjk_draw_text` UTF-8 标题与 3 颗胶囊图标按钮（`GFX_ICON_MINIMIZE` / `GFX_ICON_MAXIMIZE` / `GFX_ICON_RESTORE` / `GFX_ICON_SPLIT` / `GFX_ICON_CLOSE` + Hover/Pressed State Layer）-> 客户端像素（`radius_px == 0` 走原 `gfx_sprite_blit()`，`radius_px > 0` 走 `gfx_set_rounded_clip()` + `gfx_m3_blit_xrgb()`）-> 外描边 `outline_variant`（无黑色焦点边框；仅 `focus_ring_dp > 0 && focused` 绘 `primary` 环）-> Desktop 浮动可缩放窗右下角 `14 dp` 斜角指示线。
  - `hosttests/mk/wm.mk`：
    - 在 `$(WM_HOST_DIR)` 下为 `gfx_tokens.o`、`gfx_m3_primitives.o`、`gfx_m3_shadow.o`、`gfx_m3_bridge.o`、`gfx_icon.o`、`gfx_cjk_font.o` 编写自包含编译规则（使用 `$(GFX_CLIENT_PROD_CFLAGS)`，确保 `test_wm_suite` 等 scoped 构建无需依赖 `gui.mk`），并将这 6 个对象加入 `LINK_GROUP_wm-suite`。
    - 核实 `WM_RENDER_CFLAGS` 通过 `$(GFX_CLIENT_PROD_CFLAGS)` 已包含 `-I$(TESTS_DIR)/libgfx`，并移除不再需要的 `-I$(TESTS_DIR)/libgui/include`（或仅保留确有需要的头路径）。
  - `hosttests/cases/wm_render_fixture.c`：同步更新兜底背景色 `WMR_BG_COLOR` 为 `g_m3_palettes[GFX_SEED_SAGE][0].surface`（`0x00F4F7F2u`），移除已废除的 `gui_builtin_ascii_glyph` 桩。
  - 新增 `hosttests/cases/test_wm_m3_ssd_render.c`（`link: wm-suite`）并运行 `make regen-test-catalog`：覆盖 `gfx_handle_draw_m3` / `gfx_m3_blit_xrgb`、无装饰窗 `gfx_sprite_blit` 快路径、焦点/非焦点色板、无黑边与 `focus_ring_dp=2`、三按钮命中与局部脏区、标题栏双击、阴影脏区零残影、圆角不透明收缩不黑角、`FULLSCREEN` 盖过 `TOP` 且低于 `OVERLAY`。
- **阶段验收**：
  - `make PROFILE=x86_64-clang check-test-catalog test-host`
  - `python3 scripts/audit_libc_api.py --audit`
  - `x86_64-clang` & `aarch64-clang` 编译 `libgfx`、`user/wm` 通过。

---

### Phase 4（Commit 4）：`libgui` Super 修饰键补齐与全局快捷键引擎

- **目标**：在 `libgui` PS/2 解码器中向后兼容补齐 `GUI_MOD_LSUPER` / `GUI_MOD_RSUPER`，并在 `user/wm/wm_scene.c` 实现完整全局快捷键分派、安全槽位索引的 `suppressed_keys[32]` 抑制位图、grab 隔离与 `GUI-6C` Shell 热键钩子预留。
- **修改/新增文件**：
  - `libgui/include/gui/gui_input.h`：向后兼容追加 `GUI_MOD_LSUPER = 1 << 7`、`GUI_MOD_RSUPER = 1 << 8`（保持 bit `0..6` 不变）。
  - `libgui/src/input_ps2.c`：在 `ps2_modifier_bit()` 补充 `GUI_PS2_KEY_LSUPER -> GUI_MOD_LSUPER`、`GUI_PS2_KEY_RSUPER -> GUI_MOD_RSUPER`。
  - `hosttests/cases/test_gui_input_suite.c`：追加 `GUI_PS2_KEY_LSUPER` / `GUI_PS2_KEY_RSUPER` 按下/释放的修饰位断言。
  - `user/wm/wm_scene.h`：
    - 定义 `WM_MOD_LSHIFT_BIT (1u << 0)`、`WM_MOD_RSHIFT_BIT (1u << 1)`、`WM_MOD_LSUPER_BIT (1u << 7)`、`WM_MOD_RSUPER_BIT (1u << 8)`。
    - 定义 `wm_shell_hotkey_t`（`WM_SHELL_HOTKEY_LAUNCHER = 1`、`WM_SHELL_HOTKEY_OVERVIEW = 2`），并在 `wm_scene_ops_t` 中预留可选回调 `bool (*on_shell_hotkey)(void *ctx, wm_shell_hotkey_t hotkey)`（归属 `GUI-6C` 接入）。
    - 在 `wm_scene_t` 新增 `uint8_t suppressed_keys[32]`。
  - `user/wm/wm_scene.c`：
    - 实现与 `gui_ps2_key_slot()` 等价的内部映射 `wm_key_slot(uint16_t physical_key)`（`0x000..0x07F -> 0..127`、`0x100..0x17F -> 128..255`，越界返回 `-1`）及位图操作辅助函数。
    - 在 `wm_scene_handle_key()` 中实现：
      1. `WM_KEY_UP` 时无论焦点或 `keyboard_grab_win` 是否变化，若 `suppressed_keys` 对应槽位已置位则无条件清零并吞掉该事件；
      2. 最高优先级 `Ctrl+Alt+Esc` 绕过 `keyboard_grab_win` 触发 `wm_scene_release_all_grabs`；
      3. 无 `keyboard_grab_win` 时在 `WM_KEY_DOWN` 边沿分派 `Alt+Tab` / `Alt+Shift+Tab`、`Alt+F4`、`Super+Up` / `Alt+F10`、`Super+Down`、`Super+Left/Right`、`Super+D`、`Super+F` / `Alt+F11`、`Super+Space` / `Super+Tab`（仅在 `ops.on_shell_hotkey` 非空且返回 `true` 时消费并抑制），并在 `WM_KEY_REPEAT` 吞掉已抑制键防止抖动。
  - 新增 `hosttests/cases/test_wm_hotkeys.c`（`link: wm-suite`）并运行 `make regen-test-catalog`：覆盖全部快捷键、E0 键槽位边界、`WM_KEY_UP` 焦点切换后无条件清理、repeat 吞掉、`WM_GRAB_KEYBOARD` 隔离与 `on_shell_hotkey` 钩子。
- **阶段验收**：
  - `make PROFILE=x86_64-clang check-test-catalog test-host`
  - `x86_64-clang` & `aarch64-clang` 编译 `libgui`、`user/wm` 通过。

---

### Phase 5（Commit 5）：CLI / `--probe` 扩展、QEMU 坐标同步、无头 PPM 黄金回归与全量门禁

- **目标**：接通 `user/wm/wm_main.c` 启动参数、环境变量与 `--probe` 扩展，同步 `qemutests` 的标题栏/关闭按钮点击坐标，建立三形态无头 PPM 黄金视觉回归测试，并完成全套双架构 + PIE + 链接审计门禁。
- **修改/新增文件**：
  - `user/wm/wm_main.c`：
    - 启动读取 `getenv("OS01_SCALE")` 并解析 CLI：`--scale <100..300>`、`--form-factor <auto|desktop|compact|mobile>`、`--seed <sage|slate|orchid|clay>`、`--dark <0|1>`、`--focus-ring <0|2>`（非法值打印明确错误并返回 `1`）。
    - 将单调时钟毫秒传给 `wm_scene_handle_pointer_at()` 支持真实标题栏双击。
    - 向后兼容扩展 `--probe` 输出：顶层追加 `scale_pct=%u`、`form_factor=%u`、`compact_split=%d`、`theme_seed=%u`、`dark_mode=%d`（纳入 FNV-1a 变化哈希）；每个 `win_%u=` 条目在 `title:` 前追加 `mode:%u,minimized:%d`。
  - `qemutests/wm_e2e_test.py`（约第 `553` 行）与 `qemutests/terminal_wm_e2e.py`（约第 `546`、`803-804` 行）：核对并更新 42px 标题栏拖拽 Y 坐标与 28px 关闭按钮 X/Y 坐标（如 `fy + 21` 与 `fx + fw - 24`），确保 E2E 点击精准命中。
  - 新增宿主无头黄金渲染程序与脚本：
    - `tools/tests/wm_m3_golden_runner.c`（宿主直编，链接 `wm_scene.o`、`wm_render.o`、`wm_rect.o`、`libgfx` M3/icon/CJK 对象，零外部依赖）
    - `tools/tests/test_wm_m3_golden.sh`（延续 `tools/tests/test_gui_gallery_golden.sh` 的编译 + 生成 + SHA-256 校验模式，支持 `--update` 刷新基线）
    - `tests/golden/gui6b/manifest.sha256`（覆盖 Desktop `1280×720@100%` Sage Light、Compact 7" `1280×720@150%` Sage Dark 双栏分屏、Mobile `390×844@100%` Slate Light 3 组场景）。
- **全套收口门禁**：
  1. `python3 scripts/audit_libc_api.py --audit`
  2. `python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server --include-prefix wm/ --source-label libwm/proto/wm.ipc --check`
  3. `make PROFILE=x86_64-clang check-test-catalog test-host`
  4. `make PROFILE=x86_64-clang` 与 `make PROFILE=aarch64-clang` 双架构完整构建通过
  5. `python3 tools/tests/audit_user_pie.py --machine aarch64` 校验 `/bin/wm` 零非法重定位
  6. `bash tools/tests/test_wm_m3_golden.sh` 通过
  7. `/bin/wm` 链接审计：通过 `nm` / 归档成员审计确认 `/bin/wm` 仅允许引用 `libgui` 的 `input_ps2.o` 与 `font.o`/`cursor_icon.o`，严禁出现 `widget.o`、`layout.o`、`theme*.o`、`platform.o`、`gui_m3_*.o` 或任何 `lv_*.o` 符号。

---

## 3. 风险点与缓解预案

| 风险项 | 影响 | 缓解预案 |
|---|---|---|
| `test_wm_suite.c` 中存在隐含 `24px` 标题栏或精确 `state_flags` 断言 | Phase 1 / Phase 3 宿主机单测回归失败 | Phase 1 即先运行全量 `test_wm_suite`，明确保持常规浮动 `state_flags` 发射集合不变，逐一核查并更新 `1150`/`3123` 行等显式依赖 `WM_SSD_TITLE_H` 的断言。 |
| `hosttests/mk/wm.mk` 在 scoped 单测模式下不加载 `gui.mk` | 跨引用 `$(GUI_HOST_DIR)/gfx_*.o` 导致单独编译 `test_wm_suite` 报找不到规则 | Phase 3 在 `hosttests/mk/wm.mk` 中直接为 `$(WM_HOST_DIR)/gfx_*.o` 提供自包含编译规则，与 `gui.mk` 完全解耦。 |
| `wm_render_fixture.c` 使用 `-Wl,--wrap=gfx_sprite_blit` 校验裁剪 | 若无装饰窗口误走 `gfx_m3_blit_xrgb` 将破坏既有裁剪计数断言 | 严格执行 Spec §2.1/§4.3 约定：无装饰窗口与 `radius_px == 0` 窗口恒走 `gfx_sprite_blit()` 快路径，仅 `radius_px > 0` 走 `gfx_m3_blit_xrgb()`。 |
| QEMU E2E 测试硬编码旧 24px 标题栏与 16px 关闭按钮坐标 | `wm_e2e_test.py` / `terminal_wm_e2e.py` 点击失准 | Phase 5 统一核对并更新坐标至 42px 标题栏中线与 28px 按钮中心，避免依赖边缘像素。 |
| `/bin/wm` 意外拉入 `libgui` 控件/主题运行时 | 违反 `GUI-6_MASTER_DESIGN.md` §2.3 红线 | 全程仅在 `libgfx` 侧实现 SSD 渲染与桥接，Phase 5 收口执行 `nm` / 链接成员审计硬门禁。 |
