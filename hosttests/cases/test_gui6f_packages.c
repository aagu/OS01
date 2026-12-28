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
#include <assert.h>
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
    assert(pkg_cli_parse(12, argv, &cfg, err, sizeof(err)) == 0);
    assert(strcmp(cfg.ospkg_bin, "/tmp/mock-ospkg") == 0);
    assert(cfg.has_root_dir && strcmp(cfg.root_dir, "/mnt/sys") == 0);
    assert(cfg.width == 800u && cfg.height == 600u && cfg.scale_pct == 125u);
    assert(cfg.dark_mode_set && cfg.dark_mode);

    char title[64];
    pkg_cli_format_title(&cfg, title, sizeof(title));
    assert(strcmp(title, "Packages - /mnt/sys") == 0);

    char *bad[] = { (char *)"packages", (char *)"--width", (char *)"100" };
    assert(pkg_cli_parse(3, bad, &cfg, err, sizeof(err)) != 0);
}

static void test_parsers(void) {
    const char *list_out =
        "busybox              1.36.1       user     [installed]\n"
        "desktop              0.9.0        system   [upgradable: 0.9.0 -> 0.10.0]\n"
        "sqlite3              3.45.0       lib      [available]\n"
        "\n"
        "invalid line without brackets\n";
    pkg_list_t list;
    pkg_parse_list_text(list_out, &list);
    assert(list.count == 3u);
    assert(list.installed_count == 2u);
    assert(list.upgradable_count == 1u);
    assert(list.available_count == 1u);

    assert(strcmp(list.items[0].name, "busybox") == 0);
    assert(list.items[0].status == PKG_STATUS_INSTALLED);
    assert(strcmp(list.items[1].name, "desktop") == 0);
    assert(list.items[1].status == PKG_STATUS_UPGRADABLE);
    assert(strcmp(list.items[1].avail_version, "0.10.0") == 0);
    assert(strcmp(list.items[2].name, "sqlite3") == 0);
    assert(list.items[2].status == PKG_STATUS_AVAILABLE);

    const char *files_out =
        "file\trootfs\t/bin/files\troot:root\t0755\tabcdef\t12345\t-\tmanaged\n"
        "symlink\trootfs\t/bin/sh\troot:root\t/bin/busybox\t-\t0\t-\tmanaged\n"
        "file\trootfs\t/etc/pkg.conf\troot:root\t0644\t123456\t512\t-\tconfig\n";
    pkg_file_list_t fl;
    pkg_parse_files_text(files_out, &fl);
    assert(fl.count == 3u);
    assert(fl.entries[0].kind == PKG_FILE_REGULAR);
    assert(strcmp(fl.entries[0].path, "/bin/files") == 0);
    assert(fl.entries[0].size == 12345ULL);
    assert(fl.entries[1].kind == PKG_FILE_SYMLINK);
    assert(strcmp(fl.entries[1].mode_or_target, "/bin/busybox") == 0);
    assert(strcmp(fl.entries[2].disp, "config") == 0);

    /* All 9 verify tags from user/ospkg/ospkg_db.c:1110-1236 */
    const char *verify_out =
        "missing\tdesktop\t/bin/files\n"
        "type-mismatch\tdesktop\t/bin/sh\n"
        "unreadable\tdesktop\t/etc/shadow\n"
        "modified\tdesktop\t/bin/packages\n"
        "mode-mismatch\tdesktop\t/bin/wm\n"
        "modified-config\tdesktop\t/etc/wm.conf\n"
        "missing-list\toldpkg\n"
        "invalid-list\tbadpkg\n"
        "untrusted-list\txpkg\n";
    pkg_verify_summary_t sum;
    pkg_parse_verify_text(verify_out, &sum);
    assert(sum.total == 9u);
    for (int t = PKG_VERIFY_TAG_MISSING; t < PKG_VERIFY_TAG_COUNT; t++) {
        assert(sum.by_tag[t] == 1u);
    }

    assert(strstr(pkg_exit_code_message(PKG_OSPKG_ERR_LOCK), "lock") != NULL);
    assert(strstr(pkg_exit_code_message(PKG_OSPKG_ERR_RECOVER), "recover") != NULL);
}

static void test_log_ring_and_model(void) {
    pkg_log_ring_t ring;
    pkg_log_ring_init(&ring);
    char line[160];
    for (uint32_t i = 0; i < 700u; i++) {
        snprintf(line, sizeof(line),
                 "log-entry-%04u: padding-payload-to-exercise-64k-wrap-around-0123456789abcdef0123456789abcdef",
                 i);
        pkg_log_ring_append(&ring, line, (i % 5u) == 0u);
    }
    assert(pkg_log_ring_count(&ring) == PKG_LOG_MAX_LINES);
    char out[256];
    bool is_err = false;
    assert(pkg_log_ring_get(&ring, PKG_LOG_MAX_LINES - 1u, out, sizeof(out), &is_err));
    assert(strstr(out, "log-entry-0699") != NULL);
    assert(!is_err);

    pkg_model_t m;
    pkg_model_init(&m);
    const char *sample =
        "alpha 1.0 user [installed]\n"
        "beta  2.0 system [upgradable: 2.0 -> 2.1]\n"
        "gamma 3.0 lib [available]\n";
    pkg_model_on_proc_done(&m, PKG_JOB_LIST, "", PKG_OSPKG_OK, sample, 1000ULL);
    assert(m.filtered_count == 3u);

    pkg_model_set_filter(&m, PKG_FILTER_UPGRADABLE);
    assert(m.filtered_count == 1u);
    assert(strcmp(pkg_model_selected_item(&m)->name, "beta") == 0);

    pkg_model_set_filter(&m, PKG_FILTER_ALL);
    m.search_focused = true;
    pkg_model_search_key(&m, 0, 'G');
    pkg_model_search_key(&m, 0, 'a');
    assert(m.filtered_count == 1u);
    assert(strcmp(pkg_model_selected_item(&m)->name, "gamma") == 0);

    /* Selecting an AVAILABLE package must NOT request ospkg files */
    m.has_pending_job = false;
    pkg_model_select_row(&m, 0);
    assert(!m.has_pending_job);

    /* Clear search and select installed package alpha -> requests ospkg files */
    pkg_model_search_key(&m, 0x1Bu, 27);
    assert(m.filtered_count == 3u);
    pkg_model_select_row(&m, 0);
    assert(m.has_pending_job && m.pending_kind == PKG_JOB_FILES);
    assert(strcmp(m.pending_pkg, "alpha") == 0);

    /* Confirm dialog for remove */
    m.has_pending_job = false;
    pkg_model_open_dialog(&m, PKG_DIALOG_CONFIRM_REMOVE, "alpha");
    assert(m.dialog == PKG_DIALOG_CONFIRM_REMOVE);
    pkg_model_dialog_confirm(&m);
    assert(m.dialog == PKG_DIALOG_NONE);
    assert(m.has_pending_job && m.pending_kind == PKG_JOB_REMOVE);

    /* Error exit 3 auto-expands log drawer and shows snackbar */
    m.log_expanded = false;
    pkg_model_on_proc_done(&m, PKG_JOB_INSTALL, "gamma", PKG_OSPKG_ERR_LOCK, "", 2000ULL);
    assert(m.log_expanded);
    assert(m.snackbar_is_error);
}

typedef struct {
    int stdout_lines;
    int stderr_lines;
    bool done_called;
    int done_code;
    char done_stdout[4096];
} proc_test_ctx_t;

static void on_test_line(void *user, const char *line, bool is_stderr) {
    proc_test_ctx_t *ctx = (proc_test_ctx_t *)user;
    if (is_stderr) {
        ctx->stderr_lines++;
        assert(strstr(line, "warning:") != NULL);
    } else {
        ctx->stdout_lines++;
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

static void test_dual_pipe_proc(void) {
    char script_path[128];
    snprintf(script_path, sizeof(script_path), "/tmp/test_mock_ospkg_%d.sh", (int)getpid());
    FILE *f = fopen(script_path, "w");
    assert(f != NULL);
    fprintf(f,
            "#!/bin/sh\n"
            "echo 'ospkg: warning: incomplete transaction detected' >&2\n"
            "echo 'core 1.0 system [installed]'\n"
            "echo 'gui  2.0 user   [upgradable: 2.0 -> 2.2]'\n"
            "echo 'ospkg: warning: secondary notice' >&2\n"
            "exit 0\n");
    fclose(f);
    assert(chmod(script_path, 0755) == 0);

    proc_test_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    pkg_proc_t proc;
    pkg_proc_init(&proc, on_test_line, on_test_done, &ctx);

    assert(pkg_proc_spawn(&proc, script_path, NULL, PKG_JOB_LIST, NULL) == 0);
    assert(proc.running);
    assert(proc.stdout_fd >= 0 && proc.stderr_fd >= 0);

    /* Second spawn while running must fail (single-concurrency) */
    assert(pkg_proc_spawn(&proc, script_path, NULL, PKG_JOB_VERIFY, NULL) != 0);

    int guard = 0;
    while (proc.running && guard++ < 200) {
        struct pollfd pfds[2];
        nfds_t n = 0;
        if (proc.stdout_fd >= 0) { pfds[n].fd = proc.stdout_fd; pfds[n].events = POLLIN; n++; }
        if (proc.stderr_fd >= 0) { pfds[n].fd = proc.stderr_fd; pfds[n].events = POLLIN; n++; }
        if (n > 0) (void)poll(pfds, n, 20);
        else usleep(5000);
        pkg_proc_poll_io(&proc);
    }

    assert(ctx.done_called);
    assert(ctx.done_code == 0);
    assert(ctx.stdout_lines == 2);
    assert(ctx.stderr_lines == 2);
    /* Verify stderr warnings did NOT pollute stdout_buf */
    assert(strstr(ctx.done_stdout, "warning:") == NULL);

    pkg_list_t parsed;
    pkg_parse_list_text(ctx.done_stdout, &parsed);
    assert(parsed.count == 2u);
    assert(parsed.upgradable_count == 1u);

    pkg_proc_destroy(&proc);
    unlink(script_path);
}

static void test_layout(void) {
    pkg_layout_t l;
    pkg_layout_compute(&l, 760, 520, 100, false, false);
    assert(l.form == PKG_FORM_WIDE);
    assert(l.show_detail_pane);

    pkg_layout_compute(&l, 500, 420, 100, true, false);
    assert(l.form == PKG_FORM_COMPACT);
    assert(l.show_detail_pane);
    assert(l.log_body_rect.h > 0);

    pkg_layout_compute(&l, 360, 640, 100, false, false);
    assert(l.form == PKG_FORM_MOBILE);
    assert(!l.show_detail_pane);
    assert(l.btn_update.h >= 44);
    assert(l.row_h >= 44);

    pkg_hit_result_t h = pkg_layout_hit_test(&l, l.btn_update.x + 5, l.btn_update.y + 5,
                                             false, 0, 5);
    assert(h.kind == PKG_HIT_BTN_UPDATE);
}

HOST_CASE(HOSTTEST_SUITE_ID, cli_defaults_and_overrides, NULL, test_cli, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, list_files_verify_9tags_and_exit_codes, NULL, test_parsers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, log_ring_and_state_model, NULL, test_log_ring_and_model, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dual_pipe_proc_and_eof_drain, NULL, test_dual_pipe_proc, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, three_form_factor_layout, NULL, test_layout, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
