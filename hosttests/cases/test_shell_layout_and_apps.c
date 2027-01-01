/* @os01-test
 * id: test_shell_layout_and_apps
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: shell-core-suite
 * framework: none
 * scenarios: [gui.desktop.layout_and_apps]
 */
#define HOSTTEST_SUITE_ID shell_layout_and_apps
#include "test_framework.h"

#include "shell_apps.h"
#include "shell_cli.h"
#include "shell_layout.h"
#include "wm/wm_proto.h"

#include <string.h>

static void test_cli_privileged_fd_and_options(void)
{
    shell_cli_config_t cfg;
    char *argv_ok[] = {
        "wm_shell", "--shell-fd", "7", "--seed", "orchid",
        "--dark", "--high-contrast", "--probe", "/tmp/shell.probe",
    };
    assert_eq(0, shell_cli_parse(9, argv_ok, &cfg));
    assert_true(cfg.shell_fd_explicit);
    assert_eq(7, cfg.shell_fd);
    assert_eq((int)GFX_SEED_ORCHID, (int)cfg.seed);
    assert_true(cfg.dark_mode);
    assert_true(cfg.dark_explicit);
    assert_true(cfg.high_contrast);
    assert_true(cfg.probe_explicit);
    assert_eq(0, strcmp(cfg.probe_path, "/tmp/shell.probe"));

    int fd = -1;
    assert_eq(1, shell_cli_resolve_shell_fd(&cfg, "9", &fd));
    assert_eq(7, fd);

    /* Mutual exclusion: --shell-fd and --socket */
    char *argv_conflict[] = { "wm_shell", "--shell-fd", "5", "--socket", "/tmp/wm.sock" };
    assert_eq(-1, shell_cli_parse(5, argv_conflict, &cfg));

    /* Invalid fd < 3 */
    char *argv_bad_fd[] = { "wm_shell", "--shell-fd", "2" };
    assert_eq(-1, shell_cli_parse(3, argv_bad_fd, &cfg));

    /* Shared common parser: normalized socket and numeric seed alias */
    char *argv_common[] = { "wm_shell", "--socket", "unix:///tmp/shell.sock",
                            "--seed", "2", "--light" };
    assert_eq(0, shell_cli_parse(6, argv_common, &cfg));
    assert_true(cfg.socket_explicit);
    assert_eq(0, strcmp(cfg.socket_path, "/tmp/shell.sock"));
    assert_eq((int)GFX_SEED_ORCHID, (int)cfg.seed);
    assert_true(cfg.dark_explicit && !cfg.dark_mode);
    char *argv_tcp[] = { "wm_shell", "--socket", "tcp://127.0.0.1:9" };
    assert_eq(-1, shell_cli_parse(3, argv_tcp, &cfg));

    /* Env WM_SHELL_FD fallback & malformed rejection */
    char *argv_empty[] = { "wm_shell" };
    assert_eq(0, shell_cli_parse(1, argv_empty, &cfg));
    assert_eq(0, shell_cli_resolve_shell_fd(&cfg, NULL, &fd));
    assert_eq(-1, fd);
    assert_eq(1, shell_cli_resolve_shell_fd(&cfg, "11", &fd));
    assert_eq(11, fd);
    assert_eq(-1, shell_cli_resolve_shell_fd(&cfg, "2", &fd));
    assert_eq(-1, shell_cli_resolve_shell_fd(&cfg, "abc", &fd));

    /* OS01_SCALE clamp to [100, 300] via gui_clamp_scale_pct() */
    assert_eq(100u, shell_cli_resolve_scale_pct(NULL));
    assert_eq(100u, shell_cli_resolve_scale_pct("50"));
    assert_eq(150u, shell_cli_resolve_scale_pct("150"));
    assert_eq(300u, shell_cli_resolve_scale_pct("300"));
    assert_eq(300u, shell_cli_resolve_scale_pct("450"));
    assert_eq(100u, shell_cli_resolve_scale_pct("invalid"));
}

static void test_apps_catalog_matching_and_filtering(void)
{
    assert_eq((int)SHELL_APP_TERMINAL, (int)shell_app_match_title("Terminal - /bin/sh"));
    assert_eq(0, strcmp(g_shell_apps[SHELL_APP_MONITOR].exec_path, "/bin/pulse"));
    assert_eq((int)SHELL_APP_MONITOR, (int)shell_app_match_title("OS01 CPU Monitor"));
    assert_eq((int)SHELL_APP_FILES, (int)shell_app_match_title("文件管理器"));
    assert_eq((int)SHELL_APP_PACKAGES, (int)shell_app_match_title("ospkg packages"));
    assert_eq((int)SHELL_APP_SETTINGS, (int)shell_app_match_title("System Settings"));
    assert_eq((int)SHELL_APP_UNKNOWN, (int)shell_app_match_title("wm_demo"));
    assert_eq((int)SHELL_APP_UNKNOWN, (int)shell_app_match_title(""));

    shell_app_id_t ids[SHELL_APP_COUNT];
    assert_eq(SHELL_APP_COUNT, (uint32_t)shell_app_filter("", ids, SHELL_APP_COUNT));
    assert_eq(1u, (uint32_t)shell_app_filter("term", ids, SHELL_APP_COUNT));
    assert_eq((int)SHELL_APP_TERMINAL, (int)ids[0]);
    assert_eq(1u, (uint32_t)shell_app_filter("OSPKG", ids, SHELL_APP_COUNT));
    assert_eq((int)SHELL_APP_PACKAGES, (int)ids[0]);
    assert_eq(0u, (uint32_t)shell_app_filter("nonexistent_xyz", ids, SHELL_APP_COUNT));

    /* Mobile dock pins exactly 3 apps (Terminal, Monitor, Files) alongside All Apps */
    assert_eq(3u, (uint32_t)shell_app_pinned(SHELL_PIN_MOBILE, ids, SHELL_APP_COUNT));
    assert_eq(3u, (uint32_t)shell_app_pinned(SHELL_PIN_DESKTOP, ids, SHELL_APP_COUNT));
    assert_eq(5u, (uint32_t)shell_app_pinned(SHELL_PIN_COMPACT, ids, SHELL_APP_COUNT));
}

static void assert_spec_valid_wire(const shell_surface_spec_t *spec, uint32_t sw, uint32_t sh)
{
    wm_req_create_layer_surface_v2_t req;
    assert_true(spec->active);
    shell_layout_spec_to_wire_req(spec, &req);
    assert_eq(0, wm_proto_validate_layer_v2(&req, sw, sh));
}

static void test_three_form_factors_layer_v2_validation(void)
{
    shell_chrome_layout_t layout;
    shell_surface_spec_t ov;

    /* 1. Desktop 1280x720 @ 100% (no TopBar, aligned with Shell 03 prototype) */
    assert_eq((int)SHELL_FORM_DESKTOP, (int)shell_layout_derive_form_factor(1280u, 100u));
    shell_layout_compute_chrome(1280u, 720u, 100u, SHELL_FORM_DESKTOP, &layout);
    assert_true(!layout.chrome[SHELL_SURFACE_TOPBAR].active);
    assert_spec_valid_wire(&layout.chrome[SHELL_SURFACE_PRIMARY_BAR], 1280u, 720u);
    assert_spec_valid_wire(&layout.chrome[SHELL_SURFACE_STATUS_PILL], 1280u, 720u);
    assert_true(!layout.chrome[SHELL_SURFACE_MOBILE_HOME].active);

    /* Desktop dock: margin_bottom=0, height=exclusive_zone=62, input_rect height=54 */
    assert_eq(0u, layout.chrome[SHELL_SURFACE_PRIMARY_BAR].params.margin_bottom);
    assert_eq(62u, layout.chrome[SHELL_SURFACE_PRIMARY_BAR].height);
    assert_eq(62u, layout.chrome[SHELL_SURFACE_PRIMARY_BAR].params.exclusive_zone);
    assert_true(layout.chrome[SHELL_SURFACE_PRIMARY_BAR].has_input_rect);
    assert_eq(54u, layout.chrome[SHELL_SURFACE_PRIMARY_BAR].input_h);

    /* Desktop Launcher uses BOTTOM-only anchor for WM auto-centering */
    shell_layout_compute_overlay(&layout, SHELL_OVERLAY_LAUNCHER, &ov);
    assert_spec_valid_wire(&ov, 1280u, 720u);
    assert_eq(WM_LAYER_ANCHOR_BOTTOM, ov.params.anchor);
    assert_eq(WM_SURFACE_FLAG_AUTO_DISMISS, ov.params.flags);

    shell_layout_compute_overlay(&layout, SHELL_OVERLAY_CONTROL, &ov);
    assert_spec_valid_wire(&ov, 1280u, 720u);
    shell_layout_compute_overlay(&layout, SHELL_OVERLAY_OVERVIEW, &ov);
    assert_spec_valid_wire(&ov, 1280u, 720u);

    /* 2. Compact 7" 1280x720 @ 150% (853x480 dp) */
    assert_eq((int)SHELL_FORM_COMPACT, (int)shell_layout_derive_form_factor(1280u, 150u));
    shell_layout_compute_chrome(1280u, 720u, 150u, SHELL_FORM_COMPACT, &layout);
    assert_spec_valid_wire(&layout.chrome[SHELL_SURFACE_TOPBAR], 1280u, 720u);
    assert_spec_valid_wire(&layout.chrome[SHELL_SURFACE_PRIMARY_BAR], 1280u, 720u);
    assert_true(!layout.chrome[SHELL_SURFACE_STATUS_PILL].active);
    assert_true(!layout.chrome[SHELL_SURFACE_MOBILE_HOME].active);

    /* Safe area: left>=114px (76dp), top>=60px (40dp), w=1154px (769dp), h=648px (432dp) */
    assert_eq(114, layout.safe_area.x);
    assert_eq(60, layout.safe_area.y);
    assert_eq(1154, layout.safe_area.w);
    assert_eq(648, layout.safe_area.h);

    for (int k = SHELL_OVERLAY_LAUNCHER; k <= SHELL_OVERLAY_CONTROL; k++) {
        shell_layout_compute_overlay(&layout, (shell_overlay_kind_t)k, &ov);
        assert_spec_valid_wire(&ov, 1280u, 720u);
        assert_true(ov.width <= 1154u);
        assert_true(ov.height <= 648u);
        assert_true(ov.params.margin_top >= 60u);
    }

    /* 3. Mobile 390x844 @ 100% */
    assert_eq((int)SHELL_FORM_MOBILE, (int)shell_layout_derive_form_factor(390u, 100u));
    shell_layout_compute_chrome(390u, 844u, 100u, SHELL_FORM_MOBILE, &layout);
    assert_spec_valid_wire(&layout.chrome[SHELL_SURFACE_TOPBAR], 390u, 844u);
    assert_spec_valid_wire(&layout.chrome[SHELL_SURFACE_PRIMARY_BAR], 390u, 844u);
    assert_spec_valid_wire(&layout.chrome[SHELL_SURFACE_MOBILE_HOME], 390u, 844u);
    assert_eq(36u, layout.chrome[SHELL_SURFACE_TOPBAR].height);
    assert_eq(54u, layout.chrome[SHELL_SURFACE_PRIMARY_BAR].height);
    assert_eq(754u, layout.chrome[SHELL_SURFACE_MOBILE_HOME].height);

    for (int k = SHELL_OVERLAY_LAUNCHER; k <= SHELL_OVERLAY_CONTROL; k++) {
        shell_layout_compute_overlay(&layout, (shell_overlay_kind_t)k, &ov);
        assert_spec_valid_wire(&ov, 390u, 844u);
    }
}

static void test_memory_budget_and_oom_rejection(void)
{
    shell_budget_t b;
    shell_budget_init(&b, SHELL_BUDGET_MAX_BYTES);
    assert_eq(0u, (uint32_t)b.used_bytes);

    /* Desktop 1280x720 chrome + Overview = 6.24 MiB < 16 MiB */
    assert_true(shell_budget_try_reserve(&b, 1280u, 32u));
    assert_true(shell_budget_try_reserve(&b, 372u, 62u));
    assert_true(shell_budget_try_reserve(&b, 148u, 44u));
    assert_true(shell_budget_try_reserve(&b, 1232u, 602u));
    assert_true(b.used_bytes < SHELL_BUDGET_MAX_BYTES);

    /* Oversized allocation must be rejected without modifying used_bytes */
    uint64_t before = b.used_bytes;
    assert_true(!shell_budget_try_reserve(&b, 2000u, 1000u));
    assert_true(b.used_bytes == before);

    /* Full release returns to 0 */
    shell_budget_release(&b, 1232u, 602u);
    shell_budget_release(&b, 148u, 44u);
    shell_budget_release(&b, 372u, 62u);
    shell_budget_release(&b, 1280u, 32u);
    assert_true(b.used_bytes == 0ull);
}

HOST_CASE(HOSTTEST_SUITE_ID, cli_privileged_fd_and_options, NULL, test_cli_privileged_fd_and_options, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, apps_catalog_matching_and_filtering, NULL, test_apps_catalog_matching_and_filtering, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, three_form_factors_layer_v2_validation, NULL, test_three_form_factors_layer_v2_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, memory_budget_and_oom_rejection, NULL, test_memory_budget_and_oom_rejection, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
