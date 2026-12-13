#ifndef _GUI_WIDGET_H
#define _GUI_WIDGET_H

/*
 * gui_widget.h — 公共控件句柄与控件接口（GUI-2b / GUI-4）
 *
 * 公共契约：
 *   - 句柄是值类型（只含一个 uint64_t 身份号），不是指针：调用方不能
 *     伪造身份，也不能把句柄强转成内部对象指针。
 *   - 零身份号是 `GUI_WIDGET_NONE`：它表示"没有控件"。
 *   - 身份号进程全局递增：平台销毁/重建都不重置、不复用、不回绕。
 *   - 本头只依赖平台头与标准整数/布尔/尺寸类型，不出现任何后端符号。
 *
 * 句柄不延长对象寿命：它只是身份，不是所有权凭证。平台销毁之后所有句柄
 * 一律失效。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <gui/gui_platform.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 公共控件句柄（值类型）
 *
 * 唯一的成员是身份号：它是不透明的，调用方只能整体传递或比较，
 * 不能拆开使用，也不能当成指针。
 */
typedef struct { uint64_t id; } gui_widget_t;

/**
 * @brief 原生控件种类
 *
 * `GUI_WIDGET_KIND_COUNT` 是非法哨兵（种类数量），不得省略：种类越界的
 * 参数必须能被公共 API 拒绝。
 */
typedef enum {
    GUI_WIDGET_CONTAINER = 0, /* 容器：可以作根、可以拥有子控件 */
    GUI_WIDGET_LABEL,         /* 标签：叶子，只显示文字与可选图标 */
    GUI_WIDGET_BUTTON,        /* 按钮：可点击，可拥有子控件或图标 */
    GUI_WIDGET_SLIDER,        /* 滑块：叶子，水平数值调节 */
    GUI_WIDGET_TEXTINPUT,     /* 单行文本输入框：叶子，支持键盘编辑与光标 */
    GUI_WIDGET_KIND_COUNT     /* 非法哨兵 */
} gui_widget_kind_t;

/**
 * @brief 控件在视口中的像素矩形
 *
 * 坐标原点在视口左上角；宽度/高度是像素数（不是右边界）。
 */
typedef struct { int32_t x, y, width, height; } gui_rect_t;

/* 单行文本输入框字节长度默认上限与硬上限 */
#define GUI_TEXTINPUT_DEFAULT_MAX_LEN 255u
#define GUI_TEXTINPUT_MAX_LEN_LIMIT   4096u

/*
 * NONE 是零值构造表达式，不是指针、不是整数常量。
 *
 * C 与 C++ 的字面量语法不同（复合字面量 vs 聚合初始化），两边都要能编译：
 * 公共头的 C11 consumer 与 C++17 consumer 都要过语法检查。
 */
#ifdef __cplusplus
#define GUI_WIDGET_NONE (gui_widget_t{ 0 })
#else
#define GUI_WIDGET_NONE ((gui_widget_t){ 0 })
#endif

/**
 * @brief 查询一个身份当前是否指向一个活着的控件
 *
 * 无效身份（零句柄、未知身份、已销毁身份、别的平台的身份）一律返回 false。
 * 本函数没有任何结构副作用：它不改变注册表、不创建也不释放任何东西。
 *
 * @param platform 平台上下文句柄
 * @param widget   待查询的控件句柄
 * @return true 表示该身份当前有效
 */
bool gui_widget_is_valid(gui_platform_t *platform, gui_widget_t widget);

/**
 * @brief 查询控件的种类
 *
 * 失败时 `*out` 被清成 `GUI_WIDGET_KIND_COUNT`（非法哨兵），并且不发生
 * 部分修改：失败时输出永远是被清零的非法值，不会残留上一次的种类。
 *
 * @param platform 平台上下文句柄
 * @param widget   控件句柄
 * @param out      输出参数：控件种类，不可为 NULL
 * @return 0 成功；-1 失败（errno 已设置：无效身份为 EINVAL）
 */
int gui_widget_get_kind(gui_platform_t *platform, gui_widget_t widget, gui_widget_kind_t *out);

/**
 * @brief 创建一个原生控件
 *
 * 归属规则：父控件拥有子控件。
 *
 *   - 只有容器可以是根（`GUI_WIDGET_NONE` 父控件表示"本平台活动屏幕
 *     上的全屏根"）；其他种类不能作根。
 *   - 父控件必须是同一个平台上的活着的控件，且种类为 `CONTAINER` 或
 *     `BUTTON`：这两者都可以拥有子项（按钮的标题就是它的 LABEL 子项）。
 *   - `LABEL`、`SLIDER`、`TEXTINPUT` 是叶子，不能作父。
 *
 * 失败时不发生部分修改：参数全部先被校验，再占用槽位、初始化对象，
 * 最后才发布身份。
 *
 * @param platform 平台上下文句柄
 * @param parent   父控件（`GUI_WIDGET_NONE` 表示根容器）
 * @param kind     控件种类
 * @param out      输出参数：新控件的身份，不可为 NULL
 * @return 0 成功；-1 失败（errno：EINVAL 参数/身份非法，ENOSPC 超出容量，
 *         ENOMEM 分配失败，EOVERFLOW 身份号耗尽）
 */
int gui_widget_create(gui_platform_t *platform, gui_widget_t parent, gui_widget_kind_t kind,
                      gui_widget_t *out);

/**
 * @brief 销毁一个控件（递归销毁它的子树）
 *
 * 销毁先让身份对公共查询失效，再真正释放节点与子树。父控件被销毁时，
 * 它的整棵子树一起消失，所有旧身份立即失效。
 *
 * @param platform 平台上下文句柄
 * @param widget   控件句柄
 * @return 0 成功；-1 失败（errno：EINVAL 身份无效，EBUSY 正在业务回调中）
 */
int gui_widget_destroy(gui_platform_t *platform, gui_widget_t widget);

/**
 * @brief 清空一个容器（删掉它的子项，容器本身留下）
 *
 * @param platform  平台上下文句柄
 * @param container 容器句柄
 * @return 0 成功；-1 失败（errno：EINVAL 身份无效，EOPNOTSUPP 不是容器，
 *         EBUSY 正在业务回调中）
 */
int gui_widget_clear(gui_platform_t *platform, gui_widget_t container);

/**
 * @brief 设置标签或单行文本输入框的文字
 *
 * 文字被复制进库：调用方的缓冲可以在返回后立刻改掉或释放。`text` 为
 * NULL 时按空串处理。对 `TEXTINPUT` 自动剥离 `\r`/`\n` 并按 `max_len`
 * 在 UTF-8 字符边界安全截断，光标夹紧至新文本末尾，不触发事件。
 *
 * @param platform 平台上下文句柄
 * @param widget   标签或文本输入框句柄
 * @param text     文字（可为 NULL）
 * @return 0 成功；-1 失败（errno：EINVAL 身份无效，EOPNOTSUPP 种类不支持，
 *         ENOMEM 分配失败）
 */
int gui_widget_set_text(gui_platform_t *platform, gui_widget_t widget, const char *text);

/**
 * @brief 读取标签或单行文本输入框的文字副本与字节长度
 *
 * 若 `out_len` 非 NULL，写入实际字节长度（不含结尾 `'\0'`）。
 * 若 `buf != NULL && buf_size > 0`，复制至多 `buf_size - 1` 字节并以 `'\0'` 结尾。
 * 允许 `buf == NULL && buf_size == 0 && out_len != NULL` 仅查询长度。
 * 失败时清零非 NULL 输出参数。
 *
 * @return 0 成功；-1 失败（errno：EINVAL 参数/身份无效，EOPNOTSUPP 种类不支持）
 */
int gui_widget_get_text(gui_platform_t *platform, gui_widget_t widget,
                        char *buf, size_t buf_size, size_t *out_len);

/**
 * @brief 设置控件可见性
 *
 * @param platform 平台上下文句柄
 * @param widget   控件句柄
 * @param visible  true 可见
 * @return 0 成功；-1 失败（errno：EINVAL 身份无效）
 */
int gui_widget_set_visible(gui_platform_t *platform, gui_widget_t widget, bool visible);

/**
 * @brief 设置控件使能状态
 *
 * @param platform 平台上下文句柄
 * @param widget   控件句柄
 * @param enabled  true 可用
 * @return 0 成功；-1 失败（errno：EINVAL 身份无效）
 */
int gui_widget_set_enabled(gui_platform_t *platform, gui_widget_t widget, bool enabled);

/**
 * @brief 查询控件在视口中的像素矩形
 *
 * 查询会先让当前布局完成，因此返回的是布局之后的矩形。失败时 `*out`
 * 被清零，不发生部分修改。
 *
 * @param platform 平台上下文句柄
 * @param widget   控件句柄
 * @param out      输出参数：像素矩形，不可为 NULL
 * @return 0 成功；-1 失败（errno：EINVAL 身份无效或输出指针为空）
 */
int gui_widget_get_bounds(gui_platform_t *platform, gui_widget_t widget, gui_rect_t *out);

/* ── 滑块接口（GUI-4） ──────────────────────────────────────────────── */

/**
 * @brief 设置滑块数值范围 [min_value, max_value]（要求 min_value < max_value）
 *
 * 当前值自动夹紧至新范围。
 *
 * @return 0 成功；-1 失败（errno：EINVAL 参数/范围非法，EOPNOTSUPP 非滑块）
 */
int gui_slider_set_range(gui_platform_t *platform, gui_widget_t slider,
                         int32_t min_value, int32_t max_value);

/**
 * @brief 设置滑块当前值（自动夹紧至 [min, max]，程序化设置不触发事件）
 *
 * @return 0 成功；-1 失败（errno：EINVAL 身份无效，EOPNOTSUPP 非滑块）
 */
int gui_slider_set_value(gui_platform_t *platform, gui_widget_t slider,
                         int32_t value);

/**
 * @brief 读取滑块当前值（失败时 *out_value 清零）
 *
 * @return 0 成功；-1 失败（errno：EINVAL 参数/身份无效，EOPNOTSUPP 非滑块）
 */
int gui_slider_get_value(gui_platform_t *platform, gui_widget_t slider,
                         int32_t *out_value);

/* ── 单行文本输入框接口（GUI-4） ────────────────────────────────────── */

/**
 * @brief 设置文本输入框最大字节长度（1..GUI_TEXTINPUT_MAX_LEN_LIMIT）
 *
 * 调小上限时在 UTF-8 字符边界安全截断现有文本并夹紧光标。
 *
 * @return 0 成功；-1 失败（errno：EINVAL 参数非法，EOPNOTSUPP 非输入框）
 */
int gui_textinput_set_max_len(gui_platform_t *platform, gui_widget_t input,
                              size_t max_len);

/**
 * @brief 设置文本输入框光标字节偏移（自动夹紧并回退至 UTF-8 字符边界）
 *
 * @return 0 成功；-1 失败（errno：EINVAL 身份无效，EOPNOTSUPP 非输入框）
 */
int gui_textinput_set_cursor(gui_platform_t *platform, gui_widget_t input,
                             size_t byte_pos);

/**
 * @brief 读取文本输入框光标字节偏移（失败时 *out_pos 清零）
 *
 * @return 0 成功；-1 失败（errno：EINVAL 参数/身份无效，EOPNOTSUPP 非输入框）
 */
int gui_textinput_get_cursor(gui_platform_t *platform, gui_widget_t input,
                             size_t *out_pos);

/* ── 容器滚动位置接口（GUI-4） ──────────────────────────────────────── */

/**
 * @brief 查询容器当前滚动偏移（像素，非负）
 *
 * out_x 与 out_y 允许其一为 NULL，不可同时为 NULL。失败时非 NULL 输出清零。
 *
 * @return 0 成功；-1 失败（errno：EINVAL 参数/身份无效，EOPNOTSUPP 非容器）
 */
int gui_widget_get_scroll(gui_platform_t *platform, gui_widget_t widget,
                          int32_t *out_x, int32_t *out_y);

/**
 * @brief 设置容器滚动偏移（布局刷新后夹紧至合法范围）
 *
 * @return 0 成功；-1 失败（errno：EINVAL 身份无效，EOPNOTSUPP 非容器）
 */
int gui_widget_set_scroll_pos(gui_platform_t *platform, gui_widget_t widget,
                              int32_t x, int32_t y);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_WIDGET_H */
