/* libui/src/ui_theme.c — Single-TU definition of OS01's 8 Material Design 3
 * color palettes, seed parsing, and SSD visual parameter resolution (GUI-7A).
 */
#include <ui/theme.h>

static const ui_color_scheme_t g_ui_m3_palettes[UI_SEED_COUNT][2] = {
    /* [UI_SEED_SAGE] */
    {
        /* Light (0) */
        {
            .primary                   = 0xFF386A38u,
            .on_primary                = 0xFFFFFFFFu,
            .primary_container         = 0xFFB0E8AAu,
            .on_primary_container      = 0xFF0C210Eu,
            .secondary                 = 0xFF516350u,
            .on_secondary              = 0xFFFFFFFFu,
            .secondary_container       = 0xFFD3E8CFu,
            .on_secondary_container    = 0xFF101F10u,
            .surface                   = 0xFFF4F7F2u,
            .surface_container_low     = 0xFFECF1E9u,
            .surface_container         = 0xFFE5EBE2u,
            .surface_container_high    = 0xFFDFE6DCu,
            .surface_container_highest = 0xFFD5DDD2u,
            .on_surface                = 0xFF181D18u,
            .on_surface_variant        = 0xFF444C43u,
            .outline                   = 0xFF747D72u,
            .outline_variant           = 0xFFC4CDC1u,
            .error                     = 0xFFBA1A1Au,
            .on_error                  = 0xFFFFFFFFu,
        },
        /* Dark (1) */
        {
            .primary                   = 0xFF9AD196u,
            .on_primary                = 0xFF0A3811u,
            .primary_container         = 0xFF204F24u,
            .on_primary_container      = 0xFFB5EBB0u,
            .secondary                 = 0xFFB8CCB5u,
            .on_secondary              = 0xFF233423u,
            .secondary_container       = 0xFF394B39u,
            .on_secondary_container    = 0xFFD4E8D0u,
            .surface                   = 0xFF111511u,
            .surface_container_low     = 0xFF181D18u,
            .surface_container         = 0xFF1E231Eu,
            .surface_container_high    = 0xFF272D27u,
            .surface_container_highest = 0xFF313831u,
            .on_surface                = 0xFFE2E8E0u,
            .on_surface_variant        = 0xFFC0C9BEu,
            .outline                   = 0xFF8B9489u,
            .outline_variant           = 0xFF3B443Bu,
            .error                     = 0xFFFFB4ABu,
            .on_error                  = 0xFF690005u,
        },
    },
    /* [UI_SEED_SLATE] */
    {
        /* Light (0) */
        {
            .primary                   = 0xFF345EA8u,
            .on_primary                = 0xFFFFFFFFu,
            .primary_container         = 0xFFD8E2FFu,
            .on_primary_container      = 0xFF001A43u,
            .secondary                 = 0xFF565E71u,
            .on_secondary              = 0xFFFFFFFFu,
            .secondary_container       = 0xFFDAE2F9u,
            .on_secondary_container    = 0xFF131B2Cu,
            .surface                   = 0xFFF5F7FCu,
            .surface_container_low     = 0xFFEEF1F8u,
            .surface_container         = 0xFFE8ECF4u,
            .surface_container_high    = 0xFFE1E6F0u,
            .surface_container_highest = 0xFFD8DFEBu,
            .on_surface                = 0xFF191C22u,
            .on_surface_variant        = 0xFF44474Fu,
            .outline                   = 0xFF74777Fu,
            .outline_variant           = 0xFFC5C8D2u,
            .error                     = 0xFFBA1A1Au,
            .on_error                  = 0xFFFFFFFFu,
        },
        /* Dark (1) */
        {
            .primary                   = 0xFFADC6FFu,
            .on_primary                = 0xFF002E69u,
            .primary_container         = 0xFF18468Fu,
            .on_primary_container      = 0xFFD8E2FFu,
            .secondary                 = 0xFFBEC6DCu,
            .on_secondary              = 0xFF283041u,
            .secondary_container       = 0xFF3E4759u,
            .on_secondary_container    = 0xFFDAE2F9u,
            .surface                   = 0xFF111318u,
            .surface_container_low     = 0xFF181C22u,
            .surface_container         = 0xFF1F232Au,
            .surface_container_high    = 0xFF282D36u,
            .surface_container_highest = 0xFF323742u,
            .on_surface                = 0xFFE2E5EEu,
            .on_surface_variant        = 0xFFC4C6D0u,
            .outline                   = 0xFF8E9099u,
            .outline_variant           = 0xFF3D424Du,
            .error                     = 0xFFFFB4ABu,
            .on_error                  = 0xFF690005u,
        },
    },
    /* [UI_SEED_ORCHID] */
    {
        /* Light (0) */
        {
            .primary                   = 0xFF744C9Eu,
            .on_primary                = 0xFFFFFFFFu,
            .primary_container         = 0xFFEFDBFFu,
            .on_primary_container      = 0xFF2B0B4Eu,
            .secondary                 = 0xFF635B70u,
            .on_secondary              = 0xFFFFFFFFu,
            .secondary_container       = 0xFFE9DEF8u,
            .on_secondary_container    = 0xFF1F182Au,
            .surface                   = 0xFFF9F6FCu,
            .surface_container_low     = 0xFFF3EFF7u,
            .surface_container         = 0xFFEDE7F3u,
            .surface_container_high    = 0xFFE6E0EEu,
            .surface_container_highest = 0xFFDFD8E8u,
            .on_surface                = 0xFF1D1B20u,
            .on_surface_variant        = 0xFF49454Eu,
            .outline                   = 0xFF7A757Fu,
            .outline_variant           = 0xFFCBC5D1u,
            .error                     = 0xFFBA1A1Au,
            .on_error                  = 0xFFFFFFFFu,
        },
        /* Dark (1) */
        {
            .primary                   = 0xFFDAB9FFu,
            .on_primary                = 0xFF431D6Cu,
            .primary_container         = 0xFF5B3584u,
            .on_primary_container      = 0xFFEFDBFFu,
            .secondary                 = 0xFFCDC2DBu,
            .on_secondary              = 0xFF342D40u,
            .secondary_container       = 0xFF4B4358u,
            .on_secondary_container    = 0xFFE9DEF8u,
            .surface                   = 0xFF141218u,
            .surface_container_low     = 0xFF1C1A22u,
            .surface_container         = 0xFF221F29u,
            .surface_container_high    = 0xFF2C2834u,
            .surface_container_highest = 0xFF363240u,
            .on_surface                = 0xFFE6E1EBu,
            .on_surface_variant        = 0xFFCAC4CFu,
            .outline                   = 0xFF948F99u,
            .outline_variant           = 0xFF46414Du,
            .error                     = 0xFFFFB4ABu,
            .on_error                  = 0xFF690005u,
        },
    },
    /* [UI_SEED_CLAY] */
    {
        /* Light (0) */
        {
            .primary                   = 0xFF994624u,
            .on_primary                = 0xFFFFFFFFu,
            .primary_container         = 0xFFFFDBCEu,
            .on_primary_container      = 0xFF380D00u,
            .secondary                 = 0xFF77574Cu,
            .on_secondary              = 0xFFFFFFFFu,
            .secondary_container       = 0xFFF8DFD6u,
            .on_secondary_container    = 0xFF2C160Du,
            .surface                   = 0xFFFCF6F3u,
            .surface_container_low     = 0xFFF6EFE9u,
            .surface_container         = 0xFFF0E8E2u,
            .surface_container_high    = 0xFFEAE1DAu,
            .surface_container_highest = 0xFFE3D9D1u,
            .on_surface                = 0xFF221A17u,
            .on_surface_variant        = 0xFF52443Eu,
            .outline                   = 0xFF85736Du,
            .outline_variant           = 0xFFD7C3BBu,
            .error                     = 0xFFBA1A1Au,
            .on_error                  = 0xFFFFFFFFu,
        },
        /* Dark (1) */
        {
            .primary                   = 0xFFFFB59Au,
            .on_primary                = 0xFF5B1B00u,
            .primary_container         = 0xFF7B3010u,
            .on_primary_container      = 0xFFFFDBCEu,
            .secondary                 = 0xFFE7BDB0u,
            .on_secondary              = 0xFF442A21u,
            .secondary_container       = 0xFF5D4036u,
            .on_secondary_container    = 0xFFFFDBCEu,
            .surface                   = 0xFF181210u,
            .surface_container_low     = 0xFF211A17u,
            .surface_container         = 0xFF27201Cu,
            .surface_container_high    = 0xFF322925u,
            .surface_container_highest = 0xFF3D332Eu,
            .on_surface                = 0xFFEEE0DAu,
            .on_surface_variant        = 0xFFD7C2BAu,
            .outline                   = 0xFFA08D85u,
            .outline_variant           = 0xFF4F423Cu,
            .error                     = 0xFFFFB4ABu,
            .on_error                  = 0xFF690005u,
        },
    },
};

const ui_color_scheme_t *ui_theme_palette_get(ui_seed_t seed, int dark)
{
    uint32_t idx = ((uint32_t)seed < (uint32_t)UI_SEED_COUNT)
                   ? (uint32_t)seed : (uint32_t)UI_SEED_SAGE;
    return &g_ui_m3_palettes[idx][dark ? 1 : 0];
}

void ui_theme_resolve_ssd_style(ui_seed_t seed, int dark,
                                uint32_t focus_ring_dp,
                                ui_ssd_style_t *out)
{
    if (!out) {
        return;
    }
    const ui_color_scheme_t *sc = ui_theme_palette_get(seed, dark);
    if (focus_ring_dp > UI_FOCUS_RING_DP_MAX) {
        focus_ring_dp = UI_FOCUS_RING_DP_MAX;
    }
    out->bg_surface           = sc->surface;
    out->frame_bg             = sc->surface_container_low;
    out->titlebar_active_bg   = sc->surface_container_high;
    out->titlebar_inactive_bg = sc->surface_container;
    out->titlebar_active_fg   = sc->on_surface;
    out->titlebar_inactive_fg = sc->on_surface_variant;
    out->border_color         = sc->outline_variant;
    out->resize_grip_color    = sc->outline;
    out->focus_ring_color     = sc->primary;
    out->btn_bg               = sc->surface_container_highest;
    out->btn_fg               = sc->on_surface_variant;
    out->btn_hover_bg         = sc->secondary_container;
    out->btn_hover_fg         = sc->on_secondary_container;
    out->btn_active_bg        = sc->primary_container;
    out->btn_active_fg        = sc->on_primary_container;
    out->btn_close_hover_bg   = sc->error;
    out->btn_close_hover_fg   = sc->on_error;
    out->corner_radius_dp     = (uint32_t)UI_RADIUS_WINDOW;
    out->titlebar_h_dp        = (uint32_t)UI_CHROME_TITLEBAR_H;
    out->btn_size_dp          = (uint32_t)UI_CHROME_WIN_BTN_SIZE;
    out->btn_size_compact_dp  = (uint32_t)UI_CHROME_WIN_BTN_COMPACT;
    out->focus_ring_dp        = focus_ring_dp;
    out->pressed_alpha        = UI_STATE_ALPHA_PRESSED;
    out->dark_shadow          = dark ? 1u : 0u;
}

static bool ascii_streq_nocase(const char *a, const char *b)
{
    if (!a || !b) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') {
            ca = (char)(ca + ('a' - 'A'));
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (char)(cb + ('a' - 'A'));
        }
        if (ca != cb) {
            return false;
        }
    }
    return *a == '\0' && *b == '\0';
}

bool ui_theme_parse_seed(const char *name, ui_seed_t *out)
{
    if (!name || !out) {
        return false;
    }
    if (ascii_streq_nocase(name, "sage")) {
        *out = UI_SEED_SAGE;
        return true;
    }
    if (ascii_streq_nocase(name, "slate")) {
        *out = UI_SEED_SLATE;
        return true;
    }
    if (ascii_streq_nocase(name, "orchid")) {
        *out = UI_SEED_ORCHID;
        return true;
    }
    if (ascii_streq_nocase(name, "clay")) {
        *out = UI_SEED_CLAY;
        return true;
    }
    return false;
}

const char *ui_theme_seed_name(ui_seed_t seed)
{
    switch (seed) {
    case UI_SEED_SAGE:   return "sage";
    case UI_SEED_SLATE:  return "slate";
    case UI_SEED_ORCHID: return "orchid";
    case UI_SEED_CLAY:   return "clay";
    default:             return "sage";
    }
}
