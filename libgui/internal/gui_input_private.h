#ifndef _GUI_INPUT_PRIVATE_H
#define _GUI_INPUT_PRIVATE_H

/*
 * gui_input_private.h — 原生输入对象、命中分发与焦点引擎内部头（GUI-4）
 *
 * 本头文件不进入 sysroot，只在 libgui 内部与宿主测试之间共享。
 * 已彻底解除 LVGL 依赖并移除已退役的 GUI_FOCUS_MODE_RAW_DIAGNOSTIC。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui/gui_input_ps2.h>

#define GUI_PS2_KEY_BACKSPACE  0x00Eu
#define GUI_PS2_KEY_TAB        0x00Fu
#define GUI_PS2_KEY_ENTER      0x01Cu
#define GUI_PS2_KEY_SPACE      0x039u
#define GUI_PS2_KEY_HOME       (GUI_PS2_KEY_E0 | 0x47u)
#define GUI_PS2_KEY_UP         (GUI_PS2_KEY_E0 | 0x48u)
#define GUI_PS2_KEY_LEFT       (GUI_PS2_KEY_E0 | 0x4Bu)
#define GUI_PS2_KEY_RIGHT      (GUI_PS2_KEY_E0 | 0x4Du)
#define GUI_PS2_KEY_END        (GUI_PS2_KEY_E0 | 0x4Fu)
#define GUI_PS2_KEY_DOWN       (GUI_PS2_KEY_E0 | 0x50u)
#define GUI_PS2_KEY_DELETE     (GUI_PS2_KEY_E0 | 0x53u)
#define GUI_MOD_SHIFT          (GUI_MOD_LSHIFT | GUI_MOD_RSHIFT)

#include <gfx.h>
#include <uapi/mouse.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── 固定容量 ─────────────────────────────────────────────────────── */

#define GUI_INPUT_FIFO_CAPACITY        512
#define GUI_INPUT_DELIVERY_BUDGET      256
#define GUI_INPUT_KEYBOARD_READ_BUDGET 256
#define GUI_INPUT_MOUSE_READ_BUDGET    64

/* ── 软件重复策略 ─────────────────────────────────────────────────── */

#define GUI_INPUT_REPEAT_FIRST_MS      400u
#define GUI_INPUT_REPEAT_INTERVAL_MS   40u

/* ── 焦点组（实现见 input_focus.c） ──────────────────────────────── */

#define GUI_INPUT_FOCUS_CAPACITY       128

typedef enum {
    GUI_FOCUS_MODE_UNSET = 0,
    GUI_FOCUS_MODE_NATIVE
} gui_input_focus_mode_t;

typedef struct {
    uint64_t widget_id; /* 原生控件身份 */
    uint8_t  policy;    /* gui_focus_policy_t */
} gui_input_focus_entry_t;

/* ── 光标与滚轮 ───────────────────────────────────────────────────── */

#define GUI_INPUT_CURSOR_WIDTH         16
#define GUI_INPUT_CURSOR_HEIGHT        24
#define GUI_INPUT_CURSOR_FILL_COLOR     0x001A1C1Eu
#define GUI_INPUT_CURSOR_OUTLINE_COLOR  0x00FDFCFFu

#define GUI_INPUT_WHEEL_STEP_PX        32

#define GUI_INPUT_LEASE_MOD_CAPS       0x1u

typedef enum {
    GUI_INPUT_ITEM_KEY = 0,
    GUI_INPUT_ITEM_POINTER = 1
} gui_input_item_kind_t;

typedef struct {
    uint8_t  kind;
    uint8_t  action;
    uint16_t physical_key;
    uint16_t modifiers;
    uint32_t codepoint;
    uint64_t time_ms;

    mouse_event_t raw;
    uint8_t       changed_buttons;
    bool          is_abs;
    int32_t       abs_x;
    int32_t       abs_y;
    uint8_t       abs_buttons;
    int8_t        abs_wheel;
    uint8_t       abs_kind;
    bool key_prepared;
    bool key_consumed;
} gui_input_item_t;

/**
 * @brief 原生输入分发层状态（由 input_dispatch.c 独占维护）
 */
typedef struct {
    uint16_t active_physical;    /* 当前按住键的物理扫描码（0 = 无） */
    uint64_t pressed_widget_id;  /* 键盘或指针按下的目标控件身份（0 = 无） */
    uint64_t hovered_widget_id;  /* 当前指针悬停控件身份（0 = 无） */
    bool     key_pressed;        /* 键盘激活（Enter/Space）按住状态 */
    bool     slider_dragging;    /* 指针正在拖拽 SLIDER */

    int32_t  cursor_x;
    int32_t  cursor_y;
    bool     pointer_pressed;    /* 鼠标左键按住状态 */
    bool     cursor_shown;       /* 是否有鼠标源并显示光标 */

    uint32_t width;
    uint32_t height;
} gui_input_dispatch_t;

typedef struct {
    gui_input_focus_entry_t entries[GUI_INPUT_FOCUS_CAPACITY];
    unsigned count;

    uint64_t focus_id;          /* 当前焦点控件身份（0 = NONE） */
    bool     ever_selected;
    bool     explicit_clear;
    bool     repair_pending;
    bool     repair_bounded;
    unsigned repair_index;

    uint8_t  mode;              /* gui_input_focus_mode_t */
    uint8_t  initial;           /* gui_focus_initial_t */

    unsigned delete_depth;
} gui_input_focus_t;

struct gui_input {
    gui_platform_t *platform;
    gui_input_mode_t mode;
    bool require_mouse;

    int keyboard_fd;
    int mouse_fd;

    gfx_handle_t *gfx;
    bool bound;
    bool acquired_here;

    gui_ps2_state_t ps2;

    gui_input_item_t items[GUI_INPUT_FIFO_CAPACITY];
    unsigned head;
    unsigned count;

    uint16_t delivered_modifiers;
    uint8_t  pointer_buttons;
    uint64_t delivered_events;

    uint64_t repeat_deadline_ms;
    uint16_t repeat_physical;
    uint32_t repeat_char;
    bool     repeat_armed;

    gui_input_focus_t focus;
    gui_input_dispatch_t dispatch;

    gui_key_handler_t key_handler;
    void *key_userdata;
    gui_pointer_handler_t pointer_handler;
    void *pointer_userdata;

    int latched_errno;
    gui_status_t latched_status;
    bool stopped;
};

/* ── input.c ↔ input_dispatch.c 内部 hook ────────────────────────── */

int  gui_input_dispatch_create(gui_input_t *input);
void gui_input_dispatch_destroy(gui_input_t *input);
void gui_input_dispatch_cancel(gui_input_t *input);
bool gui_input_dispatch_cancel_key(gui_input_t *input);
void gui_input_dispatch_key_down(gui_input_t *input, const gui_key_event_t *event);
void gui_input_dispatch_repeat_after_down(gui_input_t *input, const gui_key_event_t *event,
                                          bool reached_widget, uint64_t now_ms);
bool gui_input_dispatch_repeatable(gui_input_t *input, const gui_key_event_t *event);
int  gui_input_dispatch_deliver(gui_input_t *input, const gui_key_event_t *event);
int  gui_input_dispatch_pointer(gui_input_t *input, const mouse_event_t *event);
int  gui_input_dispatch_pointer_abs(gui_input_t *input, int32_t x, int32_t y,
                                    uint8_t buttons, int8_t wheel, uint8_t kind);
void gui_input_on_resize(gui_input_t *input, uint32_t width, uint32_t height);
void gui_input_dispatch_force_release(gui_input_t *input, uint16_t physical_key);
bool gui_input_dispatch_pump(gui_input_t *input);
void gui_input_dispatch_on_widget_deleted(gui_input_t *input, uint64_t widget_id);

/* ── 唯一焦点引擎（input_focus.c 实现） ──────────────────────────── */

int      gui_input_focus_create(gui_input_t *input);
void     gui_input_focus_destroy(gui_input_t *input);
uint8_t  gui_input_focus_mode(gui_input_t *input);
int      gui_input_focus_register_native(gui_input_t *input, uint64_t native_id,
                                         gui_focus_policy_t policy);
int      gui_input_focus_unregister_native(gui_input_t *input, uint64_t native_id);
int      gui_input_focus_set_native(gui_input_t *input, uint64_t native_id);
uint64_t gui_input_focus_current_native_id(gui_input_t *input);
void     gui_input_focus_set_initial(gui_input_t *input, gui_focus_initial_t initial);
bool     gui_input_focus_navigate(gui_input_t *input, bool forward);
bool     gui_input_focus_is_text_input(gui_input_t *input);
bool     gui_input_focus_refresh(gui_input_t *input);
void     gui_input_focus_on_click(gui_input_t *input, uint64_t widget_id);
void     gui_input_focus_on_widget_deleted(gui_input_t *input, uint64_t widget_id);
void     gui_input_focus_delete_batch_begin(gui_input_t *input);
void     gui_input_focus_delete_batch_end(gui_input_t *input);

/* ── input.c ↔ platform.c hook ───────────────────────────────────── */

gui_status_t gui_input_advance(gui_input_t *input, uint64_t now_ms, uint32_t *delay_ms);
void gui_input_stop(gui_input_t *input, int reason);
void gui_input_wm_enqueue_key(gui_input_t *input, uint16_t physical_key,
                              uint16_t modifiers, uint32_t codepoint,
                              uint32_t action);
void gui_input_wm_enqueue_pointer(gui_input_t *input, int32_t x, int32_t y,
                                  uint32_t kind, uint8_t buttons,
                                  uint8_t changed_buttons, int8_t wheel);
void gui_input_wm_on_focus(gui_input_t *input, bool focused);

#ifdef OS01_HOST_TEST
int gui_input_test_feed_keybytes(gui_input_t *input, const uint8_t *bytes, size_t len);
int gui_input_test_feed_mouse(gui_input_t *input, const mouse_event_t *events, size_t count);
#endif

#ifdef __cplusplus
}
#endif

#endif /* _GUI_INPUT_PRIVATE_H */
