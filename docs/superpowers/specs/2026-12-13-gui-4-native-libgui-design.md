# GUI-4 与 LVGL 解除设计规格（Native `libgui`）

- **日期**：2026-12-13（修订版 R2）
- **分支**：`feat/gui4-native-libgui`
- **基线提交**：`b509a0f`
- **关联文档**：`docs/gui/gui.md`、`docs/roadmap.md`、`docs/superpowers/specs/2026-10-25-gui-2b-public-widget-focus-design.md`、`docs/superpowers/specs/2026-10-24-gui-3-material-desktop-design.md`

---

## 1. 背景与目标

当前 OS01 用户态 GUI 栈通过 `libgui` 封装了 `thirdpart/lvgl`（v9.5.0）子模块，面临三项结构性问题：

1. **仓库与构建成本过高**：LVGL 仓库体积大、克隆慢、数百个源文件编译耗时高，而 OS01 实际仅使用极少量核心控件与软件绘制路径。
2. **多进程内存预算障碍**：LVGL 默认 4 MiB 静态 BSS 内存池（`LV_MEM_SIZE`）随每个 GUI 进程常驻，直接阻塞 GUI-5 多应用/窗口架构。
3. **GUI-4 字体与图标能力受限**：当前仅内置 LVGL 的 5 档 ASCII Montserrat 位图字体，不支持中文字体按需加载，也缺少统一的内嵌图标与字体资源接口。

得益于 GUI-2b 与 GUI-3 已经建立起**零 `lv_*` 符号泄露**的公共头边界（`libgui/include/gui/*.h` 全 9 个头均与 LVGL 无关，`user/desktop/` 零 `lv_*` 引用），本设计以**一次性切换**方式将 `libgui` 后端完全替换为 OS01 原生轻量实现，同时交付 GUI-4 字体/图标资源体系与控件扩展。

### 1.1 明确目标

1. **一次性移除 LVGL**：在同一特性分支中以原子系列提交完成 `libgui` 原生后端替换，并彻底删除 `thirdpart/lvgl` 子模块、`thirdpart/lvgl.manifest`、`config/lv_conf.h`、`libgui/internal/gui_lvgl_private.h`、`scripts/audit_lvgl_symbols.sh` 及 `.clangd`/`README.md` 中的 LVGL 残留引用；不引入 `GUI_BACKEND=lvgl|native` 双后端过渡层。
2. **正式纳入公共控件**：将 `GUI_WIDGET_SLIDER` 与单行 `GUI_WIDGET_TEXTINPUT` 纳入 `gui_widget_kind_t`，并提供完整的查询/修改/事件/焦点公共 API，使 `user/test_gui_input` 等程序不再依赖 LVGL。
3. **交付 GUI-4 字体与图标体系**：
   - 采用 **A8（8-bit alpha）抗锯齿位图字体**；
   - 内嵌 5 档主题字号（`DISPLAY`=24、`HEADLINE`=20、`TITLE`=16、`BODY`=14、`LABEL`=12 px）的 ASCII（`U+0020..U+007E`）A8 字体，确保无文件系统依赖场景下基础 UI 与宿主测试开箱即用；
   - 定义紧凑的 `.gfont` 二进制字体格式，支持从文件系统按需加载中文字体（`lseek` + `read` + 定容 LRU 字形缓存）作为回退字体；
   - 提供内嵌 16×16 A8 矢量栅格图标与原生 16×24 ARGB8888 鼠标光标资源。
4. **公共 ABI 严格向后兼容**：`user/desktop/` 无需修改即可直接编译链接并通过所有桌面宿主测试；`input_ps2.o` 保持完全独立链接契约（仅调用 `gui_ps2_*` 时不拉入任何平台/渲染/字体对象）。
5. **双架构与审计闭环**：同时通过 `x86_64-clang` 与 `aarch64-clang` 的 `libgui.a`/`libgui.so` 构建、全量 GUI 宿主测试与更新后的 `qemutests/gui_build_audit.py`。

### 1.2 非目标（本阶段不做）

- 不实现多行文本编辑器、文本选区高亮、剪贴板或 IME 中文输入法引擎（中文支持聚焦于 UTF-8 渲染与按需字体加载）。
- 不实现运行时 TrueType/OpenType 轮廓光栅化（所有字体均通过离线脚本 `tools/gen_gfont.py` 预栅格化为 A8 位图）。
- 不实现窗口管理器、合成器或跨进程 IPC（留待 GUI-5）。
- 不修改内核 `/dev/gfx0`、`/dev/keyboard`、`/dev/mouse` 的 UAPI 协议，也不新增内核 syscall（如 `pread`）。

---

## 2. 公共 API 契约与扩展（`libgui/include/gui/`）

所有现有 9 个公共头文件保持向后兼容，新增 1 个公共资源头 `gui_resource.h`（由 `gui.h` 自动包含），继续维持**零私有头依赖、零 `lv_*` 符号、C11 与 C++17 双语法兼容**的发布契约。

### 2.1 `gui_widget.h` 扩展

#### 2.1.1 控件种类枚举

```c
typedef enum {
    GUI_WIDGET_CONTAINER = 0, /* 容器：可作根，可拥有子控件 */
    GUI_WIDGET_LABEL,         /* 标签：叶子，显示文本与可选图标 */
    GUI_WIDGET_BUTTON,        /* 按钮：可点击，可拥有子控件或内嵌图标 */
    GUI_WIDGET_SLIDER,        /* 滑块：叶子，水平数值调节 */
    GUI_WIDGET_TEXTINPUT,     /* 单行文本输入框：叶子，支持键盘编辑与光标 */
    GUI_WIDGET_KIND_COUNT     /* 非法哨兵 */
} gui_widget_kind_t;
```

- **父子归属规则**：`GUI_WIDGET_SLIDER` 与 `GUI_WIDGET_TEXTINPUT` 均为叶子控件，不可作根（`parent == GUI_WIDGET_NONE` 返回 `EINVAL`），不可作父（对其创建子控件返回 `EINVAL`）。
- **文本接口扩展**：
  - `gui_widget_set_text(platform, widget, text)` 扩展支持 `GUI_WIDGET_LABEL` 与 `GUI_WIDGET_TEXTINPUT`（对其余种类返回 `EOPNOTSUPP`）。对 `TEXTINPUT` 设置文本时自动剥离/拒绝换行控制符（`\r`/`\n` 不写入，确保单行不变量），按 `max_len` 在 UTF-8 字符边界安全截断，并将光标夹紧至新文本末尾；程序化设置不触发 `GUI_EVENT_VALUE_CHANGED`。
  - 新增文本只读回读接口：
    ```c
    int gui_widget_get_text(gui_platform_t *platform, gui_widget_t widget,
                            char *buf, size_t buf_size, size_t *out_len);
    ```
    - 支持 `LABEL` 与 `TEXTINPUT`（其余返回 `EOPNOTSUPP`）。
    - `out_len` 若非 NULL，写入实际字节长度（不含结尾 `'\0'`）。
    - 若 `buf != NULL && buf_size > 0`，复制至多 `buf_size - 1` 字节并保证以 `'\0'` 结尾；允许 `buf == NULL && buf_size == 0 && out_len != NULL` 仅查询长度；若 `buf == NULL && buf_size > 0` 或 `buf == NULL && out_len == NULL` 返回 `EINVAL`。
    - 失败时若 `out_len != NULL` 清零为 `0`，若 `buf != NULL && buf_size > 0` 置 `buf[0] = '\0'`。

#### 2.1.2 滑块 API

```c
int gui_slider_set_range(gui_platform_t *platform, gui_widget_t slider,
                         int32_t min_value, int32_t max_value);
int gui_slider_set_value(gui_platform_t *platform, gui_widget_t slider,
                         int32_t value);
int gui_slider_get_value(gui_platform_t *platform, gui_widget_t slider,
                         int32_t *out_value);
```

- 默认范围 `[0, 100]`，默认值 `0`。
- `min_value >= max_value` 返回 `EINVAL`（避免零宽或负宽范围）。
- `gui_slider_set_range` 成功后自动将当前值夹紧到 `[min_value, max_value]`。
- `gui_slider_set_value` 将 `value` 夹紧到 `[min_value, max_value]`（程序化设置不触发 `GUI_EVENT_VALUE_CHANGED`）。
- 对非 `GUI_WIDGET_SLIDER` 调用返回 `EOPNOTSUPP`；失败时 `out_value`（若非 NULL）清零。

#### 2.1.3 单行文本输入 API

```c
#define GUI_TEXTINPUT_DEFAULT_MAX_LEN 255u
#define GUI_TEXTINPUT_MAX_LEN_LIMIT   4096u

int gui_textinput_set_max_len(gui_platform_t *platform, gui_widget_t input,
                              size_t max_len);
int gui_textinput_set_cursor(gui_platform_t *platform, gui_widget_t input,
                             size_t byte_pos);
int gui_textinput_get_cursor(gui_platform_t *platform, gui_widget_t input,
                             size_t *out_pos);
```

- `max_len` 单位为字节，默认 `255`，上限 `4096`（`max_len == 0 || max_len > 4096` 返回 `EINVAL`）；调小 `max_len` 时自动在 UTF-8 字符边界安全截断现有文本并夹紧光标。
- `byte_pos` 若大于当前文本字节长度则夹紧至文本末尾；若落在多字节 UTF-8 续字节（`0x80..0xBF`）中间则回退至该字符起始字节。
- 对非 `GUI_WIDGET_TEXTINPUT` 调用返回 `EOPNOTSUPP`；失败时 `out_pos`（若非 NULL）清零。

#### 2.1.4 滚动位置查询与设置 API

```c
int gui_widget_get_scroll(gui_platform_t *platform, gui_widget_t widget,
                          int32_t *out_x, int32_t *out_y);
int gui_widget_set_scroll_pos(gui_platform_t *platform, gui_widget_t widget,
                              int32_t x, int32_t y);
```

- 仅支持 `GUI_WIDGET_CONTAINER`（其余返回 `EOPNOTSUPP`）。
- `gui_widget_get_scroll` 返回当前滚动偏移（像素，非负，`0` 表示顶部/最左）；`out_x`/`out_y` 允许其一为 NULL，但不能同时为 NULL（否则返回 `EINVAL`）；失败时非 NULL 输出参数清零。
- `gui_widget_set_scroll_pos` 先触发脏布局更新，再将 `(x, y)` 夹紧到 `[0, max_scroll_x] × [0, max_scroll_y]`，未开启对应轴滚动时该轴固定为 `0`。

### 2.2 `gui_event.h` 扩展

```c
typedef enum {
    GUI_EVENT_ACTIVATE = 0,      /* 按钮被激活（点击或 Enter/Space） */
    GUI_EVENT_VALUE_CHANGED = 1  /* 滑块数值变化或文本输入框内容变化 */
} gui_event_kind_t;
```

- `gui_widget_set_event_handler` 允许绑定至 `GUI_WIDGET_BUTTON`、`GUI_WIDGET_SLIDER`、`GUI_WIDGET_TEXTINPUT`；对 `CONTAINER`/`LABEL` 仍返回 `EOPNOTSUPP`。
- 回调重入保护不变：`callback_depth > 0` 期间，调用结构变更接口（`create`/`destroy`/`clear`/`set_layout` 及焦点变更接口）返回 `EBUSY`，嵌套 `gui_platform_step` 返回 `GUI_STATUS_ERROR`。

### 2.3 `gui_focus.h` 扩展

- `gui_focus_register` 允许登记 `GUI_WIDGET_BUTTON`、`GUI_WIDGET_SLIDER`、`GUI_WIDGET_TEXTINPUT`；对 `CONTAINER`/`LABEL` 仍返回 `EOPNOTSUPP`（保持 `test_gui_focus.c` 既有契约）。
- 既有 `GUI_FOCUS_TAB` / `GUI_FOCUS_CLICK` / `GUI_FOCUS_STRONG`、128 槽上限、禁用/不可见跳过规则、注销后焦点落到后继规则、显式 `GUI_WIDGET_NONE` 清空语义全部保持不变。

### 2.4 `gui_layout.h` 兼容性规则

- `gui_widget_set_appearance` 形态相容矩阵补充：
  - `GUI_WIDGET_SLIDER`：允许 `GUI_VARIANT_ACTION`、`GUI_VARIANT_PLAIN`。
  - `GUI_WIDGET_TEXTINPUT`：允许 `GUI_VARIANT_PANEL`、`GUI_VARIANT_CARD`、`GUI_VARIANT_PLAIN`。
- `gui_widget_set_layout`：`SLIDER` 与 `TEXTINPUT` 为叶子，与 `LABEL` 一致，仅在 `flow == GUI_FLOW_NONE && gap == 0 && pad_* == 0` 时接受 `grow` 权重，其余返回 `EOPNOTSUPP`。
- `gui_widget_set_scroll`：
  - `GUI_WIDGET_SLIDER`：不滚动且不承载长文本，要求 `horizontal == false && vertical == false && text_mode == GUI_TEXT_MODE_WRAP && text_align == GUI_TEXT_ALIGN_LEFT`（与 `CONTAINER`/`BUTTON` 文本字段校验一致，否则返回 `EOPNOTSUPP`）。
  - `GUI_WIDGET_TEXTINPUT`：要求 `horizontal == false && vertical == false`（否则返回 `EOPNOTSUPP`），接受 `text_align` 与 `text_mode`（渲染时恒单行裁切）。
- 像素尺寸上限：保留 `GUI_SIZE_VALUE_MAX = 0x1FFFFFFFu`（`libgui/src/layout.c` 既有契约），负值或超限均返回 `EINVAL`。

### 2.5 新增 `gui_resource.h`（GUI-4 字体与图标公共 API）

```c
#ifndef _GUI_RESOURCE_H
#define _GUI_RESOURCE_H

#include <stddef.h>
#include <stdint.h>

#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 不透明外部字体句柄（由 .gfont 文件按需加载） */
typedef struct gui_font gui_font_t;

/* 默认按需字形缓存容量：128 KiB */
#define GUI_FONT_DEFAULT_CACHE_BYTES (128u * 1024u)

/**
 * @brief 从文件系统打开 .gfont 位图字体文件并建立 LRU 字形缓存
 *
 * 仅将文件头与紧凑字形索引表常驻内存，A8 字形位图在首次绘制该码点时
 * 通过 lseek() + read() 按需读入缓存。
 *
 * @param path        .gfont 文件路径（不可为 NULL）
 * @param cache_bytes 字形位图 LRU 缓存上限字节数（0 使用默认 128 KiB，最小 4 KiB）
 * @return 成功返回字体句柄；失败返回 NULL 并设置 errno（EINVAL/ENOENT/ENOMEM/EIO）
 */
gui_font_t *gui_font_load_file(const char *path, size_t cache_bytes);

/**
 * @brief 卸载外部字体并释放索引表、缓存与文件描述符
 *
 * 调用方必须先通过 gui_font_set_fallback(..., NULL) 或销毁平台解除绑定。
 * font == NULL 返回 -1（errno = EINVAL）。
 * 若该字体仍被任何存活平台引用（refcount > 0），返回 -1（errno = EBUSY）且不释放。
 */
int gui_font_unload(gui_font_t *font);

/**
 * @brief 为指定主题字号角色绑定（或清除）外部回退字体（如中文字体）
 *
 * 当内嵌 ASCII 字体中不存在目标码点时，渲染器自动查询该角色的回退字体。
 * font == NULL 表示清除该角色的回退字体。
 * 同一 gui_font_t 可绑定至多个 (platform, role) 槽位，每个槽位独立持有 1 次引用计数；
 * 对同一 (platform, role) 重复绑定同一 font 为幂等操作（不重复增加引用计数）。
 * 平台销毁时自动解除对所有已绑定外部字体的引用，但不自动卸载外部字体。
 */
int gui_font_set_fallback(gui_platform_t *platform, gui_theme_font_t role,
                          gui_font_t *font);

/**
 * @brief 内嵌 16x16 A8 图标枚举
 */
typedef enum {
    GUI_ICON_NONE = 0,
    GUI_ICON_FOLDER,
    GUI_ICON_TERMINAL,
    GUI_ICON_SYSTEM,
    GUI_ICON_SETTINGS,
    GUI_ICON_BACK,
    GUI_ICON_CLOSE,
    GUI_ICON_CHECK,
    GUI_ICON_COUNT /* 非法哨兵 */
} gui_icon_id_t;

/**
 * @brief 给按钮或标签设置内嵌图标（GUI_ICON_NONE 表示清除）
 *
 * @return 0 成功；-1 失败（EINVAL 参数/枚举非法，EOPNOTSUPP 非 BUTTON/LABEL）
 */
int gui_widget_set_icon(gui_platform_t *platform, gui_widget_t widget,
                        gui_icon_id_t icon);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_RESOURCE_H */
```

### 2.6 `gui_platform_stats_t` 口径

结构体布局零改动，统计口径与既有测试（含 `test_gui_widget_event.c`）保持完全一致：
- `format`：屏幕模式由 `gfx_get_info` 回读像素格式映射，离屏模式为 `GUI_PIXEL_FORMAT_XRGB8888`。
- `pool_total` / `pool_used` / `pool_max_used`：来自 `native_pool.c` 的精确统计，满足 `pool_used == pool_total - pool_free`。
- `registry_bytes`：`sizeof(gui_widget_registry_t)`（与渲染内存池严格分账）。
- `renderer_name`：沿用现网稳定标识——屏幕模式 `"os01-gfx0"`，离屏模式 `"os01-offscreen"`。
- `renderer_version_{major,minor,patch}`：`1`, `1`, `0`（由 `GUI_NATIVE_VERSION_{MAJOR,MINOR,PATCH}` 宏定义，满足 `major != 0 && minor != 0` 既有统计契约）。

---

## 3. 原生后端架构与模块划分

### 3.1 模块总览（`libgui/src/`）

| 类别 | 文件 | 职责 | 变动说明 |
|---|---|---|---|
| **零改动复用** | `input_ps2.c` | 纯用户态 PS/2 Set 1 解码器 | 保持 0 依赖，`input_ps2.o` 独立链接契约不变 |
| **薄改复用** | `input.c` | `/dev/keyboard` + `/dev/mouse` 非阻塞泵入、512 项 FIFO、租约 | 仅移除 `lvgl` 头引用，调用 `input_dispatch` hook |
| **零改动复用** | `theme.c` | Material 3 色彩/字号/间距/圆角/阴影令牌表 | 原样保留 |
| **零改动复用** | `tick.c` | `CLOCK_MONOTONIC` 毫秒时钟 | 原样保留 |
| **资源层** | `cursor_icon.c` | 16×24 ARGB8888 光标像素资源 | 将 `lv_image_dsc_t` 换为原生 `gui_bitmap_argb8888_t`（同步更新 `tools/gen_cursor_icon.py` 与 `tools/tests/test_cursor_icon.py`） |
| **资源层（新增）** | `font.c` | UTF-8 解码、`.gfont` 文件按需加载、LRU 字形缓存、文本排版测量 | 新增 |
| **资源层（新增）** | `font_builtin.c` | 5 档（12/14/16/20/24 px）内嵌 ASCII A8 位图字体数据 | 由 `tools/gen_gfont.py` 生成 |
| **资源层（新增）** | `icon_builtin.c` | 7 个 16×16 A8 内嵌矢量栅格图标 | 新增 |
| **内存与断言（新增）** | `native_pool.c` | 每平台 `mmap` 内存池 + 统计 + 边界合并 | 新增，取代 LVGL 4 MiB 静态 BSS 池 |
| **渲染层（新增）** | `render_prim.c` | 全整数软件光栅化图元（矩形/AA 圆角矩形/描边/阴影/A8 混合/ARGB8888 blit） | 新增 |
| **渲染层（新增）** | `render.c` | 控件树绘制、裁剪栈、分条带光栅化、光标叠加 | 新增 |
| **核心重构** | `platform.c` | 平台生命周期、`/dev/gfx0`、`draw_buf`、`shadow_canvas`、64 脏矩形 `GFX_PRESENT_RECTS` 批量提交 | 去除 `lv_display_t`/`lv_init`/`lv_timer_handler` |
| **核心重构** | `widget.c` | 1024 槽控件注册表 + 原生父子兄弟树 + `SLIDER`/`TEXTINPUT`/文本/滚动/图标 API | 去除 `lv_obj_t`，树结构内化进槽 |
| **核心重构** | `layout.c` | 两阶段布局引擎（`CONTENT` 测量 + `ROW`/`COLUMN`/`FILL`/`grow`/9 点锚点定位） | 取代 LVGL flex 胶水 |
| **核心重构** | `appearance.c` | 形态校验 + 外观属性写入 + 脏区标记 | 去除 `lv_obj_set_style_*` |
| **核心重构** | `theme_apply.c` | Material 令牌到原生绘制样式（normal/hover/pressed/focused/disabled）解析器 | 从 LVGL 样式回调改为纯值解析函数 |
| **核心重构** | `event.c` | 公共事件回调注册与重入保护分发 | 去除 LVGL event 桥接 |
| **核心重构** | `input_dispatch.c` | 指针命中/拖拽/滚轮、键盘 repeat、控件交互（Button/Slider/TextInput） | 取代 `input_lvgl.c` |
| **核心重构** | `input_focus.c` + `focus.c` | 单焦点表（128 槽，按 `widget_id` 管理，支持 Tab/Click/Strong 与自动后继） | 去除 `lv_group_t`/`lv_obj_t` 与 `RAW_DIAGNOSTIC` |

### 3.2 内部头文件清理（`libgui/internal/`）

- **删除**：`gui_lvgl_private.h`
- **新增**：
  - `gui_assert.h`：原生致命断言宏 `GUI_ASSERT(expr)` / `GUI_ASSERT_MALLOC(ptr)`（调用 `_exit(1);`）。
  - `gui_pool_private.h`：原生内存池接口（含 `gui_platform_pool_alloc/free/stats` 供内部组件及 `test_gui_fault --oom` 使用）。
  - `gui_font_private.h`：`.gfont` 二进制格式结构（带 `_Static_assert`）、内嵌字体表、字形查找与文本测量内部接口。
  - `gui_render_private.h`：裁剪矩形、图元绘制与控件树光栅化内部接口。
- **更新**：`gui_platform_private.h`、`gui_widget_private.h`、`gui_input_private.h`、`gui_theme_private.h`、`gui_cursor_icon.h` 彻底移除 `#include <lvgl/lvgl.h>` 与全部 `lv_*` 字段。

---

## 4. 关键子系统详细设计

### 4.1 原生内存池与 OOM 故障契约（`native_pool.c` & `gui_assert.h`）

1. **按平台动态映射**：
   - 每个 `gui_platform_t` 创建时通过 `mmap(NULL, pool_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)` 分配独立内存池，默认大小 `GUI_NATIVE_POOL_BYTES = 1024 * 1024`（1 MiB，比原 LVGL 4 MiB 静态 BSS 降低 75%，且平台销毁时 `munmap` 立即归还操作系统）。
   - 控件文本副本（`slot->text`）、动态字符串缓冲等全部从该平台内存池分配，使得 `gui_platform_get_stats()` 的 `pool_used`/`pool_max_used` 真实反映界面内存占用。
2. **分配器实现与严格统计不变量**：
   - 采用 16 字节对齐的边界标记（`header(16B) + payload(16B aligned) + footer(16B)`）首次适配分配器，释放时立即与前后空闲块双向合并（coalescing），避免长期运行碎片化。
   - **边界保护**：`alloc(0)` 返回 `NULL`（不修改池状态）；分配前以无符号 64 位检查 `size > pool_total - 32` 防 `size + overhead` 整数溢出。
   - **严格账目不变量**：
     - 池总容量 `pool_total` 为 `mmap` 得到的总字节数（16 字节对齐）。
     - 每个已分配块的完整块大小（`header + aligned_payload + footer`）计入 `pool_used`，每个空闲块的完整块大小计入 `pool_free`，因此 `pool_used + pool_free == pool_total` 在任意时刻恒成立，满足 `test_gui_widget_event.c` 中 `stats.pool_used == pool_total - pool_free` 的独立复核；全部释放后 `pool_used == 0`。
     - `pool_max_used` 单调记录 `pool_used` 的历史最大值。
3. **致命断言与 OOM 契约**：
   - `libgui/internal/gui_assert.h` 定义：
     ```c
     #include <unistd.h>
     #define GUI_ASSERT_HANDLER do { _exit(1); } while (0);
     #define GUI_ASSERT(expr) do { if (!(expr)) { GUI_ASSERT_HANDLER } } while (0)
     #define GUI_ASSERT_MALLOC(p) GUI_ASSERT((p) != (void *)0)
     ```
   - 保持尾分号契约（供 `gui_build_audit.py --assert-config` 正向与负向编译验证），确保进程遇不可恢复致命错误时立即退出（而非死循环卡死），内核得以回收 `/dev/gfx0` 显示所有权并恢复 `terminal.elf`。
   - 普通公共 API（如 `gui_widget_set_text` 分配失败）返回 `-1` 并设 `errno = ENOMEM`（不崩溃）；`test_gui_fault --oom` 通过耗尽平台内存池后对 `NULL` 返回值执行 `GUI_ASSERT_MALLOC(p)` 验证内核显示所有权恢复路径。

### 4.2 A8 抗锯齿字体与 `.gfont` 按需加载（`font.c` & `tools/gen_gfont.py`）

#### 4.2.1 `.gfont` v1 二进制格式（小端）

```c
#define GFONT_MAGIC_0 'G'
#define GFONT_MAGIC_1 'F'
#define GFONT_MAGIC_2 'N'
#define GFONT_MAGIC_3 'T'
#define GFONT_VERSION 1u
#define GFONT_FLAG_A8 (1u << 0)
#define GFONT_MAX_PIXEL_HEIGHT 96u
#define GFONT_MAX_GLYPH_DIM    128u
#define GFONT_MAX_GLYPH_COUNT  65536u

typedef struct {
    uint8_t  magic[4];      /* "GFNT" */
    uint16_t version;       /* 1 */
    uint16_t flags;         /* bit0 = 1 表示 A8 抗锯齿位图 */
    uint16_t pixel_height;  /* 名义字号（1..96，如 12/14/16/20/24） */
    int16_t  ascender;      /* 基线以上高度（正值） */
    int16_t  descender;     /* 基线以下深度（负值或 0） */
    uint16_t line_height;   /* 行距（px） */
    uint32_t glyph_count;   /* 字形总数（1..65536） */
    uint32_t index_offset;  /* 索引表文件偏移（>= 32，4 字节对齐） */
    uint32_t bitmap_offset; /* 位图数据区文件偏移 */
    uint32_t reserved;      /* 必须为 0 */
} gfont_header_t;           /* _Static_assert(sizeof(gfont_header_t) == 32) */

typedef struct {
    uint32_t codepoint;     /* Unicode 码点，严格升序 */
    uint32_t data_offset;   /* 相对 header.bitmap_offset 的字节偏移 */
    uint16_t width;         /* 位图宽（px，<= 128） */
    uint16_t height;        /* 位图高（px，<= 128） */
    int8_t   bearing_x;     /* 相对笔位 X 偏移（-128..127） */
    int8_t   bearing_y;     /* 相对基线 Y 偏移（向上为正，-128..127） */
    uint8_t  advance;       /* 水平步进（px，0..255） */
    uint8_t  reserved;      /* 必须为 0 */
} gfont_entry_t;            /* _Static_assert(sizeof(gfont_entry_t) == 16) */
```

- **解析与跨架构安全**：
  - 在 `gui_font_private.h` 中加入 `_Static_assert(sizeof(gfont_header_t) == 32)` 与 `_Static_assert(sizeof(gfont_entry_t) == 16)`；读取文件头与索引条目时统一经显式小端字节解包辅助函数（`rd_u16_le` / `rd_u32_le`），在 `x86_64` 与 `aarch64` 下均无未对齐访问风险。
  - 将 `pixel_height` 上限收敛为 `96`、`width`/`height` 上限收敛为 `128`，保证 `int8_t bearing_x/bearing_y` 与 `uint8_t advance` 永不溢出；`tools/gen_gfont.py` 若检测到任意字形度量越界则显式报错退出。
- **加载校验（防御损坏/恶意文件）**：
  1. 校验 `magic == "GFNT"`、`version == 1`、`(flags & GFONT_FLAG_A8) != 0`、`1 <= pixel_height <= 96`、`line_height > 0`、`1 <= glyph_count <= 65536`、`reserved == 0`。
  2. 通过 `fstat()` 获取文件大小 `file_size`，以 64 位无符号整数校验 `index_offset >= 32`、`(index_offset & 3u) == 0`、`index_offset + (uint64_t)glyph_count * 16 <= bitmap_offset <= (uint64_t)file_size`（防整数溢出）。
  3. 一次性经 `lseek` + 循环 `read` 读入索引表后，线性扫描校验：`codepoint` 严格递增（确保后续二分查找正确）、每个字形 `width <= 128 && height <= 128`、`reserved == 0`、`(uint64_t)bitmap_offset + (uint64_t)data_offset + (uint64_t)width * height <= (uint64_t)file_size`。
  4. 任一校验失败立即 `close(fd)`、释放内存并返回 `NULL`（`errno = EINVAL`）。

#### 4.2.2 定容 LRU 字形缓存与按需 `lseek` + `read`

- OS01 `libc` 导出 `open`、`lseek`、`read`、`fstat`、`close`（无 `pread`）。因单进程 GUI 字体访问单线程串行执行，按需读字形统一封装 `read_exact_at(int fd, uint64_t off, void *buf, size_t len)`：先 `lseek(fd, (int64_t)off, SEEK_SET)`，再循环 `read()` 直至读满 `len` 字节（处理短读与 `EINTR`），若遇 EOF 或错误返回 `-1`。
- 仅索引表常驻内存（例如 7,000 个常用汉字仅占 `7000 * 16 ≈ 112 KiB`）。
- 缓存结构：
  - 缓存上限 `cache_bytes`（传 `0` 默认 `128 KiB`，下限 `4 KiB`，若 `0 < cache_bytes < 4096` 则夹紧或拒绝为 `EINVAL`——本规范规定 `cache_bytes != 0 && cache_bytes < 4096` 返回 `EINVAL`）。
  - 缓存节点保存 `codepoint`、字形度量、A8 位图字节及双向链表指针（MRU 头部 / LRU 尾部）+ 开放寻址哈希表（按 `codepoint` `O(1)` 查找）。
  - 命中时将节点移至 MRU 头部；未命中时先按索引表二分查找，若单字形字节数 `> cache_bytes` 则不缓存并回退占位符，否则循环淘汰 LRU 尾部节点直到 `cache_used + glyph_bytes <= cache_bytes`，再经 `read_exact_at()` 读入位图。

#### 4.2.3 内嵌 5 档 ASCII 字体与离线生成脚本 `tools/gen_gfont.py`

- 脚本 `tools/gen_gfont.py` 使用 Python + Pillow（FreeType）支持三种模式：
  - `--c-builtin`：从开源无衬线 TTF 一次性生成 5 档（`DISPLAY`=24、`HEADLINE`=20、`TITLE`=16、`BODY`=14、`LABEL`=12 px）ASCII `U+0020..U+007E` 的 `libgui/src/font_builtin.c`（总静态只读数据约 40–60 KiB）。
  - `--check`：与现有 `libgui/src/font_builtin.c` 逐字节比对确定性（输出不含时间戳、主机名或绝对路径，对齐 `tools/gen_cursor_icon.py` 风格）。
  - `--gfont`：从任意 TTF/OTF + 字符集范围生成 `.gfont` 二进制文件，供用户态程序按需加载或宿主测试使用。
- **行高约束（`test_desktop_shell.c:394-403`）**：5 档内嵌字体的 `line_height` 必须满足 `font_size <= line_height <= font_size + 8` 且按 `DISPLAY > HEADLINE > TITLE > BODY > LABEL` 严格递减，`tools/gen_gfont.py` 在生成时自动校验该不变量。
- **UTF-8 解码与字形回退链**：
  1. 解码 UTF-8 字节流得到 `uint32_t codepoint`（1–4 字节，拒绝过长编码/代理项/超 `0x10FFFF`；非法序列消费 1 字节并产出 `U+FFFD`）。
  2. 若 `0x20 <= cp <= 0x7E`，直接从对应 `gui_theme_font_t` 的内嵌 ASCII 表 `O(1)` 索引获取 A8 位图。
  3. 否则若当前平台为该 `role` 绑定了 `fallback` `gui_font_t`，调用 `gfont_get_glyph()` 从 LRU/文件系统获取。
  4. 仍未找到时渲染一个等宽 tofu 空心矩形占位符（宽 = `pixel_height * 3 / 5`，高 = `ascender`），绝不崩溃或越界。

### 4.3 原生控件树与两阶段布局引擎（`widget.c` & `layout.c`）

1. **槽内树指针**：
   - `gui_widget_slot_t` 移除 `lv_obj_t *obj`，新增：
     - 树结构：`int32_t parent_slot, first_child, last_child, next_sibling, prev_sibling;`（`-1` 为空）。
     - 交互状态：`uint32_t state_flags;`（`HOVERED` / `PRESSED` / `FOCUSED`）。
     - 滚动状态：`int32_t scroll_x, scroll_y, content_w, content_h;`。
     - 布局结果：`gui_rect_t bounds;`（视口绝对像素坐标）、`gui_rect_t prev_bounds;`（上一帧绘制坐标，用于脏区差集）。
     - 控件特有数据：
       - `SLIDER`：`int32_t slider_min, slider_max, slider_value;`
       - `TEXTINPUT`：`size_t text_cursor, text_max_len;`、`int32_t text_scroll_x;`
       - 图标：`gui_icon_id_t icon;`
2. **尺寸循环检测**：
   - 保持 GUI-2b 契约不变：在 `gui_widget_set_geometry()` 提交前检查——若父节点在某轴为 `CONTENT` 且子节点同轴为 `FILL`，或反向（父节点被改为 `CONTENT` 而已有子节点同轴为 `FILL`），立即拒绝并返回 `-1`（`errno = EINVAL`），不做任何部分修改。
3. **两阶段布局算法（`gui_layout_update(platform)`）**：
   - 仅当 `platform->layout_dirty == true` 时执行；`gui_widget_get_bounds()`、`gui_widget_set_scroll_pos()` 与 `gui_platform_step()` 渲染前自动调用。
   - 所有主轴/交叉轴尺寸累加内部使用 `int64_t` 运算并在最终写回 `int32_t` 时夹紧至 `[0, GUI_SIZE_VALUE_MAX]`，防止溢出。
   - **Pass 1（自底向上测量 `measure_w/measure_h`）**：
     - `LABEL`：根据字体测量文本（`GUI_TEXT_MODE_WRAP` 下按可用宽折行；`CLIP` 单行），若有图标加上 `16 + 6` 间距与内边距。
     - `SLIDER`：`CONTENT` 默认宽 `160`、高 `24`（含滑块圆点）。
     - `TEXTINPUT`：`CONTENT` 默认宽 `200`、高 `line_height + 16`。
     - `CONTAINER` / `BUTTON`：若为 `ROW` 则主轴求和 + `(n-1)*gap`、交叉轴取最大；若为 `COLUMN` 反之；若 `NONE` 则取子项包络；均加上容器 `pad_left+pad_right` / `pad_top+pad_bottom`。不可见子项（`!(flags & VISIBLE)`）不参与流式布局占位。
   - **Pass 2（自顶向下解析 `bounds`）**：
     - 根容器固定为 `(0, 0, platform->width, platform->height)`（除非显式设置 `PX` 尺寸）。
     - `ROW`/`COLUMN` 流式容器：先计算非 `grow` 子项与 `gap` 占用，将剩余主轴空间按 `grow` 权重整除分配给 `grow > 0` 的子项；依据 `main_align`（`START`/`CENTER`/`END`）与 `cross_align` 计算各子项相对坐标，加上父内容区原点并减去 `(parent->scroll_x, parent->scroll_y)`。
     - `NONE` 容器：若 `absolute_pos` 为真，置于 `(content_x + geom_x, content_y + geom_y)`；否则按 9 点 `anchor` + `(align_x, align_y)` 定位。
     - 更新 `content_w`/`content_h` 并夹紧 `scroll_x`/`scroll_y`。

### 4.4 软件光栅化、分条带合成与脏矩形刷新（`render_prim.c`、`render.c`、`platform.c`）

1. **纯整数光栅化（`render_prim.c`）**：
   - 全程不依赖浮点运算（避免 freestanding `x86_64` SSE / `aarch64` FP 限制），全部采用 32/64 位整数定点数运算。
   - 支持图元（目标画布为连续 `uint32_t *pixels` + `stride_px` + `origin_x/y`，统一支持条带缓冲 `draw_buf` 与全幅 `shadow_canvas`）：
     - `gui_prim_fill_rect(fb, clip, rect, color, opa)`
     - `gui_prim_fill_rounded_rect(fb, clip, rect, radius, color, opa)`（圆角区域用整数距离平方计算抗锯齿覆盖率 `0..255`，中心水平条带直接快路径行填充）
     - `gui_prim_stroke_rounded_rect(fb, clip, rect, radius, stroke_w, color, opa)`（用于普通边框与 2px `primary` 焦点环）
     - `gui_prim_draw_shadow(fb, clip, rect, radius, width, offset_y, color, opa)`（基于 `gui_theme_elevation_*` 的多层递减 alpha 扩展圆角矩形，零大缓冲开销）
     - `gui_prim_blit_a8(fb, clip, x, y, w, h, bitmap, color)`（A8 字形与 16×16 图标共享同一 read-modify-write 混合核：`out = (src * a + dst * (255 - a) + 127) / 255`）
     - `gui_prim_blit_argb8888(fb, clip, x, y, w, h, pixels)`（16×24 光标合成）
2. **外观与状态样式解析（`theme_apply.c`）**：
   - 将 `slot->appearance` + `slot->state_flags`（`HOVERED`/`PRESSED`/`FOCUSED`）+ `slot->flags`（`ENABLED`）解析为 `gui_resolved_style_t`。
   - 严格保持 GUI-3 Material 3 规则：
     - `GUI_VARIANT_ROOT` 为透明无圆角无边框无阴影底板，画布底色为 `gui_theme_colors()->surface_dim`（壁纸底色）；
     - 聚焦态默认保留原底色并绘制 2px `primary` 焦点环；若底色本身就是 `primary`，聚焦时切换为 `primary_container` / `on_primary_container` 防止焦点环被同色吞掉；
     - 禁用态降低文字/填充对比度（与 `surface` 混合 38% 透明度）；Hover/Pressed 对底色做状态层叠加（8% / 12%）。
3. **屏幕模式与离屏模式统一的条带渲染管线（严格尊重 `libgfx` 不透明句柄与 `buffer_lines`）**：
   - **屏幕模式（`GUI_MODE_ONSCREEN`）**：
     - 严格遵守 `libgfx` 不透明句柄契约（不访问 `gfx_handle_t` 内部像素指针），复用 `platform->draw_buf`（`width * buffer_lines * 4` 字节，`cfg->buffer_lines == 0` 默认 40 行，完全保留 `test_gui_platform.c` 对 `buffer_lines` 的契约）。
     - 对每个待刷新的脏矩形 `R`（或 `dirty_overflow` 时的整屏矩形 `(0, 0, width, height)`），按最大高度 `platform->buffer_lines` 纵向切分为若干条带 `S`（宽 `S.w = R.w`，高 `S.h <= buffer_lines`）。
     - 将 `draw_buf` 视为原点在 `(S.x, S.y)`、步长 `S.w` 的局部画布，执行完整绘制流水线：① 填底色 `surface_dim` → ② 前序遍历绘制与 `S` 相交的可见控件树（全 read-modify-write alpha 混合均在 `draw_buf` 内存内完成）→ ③ 若鼠标光标可见且与 `S` 相交，在顶层叠加 16×24 ARGB8888 光标。
     - 调用 `gfx_sprite_blit(platform->gfx, S.x, S.y, S.w, S.h, draw_buf)` 将该条带上传至 `libgfx` 私有缓冲，并递增 `platform->flush_count`。
     - 全部脏矩形上传完毕后，由 `platform.c` 一次调用 `gfx_present_rects(platform->gfx, dirty_rects, dirty_count)`（溢出时回退 `gfx_present()`），完整复用现有 `EAGAIN`/`EACCES`/`ESTALE` 状态机。
   - **离屏模式（`GUI_MODE_OFFSCREEN`）**：
     - 复用完全相同的 `render.c` 绘制流水线，目标画布直接指向 `platform->shadow_canvas`（原点 `(0, 0)`，步长 `width`），裁剪区设为脏矩形 `R`，绘制完成后 `gui_platform_get_pixel()` 可直接按 `0x00RRGGBB` 读回最终合成像素（含背景、控件与光标）。
   - **光标合成不变量**：因光标总是在每个脏矩形/条带重绘完底色与控件树后按裁剪区叠加，局部控件重绘永不会擦除光标；光标移动时仅将旧/新 `16×24` 矩形标脏，无需整帧重绘。

### 4.5 原生输入分发与焦点引擎（`input_dispatch.c` & `input_focus.c`）

1. **输入管线（`input.c` → `input_dispatch.c`）**：
   - `input.c` 保持现有 `/dev/keyboard` + `/dev/mouse` 读取、512 项 FIFO、每轮预算（256 键盘字节 / 64 鼠标事件）、租约管理与测试注入 hook（`OS01_HOST_TEST`）。
   - `gui_platform_step()` 调用 `gui_input_step_deliver(platform->input, now_ms)`：
     - 按单步 256 项预算从 FIFO 消费事件；
     - **按键事件**：先调用应用 `key_handler`（若返回 `true` 则消费，不进入控件路径、不产生 repeat）；未被消费的按键进入原生控件路径并更新软件重复计时器（首延迟 400 ms，间隔 40 ms，每步最多产出 1 次到期 `GUI_KEY_REPEAT`）。
     - **指针事件**：更新并夹紧光标坐标 `[0, width-1] × [0, height-1]`，标脏旧/新光标区；先调用只读 `pointer_handler`；再驱动命中测试、Hover/Pressed、拖拽捕获、滚轮滚动与点击激活。
2. **各控件交互语义**：
   - `BUTTON`：左键按下记录 `captured_slot` 并置 `PRESSED`，释放时若指针仍在按钮 `bounds` 内且使能，触发 `GUI_EVENT_ACTIVATE`；键盘聚焦时按 `Enter` 或 `Space` 触发 `GUI_EVENT_ACTIVATE`。
   - `SLIDER`：左键按下或拖拽时，按 `(pointer_x - track_x) / track_w` 整数线性映射并四舍五入至 `[min, max]`；键盘聚焦时 `Left`/`Down` 减 1，`Right`/`Up` 加 1，`Home`/`End` 跳至端点；每次值实际改变时触发 `GUI_EVENT_VALUE_CHANGED`。
   - `TEXTINPUT`（单行）：左键点击夺焦并按点击 X 坐标定位光标；键盘聚焦时：
     - 可打印 ASCII（`0x20..0x7E`）在光标处插入（若 `len + 1 <= max_len`）并右移光标；
     - `Enter` 不插入换行符（保持单行不变量）；
     - `Backspace` 删除光标前一个 UTF-8 字符；
     - `Delete` 删除光标后一个 UTF-8 字符；
     - `Left`/`Right`/`Home`/`End` 按 UTF-8 字符边界移动光标；
     - 文本内容发生变化时触发 `GUI_EVENT_VALUE_CHANGED`。
   - `CONTAINER`（滚动）：鼠标滚轮从命中控件向上查找最近 `scroll_v == true` 的容器，按 `scroll_y += (-wheel) * GUI_INPUT_WHEEL_STEP_PX`（32 px/格）更新并夹紧至 `[0, max_scroll_y]`。
3. **焦点引擎（`input_focus.c` & `focus.c`）**：
   - 彻底去除 `lv_group_t`、`lv_obj_t *` 以及原 LVGL 过渡期专用的 `GUI_FOCUS_MODE_RAW_DIAGNOSTIC` 模式；单一焦点引擎仅以原生 `uint64_t widget_id` 驱动 128 槽登记表 `{ uint64_t widget_id; uint8_t policy; }`。
   - 控件销毁时由 `widget.c` 直接通知 `gui_input_focus_on_widget_destroyed(platform->input, widget_id)`，自动按 GUI-2b 契约将焦点迁移至移除前位置的后继可用控件。

---

## 5. 现有测试、示例与构建审计迁移

### 5.1 3 个直接依赖 LVGL 的用户态程序与 QEMU 测试迁移

1. **`user/test_lvgl/test_lvgl.c`**：
   - 保留可执行文件名 `/bin/test_lvgl`、CLI 参数（`--smoke`/`smoke`/`--wait`/默认 1s）及 `[TEST PASS]` 日志格式，确保 `qemutests/gui_test.py` 无缝兼容。
   - 去除 `#include <lvgl/lvgl.h>` 与 `gui_lvgl_private.h`（及 `user/test_lvgl/app.mk` 中的 LVGL 私有 include 例外），全部改用公共 `libgui` API 构建容器、标签与 `GUI_COLOR_PRIMARY`（`#0B57D0`，RGB `(11, 87, 208)`）按钮，并确保按钮区域覆盖 `qemutests/gui_test.py:121-127` 的采样网格 `x ∈ [50, 600)`、`y ∈ [50, 400)`，稳定通过 `is_lvgl_gui()` 检测。
2. **`user/test_gui_fault/test_gui_fault.c`**：
   - 保留 `--hold` 与 `--oom` 两种模式，去除 `lvgl.h` / `gui_lvgl_private.h`（仅保留 `-I$(OS01_ROOT)/libgui/internal` 以访问 `gui_platform_private.h`、`gui_pool_private.h`、`gui_assert.h`）。
   - `--hold`：通过 `gui_platform_gfx_handle()` 经 `gfx_fill_rect(..., 0x00FF00AA)` + `gfx_present()` 呈现全屏纯品红 `(255, 0, 170)`，精确满足 `qemutests/gui_test.py` 的 `is_fault_pure_color()` 检测。
   - `--oom`：循环调用 `gui_platform_pool_alloc()`（4096/256/16/1 字节步降）耗尽平台 1 MiB 原生内存池，然后对最后一次返回 `NULL` 的分配执行 `GUI_ASSERT_MALLOC(p)` 触发 `_exit(1)`，验证内核自动回收显示所有权并恢复 `terminal.elf`。
3. **`user/test_gui_input/test_gui_input.c` 与 `qemutests/gui_input_test.py`**：
   - 彻底移除 `test_gui_input.c` 中的 `#include <lvgl/lvgl.h>`、`gui_lvgl_private.h`，并从 `user/test_gui_input/app.mk` 中移除 LVGL include 路径与 `-DLV_CONF_INCLUDE_SIMPLE`；仅保留 `-I$(OS01_ROOT)/libgui/internal` 探针例外（用于访问 `gui_platform_private.h` 中的 `platform->gfx` 以执行 `SC_OWNER` `gfx_release()` 测试及 `platform->flush_count` 以判定 `still_frames`）。
   - 使用公共 `GUI_WIDGET_BUTTON`（`btn`、`disabled_btn`）、`GUI_WIDGET_SLIDER`（`slider`）、`GUI_WIDGET_CONTAINER`（`scroll_box`，开启 `scroll_v`）、`GUI_WIDGET_TEXTINPUT`（单行 `ta1`、`ta2`）与 `gui_focus_register` 重建控件，通过 `gui_slider_get_value`、`gui_widget_get_scroll`、`gui_widget_get_text` 上报串口协议字段。
   - **同步更新 `qemutests/gui_input_test.py`**：
     - 将焦点导航预期环 `WIDGET_ORDER` 更新为 `[WIDGET_BTN, WIDGET_SLIDER, WIDGET_TA1, WIDGET_TA2]`（与公共 `gui_focus_register` 拒绝 `GUI_WIDGET_CONTAINER` 的契约一致；`scroll_box` 继续由鼠标滚轮步骤验证）；
     - 将原 `_step_multiline_text()` 更新为单行第二输入框验证（向 `ta2` 发送文本与 `Enter`，断言单行 `GUI_WIDGET_TEXTINPUT` 接受文本且不插入 `\x0a`）。

### 5.2 宿主测试（`hosttests/`）、夹具与生成器迁移清单

- **光标生成器与单测**：
  - `tools/gen_cursor_icon.py`：输出类型由 `lv_image_dsc_t` 改为原生 `gui_bitmap_argb8888_t`，包含 `<gui_cursor_icon.h>`。
  - `tools/tests/test_cursor_icon.py`：同步更新生成代码结构断言。
- **宿主构建与夹具**：
  - `hosttests/mk/gui.mk`：移除 `GUI_LVGL_ARCHIVE`、`liblvgl-host.a`、`lvgl-version.stamp`、`thirdpart/lvgl` 包含路径以及全部 `--wrap=lv_*` 与 `--wrap=gui_input_lvgl_create` 标志（替换为原生 `--wrap=gui_input_dispatch_create` 等对应钩子）。
  - `hosttests/mock/gui_native_fixture.{h,c}` 与 `hosttests/mock/gui_test_runtime.{h,c}`：移除 `gui_lvgl_private.h`、`lv_display_private.h` 及 LVGL 模拟函数；`gui_native_fixture_pool_bytes()` 改为直接查询 `gui_platform_pool_stats()`；移除已退役的 `RAW_DIAGNOSTIC` 焦点夹具钩子。
- **现有受影响宿主测试文件完整清单**：
  - `hosttests/cases/test_gui_platform.c`：去除 `gui_lvgl_private.h` / `lv_display_*` 包装，改用原生 `platform.c` 渲染与 `buffer_lines` 行为验证。
  - `hosttests/cases/test_gui_theme_apply.c`：去除 `lv_*` 样式查询，改为直接验证 `gui_theme_resolve_style()` 对各控件/状态/焦点环的解析结果及离屏像素读回。
  - `hosttests/cases/test_gui_widget.c`：去除 `lv_obj_*` 断言，验证原生槽树与生命周期契约。
  - `hosttests/cases/test_gui_focus.c`：移除已退役的 `RAW_DIAGNOSTIC` 互斥用例，保留并扩展 `GUI_WIDGET_BUTTON`/`SLIDER`/`TEXTINPUT` 的公共焦点契约用例。
  - `hosttests/cases/test_gui_input_platform.c`：将 `gui_input_lvgl_*` mock 替换为 `gui_input_dispatch_*` mock。
  - `hosttests/cases/test_gui_input_lvgl.c` & `hosttests/cases/test_gui_lvgl_integration.c`：保留用例 ID/文件名或同步注册表更新（本设计保留既有测试 ID `test_gui_input_lvgl` / `test_gui_lvgl_integration` 避免扰动外部脚本，内部改为原生端到端渲染与输入集成测试，并在注释中标注已切换至原生后端）。
- **新增 2 个宿主测试套件**（同步注册到 `mk/components/test-host.mk`、`config/test-catalog.json`、`config/test-bridge.json`、`config/test-scenarios.json`、`mk/generated/test-registry.mk`）：
  - `hosttests/cases/test_gui_font.c`：内嵌 5 档 ASCII A8 字形与 `line_height` 契约、UTF-8 1–4 字节与非法序列解码、`tools/gen_gfont.py` 生成 `.gfont` 加载、坏文件/越界/乱序索引拒绝、LRU 命中与淘汰、`gui_font_set_fallback` 幂等与多槽引用计数、`gui_font_unload` `EBUSY`/`EINVAL` 保护。
  - `hosttests/cases/test_gui_widgets_ext.c`：`GUI_WIDGET_SLIDER` 与 `GUI_WIDGET_TEXTINPUT` 创建/父子拒绝/范围夹紧/UTF-8 光标边界/`max_len` 截断/单行拒绝换行/键盘与鼠标拖拽交互/`GUI_EVENT_VALUE_CHANGED`/焦点集成与离屏像素验证。

### 5.3 构建系统、子模块与审计脚本清理

- **彻底移除**：
  - `.gitmodules` 中 `[submodule "thirdpart/lvgl"]` 条目与 `thirdpart/lvgl` gitlink；
  - `thirdpart/lvgl.manifest`、`config/lv_conf.h`、`libgui/internal/gui_lvgl_private.h`、`scripts/audit_lvgl_symbols.sh`；
  - `.clangd` 与 `README.md` 中的 `thirdpart/lvgl` 残留引用。
- **更新 `libgui/Makefile`**：
  - 移除 `lvgl.manifest`、`check-version`、`LVGL_C_SOURCES`、`-I$(LVGL_DIR)`、`-DLV_CONF_INCLUDE_SIMPLE` 及 `LVGL-LICENCE.txt` 安装；
  - 加入新源文件（`native_pool.c`、`font.c`、`font_builtin.c`、`icon_builtin.c`、`render_prim.c`、`render.c`、`input_dispatch.c`）；
  - 安装 `gui_resource.h` 至 `$(INSTALL_ROOT)/usr/include/gui/`，安装 OS01 `LICENSE` 至 `$(INSTALL_ROOT)/usr/share/licenses/libgui/LICENSE`。
- **更新 `qemutests/gui_build_audit.py`（完整项）**：
  - `GUI_PUBLIC_HEADERS` 与 `GUI_STAGED_FILES`：加入 `gui_resource.h`，将 `LVGL-LICENCE.txt` 替换为 `LICENSE`；
  - `GUI_PRIVATE_HEADERS`：加入 `gui_assert.h`、`gui_pool_private.h`、`gui_font_private.h`、`gui_render_private.h`，移除 `gui_lvgl_private.h`；
  - `GUI_REQUIRED_ARCHIVE_MEMBERS`：移除 `input_lvgl.o`，加入 `native_pool.o`、`font.o`、`font_builtin.o`、`icon_builtin.o`、`render_prim.o`、`render.o`、`input_dispatch.o`；
  - `GUI_PUBLIC_WIDGET_SYMBOLS`：加入 `gui_widget_get_text`、`gui_slider_{set_range,set_value,get_value}`、`gui_textinput_{set_max_len,set_cursor,get_cursor}`、`gui_widget_{get_scroll,set_scroll_pos}`、`gui_font_{load_file,unload,set_fallback}`、`gui_widget_set_icon`，并同步更新 C/C++ consumer 语法检查与 target link probe；
  - `audit_incremental_state()`：`incremental_headers` 加入 `gui_resource.h`；
  - `audit_assert_config()`：改为审计 `libgui/internal/gui_assert.h` 的 `GUI_ASSERT` / `GUI_ASSERT_MALLOC`（保留 `_exit(1)` 正向与缺尾分号负向编译验证）；
  - `audit_sysroot_and_build()`：反向断言 `libgui.a` 中**不存在**任何 `lv_*` 成员对象或符号，移除 `gui_platform_get_lv_display`/`lv_init`/`lv_timer_handler` 必需符号，同步更新 `required_files`/`forbidden_files`；
  - `audit_host_fixture_contract()`：验证 `hosttests/mk/gui.mk` 与构建目录中无任何 `liblvgl*.a` 残留，且 `GUI_INPUT_DIR` 与原生集成测试对象目录隔离；
  - `audit_gui_input_probe_build()`：移除 `LV_CONF_INCLUDE_SIMPLE` 检查，验证 `user/test_gui_input` 无 LVGL 标志即可编译链接；
  - `PS2_FORBIDDEN_LIBGUI_MEMBERS`：加入全部新原生 `.o` 成员，确保仅调 `gui_ps2_*` 时仍只拉入 `input_ps2.o`。

---

## 6. 风险识别与缓解

| 风险 | 影响 | 缓解措施 |
|---|---|---|
| **Freestanding 环境无标准浮点/SIMD** | `x86_64`（`-mno-red-zone`）或 `aarch64` 链接失败或异常 | 光栅化、圆角 AA、阴影、滑块映射全部纯整数运算；双架构 `libgui.a` + `libgui.so` 必过编译链接 |
| **`input_ps2.o` 链接污染** | 独立应用（如 Doom）链接 PS/2 解码器时拖入整个渲染层 | `input_ps2.c` 严禁引用任何新内部头；`gui_build_audit.py` 的 `decoder_only_link_map` 门禁强校验 |
| **损坏 `.gfont` 或恶意 UTF-8 导致越界** | 用户态崩溃或信息泄露 | 显式小端解包 + 64 位边界校验 + 索引升序校验 + 宽高与字号上限校验；`test_gui_font` 覆盖畸形文件用例 |
| **宿主测试大量 mock 与旧断言耦合** | 回归漏测或大面积重写失控 | 先保证 `user/desktop` 宿主测试全绿，再逐一按 §5.2 清单迁移原 LVGL 耦合测试 |
| **QEMU `gui_test.py` 像素颜色判定不匹配** | E2E 回归失败 | 精确核对 `test_lvgl` 按钮主色 `#0B57D0` 覆盖采样网格与 `test_gui_fault --hold` 品红 `#FF00AA` |
| **`libgui.so` `-z defs` 链接缺符号** | 动态库构建失败 | 严格限定仅使用 OS01 `libc` 已导出 POSIX 符号（`open`/`lseek`/`read`/`fstat`/`close`/`mmap`/`munmap`/`calloc`/`free`/`_exit`），同步验证双架构 `libgui.so` |

---

## 7. 验收门禁

实施完成后，以下检查必须全部退出码为 0：

1. **工具与资源确定性测试**：`python3 -m unittest tools/tests/test_cursor_icon.py` 与 `python3 tools/gen_gfont.py --check`。
2. **宿主测试**：`TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-gui-host HOST_TEST_JOBS=4`（含全部原有 GUI 宿主用例 + 新增 `test_gui_font` + `test_gui_widgets_ext`）。
3. **双架构库与用户态构建**：
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib`（产出 `libgui.a`、`libgui.so` 并发布 sysroot）
   - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib`
   - 编译 `user/desktop`、`user/test_lvgl`、`user/test_gui_fault`、`user/test_gui_input`（双架构）。
4. **构建与发布审计**：
   - `python3 qemutests/gui_build_audit.py --assert-config --sysroot build/x86_64-clang/sysroot --build-dir build/x86_64-clang --profile x86_64-clang`
   - `python3 qemutests/gui_build_audit.py --sysroot build/aarch64-clang/sysroot --build-dir build/aarch64-clang --profile aarch64-clang`
5. **LVGL 零残留核验**：`git grep -i lvgl -- libgui/ user/ config/ thirdpart/ .gitmodules .clangd README.md` 除兼容二进制名 `test_lvgl` 及历史注释/文档外无任何依赖残留。
6. **QEMU E2E**（若沙箱环境支持构建镜像与运行）：`qemutests/gui_test.py` 与 `qemutests/gui_input_test.py`；若受限于沙箱工具链版本无法构建完整镜像，须在交付说明中明确列出未运行项与复现命令。
