/* @os01-test
 * id: test_desktop_suite
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: desktop-suite
 * framework: none
 * scenarios: [gui.desktop.state, gui.desktop.audit, gui.desktop.shell]
 */
/* GUI-6D wm_shell host test suite: state machine, source audit, and M3 render contracts. */
#define HOSTTEST_SUITE_ID desktop_suite
#include "test_framework.h"

#include "app_catalog.h"
#include "shell_cli.h"
#include "shell_layout.h"
#include "shell_render.h"
#include "shell_state.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static app_catalog_t *make_settings_catalog_fixture(char *dir, size_t dir_cap,
                                                    char *prog, size_t prog_cap,
                                                    char *app_path, size_t app_cap)
{
    snprintf(dir, dir_cap, "/tmp/os01-desktop-suite.XXXXXX");
    assert_true(mkdtemp(dir) != NULL);
    snprintf(prog, prog_cap, "%s/prog", dir);
    FILE *f = fopen(prog, "wb");
    assert_not_null(f);
    fputs("#!/bin/sh\nexit 0\n", f);
    fclose(f);
    assert_eq(0, chmod(prog, 0755));
    snprintf(app_path, app_cap, "%s/settings.app", dir);
    f = fopen(app_path, "wb");
    assert_not_null(f);
    fprintf(f, "Version=1\nId=settings\nName=Settings\nExec=%s\nRole=settings\n", prog);
    fclose(f);
    assert_eq(0, chmod(app_path, 0644));
    app_catalog_t *cat = app_catalog_create();
    assert_not_null(cat);
    assert_eq(0, app_catalog_refresh(cat, dir, NULL));
    return cat;
}

static void make_window_list(wm_evt_shell_window_list_t *hdr,
                             wm_shell_window_info_t *wins,
                             uint32_t count,
                             uint32_t form_factor,
                             uint32_t scale_pct,
                             uint32_t flags)
{
    memset(hdr, 0, sizeof(*hdr));
    hdr->generation = 1u;
    hdr->form_factor = form_factor;
    hdr->scale_pct = scale_pct;
    hdr->flags = flags;
    hdr->count = count;
    hdr->focused_handle = (count > 0u) ? wins[0].handle : 0u;
}

static void test_state_form_factor_switch_and_overlays(void)
{
    shell_state_t st;
    shell_intent_t intents[SHELL_MAX_INTENTS];

    shell_state_init(&st, 1280u, 720u, 100u, GFX_SEED_SAGE, false, false, true);
    assert_eq(SHELL_FORM_DESKTOP, st.form_factor);
    assert_eq(SHELL_OVERLAY_NONE, st.active_overlay);

    /* Super+Space opens Launcher; Super+Tab switches to Overview (mutually exclusive) */
    shell_state_handle_hotkey(&st, WM_SHELL_HK_LAUNCHER, 1000ull);
    assert_eq(SHELL_OVERLAY_LAUNCHER, st.active_overlay);
    uint32_t n = shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS);
    assert_eq(1u, n);
    assert_eq(SHELL_INTENT_SWITCH_OVERLAY, intents[0].kind);
    assert_eq(SHELL_OVERLAY_LAUNCHER, intents[0].overlay_kind);

    shell_state_handle_hotkey(&st, WM_SHELL_HK_OVERVIEW, 1100ull);
    assert_eq(SHELL_OVERLAY_OVERVIEW, st.active_overlay);
    n = shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS);
    assert_eq(1u, n);
    assert_eq(SHELL_OVERLAY_OVERVIEW, intents[0].overlay_kind);

    /* External dismiss closes active overlay */
    shell_state_handle_dismiss(&st);
    assert_eq(SHELL_OVERLAY_NONE, st.active_overlay);
    n = shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS);
    assert_eq(1u, n);
    assert_eq(SHELL_OVERLAY_NONE, intents[0].overlay_kind);

    /* Snapshot-driven switch to Compact 7" (150% scale) triggers REBUILD_CHROME */
    wm_evt_shell_window_list_t hdr;
    wm_shell_window_info_t w;
    memset(&w, 0, sizeof(w));
    w.handle = 10u;
    snprintf(w.title, sizeof(w.title), "Terminal");
    make_window_list(&hdr, &w, 1u, SHELL_FORM_COMPACT, 150u, WM_SHELL_STATE_DARK_MODE);
    shell_state_apply_window_list(&st, &hdr, &w, 1u);

    assert_eq(SHELL_FORM_COMPACT, st.form_factor);
    assert_eq(150u, st.scale_pct);
    assert_true(st.dark_mode);
    n = shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS);
    bool saw_rebuild = false;
    for (uint32_t i = 0; i < n; i++) {
        if (intents[i].kind == SHELL_INTENT_REBUILD_CHROME) saw_rebuild = true;
    }
    assert_true(saw_rebuild);
}

static void test_mobile_show_desktop_guard_and_settings_shortcut(void)
{
    shell_state_t st;
    shell_intent_t intents[SHELL_MAX_INTENTS];

    shell_state_init(&st, 390u, 844u, 100u, GFX_SEED_SLATE, false, false, true);
    assert_eq(SHELL_FORM_MOBILE, st.form_factor);
    assert_eq(0u, st.visible_normal_count);
    char fixture_dir[64], prog_path[128], app_path[128];
    app_catalog_t *catalog = make_settings_catalog_fixture(fixture_dir, sizeof(fixture_dir),
                                                           prog_path, sizeof(prog_path),
                                                           app_path, sizeof(app_path));
    shell_state_set_catalog(&st, catalog);

    /* 1. On Mobile Home (visible_normal_count == 0), tapping Home must NOT emit SHOW_DESKTOP */
    shell_state_handle_click(&st, SHELL_SURFACE_PRIMARY_BAR, 195, 25, 1000ull);
    assert_eq(0u, shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS));

    /* 2. Map 1 NORMAL app -> SYNC_MOBILE_HOME emitted; visible_normal_count == 1 */
    wm_evt_shell_window_list_t hdr;
    wm_shell_window_info_t w;
    memset(&w, 0, sizeof(w));
    w.handle = 42u;
    snprintf(w.title, sizeof(w.title), "Terminal");
    make_window_list(&hdr, &w, 1u, SHELL_FORM_MOBILE, 100u, 0u);
    shell_state_apply_window_list(&st, &hdr, &w, 1u);
    assert_eq(1u, st.visible_normal_count);
    uint32_t n = shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS);
    assert_eq(1u, n);
    assert_eq(SHELL_INTENT_SYNC_MOBILE_HOME, intents[0].kind);

    /* 3. Locked UX rule #4: Mobile app-mode top-right Settings opens Settings directly,
     *    NOT Control Center */
    shell_rect_t sr = shell_geom_mobile_settings_btn(&st);
    shell_state_handle_click(&st, SHELL_SURFACE_TOPBAR, sr.x + sr.w / 2, sr.y + sr.h / 2, 1200ull);
    assert_eq(SHELL_OVERLAY_NONE, st.active_overlay);
    n = shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS);
    assert_eq(1u, n);
    assert_eq(SHELL_INTENT_LAUNCH_APP, intents[0].kind);
    assert_eq(0, strcmp(intents[0].app_id, "settings"));

    /* 4. Tapping Mobile Home when visible_normal_count == 1 emits SHOW_DESKTOP */
    shell_state_handle_click(&st, SHELL_SURFACE_PRIMARY_BAR, 195, 25, 1300ull);
    n = shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS);
    assert_eq(1u, n);
    assert_eq(SHELL_INTENT_WM_WINDOW_ACTION, intents[0].kind);
    assert_eq(WM_SHELL_ACT_SHOW_DESKTOP, intents[0].wm_action);

    /* 5. After WM reports SHOW_DESKTOP hidden (visible_normal_count == 0),
     *    tapping Home again must NOT emit SHOW_DESKTOP (no reverse restore) */
    make_window_list(&hdr, &w, 1u, SHELL_FORM_MOBILE, 100u, WM_SHELL_STATE_SHOW_DESKTOP);
    shell_state_apply_window_list(&st, &hdr, &w, 1u);
    assert_eq(0u, st.visible_normal_count);
    (void)shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS);
    shell_state_handle_click(&st, SHELL_SURFACE_PRIMARY_BAR, 195, 25, 1400ull);
    assert_eq(0u, shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS));

    app_catalog_destroy(catalog);
    (void)unlink(app_path);
    (void)unlink(prog_path);
    (void)rmdir(fixture_dir);
}

static void test_degraded_mode_blocks_privileged_requests(void)
{
    shell_state_t st;
    shell_intent_t intents[SHELL_MAX_INTENTS];

    /* privileged = false */
    shell_state_init(&st, 1280u, 720u, 100u, GFX_SEED_SAGE, false, false, false);
    shell_state_handle_click(&st, SHELL_SURFACE_STATUS_PILL, 20, 20, 1000ull);
    assert_eq(SHELL_OVERLAY_CONTROL, st.active_overlay);
    (void)shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS);

    /* Click 150% scale segment in Control Center: must NOT emit WM_SET_CONFIG */
    shell_rect_t seg = shell_geom_control_scale_segmented(&st);
    shell_state_handle_click(&st, SHELL_SURFACE_OVERLAY, seg.x + (seg.w * 5) / 8, seg.y + seg.h / 2, 1100ull);
    assert_eq(0u, shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS));
    assert_true(st.snackbar_visible);
    assert_true(st.notif_count >= 1u);
}

static void test_render_opaque_xrgb_corners_and_non_empty(void)
{
    shell_state_t st;
    shell_state_init(&st, 1280u, 720u, 100u, GFX_SEED_SAGE, false, false, true);

    /* Verify Desktop dock outer corners are transparent (alpha=0) and interior is opaque */
    const shell_surface_spec_t *dk = &st.chrome_layout.chrome[SHELL_SURFACE_PRIMARY_BAR];
    uint32_t *buf = (uint32_t *)calloc((size_t)dk->width * (size_t)dk->height, sizeof(uint32_t));
    assert_not_null(buf);
    gfx_surface_t gs;
    gfx_surface_init(&gs, buf, (int32_t)dk->width, (int32_t)dk->height, (int32_t)dk->width);
    shell_render_surface(&gs, &st, SHELL_SURFACE_PRIMARY_BAR);

    assert_eq(0u, buf[0]);
    assert_eq(0u, buf[dk->width - 1u]);
    assert_eq(0u, buf[(dk->height - 1u) * dk->width]);
    assert_eq(0xFFu, buf[(dk->height / 2u) * dk->width + (dk->width / 2u)] >> 24);
    free(buf);
}

static void test_wm_shell_source_audit_zero_lvgl_zero_float(void)
{
    DIR *dir = opendir(GUI_WM_SHELL_SRC);
    assert_not_null(dir);
    struct dirent *ent;
    int files_checked = 0;

    while ((ent = readdir(dir)) != NULL) {
        size_t n = strlen(ent->d_name);
        if (n < 3 || (strcmp(ent->d_name + n - 2, ".c") != 0 &&
                      strcmp(ent->d_name + n - 2, ".h") != 0)) {
            continue;
        }
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", GUI_WM_SHELL_SRC, ent->d_name);
        FILE *fp = fopen(path, "r");
        assert_not_null(fp);
        char line[512];
        while (fgets(line, sizeof(line), fp)) {
            assert_true(strstr(line, "lvgl") == NULL);
            assert_true(strstr(line, "desktop_apps.h") == NULL);
            assert_true(strstr(line, " float ") == NULL);
            assert_true(strstr(line, " double ") == NULL);
        }
        fclose(fp);
        files_checked++;
    }
    closedir(dir);
    assert_true(files_checked >= 10);
}

HOST_CASE(HOSTTEST_SUITE_ID, state_form_factor_switch_and_overlays, NULL, test_state_form_factor_switch_and_overlays, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mobile_show_desktop_guard_and_settings_shortcut, NULL, test_mobile_show_desktop_guard_and_settings_shortcut, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, degraded_mode_blocks_privileged_requests, NULL, test_degraded_mode_blocks_privileged_requests, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, render_opaque_xrgb_corners_and_non_empty, NULL, test_render_opaque_xrgb_corners_and_non_empty, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, wm_shell_source_audit_zero_lvgl_zero_float, NULL, test_wm_shell_source_audit_zero_lvgl_zero_float, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
