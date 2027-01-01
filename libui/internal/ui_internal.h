/* libui/internal/ui_internal.h — Private internal structures for libui core.
 *
 * Never installed into sysroot. Pure C11, zero floating-point.
 */
#ifndef _LIBUI_INTERNAL_H
#define _LIBUI_INTERNAL_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <ui/canvas.h>
#include <ui/layout.h>
#include <ui/state.h>
#include <ui/theme.h>
#include <ui/ui.h>

#define UI_MAX_ID_DEPTH    32u
#define UI_MAX_BOX_DEPTH   64u
#define UI_MAX_CLIP_DEPTH  64u

/* ── Saturating Pure-Integer Helpers ─────────────────────────────── */

static inline int32_t ui_clamp_i32_from_i64(int64_t v)
{
    if (v > (int64_t)INT32_MAX) return INT32_MAX;
    if (v < (int64_t)INT32_MIN) return INT32_MIN;
    return (int32_t)v;
}

static inline int32_t ui_sat_nonneg_i32(int64_t v)
{
    if (v <= 0) return 0;
    if (v > (int64_t)INT32_MAX) return INT32_MAX;
    return (int32_t)v;
}

static inline int32_t ui_sat_add_i32(int32_t a, int32_t b)
{
    return ui_clamp_i32_from_i64((int64_t)a + (int64_t)b);
}

static inline int32_t ui_sat_mul_i32(int32_t a, int32_t b)
{
    return ui_clamp_i32_from_i64((int64_t)a * (int64_t)b);
}

static inline int32_t ui_max_i32(int32_t a, int32_t b)
{
    return (a > b) ? a : b;
}

static inline int32_t ui_min_i32(int32_t a, int32_t b)
{
    return (a < b) ? a : b;
}

static inline bool ui_rect_is_empty(ui_rect_t r)
{
    return r.w <= 0 || r.h <= 0;
}

static inline bool ui_rect_eq(ui_rect_t a, ui_rect_t b)
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

static inline ui_rect_t ui_rect_intersect(ui_rect_t a, ui_rect_t b)
{
    if (ui_rect_is_empty(a) || ui_rect_is_empty(b)) {
        return (ui_rect_t){ 0, 0, 0, 0 };
    }
    int64_t x0 = ui_max_i32(a.x, b.x);
    int64_t y0 = ui_max_i32(a.y, b.y);
    int64_t x1 = (int64_t)a.x + (int64_t)a.w;
    int64_t bx1 = (int64_t)b.x + (int64_t)b.w;
    if (bx1 < x1) x1 = bx1;
    int64_t y1 = (int64_t)a.y + (int64_t)a.h;
    int64_t by1 = (int64_t)b.y + (int64_t)b.h;
    if (by1 < y1) y1 = by1;
    if (x1 <= x0 || y1 <= y0) {
        return (ui_rect_t){ 0, 0, 0, 0 };
    }
    return (ui_rect_t){
        ui_clamp_i32_from_i64(x0),
        ui_clamp_i32_from_i64(y0),
        ui_sat_nonneg_i32(x1 - x0),
        ui_sat_nonneg_i32(y1 - y0)
    };
}

static inline ui_rect_t ui_rect_union(ui_rect_t a, ui_rect_t b)
{
    if (ui_rect_is_empty(a)) return b;
    if (ui_rect_is_empty(b)) return a;
    int64_t x0 = ui_min_i32(a.x, b.x);
    int64_t y0 = ui_min_i32(a.y, b.y);
    int64_t ax1 = (int64_t)a.x + (int64_t)a.w;
    int64_t bx1 = (int64_t)b.x + (int64_t)b.w;
    int64_t x1 = (ax1 > bx1) ? ax1 : bx1;
    int64_t ay1 = (int64_t)a.y + (int64_t)a.h;
    int64_t by1 = (int64_t)b.y + (int64_t)b.h;
    int64_t y1 = (ay1 > by1) ? ay1 : by1;
    return (ui_rect_t){
        ui_clamp_i32_from_i64(x0),
        ui_clamp_i32_from_i64(y0),
        ui_sat_nonneg_i32(x1 - x0),
        ui_sat_nonneg_i32(y1 - y0)
    };
}

static inline bool ui_rect_contains(ui_rect_t r, int32_t px, int32_t py)
{
    if (ui_rect_is_empty(r)) return false;
    return px >= r.x && py >= r.y &&
           (int64_t)px < (int64_t)r.x + (int64_t)r.w &&
           (int64_t)py < (int64_t)r.y + (int64_t)r.h;
}

/* ── Frame-Scoped Arena Allocator ────────────────────────────────── */

typedef struct ui_arena {
    uint8_t *base;
    size_t   cap;
    size_t   used;
    size_t   peak;
    bool     oom;
} ui_arena_t;

bool  ui_arena_init(ui_arena_t *a, size_t cap_bytes);
void  ui_arena_destroy(ui_arena_t *a);
void  ui_arena_reset(ui_arena_t *a);
void *ui_arena_alloc(ui_arena_t *a, size_t size, size_t align);
void *ui_arena_alloc_zero(ui_arena_t *a, size_t size, size_t align);
char *ui_arena_strndup(ui_arena_t *a, const char *s, size_t len);

/* ── Layout Tree Node ────────────────────────────────────────────── */

typedef enum ui_node_kind {
    UI_NODE_BOX    = 0,
    UI_NODE_RECT   = 1,
    UI_NODE_TEXT   = 2,
    UI_NODE_ICON   = 3,
    UI_NODE_CANVAS = 4,
    UI_NODE_SPACER = 5
} ui_node_kind_t;

typedef struct ui_wrap_line {
    uint32_t first_idx;
    uint32_t count;
    int32_t  line_h;
} ui_wrap_line_t;

typedef struct ui_text_line {
    const char *text; /* Always NUL-terminated copy in frame Arena */
    uint32_t    len;
    int32_t     width_px;
} ui_text_line_t;

typedef struct ui_node ui_node_t;
struct ui_node {
    ui_node_kind_t  kind;
    ui_id_t         id;
    ui_style_t      style;

    ui_node_t      *parent;
    ui_node_t      *first_child;
    ui_node_t      *last_child;
    ui_node_t      *next_sibling;
    uint32_t        child_count;

    /* Text payload */
    ui_text_style_t text_style;
    const char     *text_utf8;
    ui_text_line_t *text_lines;
    uint32_t        text_line_count;
    int32_t         text_line_h_px;
    int32_t         text_size_px;

    /* Icon payload */
    gfx_icon_id_t   icon_id;
    int32_t         icon_size_dp;
    uint32_t        icon_tint_argb;

    /* Custom canvas payload */
    ui_canvas_draw_fn canvas_draw_cb;
    void             *canvas_user_data;
    uint64_t          canvas_version;

    /* Interaction snapshot captured at build time */
    ui_interact_t   interact;

    /* Resolved physical-pixel metrics */
    int32_t         pad_l;
    int32_t         pad_r;
    int32_t         pad_t;
    int32_t         pad_b;
    int32_t         gap_px;
    int32_t         cross_gap_px;
    int32_t         min_w_px;
    int32_t         max_w_px;
    int32_t         min_h_px;
    int32_t         max_h_px;
    int32_t         radius_px;
    int32_t         border_w_px;

    /* 3-pass Flexbox layout results */
    int32_t         fit_w;
    int32_t         fit_h;
    ui_rect_t       rect;
    ui_rect_t       clip_rect;
    int32_t         content_w;
    int32_t         content_h;
    int32_t         inner_w;
    int32_t         inner_h;
    int32_t         scroll_x;
    int32_t         scroll_y;

    /* Pass 2 -> Pass 3 wrap lines (stored in Arena) */
    ui_wrap_line_t *wrap_lines;
    uint32_t        wrap_line_count;

    bool            is_overlay;
    int32_t         overlay_x_px;
    int32_t         overlay_y_px;

    uint32_t        paint_order;
    uint32_t        focus_order;
};

/* ── Persistent Interaction State Pool ───────────────────────────── */

typedef enum ui_slot_state {
    UI_SLOT_EMPTY     = 0,
    UI_SLOT_OCCUPIED  = 1,
    UI_SLOT_TOMBSTONE = 2
} ui_slot_state_t;

typedef struct ui_state_entry {
    ui_slot_state_t slot_state;
    ui_id_t         id;
    uint64_t        last_seen_frame;
    ui_rect_t       last_rect;
    ui_rect_t       last_hit_rect;
    int32_t         inner_w;
    int32_t         inner_h;
    int32_t         scroll_x;
    int32_t         scroll_y;
    int32_t         content_w;
    int32_t         content_h;
    uint32_t        flags;
    uint32_t        paint_order;
    uint32_t        focus_order;
    uint64_t        custom_u64;
} ui_state_entry_t;

typedef struct ui_state_pool {
    ui_state_entry_t *entries;
    ui_state_entry_t *scratch; /* Pre-allocated for zero-malloc in-place rehash */
    uint32_t          cap;     /* Always a power of 2 */
    uint32_t          mask;
    uint32_t          occupied;
    uint32_t          tombstones;
    uint32_t          rehash_count;
} ui_state_pool_t;

bool              ui_state_pool_init(ui_state_pool_t *p, uint32_t requested_cap);
void              ui_state_pool_destroy(ui_state_pool_t *p);
ui_state_entry_t *ui_state_pool_find(const ui_state_pool_t *p, ui_id_t id);
ui_state_entry_t *ui_state_pool_upsert(ui_state_pool_t *p, ui_id_t id);
void              ui_state_pool_gc(ui_ctx_t *ctx);
void              ui_state_pool_rehash_inplace(ui_state_pool_t *p);

void              ui_state_handle_input(ui_ctx_t *ctx, const ui_input_event_t *ev);
void              ui_state_sync_tree(ui_ctx_t *ctx, ui_node_t *root);
ui_interact_t     ui_state_query_id(const ui_ctx_t *ctx, ui_id_t id);
ui_id_t           ui_state_current_id(const ui_ctx_t *ctx, const char *id_str);

/* ── Command List & Dirty-Rect Diff ──────────────────────────────── */

typedef enum ui_cmd_kind {
    UI_CMD_CLIP_PUSH     = 0,
    UI_CMD_CLIP_POP      = 1,
    UI_CMD_SHADOW        = 2,
    UI_CMD_FILL_RECT     = 3,
    UI_CMD_FILL_RRECT    = 4,
    UI_CMD_STROKE_RRECT  = 5,
    UI_CMD_STATE_LAYER   = 6,
    UI_CMD_TEXT          = 7,
    UI_CMD_ICON          = 8,
    UI_CMD_CUSTOM_CANVAS = 9
} ui_cmd_kind_t;

typedef struct ui_cmd {
    ui_cmd_kind_t     kind;
    ui_rect_t         bounds;       /* Diff & culling bounding box (includes shadow spread) */
    ui_rect_t         rect;         /* Primitive geometry */
    ui_rect_t         clip_rect;    /* Effective clip rect for hash / CLIP_PUSH */
    int32_t           radius_px;
    uint32_t          color_argb;
    int32_t           border_w_px;
    uint8_t           elevation;
    bool              dark_shadow;
    uint8_t           state_alpha;
    const char       *text;
    gfx_font_family_t font_family;
    int32_t           font_size_px;
    gfx_icon_id_t     icon_id;
    int32_t           icon_size_px;
    ui_canvas_draw_fn canvas_draw_cb;
    void             *canvas_user_data;
    uint64_t          canvas_version;
    ui_interact_t     interact;
    uint64_t          hash;
    bool              dynamic_dirty;
} ui_cmd_t;

typedef struct ui_cmd_snap {
    uint64_t  hash;
    ui_rect_t bounds;
} ui_cmd_snap_t;

/* ── Top-Level UI Context ────────────────────────────────────────── */

struct ui_ctx {
    /* Viewport & Theme */
    int32_t             viewport_w;
    int32_t             viewport_h;
    uint32_t            scale_pct;
    ui_seed_t           theme_seed;
    bool                theme_dark;
    const ui_color_scheme_t *theme;

    /* Optional text measurement hook */
    ui_text_measure_fn  text_measure;
    void               *text_measure_user;

    /* Frame Arena */
    ui_arena_t          arena;
    uint64_t            frame_index;
    bool                in_frame;
    bool                stack_unbalanced;

    /* Tree building state (frame-scoped) */
    ui_node_t          *root;
    ui_node_t          *box_stack[UI_MAX_BOX_DEPTH];
    uint32_t            box_depth;
    uint64_t            id_stack[UI_MAX_ID_DEPTH];
    uint32_t            id_depth;
    uint32_t            node_count;

    /* Persistent interaction state */
    ui_state_pool_t     state_pool;
    int32_t             pointer_x;
    int32_t             pointer_y;
    uint32_t            pointer_buttons;
    ui_id_t             hovered_id;
    ui_id_t             active_id;
    ui_id_t             focused_id;
    ui_id_t             clicked_id;
    ui_id_t             pending_clicked_id; /* Consumed during next frame, cleared in ui_end_frame */
    bool                pending_pointer_pressed;
    bool                frame_pointer_pressed;
    ui_key_event_t      pending_keys[UI_MAX_FRAME_KEYS];
    uint32_t            pending_key_count;
    ui_key_event_t      frame_keys[UI_MAX_FRAME_KEYS];
    uint32_t            frame_key_count;
    char                pending_clip_buf[UI_CLIPBOARD_MAX_BYTES + 1u];
    size_t              pending_clip_len;
    bool                pending_clip_ready;
    char                frame_clip_buf[UI_CLIPBOARD_MAX_BYTES + 1u];
    size_t              frame_clip_len;
    bool                frame_clip_ready;
    ui_clipboard_hooks_t clip_hooks;
    uint32_t            modal_min_paint_order;
    uint32_t            modal_min_focus_order;
    bool                has_pointer;
    ui_cursor_shape_t   cursor_shape;
    ui_cursor_shape_t   cursor_override;
    bool                cursor_override_set;

    /* Command List (frame-scoped in Arena) */
    ui_cmd_t           *cmds;
    uint32_t            cmd_count;
    uint32_t            cmd_cap;

    /* Previous frame snapshot for Diff (persistent heap allocation) */
    ui_cmd_snap_t      *prev_snaps;
    uint32_t            prev_snap_count;
    uint32_t            max_cmd_snaps;
    bool                force_full_repaint;

    /* Dirty rects computed at end of frame */
    ui_rect_t           dirty_rects[UI_MAX_DIRTY_RECTS];
    uint32_t            dirty_count;
};

/* ── Cross-Module Internal Entry Points ──────────────────────────── */

void ui_layout_run(ui_ctx_t *ctx);
void ui_render_build_cmds_and_diff(ui_ctx_t *ctx);
ui_cursor_shape_t ui_state_compute_cursor(const ui_ctx_t *ctx);

#endif /* _LIBUI_INTERNAL_H */
