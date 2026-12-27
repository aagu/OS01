/*
 * gui_native_fixture.c — 宿主私有的原生控件 fixture（GUI-4 原生版）
 *
 * fixture 只做三件事：建平台、（可选）建合成输入、把宿主注入桥接起来。
 * 它**不**模拟任何被测行为：平台、输入、解码器与原生控件树都是真的。
 */

#include "gui_native_fixture.h"

#include "gui_test_runtime.h"
#include <gui/gui_theme.h>
#include <gui_font_private.h>
#include <gui_input_private.h>
#include <gui_platform_private.h>
#include <gui_pool_private.h>
#include <gui_widget_private.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* 宿主视图与 libgui 内部常量必须一一对应：漂了就说明 fixture 说谎了。 */
_Static_assert(GUI_NATIVE_FLAG_VISIBLE == GUI_WIDGET_FLAG_VISIBLE, "visible flag drift");
_Static_assert(GUI_NATIVE_FLAG_ENABLED == GUI_WIDGET_FLAG_ENABLED, "enabled flag drift");
_Static_assert(GUI_NATIVE_FLAG_CLICKABLE == GUI_WIDGET_FLAG_CLICKABLE, "clickable flag drift");
_Static_assert(GUI_NATIVE_SLOT_FREE == GUI_WIDGET_SLOT_FREE, "slot state drift");
_Static_assert(GUI_NATIVE_SLOT_RESERVED == GUI_WIDGET_SLOT_RESERVED, "slot state drift");
_Static_assert(GUI_NATIVE_SLOT_LIVE == GUI_WIDGET_SLOT_LIVE, "slot state drift");
_Static_assert(GUI_NATIVE_SLOT_DESTROYING == GUI_WIDGET_SLOT_DESTROYING, "slot state drift");
_Static_assert(GUI_NATIVE_CAPACITY == GUI_WIDGET_REGISTRY_CAPACITY, "capacity drift");

int gui_native_fixture_create(gui_native_fixture_t *fx, bool with_input)
{
    if (!fx) {
        errno = EINVAL;
        return -1;
    }
    memset(fx, 0, sizeof(*fx));
    fx->root = GUI_WIDGET_NONE;

    /* 先复位宿主 mock：假时钟、计数与故障注入都回到基线。 */
    gui_test_reset();
    gui_widget_test_set_delete_cb(NULL);

    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = GUI_MODE_OFFSCREEN;
    cfg.width = 640;
    cfg.height = 480;
    cfg.buffer_lines = 40;

    gui_platform_t *platform = gui_platform_create(&cfg);
    if (!platform) {
        return -1; /* errno 已由平台设置 */
    }
    fx->platform = platform;

    if (with_input) {
        gui_input_config_t icfg;
        memset(&icfg, 0, sizeof(icfg));
        icfg.mode = GUI_INPUT_SYNTHETIC;
        icfg.require_mouse = false;

        gui_input_t *input = gui_input_create(platform, &icfg);
        if (!input) {
            int saved = errno;
            gui_platform_destroy(platform);
            fx->platform = NULL;
            errno = saved;
            return -1;
        }
        fx->input = input;
    }

    return 0;
}

void gui_native_fixture_destroy(gui_native_fixture_t *fx)
{
    if (!fx) {
        return;
    }
    gui_widget_test_set_delete_cb(NULL);
    if (fx->input) {
        gui_input_destroy(fx->input);
        fx->input = NULL;
    }
    if (fx->platform) {
        gui_platform_destroy(fx->platform);
        fx->platform = NULL;
    }
    fx->root = GUI_WIDGET_NONE;
    fx->delay = 0;
}

int gui_native_fixture_step(gui_native_fixture_t *fx, uint64_t advance_ms)
{
    if (!fx || !fx->platform) {
        errno = EINVAL;
        return -1;
    }

    gui_test_advance_now(advance_ms);

    uint32_t delay = 0;
    gui_status_t status = gui_platform_step(fx->platform, &delay);
    if (status != GUI_STATUS_OK) {
        errno = EIO;
        return -1;
    }
    fx->delay = delay;
    return 0;
}

int gui_native_fixture_keys(gui_native_fixture_t *fx, const uint8_t *bytes, size_t len)
{
    if (!fx || !fx->input) {
        errno = EINVAL;
        return -1;
    }
    return gui_input_test_feed_keybytes(fx->input, bytes, len);
}

int gui_native_fixture_mouse(gui_native_fixture_t *fx, const mouse_event_t *events, size_t count)
{
    if (!fx || !fx->input) {
        errno = EINVAL;
        return -1;
    }
    return gui_input_test_feed_mouse(fx->input, events, count);
}

/* ── 宿主私有表查询 ───────────────────────────────────────────────── */

int gui_native_fixture_query_slot(gui_platform_t *platform, gui_widget_t widget,
                                  gui_native_slot_info_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    memset(out, 0, sizeof(*out));

    gui_widget_slot_t slot;
    if (gui_widget_test_query_slot(platform, widget, &slot) != 0) {
        return -1;
    }
    if (slot.id == 0 && slot.state == GUI_WIDGET_SLOT_FREE) {
        return 0; /* 身份不存在 */
    }

    out->state = (int)slot.state;
    out->index = slot.index;
    out->id = slot.id;
    out->parent_id = slot.parent_id;
    out->kind = (int)slot.kind;
    out->has_handler = slot.handler != NULL;
    out->has_userdata = slot.userdata != NULL;
    out->has_text = slot.text != NULL;
    out->flags = slot.flags;
    out->geom_x = slot.geom_x;
    out->geom_y = slot.geom_y;
    out->geom_width = slot.geom_width;
    out->geom_height = slot.geom_height;
    return 0;
}

int gui_native_fixture_query_registry(gui_platform_t *platform, gui_native_registry_info_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    memset(out, 0, sizeof(*out));

    uint32_t count = 0;
    uint32_t peak = 0;
    if (gui_widget_test_get_counters(platform, &count, &peak) != 0) {
        return -1;
    }
    out->count = count;
    out->peak = peak;
    out->capacity = GUI_WIDGET_REGISTRY_CAPACITY;
    return 0;
}

int gui_native_fixture_plant_slot(gui_platform_t *platform, gui_widget_t widget,
                                  uint32_t stale_flags, const char *stale_text)
{
    return gui_widget_test_plant_slot(platform, widget, stale_flags, stale_text);
}

void gui_native_fixture_set_identity_last_id(uint64_t last_id)
{
    gui_widget_test_set_last_id(last_id);
}

uint64_t gui_native_fixture_get_identity_last_id(void)
{
    return gui_widget_test_get_last_id();
}

int gui_native_fixture_pool_free(gui_platform_t *platform, size_t *out_free_bytes)
{
    if (!platform || !platform->pool || !out_free_bytes) {
        errno = EINVAL;
        return -1;
    }
    gui_pool_stats_t stats;
    gui_pool_get_stats(platform->pool, &stats);
    *out_free_bytes = stats.free_bytes;
    return 0;
}

int gui_native_fixture_backend_delete(gui_platform_t *platform, gui_widget_t widget)
{
    return gui_widget_test_backend_delete(platform, widget);
}

int gui_native_fixture_set_focus_visual(gui_native_fixture_t *fx, gui_widget_t widget, bool focused)
{
    if (!fx || !fx->platform) {
        errno = EINVAL;
        return -1;
    }

    gui_widget_slot_t *slot = gui_widget_slot_find(fx->platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }

    if (focused) {
        slot->state_flags |= GUI_WIDGET_STATE_FOCUSED;
    } else {
        slot->state_flags &= ~GUI_WIDGET_STATE_FOCUSED;
    }
    fx->platform->render_full_dirty = true;
    return 0;
}

int gui_native_fixture_set_focus_key_visual(gui_native_fixture_t *fx, gui_widget_t widget,
                                            bool focused)
{
    return gui_native_fixture_set_focus_visual(fx, widget, focused);
}

int gui_native_fixture_query_focus_receiver(gui_native_fixture_t *fx, gui_widget_t *out)
{
    if (!fx || !out) {
        errno = EINVAL;
        return -1;
    }
    out->id = 0;

    if (!fx->input || !fx->platform || !fx->platform->registry) {
        return 0;
    }

    out->id = fx->input->focus.focus_id;
    return 0;
}

int gui_native_fixture_query_has_focus_receiver(gui_native_fixture_t *fx)
{
    if (!fx || !fx->input) {
        errno = EINVAL;
        return -1;
    }
    return fx->input->focus.focus_id != 0 ? 1 : 0;
}

int gui_native_fixture_create_foreign_widget(gui_platform_t *platform, bool own_registry,
                                            gui_widget_t *out)
{
    return gui_widget_test_create_foreign(platform, own_registry ? 1 : 0, out);
}

void gui_native_fixture_free_foreign_widget(gui_platform_t *platform)
{
    gui_widget_test_free_foreign(platform);
}

int gui_native_fixture_query_click_focusable(gui_platform_t *platform, gui_widget_t widget,
                                             bool *out_click_focusable)
{
    if (!platform || !out_click_focusable) {
        errno = EINVAL;
        return -1;
    }
    *out_click_focusable = false;

    gui_widget_slot_t *slot = gui_widget_slot_find(platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    *out_click_focusable = slot->click_focusable;
    return 0;
}

/* ── 焦点登记表的宿主私有观察 ─────────────────────────────────────── */

int gui_native_fixture_query_focus_order(gui_native_fixture_t *fx, gui_widget_t *out,
                                         int out_capacity)
{
    unsigned i;
    int count = 0;

    if (!fx || !fx->input || !out || out_capacity < 0) {
        errno = EINVAL;
        return -1;
    }

    for (i = 0; i < fx->input->focus.count; i++) {
        const gui_input_focus_entry_t *entry = &fx->input->focus.entries[i];

        if (count >= out_capacity) {
            break;
        }
        out[count].id = entry->widget_id;
        count++;
    }
    return count;
}

int gui_native_fixture_query_focus_history(gui_native_fixture_t *fx, bool *out_ever_selected,
                                           bool *out_explicit_clear)
{
    if (!fx || !fx->input) {
        errno = EINVAL;
        return -1;
    }
    if (out_ever_selected) {
        *out_ever_selected = fx->input->focus.ever_selected;
    }
    if (out_explicit_clear) {
        *out_explicit_clear = fx->input->focus.explicit_clear;
    }
    return 0;
}

int gui_native_fixture_query_focus_rebuild_count(gui_native_fixture_t *fx, uint32_t *out)
{
    if (!fx || !out) {
        errno = EINVAL;
        return -1;
    }
    *out = g_gui_test_focus_rebuild_count;
    return 0;
}

int gui_native_fixture_query_focus_repair_state(gui_native_fixture_t *fx, bool *out_pending,
                                                bool *out_bounded, unsigned *out_index)
{
    if (!fx || !fx->input) {
        errno = EINVAL;
        return -1;
    }
    if (out_pending) {
        *out_pending = fx->input->focus.repair_pending;
    }
    if (out_bounded) {
        *out_bounded = fx->input->focus.repair_bounded;
    }
    if (out_index) {
        *out_index = fx->input->focus.repair_index;
    }
    return 0;
}

int gui_native_fixture_query_focus_radius(gui_native_fixture_t *fx, gui_widget_t widget,
                                          int32_t *out)
{
    if (!fx || !fx->platform || !out) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = gui_widget_slot_find(fx->platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (!slot->appearance.rounded) {
        *out = 0;
    } else {
        int px = gui_theme_radius(slot->appearance.radius);
        *out = (px > 0) ? (int32_t)px : 0;
    }
    return 0;
}

/* ── 诊断(raw)登记入口已随 GUI-4 退役 ──────────────────────────────── */

int gui_native_fixture_raw_is_focused(gui_native_fixture_t *fx, unsigned index)
{
    (void)fx;
    (void)index;
    errno = ENOTSUP;
    return -1;
}

int gui_native_fixture_raw_focus_add_button(gui_native_fixture_t *fx)
{
    (void)fx;
    errno = ENOTSUP;
    return -1;
}

int gui_native_fixture_raw_focus_add_textarea(gui_native_fixture_t *fx)
{
    (void)fx;
    errno = ENOTSUP;
    return -1;
}

const char *gui_native_fixture_raw_textarea_text(gui_native_fixture_t *fx, unsigned index)
{
    (void)fx;
    (void)index;
    return NULL;
}

int gui_native_fixture_raw_click(gui_native_fixture_t *fx, unsigned index)
{
    (void)fx;
    (void)index;
    errno = ENOTSUP;
    return -1;
}

int gui_native_fixture_raw_delete_focused(gui_native_fixture_t *fx)
{
    (void)fx;
    errno = ENOTSUP;
    return -1;
}

int gui_native_fixture_pool_bytes(gui_native_fixture_t *fx, uint64_t *out_total,
                                  uint64_t *out_free, uint64_t *out_max_used)
{
    if (!fx || !fx->platform || !fx->platform->pool) {
        errno = EINVAL;
        return -1;
    }

    gui_pool_stats_t stats;
    gui_pool_get_stats(fx->platform->pool, &stats);
    if (out_total) {
        *out_total = (uint64_t)stats.total;
    }
    if (out_free) {
        *out_free = (uint64_t)stats.free_bytes;
    }
    if (out_max_used) {
        *out_max_used = (uint64_t)stats.max_used;
    }
    return 0;
}

/* ── 删除期间的创建探针 ────────────────────────────────────────────── */

static gui_platform_t *g_delete_probe_platform;
static gui_widget_t g_delete_probe_parent;
static uint64_t g_delete_probe_victim_id;
static gui_widget_t *g_delete_probe_out;
static bool g_delete_probe_armed;

static void gui_native_delete_probe_cb(gui_platform_t *platform, uint64_t widget_id)
{
    if (!g_delete_probe_armed) {
        return;
    }
    if (platform != g_delete_probe_platform || widget_id != g_delete_probe_victim_id) {
        return;
    }
    g_delete_probe_armed = false;

    gui_widget_t created;
    created.id = 0;
    if (gui_widget_create(g_delete_probe_platform, g_delete_probe_parent, GUI_WIDGET_CONTAINER,
                          &created) == 0 && g_delete_probe_out) {
        *g_delete_probe_out = created;
    }
}

int gui_native_fixture_create_during_delete(gui_platform_t *platform, gui_widget_t victim,
                                            gui_widget_t parent, gui_widget_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    out->id = 0;

    gui_widget_slot_t *slot = gui_widget_slot_find(platform, victim.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }

    g_delete_probe_platform = platform;
    g_delete_probe_parent = parent;
    g_delete_probe_victim_id = victim.id;
    g_delete_probe_out = out;
    g_delete_probe_armed = true;
    gui_widget_test_set_delete_cb(gui_native_delete_probe_cb);
    return 0;
}

int gui_native_fixture_query_backend(gui_platform_t *platform, gui_widget_t widget,
                                     gui_native_backend_info_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    memset(out, 0, sizeof(*out));

    gui_widget_slot_t *slot = gui_widget_slot_find(platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }

    out->clickable = (slot->flags & GUI_WIDGET_FLAG_CLICKABLE) != 0;
    out->platform_display = !slot->foreign_display;
    out->default_display = false;
    out->in_group = false;
    if (platform->input) {
        for (unsigned i = 0; i < platform->input->focus.count; i++) {
            if (platform->input->focus.entries[i].widget_id == widget.id) {
                out->in_group = true;
                break;
            }
        }
    }
    return 0;
}

int gui_native_fixture_set_default_display_none(void)
{
    /* 原生 libgui 无全局默认 display 概念，直接返回成功。 */
    return 0;
}

int gui_native_fixture_restore_default_display(gui_platform_t *platform)
{
    if (!platform) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

/* ── 宿主私有的字体与外来输入探针 ─────────────────────────────────── */

int gui_native_fixture_query_font_line_height(gui_native_fixture_t *fx,
                                              gui_widget_t widget,
                                              int *out_line_height)
{
    if (!fx || !fx->platform || !out_line_height) {
        errno = EINVAL;
        return -1;
    }
    *out_line_height = 0;

    gui_widget_slot_t *slot = gui_widget_slot_find(fx->platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    gui_font_metrics_t fm;
    gui_font_get_metrics(slot->appearance.font, &fm);
    if (fm.line_height == 0) {
        errno = EINVAL;
        return -1;
    }
    *out_line_height = (int)fm.line_height;
    return 0;
}

static gui_platform_t *g_foreign_platform;

int gui_native_fixture_create_foreign_input(gui_input_t **out)
{
    gui_input_t *input;
    gui_platform_t *fake;

    if (!out) {
        errno = EINVAL;
        return -1;
    }
    *out = NULL;

    gui_native_fixture_destroy_foreign_input(NULL);
    g_foreign_platform = NULL;

    fake = (gui_platform_t *)calloc(1, sizeof(*fake));
    if (!fake) {
        errno = ENOMEM;
        return -1;
    }
    input = (gui_input_t *)calloc(1, sizeof(*input));
    if (!input) {
        free(fake);
        errno = ENOMEM;
        return -1;
    }
    input->platform = fake;
    input->mode = GUI_INPUT_SYNTHETIC;

    g_foreign_platform = fake;
    *out = input;
    return 0;
}

void gui_native_fixture_destroy_foreign_input(gui_input_t *input)
{
    if (!input) {
        free(g_foreign_platform);
        g_foreign_platform = NULL;
        return;
    }
    free(input->platform);
    free(input);
    g_foreign_platform = NULL;
}
