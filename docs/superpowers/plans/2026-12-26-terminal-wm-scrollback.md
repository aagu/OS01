# GUI 终端（`terminal_wm`）内容滚动实施计划

对应设计文档：[2026-12-26-terminal-wm-scrollback-design.md](../specs/2026-12-26-terminal-wm-scrollback-design.md)

## 总体策略

按 **3 个垂直切片（Vertical Slices）** 推进，每个里程碑独立覆盖代码实现、单测/构建验收与可回滚边界，确保任意里程碑合入后 TUI 模式、双架构（`x86_64-clang` / `aarch64-clang`）构建和既有测试均保持全绿。

---

## Milestone 1：滚轮符号契约对齐 + `terminal_core` 环形回滚缓冲与原子 Resize

### 目标
统一内核/协议层鼠标滚轮正负号语义，并在零 OS 依赖的 `terminal_core` 中完成按需启用的环形回滚缓冲、视口偏移、脏坐标同步与两阶段原子 Resize。

### 涉及文件
- `kernel/driver/mouse_proto.c`
- `kernel/include/uapi/mouse.h`
- `libwm/proto/wm.ipc`（仅注释，不改 wire layout，无需重生成 `wm_proto_*_gen.{h,c}`）
- `hosttests/cases/test_mouse_proto.c`
- `user/terminal/terminal_core.h`
- `user/terminal/terminal_core.c`
- `hosttests/cases/test_terminal_suite.c`

### 实施步骤
1. **统一滚轮符号**：
   - 在 `kernel/driver/mouse_proto.c` 的 `mouse_proto_feed()` 中，对 4-bit 补码 `raw_wheel` 取反后赋值 `event->wheel = (int8_t)(-raw_wheel)`（向上滚 > 0，向下滚 < 0）。
   - 更新 `kernel/include/uapi/mouse.h` 和 `libwm/proto/wm.ipc` 中 `wheel` 字段注释。
   - 更新 `hosttests/cases/test_mouse_proto.c` 滚轮断言（`0x01 → -1`、`0x0f → +1`、`0x08 → +8`）。
2. **扩展 `term_core_t` 与公开 API**：
   - 在 `user/terminal/terminal_core.h` 中追加 `sb_buf/sb_cap/sb_cols/sb_head/sb_count/view_offset`（默认 0，TUI 零开销）。
   - 声明并实现 `term_core_set_scrollback_cap()`、`term_core_view_row()`、`term_core_scroll_view()`、`term_core_reset_view()`，更新 `term_core_free()` 释放 `sb_buf`。
3. **实现写入、视口脏坐标、清屏与选区语义**：
   - `set_glyph()` / `blank_cell()`：在 `!alt_active && view_offset > 0` 时按视口行 `vrow = row + view_offset` 标脏（`vrow >= rows` 不标脏）。
   - `scroll_active()`：主屏开启 scrollback 时先将顶行压入环形缓冲；若 `view_offset > 0` 且 `< sb_count` 则递增 `view_offset`（Sticky 静止，不增加 `scroll_lines_pending`）；若触顶覆盖则 `term_core_mark_all_dirty()`。
   - `CSI 3 J`：主屏下同步清空历史缓冲与 `view_offset`；`CSI 2 J` 保留历史。
   - `\e[?1049l`：退出备用屏时归零 `view_offset`。
   - `term_core_extract_selection()`：改用 `term_core_view_row()` 逐行提取。
4. **更新 `term_core_resize()` 两阶段原子迁移**：
   - 阶段 1 同步校验并分配 `new_sb`（`sb_cap > 0` 时），任一 OOM 全量回滚。
   - 阶段 2 线性化迁移历史行；实现主屏变矮推入历史与变高从历史拉回；`alt_buf` 保持 top-left 裁剪且不碰 `sb_buf`；clamp `alt_saved_row/col` 与 `view_offset`。
5. **补充 Host 单元测试（`hosttests/cases/test_terminal_suite.c`）**：
   - 覆盖：默认 `sb_cap == 0` 兼容、`set_scrollback_cap` 扩/缩/禁用及 OOM 回滚、环形覆写与 `view_row` 边界、Sticky 回看与触顶重绘、`CSI 2 J` vs `CSI 3 J`、`alt_active` 隔离、历史视口 `extract_selection`、Resize 变矮推入 / 变高拉回 / 变宽变窄 / OOM 回滚。

### 验收命令
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-wm-proto
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_BINARIES=test_mouse_proto
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_BINARIES=test_terminal_suite
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt kernel
```

---

## Milestone 2：`terminal_wm_render` 视口渲染、视觉光标与 6px 滚动条

### 目标
让 GUI 渲染器支持从历史视口渲染、正确跟踪/隐藏视觉光标、在快速滚动时保护右侧滚动条列，并提供可单测的 6px 滚动条绘制与坐标映射。

### 涉及文件
- `user/terminal/terminal_wm_render.h`
- `user/terminal/terminal_wm_render.c`
- `hosttests/cases/test_terminal_suite.c`

### 实施步骤
1. **文本宽度与状态扩展（`terminal_wm_render.h`）**：
   - 定义 `TERM_WM_SCROLLBAR_W = 6u`、`TERM_WM_SCROLLBAR_MIN_THUMB = 16u` 及轨道/滑块配色常量。
   - 声明 `term_wm_render_text_width()`、`term_wm_render_set_sb_dragging()`、`term_wm_render_scrollbar_offset_for_y()`。
   - 在 `term_wm_render_t` 增加 `last_view_offset/last_sb_count/sb_dragging/last_sb_dragging/last_sb_visible`。
2. **视口渲染与快速滚动保护（`terminal_wm_render.c`）**：
   - `term_wm_render_flush()` 检测 `core->view_offset != r->last_view_offset`，清零 `scroll_lines_pending` 并触发全量重绘。
   - `scroll_lines_pending > 0` 的像素 `memmove` 仅在实时底部（或 `alt_active`）执行，且仅搬移文本宽度 `[0, text_w)`，避免污染滚动条列。
   - 单元格绘制改用 `term_core_view_row(core, row)`。
3. **视觉光标更新与绘制**：
   - 新增内部视觉光标脏标记辅助函数（不改 TUI 共用的 `term_damage_mark_cursor_dirty()`），按 `vis_row = alt_active ? row : (row + view_offset)` 标脏旧/新位置；超出 `[0, rows)` 时隐藏下划线光标。
4. **滚动条绘制与命中换算**：
   - 实现 `draw_scrollbar()`：仅在 `!alt_active && sb_count > 0 && text_w < width` 时绘制轨道与滑块并上报 `[text_w, width)` 脏矩形；隐藏切换时用 `r->bg` 擦除。
   - 实现 `term_wm_render_scrollbar_offset_for_y()`：将鼠标 `y` 映射为 `[0, sb_count]`（以滑块中心对齐，顶=`sb_count`、底=`0`）。
5. **补充 Host 单元测试（`hosttests/cases/test_terminal_suite.c`）**：
   - 覆盖：历史视口像素渲染与视觉光标隐藏/恢复、快速滚动不污染滚动条列、滚动条滑块几何与 `offset_for_y` 边界（极窄窗口、0 历史、满历史、拖拽高亮）、进入/退出 `alt_active` 擦除与恢复滚动条。

### 验收命令
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_BINARIES=test_terminal_suite
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang build/x86_64-clang/artifacts/user/terminal.elf
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang build/aarch64-clang/artifacts/user/terminal.elf
```

---

## Milestone 3：`terminal_key` / `terminal_wm` 键鼠滚动、拖拽、Resize 短路径与 E2E

### 目标
打通 GUI 终端完整交互闭环（键盘快捷键、鼠标滚轮、滚动条拖拽、无选区复制校正、输入自动回底、Resize 短路径）并完成双架构构建、审计与 QEMU E2E 验证。

### 涉及文件
- `user/terminal/terminal_key.h`
- `user/terminal/terminal_key.c`
- `user/terminal/terminal_wm.c`
- `hosttests/cases/test_terminal_suite.c`
- `qemutests/terminal_wm_e2e.py`

### 实施步骤
1. **滚动快捷键翻译（`terminal_key.{h,c}`）**：
   - 扩展 `term_key_action_t`（`SCROLL_PAGE_UP/DOWN/TOP/BOTTOM`）。
   - 在 `term_key_translate()` 步骤 2 之前拦截纯 `Shift` + `PageUp/PageDown/Home/End`（允许 `WM_KEY_REPEAT`），同时填入对应回退 VT100 字节序列供 `alt_active` 透传。
2. **GUI 终端交互接入（`terminal_wm.c`）**：
   - 初始化时调用 `term_core_set_scrollback_cap(&app->core, 2000)`，按 `term_wm_render_text_width()` 计算列数。
   - `do_clipboard_copy()`：无选区回退时使用视觉光标行 `vis_row`，光标滚出视口时 no-op。
   - `on_wm_key()`：主屏处理 4 个滚动动作并清选区；备用屏透传 `kr.bytes`；任意 PTY 输入或粘贴在 `view_offset > 0` 时先 `term_core_reset_view()` 自动回底。
   - `on_wm_pointer()`：
     - 处理 `WM_POINTER_WHEEL`：主屏按 `ev->wheel * 3` 滚动；备用屏按上限 5 步转换为 `\x1b[A`/`\x1b[B` 写入 PTY。
     - 处理右侧 6px 滚动条点击与拖拽，并在左键松开、`WM_POINTER_MOTION` 且 `(buttons & 1) == 0`、`WM_POINTER_LEAVE`、失焦、`on_wm_configure` 及进入 `alt_active` 时统一结束 `sb_dragging`。
   - `on_wm_configure()`：按 `text_w` 计算 `new_cols`；若行列数未变走像素微调短路径（更新 `app->width/height/resize_count/dirty_pending/immediate_present/probe_dirty`，跳过 `term_core_resize()` 和 `send_pty_winsize()`）。
   - `write_app_probe()`：追加 `view_offset=%d` 与 `scrollback_lines=%d`。
3. **Host 单测 + QEMU E2E**：
   - `test_terminal_suite.c` 增加 `test_key_scroll_shortcuts_and_repeat`（验证 4 个快捷键、repeat 放行、Ctrl/Alt 修饰不误触发、回退字节序列正确）。
   - `qemutests/terminal_wm_e2e.py` 增加 scrollback 断言：在 TermA 打印超过视口高度的文本验证 `scrollback_lines > 0`，触发 `Shift+PageUp` 与输入回底验证 `view_offset` 变化，并确认既有缩放/选区/剪贴板/备用屏用例无回归。

### 验收命令
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel user test-user-pie
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib kernel user test-user-pie
python3 tools/tests/audit_user_pie.py --machine aarch64 --allow-dynamic build/aarch64-clang/artifacts/user/terminal.elf
# 具备 Clang 16+ 与 OVMF/QEMU 固件的宿主环境运行双架构 E2E：
python3 qemutests/terminal_wm_e2e.py --arch x86_64 --image build/x86_64-clang/image/disk.img --firmware <OVMF_X64.fd>
python3 qemutests/terminal_wm_e2e.py --arch aarch64 --image build/aarch64-clang/image/aarch64-uefi.img --firmware build/aarch64-clang/firmware/QEMU_EFI.fd
```

---

## 提交拆分建议

1. `docs: add GUI terminal scrollback design spec and plan`
2. `input,terminal: align wheel sign and add opt-in term_core scrollback`（Milestone 1）
3. `terminal: render scrollback viewport, visual cursor, and scrollbar`（Milestone 2）
4. `terminal: wire GUI scrollback input, resize short-path, and E2E`（Milestone 3）

所有提交作者使用 `aagu <aaguisme@gmail.com>`；无直接推送权限时导出 `git format-patch` 补丁包并附 `APPLY.md`。
