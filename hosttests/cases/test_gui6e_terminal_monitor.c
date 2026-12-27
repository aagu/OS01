/* @os01-test
 * id: test_gui6e_terminal_monitor
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: gui6e-terminal-monitor
 * scenarios: [gui.gui6e.terminal_monitor]
 */
#include "test_framework.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "terminal_core.h"
#include "terminal_wm_render.h"
#include "terminal_wm_theme.h"
#include "monitor_wm_theme.h"

static uint8_t *make_test_psf2_font(uint32_t w, uint32_t h)
{
    uint32_t row_bytes = (w + 7u) / 8u;
    uint32_t bpg = row_bytes * h;
    uint32_t numglyph = 128u;
    size_t total = sizeof(psf2_t) + (size_t)numglyph * (size_t)bpg;
    uint8_t *buf = (uint8_t *)calloc(1, total);
    assert_true(buf != NULL);
    psf2_t *hdr = (psf2_t *)buf;
    hdr->magic = PSF2_MAGIC;
    hdr->version = 0u;
    hdr->headersize = (uint32_t)sizeof(psf2_t);
    hdr->flags = 0u;
    hdr->numglyph = numglyph;
    hdr->bytesperglyph = bpg;
    hdr->width = w;
    hdr->height = h;
    /* Fill glyph 'A' with solid bits so fg/bg contrast is easy to assert. */
    uint8_t *glyph_a = buf + hdr->headersize + (size_t)'A' * (size_t)bpg;
    memset(glyph_a, 0xFF, bpg);
    return buf;
}

static void test_terminal_themes_and_titles(void)
{
    const char *names[GFX_SEED_COUNT] = { "sage", "slate", "orchid", "clay" };
    for (int s = 0; s < (int)GFX_SEED_COUNT; ++s) {
        gfx_seed_t parsed = GFX_SEED_SAGE;
        assert_true(term_wm_theme_parse_seed(names[s], &parsed));
        assert_eq((int)parsed, s);
        assert_eq(strcmp(term_wm_theme_seed_name(parsed), names[s]), 0);

        term_wm_theme_t light, dark;
        term_wm_theme_resolve(parsed, 0, &light);
        term_wm_theme_resolve(parsed, 1, &dark);
        assert_true(light.dark == 0 && dark.dark == 1);
        assert_true(light.fg != light.bg);
        assert_true(dark.fg != dark.bg);
        assert_true(light.bg != dark.bg);
        assert_true((light.fg & 0xFF000000u) == 0u);
        assert_true((dark.bg & 0xFF000000u) == 0u);
        assert_true(light.selection_fg != light.selection_bg);
        assert_true(dark.selection_fg != dark.selection_bg);
        assert_true(light.sb_thumb_active == light.cursor_fg);
        assert_true(dark.sb_thumb_active == dark.cursor_fg);
    }

    gfx_seed_t bad = GFX_SEED_SLATE;
    assert_true(!term_wm_theme_parse_seed("invalid", &bad));
    assert_true(!term_wm_theme_parse_seed(NULL, &bad));

    char title[64];
    term_wm_format_title(NULL, 0u, title, sizeof(title));
    assert_eq(strcmp(title, "Terminal"), 0);
    term_wm_format_title(NULL, 2u, title, sizeof(title));
    assert_eq(strcmp(title, "Terminal #2"), 0);
    term_wm_format_title("Build Shell", 5u, title, sizeof(title));
    assert_eq(strcmp(title, "Build Shell"), 0);
}

static void test_terminal_render_dynamic_theme(void)
{
    uint8_t *font_mem = make_test_psf2_font(8u, 16u);
    term_font_t font;
    assert_true(term_font_from_psf2((const psf2_t *)font_mem, &font));

    term_core_t core;
    memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 10);
    assert_true(core.main_buf != NULL);
    assert_eq(term_core_set_scrollback_cap(&core, 16), 0);

    term_wm_render_t r;
    term_wm_theme_t sage_dark, orchid_light;
    term_wm_theme_resolve(GFX_SEED_SAGE, 1, &sage_dark);
    term_wm_theme_resolve(GFX_SEED_ORCHID, 0, &orchid_light);

    assert_true(term_wm_render_init(&r, &font, &core, 86u, 64u,
                                    sage_dark.fg, sage_dark.bg,
                                    sage_dark.cursor_unfocused_fg));
    term_wm_render_set_theme(&r, &sage_dark);

    /* Write 'A' at (0,0) and select it. */
    assert_true(term_core_input(&core, 'A'));
    term_wm_render_set_selection(&r, true, 0, 0, 0, 0);
    term_wm_render_flush(&r);

    /* Solid glyph 'A' in selection uses selection_fg. */
    assert_eq(r.shadow[0], sage_dark.selection_fg);
    /* Cursor at (1,0) underline uses focused primary cursor_fg. */
    uint32_t cur_y = 15u;
    assert_eq(r.shadow[cur_y * r.width + 8u], sage_dark.cursor_fg);

    /* Switch dynamically to orchid light without reallocating buffer. */
    uint32_t *orig_shadow = r.shadow;
    term_wm_render_set_theme(&r, &orchid_light);
    assert_true(r.shadow == orig_shadow);
    assert_true(r.slot_damage[0].full && r.slot_damage[1].full);
    term_wm_render_flush(&r);
    assert_eq(r.shadow[0], orchid_light.selection_fg);
    assert_eq(r.shadow[cur_y * r.width + 8u], orchid_light.cursor_fg);
    /* Empty cell uses light background. */
    assert_eq(r.shadow[2u * r.width + 40u], orchid_light.bg);

    term_wm_render_free(&r);
    term_core_free(&core);
    free(font_mem);
}

static void test_monitor_themes_tabs_and_meters(void)
{
    const char *names[GFX_SEED_COUNT] = { "sage", "slate", "orchid", "clay" };
    for (int s = 0; s < (int)GFX_SEED_COUNT; ++s) {
        gfx_seed_t parsed = GFX_SEED_SAGE;
        assert_true(monitor_wm_theme_parse_seed(names[s], &parsed));
        assert_eq((int)parsed, s);
        assert_eq(strcmp(monitor_wm_theme_seed_name(parsed), names[s]), 0);

        monitor_wm_theme_t light, dark;
        monitor_wm_theme_resolve(parsed, 0, &light);
        monitor_wm_theme_resolve(parsed, 1, &dark);
        assert_true(light.surface != dark.surface);
        assert_true(light.text_primary != light.surface);
        assert_true(dark.text_primary != dark.surface);
        assert_true((light.accent & 0xFF000000u) == 0xFF000000u);
    }

    monitor_wm_tab_t tab = MONITOR_WM_TAB_OVERVIEW;
    assert_true(monitor_wm_tab_parse("overview", &tab) && tab == MONITOR_WM_TAB_OVERVIEW);
    assert_true(monitor_wm_tab_parse("cpu", &tab) && tab == MONITOR_WM_TAB_CPU);
    assert_true(monitor_wm_tab_parse("cpus", &tab) && tab == MONITOR_WM_TAB_CPU);
    assert_true(monitor_wm_tab_parse("procs", &tab) && tab == MONITOR_WM_TAB_PROCS);
    assert_true(monitor_wm_tab_parse("processes", &tab) && tab == MONITOR_WM_TAB_PROCS);
    assert_true(!monitor_wm_tab_parse("bogus", &tab));

    char buf[96];
    monitor_wm_format_title(NULL, 0u, buf, sizeof(buf));
    assert_eq(strcmp(buf, "System Monitor"), 0);
    monitor_wm_format_title(NULL, 3u, buf, sizeof(buf));
    assert_eq(strcmp(buf, "System Monitor #3"), 0);

    monitor_wm_fmt_tab_bar(MONITOR_WM_TAB_CPU, true, buf, sizeof(buf));
    assert_true(strstr(buf, "[2:CPUs]") != NULL);
    assert_true(strstr(buf, "Dark") != NULL);

    monitor_wm_fmt_tab_bar(MONITOR_WM_TAB_PROCS, false, buf, sizeof(buf));
    assert_true(strstr(buf, "[3:Procs]") != NULL);
    assert_true(strstr(buf, "Light") != NULL);

    assert_eq(monitor_wm_bar_fill_cells(0u, 10u), 0u);
    assert_eq(monitor_wm_bar_fill_cells(500u, 10u), 5u);
    assert_eq(monitor_wm_bar_fill_cells(1000u, 10u), 10u);
    assert_eq(monitor_wm_bar_fill_cells(1500u, 10u), 10u);

    monitor_wm_fmt_meter("CPU", 50u, 10u, buf, sizeof(buf));
    assert_eq(strcmp(buf, "CPU [#####-----]  50%"), 0);

    assert_eq((int)monitor_wm_cpu_severity(20u), (int)MONITOR_WM_SEV_OK);
    assert_eq((int)monitor_wm_cpu_severity(75u), (int)MONITOR_WM_SEV_WARN);
    assert_eq((int)monitor_wm_cpu_severity(95u), (int)MONITOR_WM_SEV_CRIT);

    assert_eq(monitor_wm_thermal_severity_mc(45000), (int)MONITOR_WM_SEV_OK);
    assert_eq(monitor_wm_thermal_severity_mc(72000), (int)MONITOR_WM_SEV_WARN);
    assert_eq(monitor_wm_thermal_severity_mc(88000), (int)MONITOR_WM_SEV_CRIT);
}

HOST_CASE(gui6e_terminal_monitor, test_terminal_themes_and_titles, NULL, test_terminal_themes_and_titles, NULL);
HOST_CASE(gui6e_terminal_monitor, test_terminal_render_dynamic_theme, NULL, test_terminal_render_dynamic_theme, NULL);
HOST_CASE(gui6e_terminal_monitor, test_monitor_themes_tabs_and_meters, NULL, test_monitor_themes_tabs_and_meters, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
