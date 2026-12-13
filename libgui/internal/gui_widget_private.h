#ifndef _GUI_WIDGET_PRIVATE_H
#define _GUI_WIDGET_PRIVATE_H

/*
 * gui_widget_private.h — 原生控件树与注册表（libgui 内部桥接头，GUI-4）
 *
 * 本头文件不进入 sysroot，只在 libgui 内部与宿主测试之间共享。
 * 每平台持有固定容量（1024 槽）的控件注册表；每个槽直接承载控件树节点、
 * 布局配置、外观令牌、交互状态与专用控件数据（SLIDER / TEXTINPUT）。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <gui/gui_event.h>
#include <gui/gui_layout.h>
#include <gui/gui_resource.h>
#include <gui/gui_widget.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GUI_WIDGET_REGISTRY_CAPACITY 1024

typedef enum {
    GUI_WIDGET_SLOT_FREE = 0,
    GUI_WIDGET_SLOT_RESERVED,
    GUI_WIDGET_SLOT_LIVE,
    GUI_WIDGET_SLOT_DESTROYING
} gui_widget_slot_state_t;

/* ── 槽标志（持久化状态） ─────────────────────────────────────────── */

#define GUI_WIDGET_FLAG_VISIBLE   (1u << 0)
#define GUI_WIDGET_FLAG_ENABLED   (1u << 1)
#define GUI_WIDGET_FLAG_CLICKABLE (1u << 2)

/* ── 交互态标志（由输入与焦点引擎维护） ──────────────────────────── */

#define GUI_WIDGET_STATE_FOCUSED  (1u << 0)
#define GUI_WIDGET_STATE_PRESSED  (1u << 1)
#define GUI_WIDGET_STATE_HOVERED  (1u << 2)

typedef struct {
    gui_widget_slot_state_t state;
    uint32_t index;               /* 槽在表中的下标（位置属性，建表时写一次） */
    uint64_t id;                  /* 进程全局唯一身份号（0 = 无身份） */
    uint64_t parent_id;           /* 父控件身份（0 = 平台根） */
    gui_widget_kind_t kind;

    /* 树拓扑（下标链表，-1 表示无） */
    int32_t parent_idx;
    int32_t first_child_idx;
    int32_t last_child_idx;
    int32_t prev_sibling_idx;
    int32_t next_sibling_idx;

    /* 事件回调 */
    gui_event_handler_t handler;
    void *userdata;

    /* 文字与图标（LABEL / TEXTINPUT / BUTTON） */
    char *text;                   /* 从平台原生内存池分配的 UTF-8 副本 */
    size_t text_len;
    gui_icon_id_t icon;

    /* 布局计算后的屏幕绝对边界 */
    int32_t geom_x;
    int32_t geom_y;
    int32_t geom_width;
    int32_t geom_height;

    /* 显式定位与尺寸来源 */
    int32_t pos_x;
    int32_t pos_y;
    gui_size_mode_t size_mode_w;
    gui_size_mode_t size_mode_h;
    int32_t size_value_w;
    int32_t size_value_h;

    gui_align_t anchor;
    int32_t align_x;
    int32_t align_y;
    bool absolute_pos;

    /* 流式布局参数 */
    gui_flow_t flow;
    gui_flow_align_t main_align;
    gui_flow_align_t cross_align;
    uint32_t grow;
    int32_t gap;
    int32_t pad_top;
    int32_t pad_bottom;
    int32_t pad_left;
    int32_t pad_right;

    /* 滚动与文本模式 */
    bool scroll_h;
    bool scroll_v;
    int32_t scroll_x;
    int32_t scroll_y;
    int32_t content_w;
    int32_t content_h;
    gui_text_mode_t text_mode;
    gui_text_align_t text_align;

    /* 外观令牌 */
    gui_appearance_t appearance;

    /* SLIDER 专用状态 */
    int32_t slider_min;
    int32_t slider_max;
    int32_t slider_value;

    /* TEXTINPUT 专用状态 */
    size_t  textinput_max_len;
    size_t  textinput_cursor;     /* UTF-8 字节偏移，始终对齐码点边界 */
    int32_t textinput_scroll_x;

    uint32_t flags;               /* GUI_WIDGET_FLAG_* */
    uint32_t state_flags;         /* GUI_WIDGET_STATE_* */
    bool     click_focusable;     /* 由焦点引擎同步：点击是否可获焦 */
    bool     pending_free;
    bool     foreign_display;     /* 仅宿主测试归属检查用 */
} gui_widget_slot_t;

typedef struct {
    gui_widget_slot_t slots[GUI_WIDGET_REGISTRY_CAPACITY];
    int32_t  root_first_idx;      /* 顶层根链表头（-1 = 空） */
    int32_t  root_last_idx;       /* 顶层根链表尾（-1 = 空） */
    uint32_t count;               /* 当前占用（RESERVED + LIVE + DESTROYING） */
    uint32_t peak;                /* 占用峰值 */
    uint32_t cursor;              /* 分配游标 */
    uint32_t callback_depth;      /* 业务回调深度 */
    uint32_t delete_depth;        /* 删除事务深度 */
} gui_widget_registry_t;

/* ── 跨模块内部接口 ───────────────────────────────────────────────── */

int  gui_widget_registry_init(gui_platform_t *platform);
void gui_widget_registry_fini(gui_platform_t *platform);
void gui_widget_registry_destroy_tree(gui_platform_t *platform);

gui_widget_slot_t *gui_widget_slot_find(gui_platform_t *platform, uint64_t id);
bool gui_widget_slot_usable(gui_platform_t *platform, const gui_widget_slot_t *slot);

void gui_widget_appearance_init(gui_widget_kind_t kind, bool is_root, gui_appearance_t *out);
void gui_widget_emit_event(gui_platform_t *platform, gui_widget_slot_t *slot,
                           gui_event_kind_t kind);

/* 布局引擎入口（layout.c 实现） */
void gui_layout_update(gui_platform_t *platform);

/* TEXTINPUT / SLIDER 内部编辑操作（widget.c 实现，input_dispatch.c 调用） */
bool gui_textinput_handle_key(gui_platform_t *platform, gui_widget_slot_t *slot,
                              uint16_t physical_key, uint32_t codepoint);
bool gui_slider_handle_key(gui_platform_t *platform, gui_widget_slot_t *slot,
                           uint16_t physical_key);
bool gui_slider_set_from_pointer(gui_platform_t *platform, gui_widget_slot_t *slot,
                                 int32_t pointer_x);
bool gui_widget_scroll_by(gui_platform_t *platform, gui_widget_slot_t *slot,
                          int32_t dx, int32_t dy);

#ifdef OS01_HOST_TEST
void     gui_widget_test_set_last_id(uint64_t last_id);
uint64_t gui_widget_test_get_last_id(void);
int      gui_widget_test_query_slot(gui_platform_t *platform, gui_widget_t widget,
                                    gui_widget_slot_t *out);
int      gui_widget_test_plant_slot(gui_platform_t *platform, gui_widget_t widget,
                                    uint32_t stale_flags, const char *stale_text);
int      gui_widget_test_get_counters(gui_platform_t *platform, uint32_t *out_count,
                                      uint32_t *out_peak);
int      gui_widget_test_backend_delete(gui_platform_t *platform, gui_widget_t widget);
int      gui_widget_test_create_foreign(gui_platform_t *platform, int mode, gui_widget_t *out);
void     gui_widget_test_free_foreign(gui_platform_t *platform);
typedef void (*gui_widget_test_delete_cb_t)(gui_platform_t *platform, uint64_t widget_id);
void     gui_widget_test_set_delete_cb(gui_widget_test_delete_cb_t cb);
#endif

#ifdef __cplusplus
}
#endif

#endif /* _GUI_WIDGET_PRIVATE_H */
