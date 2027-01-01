/* @os01-test
 * id: test_wm_hotkeys
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: wm-suite
 * framework: none
 * scenarios: [gui.wm.hotkeys]
 */
/* GUI-6B Phase 4: Global hotkey engine, suppression bitmap, and keyboard grab isolation tests. */
#define HOSTTEST_SUITE_ID wm_hotkeys
#include "test_framework.h"

#include "wm_scene.h"

#include <stdint.h>
#include <string.h>

typedef struct hk_capture {
    uint32_t          key_count;
    wm_evt_key_t      last_key;
    uint32_t          close_count;
    wm_win_handle_t   last_close_win;
    uint32_t          shell_hk_count;
    wm_shell_hotkey_t last_shell_hk;
} hk_capture_t;

static void cap_emit_key(void *ctx, const wm_window_t *win, const wm_evt_key_t *evt)
{
    (void)win;
    hk_capture_t *c = (hk_capture_t *)ctx;
    c->key_count++;
    c->last_key = *evt;
}

static void cap_emit_close(void *ctx, const wm_window_t *win)
{
    hk_capture_t *c = (hk_capture_t *)ctx;
    c->close_count++;
    c->last_close_win = win->handle;
}

static void cap_shell_hotkey(void *ctx, wm_shell_hotkey_t hk)
{
    hk_capture_t *c = (hk_capture_t *)ctx;
    c->shell_hk_count++;
    c->last_shell_hk = hk;
}

static void send_key(wm_scene_t *sc, uint16_t pk, uint16_t mods, uint8_t action)
{
    wm_evt_key_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.physical_key = pk;
    ev.modifiers = mods;
    ev.action = action;
    wm_scene_handle_key(sc, &ev);
}

static void test_alt_tab_and_orphan_up_suppression(void)
{
    hk_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    wm_scene_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.emit_key = cap_emit_key;

    wm_scene_t sc;
    wm_scene_init(&sc, 1280, 720, &ops, &cap);
    wm_window_t *w1 = wm_scene_create_window(&sc, 0, 1, 300, 200,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "W1");
    wm_window_t *w2 = wm_scene_create_window(&sc, 0, 2, 300, 200,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "W2");
    wm_scene_mark_mapped(&sc, w1->handle);
    wm_scene_mark_mapped(&sc, w2->handle);
    assert_eq(sc.focused_win, w2->handle);

    /* Alt+Tab DOWN -> switches focus to w1, zero leaked key events */
    send_key(&sc, 0x0Fu, WM_MOD_LALT_BIT, WM_KEY_DOWN);
    assert_eq(sc.focused_win, w1->handle);
    assert_eq(cap.key_count, 0u);

    /* Tab REPEAT while Alt held -> suppressed */
    send_key(&sc, 0x0Fu, WM_MOD_LALT_BIT, WM_KEY_REPEAT);
    assert_eq(cap.key_count, 0u);

    /* Tab UP AFTER Alt was already released (modifiers=0) -> still suppressed! */
    send_key(&sc, 0x0Fu, 0u, WM_KEY_UP);
    assert_eq(cap.key_count, 0u);

    /* Normal Tab DOWN/UP afterwards reaches client normally */
    send_key(&sc, 0x0Fu, 0u, WM_KEY_DOWN);
    send_key(&sc, 0x0Fu, 0u, WM_KEY_UP);
    assert_eq(cap.key_count, 2u);

    /* Alt+Shift+Tab cycles backward */
    send_key(&sc, 0x0Fu, WM_MOD_LALT_BIT | WM_MOD_LSHIFT_BIT, WM_KEY_DOWN);
    assert_eq(sc.focused_win, w2->handle);
    send_key(&sc, 0x0Fu, 0u, WM_KEY_UP);
    assert_eq(cap.key_count, 2u);
}

static void test_window_management_hotkeys(void)
{
    hk_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    wm_scene_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.emit_key = cap_emit_key;
    ops.emit_close = cap_emit_close;
    ops.on_shell_hotkey = cap_shell_hotkey;

    wm_scene_t sc;
    wm_scene_init(&sc, 1280, 720, &ops, &cap);
    wm_window_t *w = wm_scene_create_window(&sc, 0, 1, 400, 300,
                                            WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "App");
    wm_scene_mark_mapped(&sc, w->handle);

    /* Super+Up -> MAXIMIZED, Super+Up -> FLOATING */
    send_key(&sc, 0x148u, WM_MOD_LSUPER_BIT, WM_KEY_DOWN);
    assert_eq(w->mode, WM_WIN_MODE_MAXIMIZED);
    send_key(&sc, 0x148u, 0u, WM_KEY_UP);

    /* Super+Down from MAXIMIZED -> FLOATING */
    send_key(&sc, 0x150u, WM_MOD_LSUPER_BIT, WM_KEY_DOWN);
    assert_eq(w->mode, WM_WIN_MODE_FLOATING);
    send_key(&sc, 0x150u, 0u, WM_KEY_UP);

    /* Super+Down from FLOATING -> minimized */
    send_key(&sc, 0x150u, WM_MOD_LSUPER_BIT, WM_KEY_DOWN);
    assert_true(w->minimized);
    send_key(&sc, 0x150u, 0u, WM_KEY_UP);

    /* Restore and test Super+Left / Super+Right */
    wm_scene_set_minimized(&sc, w->handle, false);
    send_key(&sc, 0x14Bu, WM_MOD_LSUPER_BIT, WM_KEY_DOWN);
    assert_eq(w->mode, WM_WIN_MODE_TILED_LEFT);
    send_key(&sc, 0x14Bu, 0u, WM_KEY_UP);

    send_key(&sc, 0x14Du, WM_MOD_RSUPER_BIT, WM_KEY_DOWN);
    assert_eq(w->mode, WM_WIN_MODE_TILED_RIGHT);
    send_key(&sc, 0x14Du, 0u, WM_KEY_UP);

    /* Super+F -> FULLSCREEN, Alt+F11 -> back to TILED_RIGHT */
    send_key(&sc, 0x21u, WM_MOD_LSUPER_BIT, WM_KEY_DOWN);
    assert_eq(w->mode, WM_WIN_MODE_FULLSCREEN);
    send_key(&sc, 0x21u, 0u, WM_KEY_UP);

    send_key(&sc, 0x57u, WM_MOD_LALT_BIT, WM_KEY_DOWN);
    assert_eq(w->mode, WM_WIN_MODE_TILED_RIGHT);
    send_key(&sc, 0x57u, 0u, WM_KEY_UP);

    /* Super+D -> show desktop (minimizes all), Super+D again -> restores */
    send_key(&sc, 0x20u, WM_MOD_LSUPER_BIT, WM_KEY_DOWN);
    assert_true(w->minimized);
    send_key(&sc, 0x20u, 0u, WM_KEY_UP);

    send_key(&sc, 0x20u, WM_MOD_LSUPER_BIT, WM_KEY_DOWN);
    assert_false(w->minimized);
    send_key(&sc, 0x20u, 0u, WM_KEY_UP);

    /* Alt+F4 -> emit_close */
    send_key(&sc, 0x3Eu, WM_MOD_LALT_BIT, WM_KEY_DOWN);
    assert_eq(cap.close_count, 1u);
    assert_eq(cap.last_close_win, w->handle);
    send_key(&sc, 0x3Eu, 0u, WM_KEY_UP);

    /* Super+Space & Super+Tab -> shell hotkey hooks */
    send_key(&sc, 0x39u, WM_MOD_LSUPER_BIT, WM_KEY_DOWN);
    assert_eq(cap.shell_hk_count, 1u);
    assert_eq(cap.last_shell_hk, WM_SHELL_HOTKEY_LAUNCHER);
    send_key(&sc, 0x39u, 0u, WM_KEY_UP);

    send_key(&sc, 0x0Fu, WM_MOD_LSUPER_BIT, WM_KEY_DOWN);
    assert_eq(cap.shell_hk_count, 2u);
    assert_eq(cap.last_shell_hk, WM_SHELL_HOTKEY_OVERVIEW);
    send_key(&sc, 0x0Fu, 0u, WM_KEY_UP);

    /* None of the hotkeys leaked to client */
    assert_eq(cap.key_count, 0u);
}

static void test_keyboard_grab_isolation_and_slot_separation(void)
{
    hk_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    wm_scene_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.emit_key = cap_emit_key;
    ops.emit_close = cap_emit_close;

    wm_scene_t sc;
    wm_scene_init(&sc, 1280, 720, &ops, &cap);
    wm_window_t *w = wm_scene_create_window(&sc, 0, 1, 400, 300,
                                            WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "Grabber");
    wm_scene_mark_mapped(&sc, w->handle);

    /* E0 0x148 (Up) suppressed must NOT suppress standard 0x48 (Numpad 8) */
    send_key(&sc, 0x148u, WM_MOD_LSUPER_BIT, WM_KEY_DOWN);
    send_key(&sc, 0x48u, 0u, WM_KEY_UP);
    assert_eq(cap.key_count, 1u);
    send_key(&sc, 0x148u, 0u, WM_KEY_UP);
    assert_eq(cap.key_count, 1u);

    /* Enable WM_GRAB_KEYBOARD: Alt+F4 & Super+D must go to grabber, not WM */
    sc.keyboard_grab_win = w->handle;
    send_key(&sc, 0x3Eu, WM_MOD_LALT_BIT, WM_KEY_DOWN);
    assert_eq(cap.close_count, 0u);
    assert_eq(cap.key_count, 2u);

    /* Ctrl+Alt+Esc breaks grab even under keyboard grab and suppresses UP */
    send_key(&sc, 0x01u, WM_MOD_LCTRL_BIT | WM_MOD_LALT_BIT, WM_KEY_DOWN);
    assert_eq(sc.keyboard_grab_win, 0u);
    assert_eq(cap.key_count, 2u);
    send_key(&sc, 0x01u, 0u, WM_KEY_UP);
    assert_eq(cap.key_count, 2u);
}

static void test_handle_key_return_value_and_repeat_gating(void)
{
    hk_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    wm_scene_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.emit_key = cap_emit_key;
    ops.emit_close = cap_emit_close;
    ops.on_shell_hotkey = cap_shell_hotkey;

    wm_scene_t sc;
    wm_scene_init(&sc, 1280, 720, &ops, &cap);
    wm_window_t *w1 = wm_scene_create_window(&sc, 0, 1, 300, 200,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "W1");
    wm_window_t *w2 = wm_scene_create_window(&sc, 0, 2, 300, 200,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "W2");
    wm_scene_mark_mapped(&sc, w1->handle);
    wm_scene_mark_mapped(&sc, w2->handle);
    assert_eq(wm_scene_key_target(&sc), w2->handle);

    /* WM-consumed hotkey returns false and must not arm repeat. */
    wm_evt_key_t hk;
    memset(&hk, 0, sizeof(hk));
    hk.physical_key = 0x0Fu;
    hk.codepoint = 0x09u;
    hk.modifiers = WM_MOD_LALT_BIT;
    hk.action = WM_KEY_DOWN;
    assert_false(wm_scene_handle_key(&sc, &hk));
    assert_eq(wm_scene_key_target(&sc), w1->handle);

    /* Suppressed repeat and orphan UP also return false. */
    hk.action = WM_KEY_REPEAT;
    assert_false(wm_scene_handle_key(&sc, &hk));
    hk.action = WM_KEY_UP;
    hk.modifiers = 0u;
    assert_false(wm_scene_handle_key(&sc, &hk));

    /* Normal Backspace key delivered to focused window returns true. */
    wm_evt_key_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.action = WM_KEY_DOWN;
    ev.physical_key = 0x0Eu;
    ev.codepoint = '\b';
    assert_true(wm_scene_handle_key(&sc, &ev));
    wm_win_handle_t target = wm_scene_key_target(&sc);
    assert_eq(target, w1->handle);

    /* Repeat event delivered to focused window returns true and reaches client. */
    ev.action = WM_KEY_REPEAT;
    assert_true(wm_scene_handle_key(&sc, &ev));
    assert_eq(cap.last_key.action, WM_KEY_REPEAT);
    assert_eq(cap.last_key.physical_key, 0x0Eu);
    assert_eq(cap.last_key.codepoint, (uint32_t)'\b');

    /* Focus change updates wm_scene_key_target(). */
    wm_scene_set_focus(&sc, w2->handle);
    assert_true(wm_scene_key_target(&sc) != target);
    assert_eq(wm_scene_key_target(&sc), w2->handle);

    /* Destroy all windows -> no focused target -> wm_scene_handle_key returns false. */
    wm_scene_destroy_window(&sc, w1->handle);
    wm_scene_destroy_window(&sc, w2->handle);
    assert_eq(wm_scene_key_target(&sc), 0u);
    ev.action = WM_KEY_DOWN;
    assert_false(wm_scene_handle_key(&sc, &ev));
}

HOST_CASE(wm_hotkeys, alt_tab_and_orphan_up_suppression, NULL, test_alt_tab_and_orphan_up_suppression, NULL);
HOST_CASE(wm_hotkeys, window_management_hotkeys, NULL, test_window_management_hotkeys, NULL);
HOST_CASE(wm_hotkeys, keyboard_grab_isolation_and_slot_separation, NULL, test_keyboard_grab_isolation_and_slot_separation, NULL);
HOST_CASE(wm_hotkeys, handle_key_return_value_and_repeat_gating, NULL, test_handle_key_return_value_and_repeat_gating, NULL);

HOST_CASE_MAIN("hosttests")
