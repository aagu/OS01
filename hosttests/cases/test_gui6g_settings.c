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
#include "settings_model.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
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

    /* tty_sync == true also sets pending_wm_scale */
    m.pending_wm_scale = false;
    m.pending_wm_scale_pct = 0u;
    assert_true(settings_model_toggle_tty_sync(&m, 550ull) == 0);
    assert_true(m.cfg.tty_sync);
    assert_true(settings_model_set_scale(&m, 200u, 560ull) == 0);
    assert_true(m.pending_wm_scale);
    assert_true(m.pending_wm_scale_pct == 200u);
    /* Wait for /bin/setscale attempt to finish (missing on host -> exit 127) */
    for (int i = 0; i < 100 && m.job.active; i++) {
        if (!settings_model_poll_job(&m, 570ull + (uint64_t)i * 10ull)) sleep_ms(10);
    }

    /* Validation rejections */
    assert_true(settings_model_select_wallpaper(&m, "relative/path.png", 600ull) == -1);
    assert_true(settings_model_select_wallpaper(&m, "", 600ull) == -1);
    assert_true(settings_model_set_seed(&m, 4u, 600ull) == -1);
    assert_true(settings_model_set_focus_ring(&m, 3u, 600ull) == -1);
    assert_true(settings_model_set_scale(&m, 175u, 600ull) == -1);

    desktop_config_t loaded;
    assert_true(desktop_config_load(conf_path, &loaded) == 0);
    assert_true(loaded.theme_seed == 3u);
    assert_true(!loaded.dark_mode);
    assert_true(loaded.focus_ring_dp == 1u);
    assert_true(loaded.scale_pct == 200u);
    assert_true(loaded.tty_sync);
    assert_true(strcmp(loaded.wallpaper, "none") == 0);

    /* Confirm dialog state transitions */
    settings_model_request_confirm(&m, SETTINGS_CONFIRM_REBOOT);
    assert_true(m.confirm == SETTINGS_CONFIRM_REBOOT);
    settings_model_cancel_confirm(&m);
    assert_true(m.confirm == SETTINGS_CONFIRM_NONE);

    /* accept_confirm() resets confirm and guards missing /bin/reboot or /bin/poweroff */
    settings_model_request_confirm(&m, SETTINGS_CONFIRM_REBOOT);
    int rc = settings_model_accept_confirm(&m, 700ull);
    assert_true(m.confirm == SETTINGS_CONFIRM_NONE);
    if (access("/bin/reboot", F_OK) != 0) {
        assert_true(rc == -1);
        assert_true(m.snackbar_visible);
        assert_true(strstr(m.snackbar, "unavailable") != NULL);
    }

    /* Snackbar expires on tick */
    settings_model_show_snackbar(&m, "hello", 1000ull);
    assert_true(m.snackbar_visible);
    settings_model_tick(&m, 5000ull);
    assert_true(!m.snackbar_visible);

    settings_model_shutdown(&m);
    (void)unlink(conf_path);
    (void)rmdir(dir);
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

static void test_cli_edge_cases(void)
{
    settings_cli_config_t cli;

    /* 32-bit wraparound rejected */
    char *wrap_argv[] = { "settings", "--width", "4294968096" };
    assert_true(settings_cli_parse(3, wrap_argv, &cli) == -1);

    /* Negative, leading '+', leading whitespace rejected */
    char *neg_argv[] = { "settings", "--width", "-800" };
    assert_true(settings_cli_parse(3, neg_argv, &cli) == -1);
    char *plus_argv[] = { "settings", "--width", "+800" };
    assert_true(settings_cli_parse(3, plus_argv, &cli) == -1);
    char *ws_argv[] = { "settings", "--width", " 800" };
    assert_true(settings_cli_parse(3, ws_argv, &cli) == -1);

    /* Missing argument & unknown flag rejected */
    char *miss_argv[] = { "settings", "--socket" };
    assert_true(settings_cli_parse(2, miss_argv, &cli) == -1);
    char *unk_argv[] = { "settings", "--no-such-flag" };
    assert_true(settings_cli_parse(2, unk_argv, &cli) == -1);

    /* --light and --probe */
    char *lp_argv[] = { "settings", "--dark", "--light", "--probe", "/tmp/p.txt" };
    assert_true(settings_cli_parse(5, lp_argv, &cli) == 0);
    assert_true(cli.dark_explicit && !cli.dark_mode);
    assert_true(cli.probe_explicit && strcmp(cli.probe_path, "/tmp/p.txt") == 0);

    /* All 4 --section names + invalid section */
    const char *names[4] = { "appearance", "display", "services", "system" };
    settings_section_t secs[4] = {
        SETTINGS_SEC_APPEARANCE, SETTINGS_SEC_DISPLAY,
        SETTINGS_SEC_SERVICES, SETTINGS_SEC_SYSTEM
    };
    for (int i = 0; i < 4; i++) {
        char *sec_argv[] = { "settings", "--section", (char *)names[i] };
        assert_true(settings_cli_parse(3, sec_argv, &cli) == 0);
        assert_true(cli.initial_section == secs[i]);
    }
    char *bad_sec[] = { "settings", "--section", "unknown" };
    assert_true(settings_cli_parse(3, bad_sec, &cli) == -1);

    /* Shared env defaults: WM_SOCKET is normalized into defaults */
    assert_eq(0, setenv("WM_SOCKET", "unix:///tmp/s-env.sock", 1));
    settings_cli_defaults(&cli);
    assert_true(strcmp(cli.socket_path, "/tmp/s-env.sock") == 0);
    unsetenv("WM_SOCKET");
    settings_cli_defaults(&cli);
    assert_true(strcmp(cli.socket_path, "/tmp/wm.sock") == 0);
}

static void test_async_job_edge_cases(void)
{
    settings_cli_config_t cli;
    settings_cli_defaults(&cli);
    settings_model_t m;
    settings_model_init(&m, &cli);

    /* 1. WIFSIGNALED decoding (SIGTERM -> 128 + SIGTERM) */
    char *const sleep_argv[] = { "/bin/sleep", "10", NULL };
    assert_true(settings_model_start_job(&m, SETTINGS_JOB_CUSTOM, "sleeper", sleep_argv, 100ull) == 0);
    assert_true(m.job.pid > 0);
    assert_true(kill(m.job.pid, SIGTERM) == 0);

    bool done = false;
    for (int i = 0; i < 100 && !done; i++) {
        done = settings_model_poll_job(&m, 110ull + (uint64_t)i * 10ull);
        if (!done) sleep_ms(10);
    }
    assert_true(done);
    assert_true(!m.job.active);
    assert_true(m.job.last_failed);
    assert_true(m.job.last_exit_code == 128 + SIGTERM);

    /* 2. ECHILD / invalid pid recovery */
    m.job.active = true;
    m.job.pid = 999999; /* unlikely to be a child of this process */
    m.job.pipe_fd = -1;
    snprintf(m.job.label, sizeof(m.job.label), "ghost");
    done = settings_model_poll_job(&m, 200ull);
    assert_true(done);
    assert_true(!m.job.active);
    assert_true(m.job.pid == -1);
    assert_true(m.job.last_failed);
    assert_true(m.snackbar_visible);

    /* 3. settings_model_shutdown() reaps a sleeping child */
    assert_true(settings_model_start_job(&m, SETTINGS_JOB_CUSTOM, "shutdown-sleep", sleep_argv, 300ull) == 0);
    pid_t child_pid = m.job.pid;
    assert_true(child_pid > 0);
    settings_model_shutdown(&m);
    assert_true(!m.job.active);
    assert_true(m.job.pid == -1);
    int st = 0;
    assert_true(waitpid(child_pid, &st, WNOHANG) == -1);
}

HOST_CASE(HOSTTEST_SUITE_ID, cli_and_model_persistence, NULL, test_cli_and_model_persistence, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, cli_edge_cases, NULL, test_cli_edge_cases, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, async_command_runner_success_and_error_paths, NULL, test_async_command_runner_success_and_error_paths, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, async_job_edge_cases, NULL, test_async_job_edge_cases, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
