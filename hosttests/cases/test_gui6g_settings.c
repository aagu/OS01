/* @os01-test
 * id: test_gui6g_settings
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: gui6g-settings
 * framework: none
 * scenarios: [gui.gui6g.settings_model_and_layout]
 */
#define HOSTTEST_SUITE_ID gui6g_settings
#include "test_framework.h"

#include "settings_cli.h"
#include "settings_layout.h"
#include "settings_model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void sleep_ms(long ms)
{
    struct timespec ts = { 0, ms * 1000000l };
    (void)nanosleep(&ts, NULL);
}

static void test_cli_and_model_persistence(void)
{
    char dir[] = "/tmp/os01-gui6g-set.XXXXXX";
    assert_true(mkdtemp(dir) != NULL);
    char conf_path[256];
    snprintf(conf_path, sizeof(conf_path), "%s/os01-desktop.conf", dir);

    char *argv[] = {
        "settings", "--socket", "unix:///tmp/wm-test.sock",
        "--width", "900", "--height", "600",
        "--scale", "125", "--seed", "orchid", "--dark",
        "--config", conf_path, "--section", "display"
    };
    settings_cli_config_t cli;
    assert_true(settings_cli_parse((int)(sizeof(argv) / sizeof(argv[0])), argv, &cli) == 0);
    assert_true(strcmp(cli.socket_path, "/tmp/wm-test.sock") == 0);
    assert_true(cli.width == 900u && cli.height == 600u);
    assert_true(cli.scale_pct == 125u);
    assert_true(cli.seed == GFX_SEED_ORCHID);
    assert_true(cli.dark_mode);
    assert_true(cli.initial_section == SETTINGS_SEC_DISPLAY);

    /* Invalid option rejected */
    char *bad_argv[] = { "settings", "--scale", "133" };
    assert_true(settings_cli_parse(3, bad_argv, &cli) == -1);

    /* Model state mutations persist atomically */
    settings_cli_parse((int)(sizeof(argv) / sizeof(argv[0])), argv, &cli);
    settings_model_t m;
    settings_model_init(&m, &cli);
    assert_true(m.section == SETTINGS_SEC_DISPLAY);
    assert_true(m.cfg.scale_pct == 125u);

    assert_true(settings_model_set_seed(&m, 3u, 100ull) == 0); /* clay */
    assert_true(settings_model_toggle_dark(&m, 200ull) == 0);  /* light */
    assert_true(settings_model_set_focus_ring(&m, 1u, 300ull) == 0);
    assert_true(settings_model_select_wallpaper(&m, "none", 400ull) == 0);
    assert_true(settings_model_set_scale(&m, 150u, 500ull) == 0);
    assert_true(m.pending_wm_scale);
    assert_true(m.pending_wm_scale_pct == 150u);

    desktop_config_t loaded;
    assert_true(desktop_config_load(conf_path, &loaded) == 0);
    assert_true(loaded.theme_seed == 3u);
    assert_true(!loaded.dark_mode);
    assert_true(loaded.focus_ring_dp == 1u);
    assert_true(loaded.scale_pct == 150u);
    assert_true(strcmp(loaded.wallpaper, "none") == 0);

    /* Confirm dialog state transitions */
    settings_model_request_confirm(&m, SETTINGS_CONFIRM_REBOOT);
    assert_true(m.confirm == SETTINGS_CONFIRM_REBOOT);
    settings_model_cancel_confirm(&m);
    assert_true(m.confirm == SETTINGS_CONFIRM_NONE);

    /* Snackbar expires on tick */
    settings_model_show_snackbar(&m, "hello", 1000ull);
    assert_true(m.snackbar_visible);
    settings_model_tick(&m, 5000ull);
    assert_true(!m.snackbar_visible);

    settings_model_shutdown(&m);
    (void)unlink(conf_path);
    (void)rmdir(dir);
}

static void test_three_form_factor_layout_and_hit_test(void)
{
    settings_cli_config_t cli;
    settings_cli_defaults(&cli);
    settings_model_t m;
    settings_model_init(&m, &cli);

    /* Wide: 860x560 @ 100% -> logical 860 >= 600 */
    settings_layout_t wide;
    settings_layout_compute(&m, 860u, 560u, 100u, &wide);
    assert_true(wide.form == SETTINGS_FORM_WIDE);
    settings_hit_result_t h = settings_layout_hit_test(
        &m, &wide,
        wide.nav_items[SETTINGS_SEC_DISPLAY].x + 8,
        wide.nav_items[SETTINGS_SEC_DISPLAY].y + 8);
    assert_true(h.kind == SETTINGS_HIT_NAV && h.index == (int32_t)SETTINGS_SEC_DISPLAY);

    /* Compact: 500x500 @ 100% -> 420 <= 500 < 600 */
    settings_layout_t compact;
    settings_layout_compute(&m, 500u, 500u, 100u, &compact);
    assert_true(compact.form == SETTINGS_FORM_COMPACT);

    /* Mobile: 390x700 @ 100% -> < 420, touch targets >= 44 dp */
    settings_layout_t mobile;
    settings_layout_compute(&m, 390u, 700u, 100u, &mobile);
    assert_true(mobile.form == SETTINGS_FORM_MOBILE);
    assert_true(mobile.nav_items[0].h >= 44);
    assert_true(mobile.seed_chips[0].h >= 44);
    assert_true(mobile.dark_toggle.h >= 44);
    assert_true(mobile.dialog_ok.h >= 44);

    /* Dialog intercepts hits when active */
    settings_model_request_confirm(&m, SETTINGS_CONFIRM_POWEROFF);
    h = settings_layout_hit_test(&m, &mobile,
                                 mobile.nav_items[0].x + 5,
                                 mobile.nav_items[0].y + 5);
    assert_true(h.kind == SETTINGS_HIT_NONE);
    h = settings_layout_hit_test(&m, &mobile,
                                 mobile.dialog_ok.x + 5,
                                 mobile.dialog_ok.y + 5);
    assert_true(h.kind == SETTINGS_HIT_CONFIRM_OK);

    settings_model_shutdown(&m);
}

static void test_async_command_runner_success_and_error_paths(void)
{
    settings_cli_config_t cli;
    settings_cli_defaults(&cli);
    settings_model_t m;
    settings_model_init(&m, &cli);

    /* 1. Success path: /bin/sh -c "printf '1024x768\n1600x900 *\n'" as SETRES_LIST */
    char *const ok_argv[] = { "/bin/sh", "-c", "printf '1024x768\\n1600x900 *\\n'", NULL };
    assert_true(settings_model_start_job(&m, SETTINGS_JOB_SETRES_LIST, "setres -l", ok_argv, 100ull) == 0);
    assert_true(m.job.active);

    /* Concurrent job rejected while active */
    char *const dup_argv[] = { "/bin/true", NULL };
    assert_true(settings_model_start_job(&m, SETTINGS_JOB_CUSTOM, "dup", dup_argv, 110ull) == -1);

    bool done = false;
    for (int i = 0; i < 100 && !done; i++) {
        done = settings_model_poll_job(&m, 200ull + (uint64_t)i * 10ull);
        if (!done) sleep_ms(10);
    }
    assert_true(done);
    assert_true(!m.job.active);
    assert_true(!m.job.last_failed);
    assert_true(m.job.last_exit_code == 0);
    assert_true(m.display_modes.count == 2u);
    assert_true(m.display_modes.has_current);
    assert_true(m.display_modes.current_w == 1600u && m.display_modes.current_h == 900u);

    /* 2. Non-zero exit error path */
    char *const fail_argv[] = { "/bin/sh", "-c", "exit 7", NULL };
    assert_true(settings_model_start_job(&m, SETTINGS_JOB_BUGREPORT, "bugreport", fail_argv, 500ull) == 0);
    done = false;
    for (int i = 0; i < 100 && !done; i++) {
        done = settings_model_poll_job(&m, 600ull + (uint64_t)i * 10ull);
        if (!done) sleep_ms(10);
    }
    assert_true(done);
    assert_true(m.job.last_failed);
    assert_true(m.job.last_exit_code == 7);
    assert_true(m.snackbar_visible);
    assert_true(strstr(m.snackbar, "failed") != NULL);

    /* 3. Missing executable -> child exits 127 */
    char *const missing_argv[] = { "/nonexistent/os01-missing-cmd", NULL };
    assert_true(settings_model_start_job(&m, SETTINGS_JOB_CUSTOM, "missing", missing_argv, 900ull) == 0);
    done = false;
    for (int i = 0; i < 100 && !done; i++) {
        done = settings_model_poll_job(&m, 1000ull + (uint64_t)i * 10ull);
        if (!done) sleep_ms(10);
    }
    assert_true(done);
    assert_true(m.job.last_failed);
    assert_true(m.job.last_exit_code == 127);

    settings_model_shutdown(&m);
}

HOST_CASE(HOSTTEST_SUITE_ID, cli_and_model_persistence, NULL, test_cli_and_model_persistence, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, three_form_factor_layout_and_hit_test, NULL, test_three_form_factor_layout_and_hit_test, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, async_command_runner_success_and_error_paths, NULL, test_async_command_runner_success_and_error_paths, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
