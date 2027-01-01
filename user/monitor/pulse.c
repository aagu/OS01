#include "monitor_wm.h"
#include "options.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    int samples = -1;
    const char *wm_socket = NULL;
    const char *wm_title = NULL;
    const char *wm_probe = NULL;
    int wm_width = 0;
    int wm_height = 0;
    int wm_dark = 1;
    int wm_instance = 0;
    gfx_seed_t wm_seed = GFX_SEED_SAGE;
    monitor_wm_tab_t wm_tab = MONITOR_WM_TAB_OVERVIEW;
    const char *env_seed = getenv("OS01_THEME_SEED");
    if (env_seed && env_seed[0] != '\0') {
        (void)monitor_wm_theme_parse_seed(env_seed, &wm_seed);
    }
    const char *env_dark = getenv("OS01_THEME_DARK");
    if (env_dark && env_dark[0] != '\0') {
        wm_dark = (env_dark[0] == '0') ? 0 : 1;
    }
    /* ── arguments ─────────────────────────────────────────────── */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--samples") == 0) {
            if (i + 1 >= argc || monitor_parse_count(argv[i + 1], &samples) != 0) {
                fputs("pulse: --samples requires a positive count\n", stderr);
                return 2;
            }
            i++;
        } else if (strcmp(argv[i], "--socket") == 0) {
            if (i + 1 >= argc) {
                fputs("pulse: --socket requires a path\n", stderr);
                return 2;
            }
            wm_socket = argv[++i];
        } else if (strcmp(argv[i], "--title") == 0) {
            if (i + 1 >= argc) {
                fputs("pulse: --title requires a string\n", stderr);
                return 2;
            }
            wm_title = argv[++i];
        } else if (strcmp(argv[i], "--probe") == 0) {
            if (i + 1 >= argc) {
                fputs("pulse: --probe requires a path\n", stderr);
                return 2;
            }
            wm_probe = argv[++i];
        } else if (strcmp(argv[i], "--width") == 0) {
            if (i + 1 >= argc || monitor_parse_count(argv[i + 1], &wm_width) != 0) {
                fputs("pulse: --width requires a positive integer\n", stderr);
                return 2;
            }
            i++;
        } else if (strcmp(argv[i], "--height") == 0) {
            if (i + 1 >= argc || monitor_parse_count(argv[i + 1], &wm_height) != 0) {
                fputs("pulse: --height requires a positive integer\n", stderr);
                return 2;
            }
            i++;
        } else if (strcmp(argv[i], "--seed") == 0) {
            if (i + 1 >= argc || !monitor_wm_theme_parse_seed(argv[i + 1], &wm_seed)) {
                fputs("pulse: --seed expects sage|slate|orchid|clay\n", stderr);
                return 2;
            }
            i++;
        } else if (strcmp(argv[i], "--dark") == 0) {
            if (i + 1 >= argc || (strcmp(argv[i + 1], "0") && strcmp(argv[i + 1], "1"))) {
                fputs("pulse: --dark requires 0 or 1\n", stderr);
                return 2;
            }
            wm_dark = (strcmp(argv[++i], "0") == 0) ? 0 : 1;
        } else if (strcmp(argv[i], "--light") == 0) {
            wm_dark = 0;
        } else if (strcmp(argv[i], "--tab") == 0) {
            if (i + 1 >= argc || !monitor_wm_tab_parse(argv[i + 1], &wm_tab)) {
                fputs("pulse: --tab expects overview|cpu|procs\n", stderr);
                return 2;
            }
            i++;
        } else if (strcmp(argv[i], "--instance") == 0) {
            if (i + 1 >= argc || monitor_parse_count(argv[i + 1], &wm_instance) != 0) {
                fputs("pulse: --instance requires a positive integer\n", stderr);
                return 2;
            }
            i++;
        } else {
            fputs("pulse: unknown argument\n", stderr);
            return 2;
        }
    }

    const struct monitor_wm_config cfg = {
        .socket_path = wm_socket,
        .title = wm_title,
        .probe_path = wm_probe,
        .width = (uint32_t)wm_width,
        .height = (uint32_t)wm_height,
        .samples = samples,
        .seed = wm_seed,
        .dark = wm_dark,
        .initial_tab = wm_tab,
        .instance = (uint32_t)wm_instance,
    };
    return monitor_wm_run(&cfg);
}
