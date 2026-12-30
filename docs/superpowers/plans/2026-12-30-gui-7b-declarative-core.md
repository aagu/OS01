# GUI-7B 实施计划：`libui.so` 声明式 UI 内核、纯整数 Flexbox 布局与脏区 Diff

- **状态**：Approved
- **日期**：2026-12-30
- **关联规格**：`docs/superpowers/specs/2026-12-30-gui-7b-declarative-core-design.md`（Approved）
- **工作分支**：`feat/gui-7b-declarative-core`（基于 `64dc8db`）

---

## 1. 阶段划分与提交拓扑（6 个原子垂直提交）

| Commit | 主题 | 涉及文件 | 阶段验收 |
| :--- | :--- | :--- | :--- |
| **C1** | `docs(gui-7b): add declarative UI core design spec and implementation plan` | `docs/superpowers/specs/2026-12-30-gui-7b-declarative-core-design.md`, `docs/superpowers/plans/2026-12-30-gui-7b-declarative-core.md` | 文档评审 `APPROVE` |
| **C2** | `libui: add public core headers, frame arena allocator, and ID state pool` | `libui/include/ui/{layout,state,canvas,wm_bridge,ui}.h`, `libui/internal/ui_internal.h`, `libui/src/{ui_arena,ui_state}.c` | 语法无告警、零浮点、零每帧堆分配 |
| **C3** | `libui: implement pure-integer 3-pass Flexbox layout, dirty-rect diff, and core DSL` | `libui/src/{ui_layout,ui_render,ui_core}.c` | 3-Pass 布局、UTF-8/CJK 折行、命令 Diff、圆角裁剪与 `UI_CUSTOM_CANVAS` |
| **C4** | `libui: add poll-driven WM bridge and dual-arch libui.so build/packaging wiring` | `libui/src/ui_wm_bridge.c`, `libui/Makefile`, `mk/components/{sysroot,user,test-static}.mk`, `user/Makefile`, `config/rootfs.mk`, `config/packages/libgui/recipe.json`, `tools/tests/test_user_build.py` | 双架构 `lib` 编译通过、`DT_NEEDED` 仅含 `libwm`/`libgfx`/`libc`、零浮点指令、`test-archive-audit` + `test_user_build.py` 通过 |
| **C5** | `test(libui): add test_ui_core host suite and headless PPM golden regression` | `hosttests/cases/test_ui_core.c`, `hosttests/mk/gui.mk`, `config/test-scenarios.json`, `config/test-catalog.json`, `mk/generated/*`, `tools/tests/test_ui_core_golden.sh`, `tools/tests/golden/ui_core/*.sha256` | `test_ui_core` + `test_ui_theme` + `check-test-catalog` + 3 场景新黄金 PPM + 既有 5 套 23 场景零漂移 |
| **C6** | `docs(gui-7b): mark GUI-7B complete in roadmap, gui architecture doc, and changelog` | `docs/roadmap.md`, `docs/gui/gui.md`, `docs/changelog.md` | 全量门禁复核通过，`git status` 干净 |

---

## 2. 逐模块实施细节

### Phase 1（C2）：公共头文件、内部结构体、Arena 与状态池

1. **`libui/include/ui/layout.h`**：
   - `ui_form_factor_t`（`UI_FORM_DESKTOP = 0`, `UI_FORM_COMPACT = 1`, `UI_FORM_MOBILE = 2`）及内联纯整数辅助函数 `ui_clamp_scale_pct()`、`ui_dp_to_px()`、`ui_px_to_dp()`、`ui_compute_form_factor()`（与 `user/wm/wm_scene.c:109-120` 逐像素等价）。
   - `ui_rect_t { int32_t x, y, w, h; }`、`ui_edges_t { int32_t top, right, bottom, left; }`（辅以 `UI_EDGES_ALL(v)`、`UI_EDGES_XY(x, y)`、`UI_EDGES(t, r, b, l)`）。
   - `ui_size_kind_t`（`UI_SIZE_KIND_FIT`, `FIXED`, `GROW`, `PERCENT`）与 `ui_size_t` 构造宏 `UI_SIZE_FIT()`, `UI_SIZE_FIXED(dp)`, `UI_SIZE_GROW(w)`, `UI_SIZE_PERCENT(pct)`, `UI_SIZE_BPS(bps)`。
   - `ui_dir_t`（`ROW`, `COLUMN`, `STACK`）、`ui_justify_t`（6 种）、`ui_align_t`（4 种）、`ui_style_t`（尺寸、`min/max`、`padding`、`gap_dp`、`cross_gap_dp`、`wrap`、`clip`、`scroll_x`/`scroll_y`、背景色、边框色与宽度、圆角 `radius_dp`、阴影 `elevation` 0..2、交互标志 `UI_FLAG_INTERACTIVE`/`FOCUSABLE`/`SCROLLABLE`/`DISABLED`/`STATE_LAYER`、状态层前景色 `state_layer_argb`）。
   - `ui_text_style_t`（`gfx_font_family_t family`、`int32_t size_dp`、`uint32_t color_argb`、`uint32_t max_lines`、`bool wrap`、`bool monospace`、`ui_align_t text_align`）。

2. **`libui/include/ui/state.h`**：
   - `typedef uint64_t ui_id_t;`
   - `ui_interact_t { ui_id_t id; ui_rect_t rect; bool hovered; bool active; bool focused; bool clicked; int32_t scroll_x; int32_t scroll_y; int32_t content_w; int32_t content_h; }`
   - `ui_input_event_t`（`UI_INPUT_POINTER_MOVE` / `POINTER_BUTTON` / `POINTER_WHEEL` / `KEY` / `FOCUS` / `RESIZE` / `SCALE` / `THEME`）及键码常量（与 `libwm` / Linux input keycodes 兼容：`UI_KEY_TAB = 15`, `UI_KEY_ENTER = 28`, `UI_KEY_SPACE = 57`, `UI_MOD_SHIFT = 1`）。
   - ID 哈希辅助函数：`ui_id_hash_str(uint64_t seed, const char *s)`、`ui_id_hash_u64(uint64_t seed, uint64_t v)`。

3. **`libui/include/ui/canvas.h`**：
   - `typedef void (*ui_canvas_draw_fn)(gfx_surface_t *surface, ui_rect_t bounds, const ui_interact_t *interact, void *user_data);`
   - `ui_interact_t ui_custom_canvas(ui_ctx_t *ctx, const char *id, ui_style_t style, ui_canvas_draw_fn draw_cb, void *user_data, uint64_t content_version);`
   - `#define UI_CUSTOM_CANVAS(ctx, id, style, draw_cb, user_data, version) ui_custom_canvas((ctx), (id), (style), (draw_cb), (user_data), (version))`

4. **`libui/include/ui/wm_bridge.h`**：
   - `UI_SURFACE_BUDGET_BYTES = (16u * 1024u * 1024u)`
   - `ui_wm_app_config_t`（`title`, `width`, `height`, `surface_type`, `flags`, `arena_bytes`, `state_cap`, `extra_fd`, `extra_fd_cb`, `extra_fd_user`, `on_close_cb`, `on_close_user`）
   - `ui_wm_app_create()`, `ui_wm_app_destroy()`, `ui_wm_app_run()`, `ui_wm_app_step_once(app, timeout_ms, build_cb, user_data)`, `ui_wm_app_request_quit()`, `ui_wm_app_ctx()`, `ui_wm_app_theme()`, `ui_wm_app_surface_budget_ok(w, h)`。

5. **`libui/include/ui/ui.h`**：
   - `ui_text_measure_fn`（可选测试桩回调：`int32_t (*)(uint32_t codepoint, int32_t size_px, bool monospace, void *user)`，缺省使用 `gfx_font_default` + `gfx_font_get_glyph`）。
   - `ui_config_t`（`viewport_w`, `viewport_h`, `scale_pct`, `arena_bytes`, `state_cap`, `max_cmd_snaps`, `theme`, `text_measure`, `text_measure_user`）。
   - 生命周期与输入：`ui_ctx_create`, `ui_ctx_destroy`, `ui_set_viewport`, `ui_set_scale_pct`, `ui_set_theme`, `ui_get_theme`, `ui_form_factor`, `ui_push_input`, `ui_begin_frame`, `ui_end_frame`。
   - DSL 与原语：`ui_begin_box`, `ui_end_box`, `ui_push_id_str`, `ui_push_id_u64`, `ui_pop_id`, `UI_BOX`, `UI_ROW`, `UI_COLUMN`, `UI_STACK`, `UI_SCROLL`, `UI_ID_SCOPE`, `UI_ID_INDEX`, `ui_spacer`, `ui_rect`, `ui_text`, `ui_icon`。
   - 状态查询与渲染：`ui_query_interact`, `ui_state_get_custom`, `ui_state_set_custom`, `ui_dirty_rects`, `ui_force_full_repaint`, `ui_render`, `ui_render_rects`, `ui_get_stats`。

6. **`libui/internal/ui_internal.h` + `ui_arena.c` + `ui_state.c`**：
   - `ui_arena_t` 实现 8 字节对齐线性分配、无符号溢出检测、`ui_arena_alloc_zero()`、`ui_arena_strndup()`、`ui_arena_reset()`。
   - `ui_state_pool_t` 实现 2 的幂容量开放寻址（`EMPTY/OCCUPIED/TOMBSTONE`）、严格 `i < cap` 探测上界、复用首个 `TOMBSTONE`、原地零堆分配 rehash（使用帧 Arena 临时表或预分配辅助数组在 `tombstone_count > cap / 4` 时压缩）、逆绘制序命中测试、指针捕获 + `UI_INPUT_FOCUS` 失焦清零、`Tab`/`Shift+Tab`（含 `focused_id == 0` 首/末选中）+ `Enter`/`Space` 激活、滚轮使用 `inner_h` 立即钳位、2 帧陈旧条目自动 GC。

### Phase 2（C3）：3-Pass Flexbox、命令列表 Diff、裁剪光栅化与核心总控

1. **`libui/src/ui_layout.c`**：
   - `int64_t` 饱和整数算术工具函数（`ui_sat_add`, `ui_sat_mul`, `ui_clamp_i32`）。
   - Pass 1 `measure_x`：递归计算 `fit_w`（文本使用码点推进测量、`UI_SIZE_PERCENT` 贡献 `min_w`）。
   - Pass 2 `resolve_x`：迭代冻结 `Grow` + 余数 `+1 px` 分配；负余量确定性收缩（`shrinkable_i = max(0, w_i - min_w_i)`）；`UI_DIR_ROW` `wrap == true` 分配 `ui_wrap_line_t[]` 存于 Arena 并每行独立分配 `Grow`；非滚动父容器下 `UI_NODE_TEXT` 钳位至 `<= inner_w`。
   - Pass 3 `wrap_text` + `measure_y` + `resolve_y` + `position`：
     - O(N) 码点推进 UTF-8/CJK 折行，每行通过 `ui_arena_strndup()` 产出 NUL 终止副本，支持 `max_lines` + `"..."`；
     - `UI_DIR_COLUMN` 主轴 `Grow`/收缩；`UI_DIR_ROW` `wrap == true` 复用 Pass 2 `ui_wrap_line_t[]` 累加行高 + `cross_gap`；
     - `UI_SCROLL` 回写 `(content_w, content_h, inner_w, inner_h)` 并钳位 `(scroll_x, scroll_y)`；
     - 绝对坐标定位 + 6 种 `justify` + 4 种 `align` + 祖先滚动偏移与 `clip_rect` 传递。

2. **`libui/src/ui_render.c`**：
   - DFS 命令发射：按 `CLIP_PUSH` → `SHADOW`（L1: `6/6/6/8 px`, L2+: `14/14/14/20 px`）→ `FILL_RECT/RRECT` → `STATE_LAYER` → `STROKE_RRECT` → `TEXT`（逐行）/ `ICON` / `CUSTOM_CANVAS` → 子节点 → `CLIP_POP`。
   - 每条绘制命令计算 64 位 FNV-1a 内容哈希；与 `prev_snaps[]` 逐条 Diff；合并相邻/重叠脏矩形并在 `> 16` 时选最小面积增量对合并至 `<= 16`；静止帧输出 `0` 脏区。
   - `ui_render_rects()`：遍历 `dr`，永不跳过 `CLIP_PUSH`/`CLIP_POP`；对 `active_clip.radius_px > 0` 精确检测 `dr` 是否命中四个 `r × r` 角域（不命中则 `gfx_set_clip_rect(s, dr ∩ active_clip)`，命中则 `gfx_set_rounded_clip(s, active_clip...)`），每条命令结束调用 `gfx_clear_clip(s)`。

3. **`libui/src/ui_core.c`**：
   - `ui_ctx_create`/`destroy`、帧生命周期（`ui_begin_frame` 复位 Arena 与临时计数器；`ui_end_frame` 兜底弹栈并记录 `stack_unbalanced` → 执行布局 → 同步状态池与 GC/rehash → 发射命令列表 → 脏区 Diff → 清除单帧 `clicked_id`）、节点构建 API 与统计导出。

### Phase 3（C4）：WM 桥接与双架构构建/打包集成

1. **`libui/src/ui_wm_bridge.c`**：
   - `ui_wm_app_surface_budget_ok(w, h)` 严守 `w * h * 4 * 2 <= 16 MiB`（`uint64_t` 防乘法溢出）。
   - `wm_connect` + `wm_surface_create` + `wm_callbacks_t` 全套回调映射至 `ui_push_input` / `ui_set_theme` / `ui_set_scale_pct` / `ui_set_viewport`。
   - `poll()` 事件循环（`wm_client_get_fd()` + 可选 `extra_fd`），零 60fps 空转。
   - 双缓冲脏区合并：非静止帧光栅化 `curr_dirty ∪ prev_frame_dirty`，提交 `wm_surface_damage(curr_dirty)`，再设 `prev_frame_dirty = curr_dirty`；静止帧（`curr_dirty_count == 0`）跳过呈现且**保留 `prev_frame_dirty`**；`resize` 时重置 `prev_frame_dirty` 为全屏。
2. **构建与打包文件修改**：
   - `libui/Makefile`、`mk/components/sysroot.mk`、`mk/components/user.mk`、`user/Makefile`、`config/rootfs.mk`、`config/packages/libgui/recipe.json`、`mk/components/test-static.mk`、`tools/tests/test_user_build.py`。

### Phase 4（C5）：宿主单测与 Offscreen 黄金 PPM 回归

1. **`hosttests/cases/test_ui_core.c`**：完整覆盖规格 §4.1 所列 7 大类测试（Arena 零每帧分配与 OOM、宏嵌套与未平衡恢复、Flexbox 全模式与负余量收缩、UTF-8/CJK 折行与 NUL 终止、三形态断点、状态池与 tombstone 压缩/失焦/焦点环、命令 Diff/阴影 L2 20px/圆角角域裁剪/`UI_CUSTOM_CANVAS`）。
2. **`hosttests/mk/gui.mk` + `config/test-scenarios.json` + `scripts/scan_tests.py`**：接入 `test_ui_core` 并重新生成 `config/test-catalog.json` 与 `mk/generated/*`，通过 `check-test-catalog`。
3. **`tools/tests/test_ui_core_golden.sh`**：编译无头 Offscreen 渲染器渲染 3 场景（Desktop / Compact / Mobile），校验 SHA-256 确定性与静止二次重绘 `dirty_count == 0`。

### Phase 5（C6）：文档更新与全量门禁复核

1. 更新 `docs/roadmap.md`（勾选 `GUI-7B` 全部交付项并记录闭环证据）、`docs/gui/gui.md`（新增 GUI-7B 架构章节）、`docs/changelog.md`。
2. 逐项运行规格 §4.3 全部验证门禁，最后导出 `git format-patch` 与 `APPLY.md`。
