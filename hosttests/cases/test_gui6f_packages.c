/* @os01-test
 * id: test_gui6f_packages
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: gui6f-packages
 * framework: none
 * scenarios: [gui.gui6f.packages_parse_and_proc]
 */
#define HOSTTEST_SUITE_ID gui6f_packages
#include "test_framework.h"

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pkg_cli.h"
#include "pkg_layout.h"
#include "pkg_model.h"
#include "pkg_parse.h"
#include "pkg_proc.h"

static void test_cli(void) {
    pkg_cli_config_t cfg;
    char err[128] = {0};
    char *argv[] = {
        (char *)"packages",
        (char *)"--ospkg-bin", (char *)"/tmp/mock-ospkg",
        (char *)"--root", (char *)"/mnt/sys",
        (char *)"--width", (char *)"800",
        (char *)"--height", (char *)"600",
        (char *)"--scale", (char *)"125",
        (char *)"--dark",
    };
    assert_eq(0, pkg_cli_parse(12, argv, &cfg, err, sizeof(err)));
    assert_true(strcmp(cfg.ospkg_bin, "/tmp/mock-ospkg") == 0);
    assert_true(cfg.has_root_dir && strcmp(cfg.root_dir, "/mnt/sys") == 0);
    assert_eq(800u, cfg.width);
    assert_eq(600u, cfg.height);
    assert_eq(125u, cfg.scale_pct);
    assert_true(cfg.dark_mode_set && cfg.dark_mode);

    char title[PKG_PATH_MAX + 32];
    pkg_cli_format_title(&cfg, title, sizeof(title));
    assert_true(strcmp(title, "Packages - /mnt/sys") == 0);

    /* --help */
    char *help_argv[] = { (char *)"packages", (char *)"--help" };
    assert_eq(0, pkg_cli_parse(2, help_argv, &cfg, err, sizeof(err)));
    assert_true(cfg.show_help);

    /* Unknown flag */
    char *unk_argv[] = { (char *)"packages", (char *)"--bogus" };
    assert_true(pkg_cli_parse(2, unk_argv, &cfg, err, sizeof(err)) != 0);

    /* Missing value */
    char *miss_argv[] = { (char *)"packages", (char *)"--root" };
    assert_true(pkg_cli_parse(2, miss_argv, &cfg, err, sizeof(err)) != 0);

    /* Invalid numbers: below min, negative, leading whitespace, non-numeric */
    char *bad_w[] = { (char *)"packages", (char *)"--width", (char *)"100" };
    assert_true(pkg_cli_parse(3, bad_w, &cfg, err, sizeof(err)) != 0);

    char *neg_w[] = { (char *)"packages", (char *)"--width", (char *)"-500" };
    assert_true(pkg_cli_parse(3, neg_w, &cfg, err, sizeof(err)) != 0);

    char *ws_w[] = { (char *)"packages", (char *)"--width", (char *)" 640" };
    assert_true(pkg_cli_parse(3, ws_w, &cfg, err, sizeof(err)) != 0);

    char *nan_s[] = { (char *)"packages", (char *)"--scale", (char *)"abc" };
    assert_true(pkg_cli_parse(3, nan_s, &cfg, err, sizeof(err)) != 0);

    char *neg_seed[] = { (char *)"packages", (char *)"--seed", (char *)"-1" };
    assert_true(pkg_cli_parse(3, neg_seed, &cfg, err, sizeof(err)) != 0);
}

static void test_parsers(void) {
    const char *list_out =
        "busybox              1.36.1       user     [installed]\r\n"
        "desktop              0.9.0        system   [upgradable: 0.9.0 -> 0.10.0]\r\n"
        "sqlite3              3.45.0       lib      [available]\n"
        "foo[bar]             1.0.0        user     [installed]\n"
        "badstatus            1.0.0        user     [unknown]\n"
        "too-few              1.0.0        [installed]\n"
        "\n"
        "invalid line without brackets\n";
    pkg_list_t list;
    pkg_parse_list_text(list_out, &list);
    assert_eq(4u, (unsigned)list.count);
    assert_eq(3u, (unsigned)list.installed_count);
    assert_eq(1u, (unsigned)list.upgradable_count);
    assert_eq(1u, (unsigned)list.available_count);

    assert_true(strcmp(list.items[0].name, "busybox") == 0);
    assert_eq((int)PKG_STATUS_INSTALLED, (int)list.items[0].status);
    assert_true(strcmp(list.items[1].name, "desktop") == 0);
    assert_eq((int)PKG_STATUS_UPGRADABLE, (int)list.items[1].status);
    assert_true(strcmp(list.items[1].avail_version, "0.10.0") == 0);
    assert_true(strcmp(list.items[2].name, "sqlite3") == 0);
    assert_eq((int)PKG_STATUS_AVAILABLE, (int)list.items[2].status);
    assert_true(strcmp(list.items[3].name, "foo[bar]") == 0);
    assert_eq((int)PKG_STATUS_INSTALLED, (int)list.items[3].status);

    /* Filter and query matching */
    assert_true(pkg_item_matches_filter(&list.items[0], PKG_FILTER_INSTALLED, ""));
    assert_true(pkg_item_matches_filter(&list.items[1], PKG_FILTER_INSTALLED, ""));
    assert_true(!pkg_item_matches_filter(&list.items[2], PKG_FILTER_INSTALLED, ""));
    assert_true(pkg_item_matches_filter(&list.items[2], PKG_FILTER_AVAILABLE, ""));
    assert_true(!pkg_item_matches_filter(&list.items[0], PKG_FILTER_AVAILABLE, ""));
    assert_true(pkg_item_matches_filter(&list.items[1], PKG_FILTER_ALL, "SYS"));
    assert_true(pkg_item_matches_filter(&list.items[2], PKG_FILTER_ALL, "3.45"));

    const char *files_out =
        "file\trootfs\t/bin/files\troot:root\t0755\tabcdef\t12345\t-\tmanaged\r\n"
        "symlink\trootfs\t/bin/sh\troot:root\t/bin/busybox\t-\t0\t-\tmanaged\n"
        "file\trootfs\t/etc/pkg.conf\troot:root\t0644\t123456\t512\t-\tconfig\n"
        "file\trootfs\t/bad/neg\troot:root\t0644\t123\t-5\t-\tmanaged\n"
        "file\trootfs\t/bad/alpha\troot:root\t0644\t123\t12abc\t-\tmanaged\n"
        "file\trootfs\t/bad/empty\troot:root\t0644\t123\t\t-\tmanaged\n"
        "dir\trootfs\t/bin\troot:root\t0755\t-\t0\t-\tmanaged\n"
        "malformed\trow\n";
    pkg_file_list_t fl;
    pkg_parse_files_text(files_out, &fl);
    assert_eq(3u, (unsigned)fl.count);
    assert_eq((int)PKG_FILE_REGULAR, (int)fl.entries[0].kind);
    assert_true(strcmp(fl.entries[0].path, "/bin/files") == 0);
    assert_eq(12345ULL, (unsigned long long)fl.entries[0].size);
    assert_eq((int)PKG_FILE_SYMLINK, (int)fl.entries[1].kind);
    assert_true(strcmp(fl.entries[1].mode_or_target, "/bin/busybox") == 0);
    assert_true(strcmp(fl.entries[2].disp, "config") == 0);

    /* pkg_format_size boundaries */
    char szbuf[32];
    pkg_format_size(0ULL, szbuf, sizeof(szbuf));
    assert_true(strcmp(szbuf, "0 B") == 0);
    pkg_format_size(1023ULL, szbuf, sizeof(szbuf));
    assert_true(strcmp(szbuf, "1023 B") == 0);
    pkg_format_size(1024ULL, szbuf, sizeof(szbuf));
    assert_true(strcmp(szbuf, "1.0 KiB") == 0);
    pkg_format_size(1024ULL * 1024ULL, szbuf, sizeof(szbuf));
    assert_true(strcmp(szbuf, "1.0 MiB") == 0);

    /* All 9 verify tags with CRLF and malformed lines */
    const char *verify_out =
        "missing\tdesktop\t/bin/files\r\n"
        "type-mismatch\tdesktop\t/bin/sh\r\n"
        "unreadable\tdesktop\t/etc/shadow\n"
        "modified\tdesktop\t/bin/packages\n"
        "mode-mismatch\tdesktop\t/bin/wm\n"
        "modified-config\tdesktop\t/etc/wm.conf\n"
        "missing-list\toldpkg\r\n"
        "invalid-list\tbadpkg\n"
        "untrusted-list\txpkg\r\n"
        "unknown-tag\tfoo\n"
        "no-tab-line\n";
    pkg_verify_summary_t sum;
    pkg_parse_verify_text(verify_out, &sum);
    assert_eq(9u, sum.total);
    for (int t = PKG_VERIFY_TAG_MISSING; t < PKG_VERIFY_TAG_COUNT; t++) {
        assert_eq(1u, sum.by_tag[t]);
    }

    assert_true(strstr(pkg_exit_code_message(PKG_OSPKG_ERR_LOCK), "lock") != NULL);
    assert_true(strstr(pkg_exit_code_message(PKG_OSPKG_ERR_RECOVER), "recover") != NULL);
}

static void test_log_ring_wraparound_and_model(void) {
    /* 1. Buffer wrap-around before PKG_LOG_MAX_LINES is reached:
     *    300 lines of ~400 bytes = ~120 KiB > 64 KiB buffer. */
    pkg_log_ring_t ring;
    pkg_log_ring_init(&ring);
    char line[420];
    char pad[360];
    memset(pad, 'X', sizeof(pad));
    pad[sizeof(pad) - 1u] = '\0';

    for (uint32_t i = 0; i < 300u; i++) {
        snprintf(line, sizeof(line), "wrap-%04u:%s", i, pad);
        pkg_log_ring_append(&ring, line, (i % 7u) == 0u);
    }
    uint32_t cnt = pkg_log_ring_count(&ring);
    assert_true(cnt > 0u && cnt < 300u);

    char out[512];
    bool is_err = false;
    uint32_t first_idx = 300u - cnt;
    for (uint32_t k = 0; k < cnt; k++) {
        char expect[32];
        snprintf(expect, sizeof(expect), "wrap-%04u:", first_idx + k);
        assert_true(pkg_log_ring_get(&ring, k, out, sizeof(out), &is_err));
        assert_true(strncmp(out, expect, strlen(expect)) == 0);
        assert_eq(strlen(expect) + sizeof(pad) - 1u, strlen(out));
        assert_eq(((first_idx + k) % 7u) == 0u, is_err);
    }

    /* 2. Line-count wrap-around with > 64 KiB payload */
    pkg_log_ring_init(&ring);
    for (uint32_t i = 0; i < 700u; i++) {
        snprintf(line, sizeof(line),
                 "log-entry-%04u: padding-payload-to-exercise-64k-wrap-around-0123456789abcdef0123456789abcdef",
                 i);
        pkg_log_ring_append(&ring, line, (i % 5u) == 0u);
    }
    assert_eq(PKG_LOG_MAX_LINES, pkg_log_ring_count(&ring));
    assert_true(pkg_log_ring_get(&ring, 0u, out, sizeof(out), &is_err));
    assert_true(strstr(out, "log-entry-0188") != NULL);
    assert_true(pkg_log_ring_get(&ring, PKG_LOG_MAX_LINES - 1u, out, sizeof(out), &is_err));
    assert_true(strstr(out, "log-entry-0699") != NULL);
    assert_true(!is_err);

    /* 3. Model lifecycle */
    pkg_model_t m;
    pkg_model_init(&m);
    const char *sample =
        "alpha 1.0 user [installed]\n"
        "beta  2.0 system [upgradable: 2.0 -> 2.1]\n"
        "gamma 3.0 lib [available]\n";
    pkg_model_on_proc_done(&m, PKG_JOB_LIST, "", PKG_OSPKG_OK, sample, 1000ULL);
    assert_eq(3u, (unsigned)m.filtered_count);
    /* LIST completion auto-queues FILES for selected installed item alpha */
    assert_true(m.has_pending_job && m.pending_kind == PKG_JOB_FILES);
    assert_true(strcmp(m.pending_pkg, "alpha") == 0);
    m.has_pending_job = false;

    /* Populate detail_files for alpha, then refresh LIST -> stale files cleared */
    pkg_model_on_proc_done(&m, PKG_JOB_FILES, "alpha", PKG_OSPKG_OK,
                           "file\trootfs\t/bin/alpha\troot:root\t0755\tabc\t10\t-\tmanaged\n",
                           1100ULL);
    assert_eq(1u, (unsigned)m.detail_files.count);
    pkg_model_on_proc_done(&m, PKG_JOB_LIST, "", PKG_OSPKG_OK, sample, 1200ULL);
    assert_eq(0u, (unsigned)m.detail_files.count);
    m.has_pending_job = false;

    pkg_model_set_filter(&m, PKG_FILTER_UPGRADABLE);
    assert_eq(1u, (unsigned)m.filtered_count);
    assert_true(strcmp(pkg_model_selected_item(&m)->name, "beta") == 0);

    pkg_model_set_filter(&m, PKG_FILTER_ALL);
    m.search_focused = true;
    pkg_model_search_key(&m, 0, 'G');
    pkg_model_search_key(&m, 0, 'a');
    assert_eq(1u, (unsigned)m.filtered_count);
    assert_true(strcmp(pkg_model_selected_item(&m)->name, "gamma") == 0);

    /* Selecting an AVAILABLE package must NOT request ospkg files */
    m.has_pending_job = false;
    pkg_model_select_row(&m, 0);
    assert_true(!m.has_pending_job);

    /* Clear search and test job_running guard when selecting beta while busy */
    pkg_model_search_key(&m, 0x1Bu, 27);
    assert_eq(3u, (unsigned)m.filtered_count);
    pkg_model_on_proc_started(&m, PKG_JOB_INSTALL, "ospkg install gamma");
    m.has_pending_job = false;
    pkg_model_request_job(&m, PKG_JOB_VERIFY, "");
    assert_true(!m.has_pending_job);
    pkg_model_open_dialog(&m, PKG_DIALOG_CONFIRM_REMOVE, "alpha");
    assert_eq((int)PKG_DIALOG_NONE, (int)m.dialog);
    pkg_model_select_row(&m, 1); /* beta while busy */
    assert_true(!m.has_pending_job);
    assert_true(strcmp(m.detail_pkg_name, "") == 0);

    /* Mutating job success snackbar must NOT duplicate package name */
    pkg_model_on_proc_done(&m, PKG_JOB_INSTALL, "gamma", PKG_OSPKG_OK, "", 2000ULL);
    assert_true(strcmp(m.snackbar_text, "ospkg install gamma succeeded") == 0);
    m.has_pending_job = false;

    /* Verify 0 issues vs >0 issues */
    pkg_model_on_proc_done(&m, PKG_JOB_VERIFY, "", PKG_OSPKG_OK, "", 2500ULL);
    assert_true(!m.snackbar_is_error);
    m.log_expanded = false;
    pkg_model_on_proc_done(&m, PKG_JOB_VERIFY, "", PKG_OSPKG_ERR_VERIFY,
                           "missing\talpha\t/bin/alpha\n", 2600ULL);
    assert_true(m.log_expanded);
    assert_true(m.snackbar_is_error);
    assert_eq(1u, m.last_verify.total);

    /* Snackbar expiry tick */
    pkg_model_tick_snackbar(&m, 2600ULL + PKG_SNACKBAR_TTL_MS - 1ULL);
    assert_true(m.snackbar_text[0] != '\0');
    pkg_model_tick_snackbar(&m, 2600ULL + PKG_SNACKBAR_TTL_MS);
    assert_true(m.snackbar_text[0] == '\0');

    /* Confirm dialog for remove */
    pkg_model_select_row(&m, 0);
    m.has_pending_job = false;
    pkg_model_open_dialog(&m, PKG_DIALOG_CONFIRM_REMOVE, "alpha");
    assert_eq((int)PKG_DIALOG_CONFIRM_REMOVE, (int)m.dialog);
    pkg_model_dialog_confirm(&m);
    assert_eq((int)PKG_DIALOG_NONE, (int)m.dialog);
    assert_true(m.has_pending_job && m.pending_kind == PKG_JOB_REMOVE);

    /* Error exit 3 auto-expands log drawer and shows snackbar */
    m.log_expanded = false;
    pkg_model_on_proc_done(&m, PKG_JOB_INSTALL, "gamma", PKG_OSPKG_ERR_LOCK, "", 8000ULL);
    assert_true(m.log_expanded);
    assert_true(m.snackbar_is_error);
}

typedef struct {
    int stdout_lines;
    int stderr_lines;
    bool done_called;
    int done_code;
    char done_stdout[4096];
    char last_stdout_line[256];
} proc_test_ctx_t;

static void on_test_line(void *user, const char *line, bool is_stderr) {
    proc_test_ctx_t *ctx = (proc_test_ctx_t *)user;
    if (is_stderr) {
        ctx->stderr_lines++;
        assert_true(strstr(line, "warning:") != NULL);
    } else {
        ctx->stdout_lines++;
        snprintf(ctx->last_stdout_line, sizeof(ctx->last_stdout_line), "%s", line);
    }
}

static void on_test_done(void *user, pkg_job_kind_t kind, const char *target_pkg,
                         int exit_code, const char *stdout_buf, size_t stdout_len) {
    (void)kind;
    (void)target_pkg;
    proc_test_ctx_t *ctx = (proc_test_ctx_t *)user;
    ctx->done_called = true;
    ctx->done_code = exit_code;
    size_t n = stdout_len < sizeof(ctx->done_stdout) - 1u ? stdout_len : sizeof(ctx->done_stdout) - 1u;
    memcpy(ctx->done_stdout, stdout_buf, n);
    ctx->done_stdout[n] = '\0';
}

static void wait_proc_done(pkg_proc_t *proc) {
    int guard = 0;
    while (proc->running && guard++ < 200) {
        struct pollfd pfds[2];
        nfds_t n = 0;
        if (proc->stdout_fd >= 0) { pfds[n].fd = proc->stdout_fd; pfds[n].events = POLLIN; n++; }
        if (proc->stderr_fd >= 0) { pfds[n].fd = proc->stderr_fd; pfds[n].events = POLLIN; n++; }
        if (n > 0) (void)poll(pfds, n, 20);
        else usleep(5000);
        pkg_proc_poll_io(proc);
    }
}

static void test_dual_pipe_proc(void) {
    char script_path[128];
    snprintf(script_path, sizeof(script_path), "/tmp/test_mock_ospkg_%d.sh", (int)getpid());
    FILE *f = fopen(script_path, "w");
    assert_true(f != NULL);
    fprintf(f,
            "#!/bin/sh\n"
            "echo 'ospkg: warning: incomplete transaction detected' >&2\n"
            "echo 'core 1.0 system [installed]'\n"
            "echo 'gui  2.0 user   [upgradable: 2.0 -> 2.2]'\n"
            "echo 'ospkg: warning: secondary notice' >&2\n"
            "exit 0\n");
    fclose(f);
    assert_eq(0, chmod(script_path, 0755));

    proc_test_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    pkg_proc_t proc;
    pkg_proc_init(&proc, on_test_line, on_test_done, &ctx);

    /* Missing target_pkg and leading '-' guard */
    assert_true(pkg_proc_spawn(&proc, script_path, NULL, PKG_JOB_INSTALL, "") != 0);
    assert_true(pkg_proc_spawn(&proc, script_path, NULL, PKG_JOB_INSTALL, "-bad") != 0);

    assert_eq(0, pkg_proc_spawn(&proc, script_path, NULL, PKG_JOB_LIST, NULL));
    assert_true(proc.running);
    assert_true(proc.stdout_fd >= 0 && proc.stderr_fd >= 0);

    /* Second spawn while running must fail (single-concurrency) */
    assert_true(pkg_proc_spawn(&proc, script_path, NULL, PKG_JOB_VERIFY, NULL) != 0);

    wait_proc_done(&proc);

    assert_true(ctx.done_called);
    assert_eq(0, ctx.done_code);
    assert_eq(2, ctx.stdout_lines);
    assert_eq(2, ctx.stderr_lines);
    assert_true(strstr(ctx.done_stdout, "warning:") == NULL);

    pkg_list_t parsed;
    pkg_parse_list_text(ctx.done_stdout, &parsed);
    assert_eq(2u, (unsigned)parsed.count);
    assert_eq(1u, (unsigned)parsed.upgradable_count);

    /* Non-zero exit, partial line without trailing newline, and --root propagation */
    f = fopen(script_path, "w");
    assert_true(f != NULL);
    fprintf(f,
            "#!/bin/sh\n"
            "printf '%%s' \"$1=$2:$3\"\n"
            "exit 4\n");
    fclose(f);
    assert_eq(0, chmod(script_path, 0755));

    memset(&ctx, 0, sizeof(ctx));
    assert_eq(0, pkg_proc_spawn(&proc, script_path, "/mnt/root", PKG_JOB_FILES, "busybox"));
    wait_proc_done(&proc);
    assert_true(ctx.done_called);
    assert_eq(4, ctx.done_code);
    assert_eq(1, ctx.stdout_lines);
    assert_true(strcmp(ctx.last_stdout_line, "--root=/mnt/root:files") == 0);

    /* Cancel on sleeping child */
    f = fopen(script_path, "w");
    assert_true(f != NULL);
    fprintf(f,
            "#!/bin/sh\n"
            "sleep 10\n");
    fclose(f);
    assert_eq(0, chmod(script_path, 0755));

    assert_eq(0, pkg_proc_spawn(&proc, script_path, NULL, PKG_JOB_UPDATE, NULL));
    assert_true(proc.running && proc.pid > 0);
    pkg_proc_cancel(&proc);
    assert_true(!proc.running && proc.pid == -1);

    pkg_proc_destroy(&proc);
    unlink(script_path);
}

static void test_layout(void) {
    pkg_layout_t l;
    pkg_layout_compute(&l, 760, 520, 100, false, false);
    assert_eq((int)PKG_FORM_WIDE, (int)l.form);
    assert_true(l.show_detail_pane);

    pkg_layout_compute(&l, 500, 420, 100, true, false);
    assert_eq((int)PKG_FORM_COMPACT, (int)l.form);
    assert_true(l.show_detail_pane);
    assert_true(l.log_body_rect.h > 0);

    pkg_layout_compute(&l, 360, 640, 100, false, false);
    assert_eq((int)PKG_FORM_MOBILE, (int)l.form);
    assert_true(!l.show_detail_pane);
    assert_true(l.btn_update.h >= 44);
    assert_true(l.row_h >= 44);

    /* PKG_MIN_WIDTH (320x240) bounds: all toolbar buttons fit and log drawer stays inside H */
    pkg_layout_compute(&l, PKG_MIN_WIDTH, PKG_MIN_HEIGHT, 100, true, false);
    assert_true(l.btn_update.x >= 0);
    assert_true(l.btn_rollback.x + l.btn_rollback.w <= (int32_t)PKG_MIN_WIDTH);
    assert_true(l.log_bar_rect.y + l.log_bar_rect.h <= (int32_t)PKG_MIN_HEIGHT);
    assert_true(l.log_body_rect.y + l.log_body_rect.h <= (int32_t)PKG_MIN_HEIGHT);

    pkg_hit_result_t h = pkg_layout_hit_test(&l, l.btn_update.x + 5, l.btn_update.y + 5,
                                             false, 0, 5);
    assert_eq((int)PKG_HIT_BTN_UPDATE, (int)h.kind);
}

HOST_CASE(HOSTTEST_SUITE_ID, cli_defaults_and_overrides, NULL, test_cli, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, list_files_verify_9tags_and_exit_codes, NULL, test_parsers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, log_ring_and_state_model, NULL, test_log_ring_wraparound_and_model, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dual_pipe_proc_and_eof_drain, NULL, test_dual_pipe_proc, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, three_form_factor_layout, NULL, test_layout, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
