#include "monitor_wm_theme.h"

#include <stdio.h>
#include <string.h>

bool monitor_wm_theme_parse_seed(const char *name, gfx_seed_t *out)
{
    if (!name || !out) return false;
    if (strcmp(name, "sage") == 0) {
        *out = GFX_SEED_SAGE;
        return true;
    }
    if (strcmp(name, "slate") == 0) {
        *out = GFX_SEED_SLATE;
        return true;
    }
    if (strcmp(name, "orchid") == 0) {
        *out = GFX_SEED_ORCHID;
        return true;
    }
    if (strcmp(name, "clay") == 0) {
        *out = GFX_SEED_CLAY;
        return true;
    }
    return false;
}

const char *monitor_wm_theme_seed_name(gfx_seed_t seed)
{
    switch (seed) {
    case GFX_SEED_SLATE:  return "slate";
    case GFX_SEED_ORCHID: return "orchid";
    case GFX_SEED_CLAY:   return "clay";
    case GFX_SEED_SAGE:
    default:              return "sage";
    }
}

void monitor_wm_theme_resolve(gfx_seed_t seed, int dark, monitor_wm_theme_t *out)
{
    if (!out) return;
    uint32_t idx = ((uint32_t)seed < (uint32_t)GFX_SEED_COUNT)
                   ? (uint32_t)seed : (uint32_t)GFX_SEED_SAGE;
    int is_dark = dark ? 1 : 0;
    const gfx_color_scheme_t *s = gfx_palette_get((gfx_seed_t)idx, is_dark);

    out->seed = (gfx_seed_t)idx;
    out->dark = is_dark;
    out->surface = s->surface;
    out->card_bg = s->surface_container;
    out->card_border = s->outline_variant;
    out->text_primary = s->on_surface;
    out->text_secondary = s->on_surface_variant;
    out->accent = s->primary;
    out->on_accent = s->on_primary;
    out->tab_active_bg = s->secondary_container;
    out->tab_active_fg = s->on_secondary_container;
    out->bar_track = s->surface_container_highest;
    out->bar_ok = s->primary;
    out->bar_warn = 0xFFD97706u; /* semantic amber */
    out->bar_crit = s->error;
}

bool monitor_wm_tab_parse(const char *name, monitor_wm_tab_t *out)
{
    if (!name || !out) return false;
    if (strcmp(name, "overview") == 0) {
        *out = MONITOR_WM_TAB_OVERVIEW;
        return true;
    }
    if (strcmp(name, "cpu") == 0 || strcmp(name, "cpus") == 0) {
        *out = MONITOR_WM_TAB_CPU;
        return true;
    }
    if (strcmp(name, "procs") == 0 || strcmp(name, "processes") == 0) {
        *out = MONITOR_WM_TAB_PROCS;
        return true;
    }
    return false;
}

const char *monitor_wm_tab_name(monitor_wm_tab_t tab)
{
    switch (tab) {
    case MONITOR_WM_TAB_CPU:   return "cpu";
    case MONITOR_WM_TAB_PROCS: return "procs";
    case MONITOR_WM_TAB_OVERVIEW:
    default:                   return "overview";
    }
}

void monitor_wm_format_title(const char *explicit_title, uint32_t instance,
                             char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (explicit_title && explicit_title[0] != '\0') {
        snprintf(out, cap, "%s", explicit_title);
    } else if (instance > 0u) {
        snprintf(out, cap, "System Monitor #%u", (unsigned)instance);
    } else {
        snprintf(out, cap, "System Monitor");
    }
}

void monitor_wm_fmt_tab_bar(monitor_wm_tab_t active, bool dark,
                            char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    const char *ov = (active == MONITOR_WM_TAB_OVERVIEW) ? "[1:Overview]" : " 1:Overview ";
    const char *cp = (active == MONITOR_WM_TAB_CPU)      ? "[2:CPUs]"     : " 2:CPUs ";
    const char *pr = (active == MONITOR_WM_TAB_PROCS)    ? "[3:Procs]"    : " 3:Procs ";
    snprintf(out, cap, "%s  %s  %s   | Theme: %s",
             ov, cp, pr, dark ? "Dark" : "Light");
}

uint32_t monitor_wm_bar_fill_cells(uint32_t permille, uint32_t width_cells)
{
    if (width_cells == 0u) return 0u;
    if (permille >= 1000u) return width_cells;
    return (uint32_t)(((uint64_t)permille * (uint64_t)width_cells + 500u) / 1000u);
}

void monitor_wm_fmt_meter(const char *label, uint32_t pct,
                          uint32_t bar_cells, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (pct > 100u) pct = 100u;
    if (bar_cells > 32u) bar_cells = 32u;
    uint32_t filled = monitor_wm_bar_fill_cells(pct * 10u, bar_cells);
    char bar[33];
    for (uint32_t i = 0u; i < bar_cells; ++i) {
        bar[i] = (i < filled) ? '#' : '-';
    }
    bar[bar_cells] = '\0';
    snprintf(out, cap, "%s [%s] %3u%%",
             (label && label[0]) ? label : "",
             bar, (unsigned)pct);
}

monitor_wm_severity_t monitor_wm_cpu_severity(uint32_t pct)
{
    if (pct >= 90u) return MONITOR_WM_SEV_CRIT;
    if (pct >= 70u) return MONITOR_WM_SEV_WARN;
    return MONITOR_WM_SEV_OK;
}

monitor_wm_severity_t monitor_wm_thermal_severity_mc(int32_t temp_mc)
{
    if (temp_mc >= 85000) return MONITOR_WM_SEV_CRIT;
    if (temp_mc >= 70000) return MONITOR_WM_SEV_WARN;
    return MONITOR_WM_SEV_OK;
}
