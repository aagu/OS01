# GUI-4 与 LVGL 解除（Native `libgui`）实施计划

- **日期**：2026-12-13（修订版 R3）
- **对应规格**：`docs/superpowers/specs/2026-12-13-gui-4-native-libgui-design.md`（R2，已评审通过）
- **分支**：`feat/gui4-native-libgui`（基于 `b509a0f`）
- **Git 作者**：`aagu <aaguisme@gmail.com>`

---

## 1. 实施策略与提交切分总览

按照规格的**一次性切换**约束（不引入 `GUI_BACKEND` 双后端过渡层）并确保**每个中间提交均可独立编译与通过对应门禁（严格可 bisect）**，将全部工作切分为 **6 个逻辑原子提交**：

| 提交序号 | 提交标题 | 核心交付 | 阶段验证门禁 |
|---|---|---|---|
| Commit 1 | `docs(gui): add GUI-4 native libgui design spec and implementation plan` | 规格与实施计划文档 | 独立子代理双双 `APPROVE` |
| Commit 2 | `feat(gui): extend public GUI headers with slider, textinput, scroll, and resource APIs` | 纯增量公共头扩展（`gui_widget.h`、`gui_event.h`、`gui_resource.h`、`gui.h` 等），不破坏现有构建 | C11 / C++17 `-fsyntax-only` 双语法检查 |
| Commit 3 | `feat(gui): add A8 bitmap font generator, .gfont on-demand loader, builtin fonts, and icons` | 纯增量资源层（`tools/gen_gfont.py`、`gui_font_private.h`、`font.c`、`font_builtin.c`、`icon_builtin.c`），不动 `cursor_icon` 与既有 LVGL 路径 | `python3 tools/gen_gfont.py --check` + 语法编译检查 |
| Commit 4 | `feat(gui): replace LVGL backend with native libgui and migrate consumers, tests, and audit` | **一次性原子切换**：原生引擎（`native_pool`/`render`/`layout`/`widget`/`input_dispatch`/`input_focus`）+ 光标原生化 + `libgui/Makefile` 切换 + 3 个用户态程序与 `qemutests/gui_input_test.py` 及对应 harness 单测同步 + 既有宿主测试与 `gui_build_audit.py` 同步 | 双架构 `make lib` + `test-gui-host` + 双架构用户态 GUI ELF + 双架构 `gui_build_audit.py` + harness 单测全绿 |
| Commit 5 | `test(gui): add host tests for .gfont loader, LRU cache, slider, and textinput` | 新增 `test_gui_font.c` 与 `test_gui_widgets_ext.c`（使用 `/* @os01-test */` 元数据，不动 `config/test-bridge.json`），经 `make regen-test-catalog` 重新生成注册表，并接入 `gen_gfont.py --check` | `make check-test-catalog check-scenarios test-gui-host` + `test_bridge_export` 全绿 |
| Commit 6 | `chore(gui): remove thirdpart/lvgl submodule, legacy config, and update docs` | `git rm thirdpart/lvgl`、清理 `.gitmodules` / `thirdpart/lvgl.manifest` / `config/lv_conf.h` / `scripts/audit_lvgl_symbols.sh` / `.clangd` / `README.md`、更新 `docs/gui/gui.md` 与 `docs/roadmap.md` | 全量最终验收门禁 + `git grep` 零 LVGL 残留核验 |

---

## 2. 分步详细任务清单

### Commit 1：设计规格与实施计划入库

- **变更文件**：
  - `docs/superpowers/specs/2026-12-13-gui-4-native-libgui-design.md`
  - `docs/superpowers/plans/2026-12-13-gui-4-native-libgui.md`
- **提交前检查**：确认规格与实施计划均经独立子代理评审输出 `VERDICT: APPROVE`。

---

### Commit 2：公共头文件 API 扩展（纯增量，零破坏）

- **修改文件**：
  1. `libgui/include/gui/gui_widget.h`：
     - `gui_widget_kind_t` 在 `GUI_WIDGET_KIND_COUNT` 前新增 `GUI_WIDGET_SLIDER`、`GUI_WIDGET_TEXTINPUT`。
     - 新增常量 `GUI_TEXTINPUT_DEFAULT_MAX_LEN`（`255u`）、`GUI_TEXTINPUT_MAX_LEN_LIMIT`（`4096u`）。
     - 声明：
       - `gui_widget_get_text(platform, widget, buf, buf_size, out_len)`
       - `gui_slider_set_range(platform, slider, min_value, max_value)`
       - `gui_slider_set_value(platform, slider, value)`
       - `gui_slider_get_value(platform, slider, out_value)`
       - `gui_textinput_set_max_len(platform, input, max_len)`
       - `gui_textinput_set_cursor(platform, input, byte_pos)`
       - `gui_textinput_get_cursor(platform, input, out_pos)`
       - `gui_widget_get_scroll(platform, widget, out_x, out_y)`
       - `gui_widget_set_scroll_pos(platform, widget, x, y)`
  2. `libgui/include/gui/gui_event.h`：
     - `gui_event_kind_t` 新增 `GUI_EVENT_VALUE_CHANGED = 1`。
     - 更新 `gui_widget_set_event_handler` 注释说明允许 `BUTTON`/`SLIDER`/`TEXTINPUT`。
  3. `libgui/include/gui/gui_resource.h`（新建）：
     - 定义 `gui_font_t`、`GUI_FONT_DEFAULT_CACHE_BYTES`、`gui_icon_id_t`（`GUI_ICON_NONE..GUI_ICON_CHECK, GUI_ICON_COUNT`）。
     - 声明 `gui_font_load_file`、`gui_font_unload`、`gui_font_set_fallback`、`gui_widget_set_icon`。
  4. `libgui/include/gui/gui.h`：
     - 增加 `#include <gui/gui_resource.h>`。
  5. `libgui/include/gui/gui_layout.h` & `libgui/include/gui/gui_focus.h`：
     - 更新文档注释覆盖 `SLIDER` 与 `TEXTINPUT` 的形态、布局、滚动与焦点规则。
- **验证命令**：
  - 使用 `clang -fsyntax-only -Wall -Wextra -Werror -Ilibgui/include` 分别以 `-x c -std=c11` 和 `-x c++ -std=c++17` 检查包含全部 10 个公共头的最小测试片段，确认无 `lv_*` 符号且双语言零警告。

---

### Commit 3：字体生成器、`.gfont` 按需加载器、内嵌字体与图标（纯增量，零破坏）

本提交仅新增文件，不改动 `cursor_icon.c`、`gui_cursor_icon.h`、`libgui/Makefile` 或任何既有 LVGL 文件，确保既有代码与测试完全不受影响。

- **新增文件**：
  1. `libgui/internal/gui_font_private.h`（新建）：
     - 定义 `gfont_header_t`（32 B）与 `gfont_entry_t`（16 B）及 `_Static_assert(sizeof(...) == 32/16)`。
     - 定义显式小端解包内联函数 `gui_rd_u16_le` / `gui_rd_i16_le` / `gui_rd_u32_le`。
     - 定义内嵌 ASCII 字体结构 `gui_builtin_font_t`、统一字形视图 `gui_glyph_view_t`、内嵌 16×16 A8 图标表 `gui_icon_get_bitmap(gui_icon_id_t)`。
     - 声明内部文本测量与字形获取接口：`gui_font_get_builtin(gui_theme_font_t)`、`gui_font_utf8_next(const char **p)`、`gui_font_lookup_glyph(platform, role, cp, out_glyph)`、`gui_font_measure_text(...)`、`gui_font_ref_inc/dec`。
  2. `tools/gen_gfont.py`（新建，Python 3 + Pillow/FreeType）：
     - 选用系统开源无衬线 TTF（支持 `--ttf` 参数指定），实现三种模式：
       - `--c-builtin`：生成 5 档（24/20/16/14/12 px）ASCII `U+0020..U+007E` A8 位图到 `libgui/src/font_builtin.c`，强制校验 `font_size <= line_height <= font_size + 8` 与严格递减顺序、`bearing_x/y ∈ [-128, 127]`、`advance ∈ [0, 255]`；输出确定性（不含时间戳与绝对路径）。
       - `--check`：与现有 `libgui/src/font_builtin.c` 逐字节比对。
       - `--gfont`：从指定 TTF 与码点范围生成标准 `.gfont` v1 二进制文件。
  3. `libgui/src/font_builtin.c`（由 `tools/gen_gfont.py --c-builtin` 生成）。
  4. `libgui/src/font.c`（新建）：
     - 实现 UTF-8 解码器（1–4 字节，拒绝过长编码/UTF-16 代理项/超 `0x10FFFF`，非法序列消耗 1 字节返回 `U+FFFD`）。
     - 实现 `read_exact_at(fd, off, buf, len)`（`lseek` + 循环 `read` 处理短读与 `EINTR`，零 `pread` 依赖）。
     - 实现 `gui_font_load_file(path, cache_bytes)`：完整校验文件头、64 位偏移防溢出、索引严格升序、单字形尺寸上限；建立开放寻址哈希表 + 双向链表定容 LRU 缓存（默认 128 KiB，最小 4 KiB）。
     - 实现 `gui_font_unload(font)`（`NULL` 返回 `EINVAL`，`refcount > 0` 返回 `EBUSY`）。
     - 实现字形回退链（内嵌 ASCII → 平台绑定 `fallback[role]` → tofu 占位符）及折行/单行文本测量。
  5. `libgui/src/icon_builtin.c`（新建）：
     - 实现 7 个 16×16 A8 图标（`FOLDER`、`TERMINAL`、`SYSTEM`、`SETTINGS`、`BACK`、`CLOSE`、`CHECK`）。
- **验证命令**：
  - `python3 tools/gen_gfont.py --check`

---

### Commit 4：一次性原子切换原生 `libgui` 后端、消费者、既有测试与审计

本提交原子完成从 LVGL 到原生 `libgui` 的全部切换，提交后双架构库、用户态 GUI 程序、全部既有宿主测试、构建审计与 harness 单测同时全绿。

#### 4.1 原生核心引擎与光标资源原生化

1. **光标资源原生化**：
   - `libgui/internal/gui_cursor_icon.h`：移除 `#include <lvgl/lvgl.h>`，定义 `gui_bitmap_argb8888_t { uint16_t width, height; const uint8_t *pixels; }` 与 `extern const gui_bitmap_argb8888_t gui_cursor_icon;`。
   - `tools/gen_cursor_icon.py`：生成 `gui_bitmap_argb8888_t` 而非 `lv_image_dsc_t`，保持相同 16×24 ARGB8888 像素数据。
   - `tools/tests/test_cursor_icon.py`：同步更新生成代码结构断言。
   - 重新生成 `libgui/src/cursor_icon.c`。
2. **原生断言、内存池与光栅化**：
   - `libgui/internal/gui_assert.h`：定义 `GUI_ASSERT_HANDLER`（`do { _exit(1); } while (0);`）、`GUI_ASSERT(expr)`、`GUI_ASSERT_MALLOC(p)`。
   - `libgui/internal/gui_pool_private.h` & `libgui/src/native_pool.c`：1 MiB 匿名 `mmap` 内存池、16 字节对齐边界标记双向合并分配器，严格满足 `pool_used + pool_free == pool_total`，`alloc(0)` 返回 `NULL`，防 `size + overhead` 溢出。
   - `libgui/internal/gui_render_private.h`、`libgui/src/render_prim.c`、`libgui/src/render.c`：
     - 纯整数 `XRGB8888` 软件光栅化图元（矩形、AA 圆角矩形、描边/2px 焦点环、elevation 偏移阴影、A8 字形/图标混合、ARGB8888 光标合成）；
     - 屏幕模式按 `buffer_lines` 分条带渲染入 `draw_buf`，调用 `gfx_sprite_blit(platform->gfx, sx, sy, draw_buf, (uint32_t)sw * 4u, (uint32_t)sw, (uint32_t)sh, false, 0)` 上传并递增 `flush_count`；
     - 离屏模式直接渲染入 `shadow_canvas`；每个脏矩形/条带末均按裁剪区叠加光标。
3. **核心模块重构与 `libgui/Makefile` 切换**：
   - 更新 `libgui/internal/{gui_platform_private.h,gui_widget_private.h,gui_theme_private.h,gui_input_private.h}`，彻底移除 `lvgl.h`、`lv_*` 与 `GUI_FOCUS_MODE_RAW_DIAGNOSTIC`。
   - 重构 `libgui/src/{platform.c,widget.c,layout.c,appearance.c,theme_apply.c,event.c,input.c,input_focus.c,focus.c}`，新增 `libgui/src/input_dispatch.c`，删除 `libgui/src/input_lvgl.c` 与 `libgui/internal/gui_lvgl_private.h`。
   - 更新 `libgui/Makefile`：移除 `lvgl.manifest`、`check-version`、`LVGL_C_SOURCES`、`-I$(LVGL_DIR)`、`-DLV_CONF_INCLUDE_SIMPLE`；加入全部新 `.c` 源并安装 `gui_resource.h` 与 `LICENSE`。

#### 4.2 用户态程序与 QEMU / Harness 测试同步

4. `user/test_lvgl/test_lvgl.c` & `user/test_lvgl/app.mk`：
   - 去除 LVGL 私有 include，使用公共 `libgui` API，主按钮使用 `GUI_COLOR_PRIMARY`（`#0B57D0`）覆盖 `x ∈ [50, 600), y ∈ [50, 400)` 采样网格；
   - **完整保留全部 CLI 分支**：`--smoke`、`smoke`、`--wait`、**`--watch-display`**（`qemutests/test_resolution_switcher.py` 依赖）及 `[TEST PASS] LVGL compatibility smoke test succeeded.` 输出格式。
5. `user/test_gui_fault/test_gui_fault.c` & `user/test_gui_fault/app.mk`：
   - 去除 LVGL 路径，仅保留 `-I$(OS01_ROOT)/libgui/internal`；`--hold` 经 `gui_platform_gfx_handle` 绘制 `0x00FF00AA` 并 `gfx_present`；`--oom` 经 `gui_platform_pool_alloc` 耗尽 1 MiB 池后调用 `GUI_ASSERT_MALLOC(p)` 触发 `_exit(1)`。
6. `user/test_gui_input/test_gui_input.c` & `user/test_gui_input/app.mk`：
   - 去除 LVGL 路径与 `-DLV_CONF_INCLUDE_SIMPLE`，仅保留 `-I$(OS01_ROOT)/libgui/internal`；用公共 `BUTTON`/`SLIDER`/`CONTAINER`/`TEXTINPUT` 重建控件。
7. `qemutests/gui_input_test.py`、`qemutests/test_gui_runner.py`、`qemutests/test_gui_input_runner.py`：
   - `gui_input_test.py`：`WIDGET_ORDER` 更新为 `[WIDGET_BTN, WIDGET_SLIDER, WIDGET_TA1, WIDGET_TA2]`，原多行输入步骤更新为单行 `ta2` 验证（输入文本 + `Enter` 不插入 `\x0a`）；
   - `test_gui_runner.py` 与 `test_gui_input_runner.py` 同步更新伪探针焦点顺序与单行 `ta2` 用例断言。

#### 4.3 既有宿主测试与构建审计同步

8. `hosttests/mk/gui.mk`、`hosttests/mock/gui_native_fixture.{h,c}`、`hosttests/mock/gui_test_runtime.{h,c}`：
   - 移除 `liblvgl-host.a`、`lvgl-version.stamp`、`thirdpart/lvgl` 包含路径与 `--wrap=lv_*` / `--wrap=gui_input_lvgl_create`（替换为 `--wrap=gui_input_dispatch_create` 等）；`gui_native_fixture_pool_bytes()` 对接 `gui_platform_pool_stats()`；移除 `RAW_DIAGNOSTIC` 夹具钩子。
9. 迁移既有宿主测试：
   - `test_gui_platform.c`、`test_gui_theme_apply.c`、`test_gui_widget.c`、`test_gui_focus.c`、`test_gui_input_platform.c`、`test_gui_input_lvgl.c`、`test_gui_lvgl_integration.c`；
   - `hosttests/cases/test_desktop_audit.c`：同步 `g_private_headers[]`（移除 `gui_lvgl_private.h`，加入 `gui_assert.h`、`gui_pool_private.h`、`gui_font_private.h`、`gui_render_private.h`）。
10. `qemutests/gui_build_audit.py` 与 `qemutests/test_gui_build_audit.py`：
    - 完整落地规格 §5.3 的全部 10 项更新，并同步更新 `qemutests/test_gui_build_audit.py` 单元测试。

- **Commit 4 验证命令**：
  ```bash
  python3 -m unittest tools/tests/test_cursor_icon.py
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-gui-host HOST_TEST_JOBS=4
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang \
    "$(pwd)/build/x86_64-clang/artifacts/user/desktop.elf" \
    "$(pwd)/build/x86_64-clang/artifacts/user/test_lvgl.elf" \
    "$(pwd)/build/x86_64-clang/artifacts/user/test_gui_fault.elf" \
    "$(pwd)/build/x86_64-clang/artifacts/user/test_gui_input.elf"
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang \
    "$(pwd)/build/aarch64-clang/artifacts/user/desktop.elf" \
    "$(pwd)/build/aarch64-clang/artifacts/user/test_lvgl.elf" \
    "$(pwd)/build/aarch64-clang/artifacts/user/test_gui_fault.elf" \
    "$(pwd)/build/aarch64-clang/artifacts/user/test_gui_input.elf"
  python3 qemutests/gui_build_audit.py --assert-config --sysroot build/x86_64-clang/sysroot --build-dir build/x86_64-clang --profile x86_64-clang
  python3 qemutests/gui_build_audit.py --sysroot build/aarch64-clang/sysroot --build-dir build/aarch64-clang --profile aarch64-clang
  python3 -m unittest qemutests.test_gui_build_audit qemutests.test_gui_input_runner qemutests.test_gui_runner qemutests.test_bridge_export
  ```

---

### Commit 5：新增 GUI-4 字体与扩展控件宿主测试并刷新测试目录

- **新增测试文件**：
  1. `hosttests/cases/test_gui_font.c`（文件头带标准 `/* @os01-test ... */` 元数据，覆盖内嵌 5 档 ASCII 与 `line_height` 契约、UTF-8 1–4 字节与非法序列解码、`tools/gen_gfont.py` 生成的 `.gfont` 加载、坏文件/越界/乱序索引拒绝、LRU 命中与淘汰、回退绑定幂等与多槽引用计数、`gui_font_unload` `EBUSY`/`EINVAL` 保护）。
  2. `hosttests/cases/test_gui_widgets_ext.c`（文件头带标准 `/* @os01-test ... */` 元数据，覆盖 `GUI_WIDGET_SLIDER` 与 `GUI_WIDGET_TEXTINPUT` 创建/父子拒绝/范围夹紧/UTF-8 光标边界/`max_len` 截断/单行拒绝换行/键盘与指针拖拽交互/`GUI_EVENT_VALUE_CHANGED`/焦点集成与离屏像素验证）。
- **测试目录与构建接入（严格遵循只缩不增桥接表规则）**：
  - **绝不修改 `config/test-bridge.json`**（由 `test_bridge_export` 锁定）。
  - 在 `hosttests/mk/gui.mk` 中添加 `test_gui_font.elf` / `test_gui_widgets_ext.elf` 编译链接规则与 `test-gui-font` / `test-gui-widgets-ext` 目标。
  - 在 `mk/components/test-host.mk` 中将 `font:test-gui-font`、`widgets-ext:test-gui-widgets-ext` 加入 `test-gui-host` 用例组，并接入 `python3 tools/gen_gfont.py --check`。
  - 在 `config/test-scenarios.json` 中登记对应场景 ID。
  - 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog` 自动重新生成 `config/test-catalog.json` 与 `mk/generated/test-registry.mk`（不手改生成文件）。
- **Commit 5 验证命令**：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios test-gui-host HOST_TEST_JOBS=4
  python3 -m unittest qemutests.test_bridge_export
  ```

---

### Commit 6：彻底移除 `thirdpart/lvgl` 子模块、清理残留配置与更新文档

- **删除与清理**：
  - `git rm thirdpart/lvgl` 并移除 `.gitmodules` 中的 `[submodule "thirdpart/lvgl"]` 段落；
  - `git rm thirdpart/lvgl.manifest config/lv_conf.h scripts/audit_lvgl_symbols.sh`；
  - 清理 `.clangd` 与 `README.md` 中的 `thirdpart/lvgl` 残留。
- **文档更新**：
  - `docs/gui/gui.md`：更新架构说明、内存池预算（每平台 1 MiB `mmap` 取代 4 MiB 静态 BSS）、GUI-4 字体与图标资源（A8 / `.gfont` / LRU）及 `SLIDER`/`TEXTINPUT` 公共控件说明。
  - `docs/roadmap.md`：更新 GUI-4 状态为完成并记录 LVGL 依赖已彻底解除。
- **最终全量验收命令**：
  ```bash
  python3 -m unittest tools/tests/test_cursor_icon.py
  python3 tools/gen_gfont.py --check
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios test-gui-host HOST_TEST_JOBS=4
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib
  python3 qemutests/gui_build_audit.py --assert-config --sysroot build/x86_64-clang/sysroot --build-dir build/x86_64-clang --profile x86_64-clang
  python3 qemutests/gui_build_audit.py --sysroot build/aarch64-clang/sysroot --build-dir build/aarch64-clang --profile aarch64-clang
  python3 -m unittest qemutests.test_gui_build_audit qemutests.test_gui_input_runner qemutests.test_gui_runner qemutests.test_bridge_export
  git grep -i lvgl -- libgui/ user/ config/ thirdpart/ .gitmodules .clangd README.md || true
  ```
  验证全绿后，使用 `git format-patch` 导出完整 6 补丁系列及 `APPLY.md` 交付给用户。
