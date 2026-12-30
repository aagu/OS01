/* user/ui_gallery/gallery_model.c — State initialization & CLI arg parsing. */
#include "gallery_model.h"

#include <stdlib.h>
#include <string.h>

void gallery_model_init(gallery_model_t *m)
{
    if (!m) return;
    memset(m, 0, sizeof(*m));

    m->active_tab = 0;
    m->sub_tab = 0;
    m->switch_notify = true;
    m->switch_compact = false;
    m->check_sync = true;
    m->check_telemetry = false;
    m->radio_choice = 1;
    m->slider_volume = 64;
    m->chip_filter_md3 = true;
    m->chip_filter_utf8 = false;
    m->chip_input_tag = true;

    const char *init_name = "OS01 \xE6\xA1\x8C\xE9\x9D\xA2 Gallery";
    size_t nlen = strlen(init_name);
    if (nlen >= GALLERY_TF_CAP) nlen = GALLERY_TF_CAP - 1u;
    memcpy(m->name_buf, init_name, nlen);
    m->name_buf[nlen] = '\0';
    m->tf_name.buf = m->name_buf;
    m->tf_name.cap = GALLERY_TF_CAP;
    m->tf_name.len = nlen;
    m->tf_name.cursor = nlen;
    m->tf_name.sel_anchor = nlen;

    const char *init_search = "libui.so";
    size_t slen = strlen(init_search);
    memcpy(m->search_buf, init_search, slen + 1u);
    m->tf_search.buf = m->search_buf;
    m->tf_search.cap = GALLERY_TF_CAP;
    m->tf_search.len = slen;
    m->tf_search.cursor = slen;
    m->tf_search.sel_anchor = slen;

    m->selected_vlist_row = 2;
    m->seed = UI_SEED_SAGE;
    m->dark = false;
    m->scale_pct = 100u;
}

static ui_seed_t parse_seed(const char *s)
{
    if (!s) return UI_SEED_SAGE;
    if (strcmp(s, "slate") == 0)  return UI_SEED_SLATE;
    if (strcmp(s, "clay") == 0)   return UI_SEED_CLAY;
    if (strcmp(s, "orchid") == 0) return UI_SEED_ORCHID;
        return UI_SEED_SAGE;
}

void gallery_model_parse_args(gallery_model_t *m, int argc, char **argv)
{
    if (!m || !argv) return;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dark") == 0) {
            m->dark = true;
        } else if (strcmp(argv[i], "--light") == 0) {
            m->dark = false;
        } else if (strcmp(argv[i], "--open-dialog") == 0) {
            m->dialog_open = true;
        } else if (strcmp(argv[i], "--open-popover") == 0) {
            m->popover_open = true;
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            m->seed = parse_seed(argv[++i]);
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            int s = atoi(argv[++i]);
            if (s > 0) m->scale_pct = ui_clamp_scale_pct((uint32_t)s);
        } else if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
            int t = atoi(argv[++i]);
            if (t >= 0 && t < 4) m->active_tab = t;
        }
    }
}
