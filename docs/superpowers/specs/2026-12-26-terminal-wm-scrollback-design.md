# GUI 终端（`terminal_wm`）内容滚动与回滚缓冲设计

## 1. 背景与范围

OS01 的 `user/terminal` 通过同一可执行文件同时支持全屏 TUI（`terminal.c` + `terminal_render.c`）和窗口化 GUI（`terminal_wm.c` + `terminal_wm_render.c`）两种模式。目前 GUI 模式的滚轮事件链路在协议与窗口管理器层已经基本打通（`wm.ipc` 的 `WM_POINTER_WHEEL`、`user/wm`、`tools/wm-viewer` 均已透传 `wm_evt_pointer_t.wheel`），但 `user/terminal` 尚未实现历史回滚缓冲（scrollback）、视口偏移渲染及键鼠滚动交互。

### 范围（In-Scope）
1. **滚轮符号契约对齐**：统一 `mouse_event_t.wheel` 与 `wm_evt_pointer_t.wheel` 为“向上滚动 > 0，向下滚动 < 0”，修正 PS/2 鼠标驱动符号并更新对应测试。
2. **`terminal_core` 环形回滚缓冲与视口模型**：按需启用（默认关闭，TUI 零开销），支持主屏历史写入、视口偏移读取、Sticky 回看、历史选区提取、`CSI 3 J` 清历史、`alt_active` 隔离及原子 Resize（含高度增减与历史联动）。
3. **`terminal_wm_render` 视口渲染与右侧滚动条**：按视口行渲染、视觉光标定位与隐藏、像素快速滚动保护、6px 轻量滚动条绘制与拖拽坐标映射。
4. **`terminal_key` 与 `terminal_wm` 交互**：`Shift+PageUp/PageDown/Home/End` 快捷键（支持 repeat）、鼠标滚轮（含备用屏转方向键）、滚动条拖拽、按键/粘贴自动回底、无选区复制回退校正、像素微调 Resize 短路径，以及 Probe 状态扩展。

### 非目标（Non-Goals）
- **软换行重排（Reflow）**：首版维持 `terminal_core_resize()` 现有的 No-reflow 语义，不追踪逻辑行 `wrapped` 标志。
- **跨滚动保留选区锚点**：发生视口滚动时清除当前高亮选区，避免视口坐标漂移；未来可独立演进为绝对行号选区。
- **TUI 模式滚动交互**：本设计保证 TUI 模式 100% 向后兼容且零内存增量，暂不在 `terminal.c` 开启滚动交互。
- **USB HID 鼠标滚轮驱动**：`kernel/driver/usb_hid_report.c` 目前采用 3 字节 Boot Report（写死 `out->wheel = 0`），USB 鼠标滚轮解析作为独立后续切片，不阻塞本功能。

---

## 2. 滚轮事件符号契约对齐

当前代码库中两处滚轮来源符号相反：
- `tools/wm-viewer/wm_viewer_sdl.c` 直接透传 SDL2 `ev->wheel.y`：**向上滚动为正（`+1`），向下滚动为负（`-1`）**。
- `kernel/driver/mouse_proto.c` 直接透传 PS/2 IntelliMouse 4-bit 补码 Z 轴：**向上滚动为负（`-1`），向下滚动为正（`+1`）**（驱动此前已对 `dy` 取反，但未对 `wheel` 取反）。

### 约定与改动
- **统一规范**：`mouse_event_t.wheel`（`kernel/include/uapi/mouse.h`）与 `wm_evt_pointer_t.wheel`（`libwm/proto/wm.ipc`）统一定义为：**正值表示向上滚动（远离用户 / 查看更早历史），负值表示向下滚动（朝向用户 / 返回较新内容）**。
- **`kernel/driver/mouse_proto.c`**：将 4-bit 补码解码出的 `int raw_wheel`（范围 `[-8, +7]`）取反后写入 `event->wheel = (int8_t)(-raw_wheel)`（范围 `[-7, +8]`，无 `int8_t` 溢出）。
- **`libwm/proto/wm.ipc`**：在 `wm_evt_pointer_t.wheel` 处补充符号约定注释，**不修改 wire layout、字段类型或协议版本**。
- **`hosttests/cases/test_mouse_proto.c`**：同步更新第 57–61 行滚轮断言（`0x01 → -1`、`0x0f → +1`、`0x08 → +8`）。

---

## 3. `terminal_core` 环形回滚缓冲与视口模型

文件：`user/terminal/terminal_core.h`、`user/terminal/terminal_core.c`

### 3.1 结构体扩展与兼容性

在 `term_core_t` 末尾追加以下字段，所有既有字段与公开函数签名保持不变：

```c
// Scrollback ring buffer (opt-in; sb_cap == 0 disables allocation, preserving TUI footprint)
term_cell_t *sb_buf;   // flat [sb_cap * sb_cols], NULL when sb_cap == 0
int          sb_cap;   // max history lines (0 = disabled)
int          sb_cols;  // column width of each row in sb_buf (always == cols when sb_buf != NULL)
int          sb_head;  // next write slot index in [0, sb_cap)
int          sb_count; // valid history lines in [0, sb_cap]
int          view_offset; // lines scrolled up from live bottom in [0, sb_count]
```

- `term_core_init(t, rows, cols)` 默认 `sb_cap = 0, sb_buf = NULL, sb_count = 0, view_offset = 0`，因此 TUI 模式和既有 `hosttests` 零内存增量、零行为变化。
- `term_core_free(t)` 释放 `sb_buf` 并将 `sb_buf/sb_cap/sb_cols/sb_head/sb_count/view_offset` 清零。

### 3.2 新增 API

1. **`int term_core_set_scrollback_cap(term_core_t *t, int cap)`**
   - `cap < 0` 或 `!t` 或 `t->cols <= 0` 返回 `-1`。
   - `cap == 0`：释放 `sb_buf`，重置 `sb_cap = sb_cols = sb_head = sb_count = view_offset = 0`，若原 `view_offset > 0` 则 `term_core_mark_all_dirty(t)`，返回 `0`。
   - `cap > 0`：做 `size_t` 乘法溢出检查（`cap * cols * sizeof(term_cell_t)`），分配新缓冲 `new_sb` 并清零；若原 `sb_buf` 存在，将最近 `keep = min(sb_count, cap)` 行按从老到新线性拷贝到 `new_sb[0..keep-1]`，提交新指针并置 `sb_head = keep % cap, sb_count = keep, sb_cap = cap, sb_cols = t->cols`，将 `view_offset` 夹紧到 `[0, keep]`。分配失败时保持原状态不变并返回 `-1`。

2. **`const term_cell_t *term_core_view_row(const term_core_t *t, int vrow)`**
   - 若 `!t || vrow < 0 || vrow >= t->rows` 返回 `NULL`。
   - 若 `t->alt_active || t->view_offset <= 0 || !t->sb_buf || t->sb_count <= 0`：返回 `term_core_screen(t) + (size_t)vrow * (size_t)t->cols`。
   - 否则设 `eff = (t->view_offset <= t->sb_count) ? t->view_offset : t->sb_count`：
     - 若 `vrow < eff`：`dist = eff - vrow`（`1..eff`，`1` 为最新历史行），`idx = (t->sb_head - dist + t->sb_cap) % t->sb_cap`（由于 `1 <= dist <= sb_count <= sb_cap`，`sb_head - dist + sb_cap >= 0`，无负数取模问题），返回 `t->sb_buf + (size_t)idx * (size_t)t->sb_cols`。
     - 若 `vrow >= eff`：返回 `t->main_buf + (size_t)(vrow - eff) * (size_t)t->cols`。

3. **`bool term_core_scroll_view(term_core_t *t, int delta)`**
   - `delta > 0` 向上翻历史，`delta < 0` 向下回实时。
   - 若 `!t || t->alt_active || t->sb_count <= 0 || delta == 0` 返回 `false`。
   - 使用饱和加减计算 `next = clamp(t->view_offset + delta, 0, t->sb_count)`（避免 `int` 溢出）。
   - 若 `next == t->view_offset` 返回 `false`；否则更新 `t->view_offset = next`，调用 `term_core_mark_all_dirty(t)`（同时清零 `scroll_lines_pending`），返回 `true`。

4. **`bool term_core_reset_view(term_core_t *t)`**
   - 若 `!t || t->view_offset == 0` 返回 `false`。
   - 置 `t->view_offset = 0`，若 `!t->alt_active` 则调用 `term_core_mark_all_dirty(t)`，返回 `true`。

### 3.3 写入、脏标记、清屏与备用屏语义

- **脏数组坐标系约定（关键不变量）**：
  - `t->dirty[vrow * cols + col]` 始终表示**当前视口坐标系**下 `(vrow, col)` 是否需要重绘。
  - 在 `set_glyph()` 和 `blank_cell()` 中：
    - 当 `t->alt_active || t->view_offset == 0` 时，`vrow = row`，与现状完全一致。
    - 当 `!t->alt_active && t->view_offset > 0` 时，主屏第 `row` 行对应视口行 `vrow = row + t->view_offset`；仅当 `vrow < t->rows` 时置 `t->dirty[vrow * cols + col] = true`，超出视口底部的写入不标脏。
- **`scroll_active()`**：
  - 若 `!t->alt_active && t->sb_buf && t->sb_cap > 0`：先将 `main_buf[0..cols-1]` 拷贝至 `sb_buf[sb_head * cols]`，`sb_head = (sb_head + 1) % sb_cap`，若 `sb_count < sb_cap` 则 `sb_count++`。
  - 执行 `main_buf` 上移 1 行并清空底行（与现状一致）。
  - 脏标记与视口同步：
    - 若 `t->alt_active || t->view_offset == 0`：按现状 `memmove(t->dirty, ...)`，底行标脏，递增 `t->scroll_lines_pending++`。
    - 若 `!t->alt_active && t->view_offset > 0`（用户正在回看历史）：
      - **不** `memmove(t->dirty)`，**不**递增 `t->scroll_lines_pending`。
      - 若 `t->view_offset < t->sb_count`（未触顶）：`t->view_offset++`。此时视口中所有行（含历史行与可见的主屏顶部行）在画面上的位置完全保持静止（Sticky 语义），无需重绘。
      - 若 `t->view_offset == t->sb_count`（已触顶且最老一行被环形覆盖）：`view_offset` 维持 `sb_count` 不变，调用 `term_core_mark_all_dirty(t)` 重绘全屏以反映内容顶出。
- **清屏（`CSI J`）**：
  - `CSI 0 J` / `CSI 1 J` / `CSI 2 J`：仅清除当前屏缓冲，**保留** `sb_buf` 与 `sb_count`。
  - `CSI 3 J`：清当前屏；若 `!t->alt_active`，同时清空历史（`sb_head = 0, sb_count = 0, view_offset = 0`）并 `term_core_mark_all_dirty(t)`。
- **备用屏（`\e[?1049h` / `\e[?1049l`）**：
  - 进入备用屏（`1049h`）：`sb_buf` 与 `sb_count` 保持不动，置 `alt_active = true`；在 `alt_active` 期间 `term_core_view_row()` 始终返回 `alt_buf`。
  - 退出备用屏（`1049l`）：置 `alt_active = false`，置 `view_offset = 0`（回到实时底部，方便用户立即看到退出全屏程序后的命令行），`term_core_mark_all_dirty(t)`。
- **选区提取（`term_core_extract_selection()`）**：
  - 逐行改用 `term_core_view_row(t, r)` 获取行指针，使历史视口下拖拽选中 + `Ctrl+Shift+C` 复制自然生效。

### 3.4 原子 Resize（含高度垂直联动）

`term_core_resize(term_core_t *t, int rows, int cols)` 保持两阶段原子性（失败返回 `-1` 且不修改 `t` 任何状态）：

1. **阶段 1（全部预分配与溢出校验）**：
   - 检查 `rows > 0 && cols > 0` 及 `rows * cols * sizeof(term_cell_t)` 溢出。
   - 若 `t->sb_cap > 0`，检查 `sb_cap * cols * sizeof(term_cell_t)` 溢出并分配 `new_sb`。
   - 分配 `nm`（`main_buf`）、`na`（`alt_buf`）、`nd`（`dirty`）。任一失败全部释放并返回 `-1`。
2. **阶段 2（数据迁移，无失败路径）**：
   - `alt_buf → na`：严格按现状拷贝左上角重叠矩形 `min(old_rows, rows) × min(old_cols, cols)`，绝不读写 `sb_buf`。
   - `main_buf` 与 `sb_buf` 迁移：
     - 先将旧 `sb_buf` 中有效 `sb_count` 行按从老到新线性拷贝到 `new_sb`（每行拷贝 `copy_cols = min(old_cols, cols)`，其余清零）。
     - **变矮联动**（`!t->alt_active && rows < old_rows && t->row >= rows`）：
       - `push = t->row - (rows - 1)`（范围 `1..old_rows - rows`）。
       - 若 `new_sb != NULL`：将旧 `main_buf[0..push-1]` 按顺序压入 `new_sb`（环形写入更新 `new_head` / `new_count`）。
       - 将旧 `main_buf[push..push + rows - 1]` 拷贝至 `nm[0..rows-1]`；新光标行 `new_row = rows - 1`。
     - **变高联动**（`!t->alt_active && rows > old_rows && new_sb != NULL && new_count > 0`）：
       - `pull = min(new_count, rows - old_rows)`。
       - 从 `new_sb` 尾部弹出 `pull` 行填入 `nm[0..pull-1]`，原 `main_buf[0..old_rows-1]` 拷贝至 `nm[pull..pull+old_rows-1]`；更新 `new_count -= pull`、`new_head = (new_head - pull + sb_cap) % sb_cap`、`new_row = t->row + pull`。
     - **其他情况**（高度不变、无历史或处于 `alt_active`）：主屏按左上角重叠矩形拷贝，`new_row = clamp(t->row, 0, rows - 1)`。
   - 提交指针与维度：更新 `main_buf/alt_buf/dirty/sb_buf/sb_cols/sb_head/sb_count`，将 `row/col/saved_row/saved_col/alt_saved_row/alt_saved_col` 全部夹紧到新尺寸，`view_offset = clamp(t->view_offset, 0, new_count)`，`scroll_lines_pending = 0`，`dirty` 全置 `true`。

---

## 4. `terminal_wm_render` 视口渲染与滚动条

文件：`user/terminal/terminal_wm_render.h`、`user/terminal/terminal_wm_render.c`

### 4.1 布局与状态扩展

- 定义常量：
  - `TERM_WM_SCROLLBAR_W = 6u`（右侧滚动条宽度，像素）
  - `TERM_WM_SCROLLBAR_MIN_THUMB = 16u`（滑块最小高度，像素）
  - 配色：`TERM_WM_SB_TRACK = 0x00181E26u`、`TERM_WM_SB_THUMB = 0x004A5568u`、`TERM_WM_SB_THUMB_ACTIVE = 0x006B7A90u`。
- 文本区域宽度计算（统一封装为 `uint32_t term_wm_render_text_width(uint32_t surface_w, uint32_t font_w)`）：
  - 当 `surface_w > font_w + TERM_WM_SCROLLBAR_W` 时返回 `surface_w - TERM_WM_SCROLLBAR_W`；否则返回 `surface_w`（极窄窗口自动隐藏滚动条，保证至少 1 列文本）。
- `term_wm_render_t` 新增字段：
  - `int last_view_offset`
  - `int last_sb_count`
  - `bool sb_dragging`（用于渲染拖拽高亮色）
  - `bool last_sb_dragging`
  - `bool last_sb_visible`

### 4.2 渲染管线与快速滚动保护

1. **视口切换检测**：
   - 在 `term_wm_render_flush()` 中，若 `core->view_offset != r->last_view_offset`：清零 `core->scroll_lines_pending`，调用 `term_core_mark_all_dirty(core)` 与 `mark_both_slots_full(r)`，并重置 `r->last_cursor_row = -1; r->last_cursor_visible = false`。
2. **像素快速滚动保护（`scroll_lines_pending > 0`）**：
   - 仅当 `core->alt_active || (core->view_offset == 0 && r->last_view_offset == 0)` 时执行像素 `memmove`。
   - 若存在右侧滚动条预留区（`text_w < r->width`），逐行对 `[0, text_w)` 执行 `memmove`（或清零右侧区域后由滚动条重绘步骤覆盖），避免把旧滚动条像素带入滚动。
3. **单元格读取**：
   - 逐行通过 `const term_cell_t *vrow = term_core_view_row(core, row)` 取行，按 `vrow[col]` 绘制，其余字形与选区反色逻辑不变。
4. **视觉光标更新与绘制**：
   - 计算当前视觉光标：`vis_row = core->alt_active ? core->row : (core->row + core->view_offset)`，`vis_visible = core->cursor_visible && vis_row >= 0 && vis_row < core->rows && core->col >= 0 && core->col < core->cols`。
   - `term_wm_render_cursor_update()` 改为比较 `(core->col, vis_row, vis_visible, r->focused)` 与 `(r->last_cursor_col, r->last_cursor_row, r->last_cursor_visible, r->last_focused)`，变化时在 `core->dirty` 上标脏旧/新视觉位置（**不修改** TUI 共用的 `term_damage_mark_cursor_dirty()`，直接新增或内联视觉光标脏标记函数，避免影响 `terminal_render.c`）。
   - 绘制下划线光标时使用 `vis_row` 且仅在 `vis_visible` 为真时绘制；帧末将 `r->last_cursor_row = vis_row`、`r->last_cursor_visible = vis_visible`。
5. **右侧滚动条绘制与坐标映射**：
   - 当 `sb_visible = (!core->alt_active && core->sb_count > 0 && text_w < r->width)`：
     - 计算滑块高度与顶部位置：
       - `total = (uint64_t)core->rows + (uint64_t)core->sb_count`
       - `thumb_h = max(TERM_WM_SCROLLBAR_MIN_THUMB, (uint32_t)((uint64_t)r->height * (uint64_t)core->rows / total))`（并夹紧 `<= r->height`）
       - `track_span = r->height - thumb_h`
       - `thumb_y = (track_span > 0u) ? (uint32_t)((uint64_t)track_span * (uint64_t)(core->sb_count - core->view_offset) / (uint64_t)core->sb_count) : 0u`
     - 仅当 `sb_visible != last_sb_visible` 或 `view_offset / sb_count / sb_dragging` 变化或本帧发生全屏重绘时，重绘 `[text_w, r->width) × [0, r->height)` 并 `add_damage_both(r, text_w, 0, r->width - text_w, r->height)`。
   - 若 `sb_visible` 从 `true` 变为 `false`（如进入 `alt_active` 或 `CSI 3 J` 清空历史），用 `r->bg` 填充 `[text_w, r->width)` 并上报脏矩形。
   - 导出纯逻辑辅助函数 `int term_wm_render_scrollbar_offset_for_y(const term_wm_render_t *r, int y)`：将鼠标 `y` 坐标映射为目标 `view_offset ∈ [0, core->sb_count]`（以滑块中心对齐 `y`，顶部对应 `sb_count`，底部对应 `0`），供 `terminal_wm.c` 鼠标点击/拖拽滚动条复用。

---

## 5. `terminal_key` 与 `terminal_wm` 交互

### 5.1 键盘快捷键（`user/terminal/terminal_key.{h,c}`）

- `term_key_action_t` 扩展：
  ```c
  typedef enum {
      TERM_KEY_ACTION_NONE             = 0,
      TERM_KEY_ACTION_COPY             = 1,
      TERM_KEY_ACTION_PASTE            = 2,
      TERM_KEY_ACTION_SCROLL_PAGE_UP   = 3,
      TERM_KEY_ACTION_SCROLL_PAGE_DOWN = 4,
      TERM_KEY_ACTION_SCROLL_TOP       = 5,
      TERM_KEY_ACTION_SCROLL_BOTTOM    = 6,
  } term_key_action_t;
  ```
- 在 `term_key_translate()` 步骤 2 的 `switch (sc)` **之前**，检查纯 `Shift` 修饰（`(mods & TERM_MOD_SHIFT) != 0 && (mods & (TERM_MOD_CTRL | TERM_MOD_ALT)) == 0`）：
  - `0x149u`（PageUp）→ `TERM_KEY_ACTION_SCROLL_PAGE_UP`，同时在 `out->bytes` 填入回退序列 `"\x1b[5~"`（`len = 4`）
  - `0x151u`（PageDown）→ `TERM_KEY_ACTION_SCROLL_PAGE_DOWN`，回退序列 `"\x1b[6~"`（`len = 4`）
  - `0x147u`（Home）→ `TERM_KEY_ACTION_SCROLL_TOP`，回退序列 `"\x1b[H"`（`len = 3`）
  - `0x14Fu`（End）→ `TERM_KEY_ACTION_SCROLL_BOTTOM`，回退序列 `"\x1b[F"`（`len = 3`）
  - **允许 `WM_KEY_REPEAT`**（仅拦截 `WM_KEY_UP`），支持长按 `Shift+PageUp/PageDown` 连续翻页。
  - 在 `out->bytes` 中同时填充回退 VT100 序列的好处：`terminal_wm.c` 在 `alt_active == true` 时无需硬编码重复映射表，直接将 `kr.bytes` 发给 PTY 即可。

### 5.2 GUI 终端事件循环（`user/terminal/terminal_wm.c`）

- **初始化**：
  - 定义 `TERM_WM_SCROLLBACK_LINES = 2000`、`TERM_WM_WHEEL_LINES = 3`、`TERM_WM_ALT_WHEEL_MAX_STEPS = 5`。
  - 使用 `text_w = term_wm_render_text_width(init_w, font->width)` 计算初始 `init_cols = max(1, (int)(text_w / font->width))`。
  - `term_core_init()` 之后立即调用 `term_core_set_scrollback_cap(&app->core, TERM_WM_SCROLLBACK_LINES)`（失败则按 OOM 清理退出）。
- **无选区复制回退校正（`do_clipboard_copy()`）**：
  - 当 `app->sel_active == true` 时，直接将视口选区坐标交给 `term_core_extract_selection()`。
  - 当 `app->sel_active == false` 时，计算视觉光标行 `vis_row = app->core.alt_active ? app->core.row : (app->core.row + app->core.view_offset)`：若 `vis_row < 0 || vis_row >= app->core.rows`（光标已滚出当前视口），直接返回不做无意义的误复制；否则将 `vis_row` 作为起止行提取当前光标行。
- **键盘处理（`on_wm_key()`）**：
  - 收到 `TERM_KEY_ACTION_SCROLL_*` 时：
    - 若 `!app->core.alt_active`：计算步长（整页 `step = max(1, app->core.rows - 1)`；到顶 `delta = app->core.sb_count`；到底调用 `term_core_reset_view()`），若视口实际变化则 `clear_selection(app)` 并置 `dirty_pending = immediate_present = probe_dirty = true`，然后 `return`（不发往 PTY）。
    - 若 `app->core.alt_active`：落到下方 PTY 发送路径，把 `kr.bytes` 发给全屏程序。
  - 收到 `TERM_KEY_ACTION_PASTE` 或任何即将发往 PTY 的输入（`kr.len > 0 || kr.send_sigint`）时：若 `!app->core.alt_active && app->core.view_offset > 0`，先调用 `term_core_reset_view(&app->core)`、`clear_selection(app)` 并置 `dirty_pending = immediate_present = probe_dirty = true`。
- **指针处理（`on_wm_pointer()`）**：
  - **`WM_POINTER_WHEEL`**：
    - 当 `ev->wheel != 0`：
      - 主屏（`!app->core.alt_active`）：`delta = (int)ev->wheel * TERM_WM_WHEEL_LINES`；若 `term_core_scroll_view(&app->core, delta)` 返回 `true`，则 `clear_selection(app)` 并置 `dirty_pending = immediate_present = probe_dirty = true`。
      - 备用屏（`app->core.alt_active`）：将 `steps = min(abs((int)ev->wheel), TERM_WM_ALT_WHEEL_MAX_STEPS)` 转换为 `steps * TERM_WM_WHEEL_LINES` 次 `"\x1b[A"`（`wheel > 0`）或 `"\x1b[B"`（`wheel < 0`）写入 `pty_tx_enqueue()` 并 `pty_tx_drain()`。
  - **滚动条点击/拖拽（防卡死保护）**：
    - `term_wm_app_t` 新增 `bool sb_dragging`。
    - 由于 `user/wm/wm_scene.c` 对普通客户端点击不启用隐式指针抓取（`pointer_grab_win` 仅在显式 `WM_GRAB_POINTER` 时激活），为避免光标移出 6px 滚动条后丢失松开事件导致 `sb_dragging` 卡死，采用以下保护策略：
      1. 左键按下时，若 `!app->core.alt_active && app->core.sb_count > 0 && text_w < app->width && ev->x >= (int)text_w`：设置 `app->sb_dragging = true`，通知渲染器 `term_wm_render_set_sb_dragging(&app->render, true)`，按 `term_wm_render_scrollbar_offset_for_y(&app->render, ev->y)` 跳转视口、清选区并立即重绘，**不进入文本选区逻辑**。
      2. `WM_POINTER_MOTION` 且 `app->sb_dragging`：先检查 `(ev->buttons & 0x01u) == 0u`，若左键已松开则立即结束拖拽；否则持续按 `ev->y` 更新 `view_offset` 并立即重绘。
      3. 左键松开（`WM_POINTER_BUTTON` 且 `(ev->changed_buttons & 0x01u) != 0 && (ev->buttons & 0x01u) == 0`）、`WM_POINTER_LEAVE`、失焦（`on_wm_focus` `next_focus == false`）、`on_wm_configure` 或进入 `alt_active` 时，统一结束拖拽（`app->sb_dragging = false` + `term_wm_render_set_sb_dragging(&app->render, false)` + 置 `dirty_pending = immediate_present = true`）。
- **窗口 Resize（`on_wm_configure()`）**：
  - 使用 `text_w = term_wm_render_text_width(new_w, app->font->width)` 计算 `new_cols` 与 `new_rows`。
  - **像素微调短路径**（`new_rows == app->core.rows && new_cols == app->core.cols`）：
    - 依次执行 `term_wm_render_alloc_shadow()` → `wm_surface_resize()` → 清除 `sel_dragging/sel_active/sb_dragging` → `term_wm_render_commit_shadow()` → `term_core_mark_all_dirty()` → 更新 `app->width = new_w`、`app->height = new_h`、`app->resize_count++`、`app->dirty_pending = true`、`app->immediate_present = true`、`app->probe_dirty = true`，仅跳过 `term_core_resize()` 和 `send_pty_winsize()`。
  - **行列变化完整路径**：按原有两阶段原子顺序执行：`alloc_shadow` → `wm_surface_resize` → `term_core_resize`（失败回滚 `wm_surface_resize`）→ 清除 `sel_dragging/sel_active/sb_dragging` → `commit_shadow` → `term_core_mark_all_dirty` → 更新上述全部 `app->*` 状态 → `send_pty_winsize`。
- **Probe 扩展（`write_app_probe()`）**：
  - 追加 `view_offset=%d\n` 与 `scrollback_lines=%d\n`，不破坏现有键名与解析顺序。

---

## 6. TUI 兼容性与验证矩阵

- **TUI 兼容性保障**：
  - `terminal.c` 不调用 `term_core_set_scrollback_cap()`，`sb_cap == 0`，内存占用、启动检查和 `terminal_render.c` 的 `gfx_scroll()` 路径与改造前完全等价。
- **Host 单元测试**：
  - `test_mouse_proto`：验证 PS/2 滚轮符号取反（`0x01 → -1`、`0x0f → +1`、`0x08 → +8`）。
  - `test_terminal_suite`：覆盖环形缓冲覆盖、`term_core_set_scrollback_cap` 扩缩容与禁用、`term_core_view_row` 边界、Sticky 偏移与触顶重绘、`CSI 2 J` vs `CSI 3 J`、`alt_active` 隔离、历史视口 `term_core_extract_selection()`、Resize 变矮推入 / 变高拉回 / 变宽变窄 / OOM 回滚、`term_wm_render` 视觉光标与滚动条绘制/坐标映射、`term_key_translate` 的 4 个滚动快捷键及 repeat。
- **双架构构建与审计**：
  - `x86_64-clang` 与 `aarch64-clang` 构建 `kernel.bin` / `aarch64-uefi-kernel` / `terminal.elf` / `wm.elf`、`check-test-catalog`、`test-host`、`audit_user_pie.py`。
- **QEMU E2E**：
  - `qemutests/terminal_wm_e2e.py` 扩展（或验证）probe 中的 `scrollback_lines` 与 `view_offset` 变化。
