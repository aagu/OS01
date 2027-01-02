/* terminal_main.c — OS01 GUI windowed terminal emulator entry (libterm + libwm)
 *
 * Pure GUI entrypoint: owns CLI parsing for windowed libwm mode and delegates
 * immediately to terminal_wm_run(). Has zero /dev/fb, /dev/tty, or
 * terminal_display/terminal_render dependencies.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "terminal_fonts.h"
#include "terminal_scale.h"
#include "terminal_wm.h"
#include "terminal_wm_theme.h"

int main(int argc, char **argv)
{
    terminal_wm_config_t wm_cfg;
    memset(&wm_cfg, 0, sizeof(wm_cfg));
    wm_cfg.seed = UI_SEED_SAGE;
    wm_cfg.dark = 1;

    const char *env_seed = getenv("OS01_THEME_SEED");
    if (env_seed && env_seed[0] != '\0') {
        (void)term_wm_theme_parse_seed(env_seed, &wm_cfg.seed);
    }
    const char *env_dark = getenv("OS01_THEME_DARK");
    if (env_dark && env_dark[0] != '\0') {
        wm_cfg.dark = (env_dark[0] == '0') ? 0 : 1;
    }

    bool end_opts = false;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!end_opts) {
            if (strcmp(arg, "--") == 0) {
                end_opts = true;
                continue;
            } else if (strcmp(arg, "--winch-probe") == 0) {
                if (i + 2 >= argc) return 2;
                return terminal_winch_probe_run(argv[i + 1], atoi(argv[i + 2]));
            } else if (strcmp(arg, "--windowed") == 0) {
                /* Accepted for compatibility; terminal is always GUI windowed. */
                continue;
            } else if (strcmp(arg, "--socket") == 0 && i + 1 < argc) {
                wm_cfg.socket_path = argv[++i];
                continue;
            } else if (strcmp(arg, "--width") == 0 && i + 1 < argc) {
                wm_cfg.width = (uint32_t)strtoul(argv[++i], NULL, 10);
                continue;
            } else if (strcmp(arg, "--height") == 0 && i + 1 < argc) {
                wm_cfg.height = (uint32_t)strtoul(argv[++i], NULL, 10);
                continue;
            } else if (strcmp(arg, "--title") == 0 && i + 1 < argc) {
                wm_cfg.title = argv[++i];
                continue;
            } else if (strcmp(arg, "--exec") == 0 && i + 1 < argc) {
                wm_cfg.exec_cmd = argv[++i];
                continue;
            } else if (strcmp(arg, "--probe") == 0 && i + 1 < argc) {
                wm_cfg.probe_path = argv[++i];
                continue;
            } else if (strcmp(arg, "--seed") == 0 && i + 1 < argc) {
                if (term_wm_theme_parse_seed(argv[++i], &wm_cfg.seed)) {
                    wm_cfg.theme_pinned_by_cli = true;
                }
                continue;
            } else if (strcmp(arg, "--dark") == 0 && i + 1 < argc) {
                wm_cfg.dark = (strcmp(argv[++i], "0") == 0) ? 0 : 1;
                wm_cfg.theme_pinned_by_cli = true;
                continue;
            } else if (strcmp(arg, "--light") == 0) {
                wm_cfg.dark = 0;
                wm_cfg.theme_pinned_by_cli = true;
                continue;
            } else if (strcmp(arg, "--instance") == 0 && i + 1 < argc) {
                wm_cfg.instance = (uint32_t)strtoul(argv[++i], NULL, 10);
                continue;
            } else if (arg[0] == '-') {
                /* Unknown option: preserve legacy ignore behavior. */
                continue;
            }
        }
        /* First positional argument is the direct-exec target program; the
         * remaining argv entries (including NULL) are passed unchanged. */
        wm_cfg.exec_argv = &argv[i];
        break;
    }
    if (wm_cfg.exec_cmd && wm_cfg.exec_argv) {
        return 2;
    }

    const term_font_t *wm_font = term_font_for_scale(TERM_SCALE_PCT_100);
    if (!wm_font) {
        return 1;
    }
    return terminal_wm_run(&wm_cfg, wm_font);
}
