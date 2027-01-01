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

#include "app_catalog.h"
#include "shell_apps.h"
#include "shell_cli.h"
#include "shell_layout.h"
#include "shell_state.h"
#include "wm/wm_proto.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Test-only allocation failure injection (linked with --wrap=malloc/calloc/realloc). */
extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t count, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
static int g_alloc_fail_at = 0;
static int g_alloc_calls = 0;

void *__wrap_malloc(size_t size)
{
    g_alloc_calls++;
    if (g_alloc_fail_at > 0 && g_alloc_calls == g_alloc_fail_at) {
        return NULL;
    }
    return __real_malloc(size);
}

void *__wrap_calloc(size_t count, size_t size)
{
    g_alloc_calls++;
    if (g_alloc_fail_at > 0 && g_alloc_calls == g_alloc_fail_at) {
        return NULL;
    }
    return __real_calloc(count, size);
}

void *__wrap_realloc(void *ptr, size_t size)
{
    g_alloc_calls++;
    if (g_alloc_fail_at > 0 && g_alloc_calls == g_alloc_fail_at) {
        return NULL;
    }
    return __real_realloc(ptr, size);
}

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


/* ── GUI app catalog (app_catalog) host tests ─────────────────────── */

static void cat_write_bytes(const char *path, const void *data, size_t len, mode_t mode)
{
    FILE *f = fopen(path, "wb");
    assert_true(f != NULL);
    if (len > 0u) {
        assert_eq(len, fwrite(data, 1, len, f));
    }
    assert_eq(0, fclose(f));
    assert_eq(0, chmod(path, mode));
}

static void cat_write_text(const char *path, const char *text, mode_t mode)
{
    cat_write_bytes(path, text, strlen(text), mode);
}

static void cat_rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) {
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                    continue;
                }
                char child[512];
                snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
                cat_rm_rf(child);
            }
            closedir(d);
        }
        (void)rmdir(path);
    } else {
        (void)unlink(path);
    }
}

static void cat_make_dir(const char *path)
{
    assert_eq(0, mkdir(path, 0755));
}

static void cat_make_exe(const char *dir, const char *name, char *out, size_t out_cap)
{
    snprintf(out, out_cap, "%s/%s", dir, name);
    cat_write_text(out, "#!/bin/sh\nexit 0\n", 0755);
}

static void cat_write_app(const char *dir, const char *file_id, const char *id_field,
                          const char *name, const char *exec, const char *extra)
{
    char path[512];
    char body[4600];
    int n = snprintf(body, sizeof(body),
                     "Version=1\nId=%s\nName=%s\nExec=%s\n%s",
                     id_field, name, exec, extra ? extra : "");
    assert_true(n > 0 && (size_t)n < sizeof(body));
    snprintf(path, sizeof(path), "%s/%s.app", dir, file_id);
    cat_write_text(path, body, 0644);
}

static void cat_write_simple_app(const char *dir, const char *id, const char *exec)
{
    cat_write_app(dir, id, id, id, exec, NULL);
}

static void cat_write_app_full(const char *dir, const char *id, const char *exec,
                               const char *name, const char *keywords,
                               const char *icon, const char *role)
{
    char extra[1024];
    int n = snprintf(extra, sizeof(extra), "Keywords=%s\nIcon=%s\nRole=%s\n",
                     keywords ? keywords : "", icon ? icon : "", role ? role : "");
    assert_true(n > 0 && (size_t)n < sizeof(extra));
    cat_write_app(dir, id, id, name, exec, extra);
}

static void test_catalog_files(void)
{
    TEST_SUITE("app_catalog descriptor parsing and filtering");
    char tmpl[] = "/tmp/os01-appcat-files.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_true(dir != NULL);

    char prog[512];
    cat_make_exe(dir, "prog", prog, sizeof(prog));

    /* Valid descriptor with one Arg preserving internal spaces (matches spec sample). */
    char extra[1024];
    int n = snprintf(extra, sizeof(extra),
                     "Keywords=monitor;cpu\nIcon=monitor\nRole=system-monitor\n"
                     "# comment line\n\nArg=two words\n");
    assert_true(n > 0 && (size_t)n < sizeof(extra));
    cat_write_app(dir, "pulse", "pulse", "系统监控", prog, extra);

    /* Empty argument and leading/trailing spaces are preserved verbatim. */
    cat_write_app(dir, "alpha", "alpha", "Alpha",
                  prog, "Keywords=alpha;search\nArg=  spaced  \nArg=\nArg=a=b=c\n");

    /* Invalid descriptors must be skipped without failing the refresh. */
    cat_write_app(dir, "badid", "Bad", "Bad", prog, NULL);                    /* invalid id */
    cat_write_app(dir, "mismatch", "other", "Mismatch", prog, NULL);          /* filename/Id mismatch */
    char path[512];
    snprintf(path, sizeof(path), "%s/nover.app", dir);
    cat_write_text(path, "Id=nover\nName=NoVer\nExec=", 0644);
    {
        char body[1024];
        int bn = snprintf(body, sizeof(body), "Version=2\nId=badver\nName=BadVer\nExec=%s\n", prog);
        assert_true(bn > 0 && (size_t)bn < sizeof(body));
        snprintf(path, sizeof(path), "%s/badver.app", dir);
        cat_write_text(path, body, 0644);
    }
    snprintf(path, sizeof(path), "%s/dup.app", dir);
    {
        char body[1024];
        int bn = snprintf(body, sizeof(body),
                          "Version=1\nId=dup\nName=One\nName=Two\nExec=%s\n", prog);
        assert_true(bn > 0 && (size_t)bn < sizeof(body));
        cat_write_text(path, body, 0644);
    }
    snprintf(path, sizeof(path), "%s/noexec.app", dir);
    {
        char body[1024];
        int bn = snprintf(body, sizeof(body),
                          "Version=1\nId=noexec\nName=NoExec\nExec=%s/noexec-bin\n", dir);
        assert_true(bn > 0 && (size_t)bn < sizeof(body));
        cat_write_text(path, body, 0644);
    }
    char nonexec[512];
    snprintf(nonexec, sizeof(nonexec), "%s/noexec-bin", dir);
    cat_write_text(nonexec, "#!/bin/sh\n", 0644);

    /* Embedded NUL, invalid UTF-8, over-size file, over-long fields. */
    snprintf(path, sizeof(path), "%s/embed.app", dir);
    {
        uint8_t body[256];
        int bn = snprintf((char *)body, sizeof(body),
                          "Version=1\nId=embed\nName=Em");
        assert_true(bn > 0);
        size_t pos = (size_t)bn;
        body[pos++] = 0u;
        int tn = snprintf((char *)body + pos, sizeof(body) - pos,
                          "bed\nExec=%s\n", prog);
        assert_true(tn > 0 && pos + (size_t)tn < sizeof(body));
        cat_write_bytes(path, body, pos + (size_t)tn, 0644);
    }
    snprintf(path, sizeof(path), "%s/badutf8.app", dir);
    {
        char body[1024];
        int bn = snprintf(body, sizeof(body), "Version=1\nId=badutf8\nName=Bad\xc3\x28\nExec=%s\n", prog);
        assert_true(bn > 0 && (size_t)bn < sizeof(body));
        cat_write_text(path, body, 0644);
    }
    snprintf(path, sizeof(path), "%s/bigfile.app", dir);
    {
        char big[4200];
        memset(big, '#', sizeof(big));
        big[0] = 'V'; big[1] = 'e'; big[2] = 'r'; big[3] = 's';
        cat_write_bytes(path, big, sizeof(big), 0644);
    }
    snprintf(path, sizeof(path), "%s/longname.app", dir);
    {
        char name97[98];
        memset(name97, 'a', 97);
        name97[97] = '\0';
        char body[1024];
        int bn = snprintf(body, sizeof(body),
                          "Version=1\nId=longname\nName=%s\nExec=%s\n", name97, prog);
        assert_true(bn > 0 && (size_t)bn < sizeof(body));
        cat_write_text(path, body, 0644);
    }
    snprintf(path, sizeof(path), "%s/longkw.app", dir);
    {
        char kw257[258];
        memset(kw257, 'k', 257);
        kw257[257] = '\0';
        char body[1024];
        int bn = snprintf(body, sizeof(body),
                          "Version=1\nId=longkw\nName=LongKw\nKeywords=%s\nExec=%s\n",
                          kw257, prog);
        assert_true(bn > 0 && (size_t)bn < sizeof(body));
        cat_write_text(path, body, 0644);
    }
    snprintf(path, sizeof(path), "%s/longarg.app", dir);
    {
        char body[2048];
        int off = snprintf(body, sizeof(body),
                           "Version=1\nId=longarg\nName=LongArg\nExec=%s\n", prog);
        for (int i = 0; i < 16 && off > 0 && (size_t)off < sizeof(body); ++i) {
            off += snprintf(body + off, sizeof(body) - (size_t)off, "Arg=a%d\n", i);
        }
        cat_write_text(path, body, 0644);
    }
    snprintf(path, sizeof(path), "%s/longarglen.app", dir);
    {
        char arg256[257];
        memset(arg256, 'x', 256);
        arg256[256] = '\0';
        char body[1024];
        int bn = snprintf(body, sizeof(body),
                          "Version=1\nId=longarglen\nName=LongArgLen\nExec=%s\nArg=%s\n",
                          prog, arg256);
        assert_true(bn > 0 && (size_t)bn < sizeof(body));
        cat_write_text(path, body, 0644);
    }

    app_catalog_t *catalog = app_catalog_create();
    assert_not_null(catalog);
    assert_null(app_catalog_find(catalog, "pulse"));

    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));
    const app_entry_t *pulse = app_catalog_find(catalog, "pulse");
    assert_true(pulse != NULL);
    assert_eq(0, strcmp(pulse->name, "系统监控"));
    assert_eq(0, strcmp(pulse->keywords, "monitor;cpu"));
    assert_eq(0, strcmp(pulse->role, "system-monitor"));
    assert_eq((int)GFX_ICON_MONITOR, (int)pulse->icon);
    assert_true(pulse->argb == NULL);
    assert_eq(0, strcmp(pulse->argv[0], prog));
    assert_eq(0, strcmp(pulse->argv[1], "two words"));
    assert_true(pulse->argv[2] == NULL);
    assert_eq(1u, app_catalog_filter(catalog, "CPU", NULL, SHELL_FORM_DESKTOP, NULL, 0));
    const app_entry_t *matches[4];
    assert_eq(1u, app_catalog_filter(catalog, "CPU", NULL, SHELL_FORM_DESKTOP,
                                     matches, 4));
    assert_true(matches[0] == pulse);

    const app_entry_t *alpha = app_catalog_find(catalog, "alpha");
    assert_not_null(alpha);
    assert_eq(0, strcmp(alpha->argv[1], "  spaced  "));
    assert_eq(0, strcmp(alpha->argv[2], ""));
    assert_eq(0, strcmp(alpha->argv[3], "a=b=c"));
    assert_true(alpha->argv[4] == NULL);
    assert_eq(1u, app_catalog_filter(catalog, "ALPHA", NULL, SHELL_FORM_DESKTOP, NULL, 0));

    assert_null(app_catalog_find(catalog, "badid"));
    assert_null(app_catalog_find(catalog, "other"));
    assert_null(app_catalog_find(catalog, "nover"));
    assert_null(app_catalog_find(catalog, "badver"));
    assert_null(app_catalog_find(catalog, "dup"));
    assert_null(app_catalog_find(catalog, "noexec"));
    assert_null(app_catalog_find(catalog, "embed"));
    assert_null(app_catalog_find(catalog, "badutf8"));
    assert_null(app_catalog_find(catalog, "bigfile"));
    assert_null(app_catalog_find(catalog, "longname"));
    assert_null(app_catalog_find(catalog, "longkw"));
    assert_null(app_catalog_find(catalog, "longarg"));
    assert_null(app_catalog_find(catalog, "longarglen"));
    assert_eq(2u, app_catalog_filter(catalog, "", NULL, SHELL_FORM_DESKTOP, NULL, 0));

    app_catalog_destroy(catalog);
    cat_rm_rf(dir);
}

static void test_catalog_refresh(void)
{
    TEST_SUITE("app_catalog directory refresh, sorting, error isolation and rollback");
    char tmpl[] = "/tmp/os01-appcat-refresh.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_true(dir != NULL);
    char dir2[512];
    snprintf(dir2, sizeof(dir2), "%s/second", dir);
    cat_make_dir(dir2);
    char prog[512];
    cat_make_exe(dir, "prog", prog, sizeof(prog));
    char prog2[512];
    cat_make_exe(dir2, "prog", prog2, sizeof(prog2));

    cat_write_simple_app(dir, "zeta", prog);
    cat_write_simple_app(dir, "beta", prog);
    cat_write_simple_app(dir, "alpha", prog);
    /* Directory named like an app and non-.app files are ignored. */
    char p[512];
    snprintf(p, sizeof(p), "%s/ghost.app", dir);
    cat_make_dir(p);
    snprintf(p, sizeof(p), "%s/README", dir);
    cat_write_text(p, "not an app\n", 0644);

    app_catalog_t *catalog = app_catalog_create();
    assert_not_null(catalog);
    assert_eq(0u, app_catalog_filter(catalog, NULL, NULL, SHELL_FORM_DESKTOP, NULL, 0));
    assert_eq(0u, app_catalog_pinned(catalog, SHELL_FORM_DESKTOP, NULL, 0));
    assert_null(app_catalog_default(catalog, "terminal"));

    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));
    const app_entry_t *list[8];
    assert_eq(3u, app_catalog_filter(catalog, "", NULL, SHELL_FORM_DESKTOP, list, 8));
    assert_eq(0, strcmp(list[0]->id, "alpha"));
    assert_eq(0, strcmp(list[1]->id, "beta"));
    assert_eq(0, strcmp(list[2]->id, "zeta"));

    /* Refresh removes deleted entries. */
    snprintf(p, sizeof(p), "%s/alpha.app", dir);
    assert_eq(0, unlink(p));
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));
    assert_null(app_catalog_find(catalog, "alpha"));
    assert_not_null(app_catalog_find(catalog, "beta"));

    /* Read-directory failure keeps previous successful catalog. */
    assert_eq(-1, app_catalog_refresh(catalog, prog, NULL));
    assert_not_null(app_catalog_find(catalog, "beta"));
    assert_not_null(app_catalog_find(catalog, "zeta"));

    /* Allocation failures roll back and keep previous catalog. */
    cat_write_simple_app(dir2, "omega", prog2);
    g_alloc_calls = 0;
    g_alloc_fail_at = 1;
    assert_eq(-1, app_catalog_refresh(catalog, dir2, NULL));
    g_alloc_fail_at = 0;
    assert_not_null(app_catalog_find(catalog, "beta"));
    assert_null(app_catalog_find(catalog, "omega"));

    g_alloc_calls = 0;
    g_alloc_fail_at = 2;
    assert_eq(-1, app_catalog_refresh(catalog, dir2, NULL));
    g_alloc_fail_at = 0;
    assert_not_null(app_catalog_find(catalog, "beta"));
    assert_not_null(app_catalog_find(catalog, "zeta"));

    /* First failure starts empty. */
    app_catalog_t *empty_cat = app_catalog_create();
    assert_not_null(empty_cat);
    g_alloc_calls = 0;
    g_alloc_fail_at = 1;
    assert_eq(-1, app_catalog_refresh(empty_cat, dir2, NULL));
    g_alloc_fail_at = 0;
    assert_eq(0u, app_catalog_filter(empty_cat, NULL, NULL, SHELL_FORM_DESKTOP, NULL, 0));
    assert_eq(0, app_catalog_refresh(empty_cat, dir2, NULL));
    assert_not_null(app_catalog_find(empty_cat, "omega"));
    app_catalog_destroy(empty_cat);

    /* Empty directory clears old entries; missing directory is an empty success. */
    const char *empty_dir = dir2;
    snprintf(p, sizeof(p), "%s/omega.app", empty_dir);
    assert_eq(0, unlink(p));
    assert_eq(0, app_catalog_refresh(catalog, empty_dir, NULL));
    assert_eq(0u, app_catalog_filter(catalog, NULL, NULL, SHELL_FORM_DESKTOP, NULL, 0));
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));
    assert_not_null(app_catalog_find(catalog, "beta"));
    char missing[512];
    snprintf(missing, sizeof(missing), "%s/does-not-exist", dir);
    assert_eq(0, app_catalog_refresh(catalog, missing, NULL));
    assert_null(app_catalog_find(catalog, "beta"));

    app_catalog_destroy(catalog);
    cat_rm_rf(dir);
}

static void test_catalog_policy(void)
{
    TEST_SUITE("app_catalog pins, search, role filter and defaults policy");
    char tmpl[] = "/tmp/os01-appcat-policy.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_true(dir != NULL);
    char prog[512];
    cat_make_exe(dir, "prog", prog, sizeof(prog));

    cat_write_app_full(dir, "terminal", prog, "终端", "terminal;sh", "terminal", "terminal");
    cat_write_app_full(dir, "pulse", prog, "系统监控", "monitor;cpu", "monitor", "system-monitor");
    cat_write_app_full(dir, "pulse2", prog, "系统监控2", "monitor;cpu", "monitor", "system-monitor");
    cat_write_app_full(dir, "files", prog, "文件", "files;folder", "files", "file-manager");
    cat_write_app_full(dir, "files2", prog, "文件2", "files", "files", "file-manager");
    cat_write_app_full(dir, "packages", prog, "软件包", "packages;ospkg", "packages", "");
    cat_write_app_full(dir, "settings", prog, "系统设置", "settings;config", "settings", "settings");
    cat_write_simple_app(dir, "alpha", prog);

    app_catalog_t *catalog = app_catalog_create();
    assert_not_null(catalog);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));

    /* Built-in default policy (no defaults.conf). */
    const app_entry_t *pinned[16];
    assert_eq(3u, app_catalog_pinned(catalog, SHELL_FORM_DESKTOP, pinned, 16));
    assert_eq(0, strcmp(pinned[0]->id, "terminal"));
    assert_eq(0, strcmp(pinned[1]->id, "pulse"));
    assert_eq(0, strcmp(pinned[2]->id, "files"));
    assert_eq(5u, app_catalog_pinned(catalog, SHELL_FORM_COMPACT, pinned, 16));
    assert_eq(3u, app_catalog_pinned(catalog, SHELL_FORM_MOBILE, NULL, 0));
    assert_eq(3u, app_catalog_pinned(catalog, SHELL_FORM_DESKTOP, pinned, 2));
    assert_eq(0, strcmp(pinned[0]->id, "terminal"));
    assert_eq(0, strcmp(pinned[1]->id, "pulse"));

    /* Filter ordering: pinned first, then remaining by ID. */
    const app_entry_t *all[16];
    assert_eq(8u, app_catalog_filter(catalog, "", "", SHELL_FORM_DESKTOP, all, 16));
    assert_eq(0, strcmp(all[0]->id, "terminal"));
    assert_eq(0, strcmp(all[1]->id, "pulse"));
    assert_eq(0, strcmp(all[2]->id, "files"));
    assert_eq(0, strcmp(all[3]->id, "alpha"));
    assert_eq(0, strcmp(all[4]->id, "files2"));
    assert_eq(0, strcmp(all[5]->id, "packages"));
    assert_eq(0, strcmp(all[6]->id, "pulse2"));
    assert_eq(0, strcmp(all[7]->id, "settings"));
    assert_eq(8u, app_catalog_filter(catalog, "", NULL, SHELL_FORM_DESKTOP, all, 2));
    assert_eq(0, strcmp(all[1]->id, "pulse"));

    /* Search is ASCII case-insensitive over Name and Keywords. */
    assert_eq(2u, app_catalog_filter(catalog, "CPU", NULL, SHELL_FORM_DESKTOP, NULL, 0));
    assert_eq(1u, app_catalog_filter(catalog, "ospkg", NULL, SHELL_FORM_DESKTOP, NULL, 0));
    assert_eq(1u, app_catalog_filter(catalog, "终端", NULL, SHELL_FORM_DESKTOP, NULL, 0));
    assert_eq(0u, app_catalog_filter(catalog, "nothing-matches", NULL,
                                     SHELL_FORM_DESKTOP, NULL, 0));

    /* Role filter and default resolution with multiple candidates. */
    assert_eq(1u, app_catalog_filter(catalog, NULL, "terminal", SHELL_FORM_DESKTOP, NULL, 0));
    assert_eq(2u, app_catalog_filter(catalog, NULL, "system-monitor", SHELL_FORM_DESKTOP, NULL, 0));
    assert_eq(2u, app_catalog_filter(catalog, NULL, "file-manager", SHELL_FORM_COMPACT, all, 16));
    const app_entry_t *def = app_catalog_default(catalog, "system-monitor");
    assert_not_null(def);
    assert_eq(0, strcmp(def->id, "pulse"));
    def = app_catalog_default(catalog, "file-manager");
    assert_not_null(def);
    assert_eq(0, strcmp(def->id, "files"));
    def = app_catalog_default(catalog, "settings");
    assert_not_null(def);
    assert_eq(0, strcmp(def->id, "settings"));
    assert_null(app_catalog_default(catalog, "unknown-role"));
    assert_null(app_catalog_default(catalog, ""));

    /* defaults.conf key overrides and user config overrides. */
    char conf[512];
    snprintf(conf, sizeof(conf), "%s/defaults.conf", dir);
    cat_write_text(conf,
                   "PinDesktop=pulse;missing;terminal;pulse\n"
                   "PinMobile=\n"
                   "PinCompact=files;files\n"
                   "Default.system-monitor=pulse2\n"
                   "Default.settings=terminal\n"
                   "Default.file-manager=missing2\n",
                   0644);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));
    assert_eq(2u, app_catalog_pinned(catalog, SHELL_FORM_DESKTOP, pinned, 16));
    assert_eq(0, strcmp(pinned[0]->id, "pulse"));
    assert_eq(0, strcmp(pinned[1]->id, "terminal"));
    assert_eq(0u, app_catalog_pinned(catalog, SHELL_FORM_MOBILE, NULL, 0));
    assert_eq(1u, app_catalog_pinned(catalog, SHELL_FORM_COMPACT, pinned, 16));
    assert_eq(0, strcmp(pinned[0]->id, "files"));
    def = app_catalog_default(catalog, "system-monitor");
    assert_not_null(def);
    assert_eq(0, strcmp(def->id, "pulse2"));
    /* Invalid role target falls back to the unique candidate. */
    def = app_catalog_default(catalog, "settings");
    assert_not_null(def);
    assert_eq(0, strcmp(def->id, "settings"));
    /* Invalid missing target with multiple candidates yields NULL. */
    assert_null(app_catalog_default(catalog, "file-manager"));
    /* Caller can distinguish multiple candidates via filter count. */
    assert_eq(2u, app_catalog_filter(catalog, NULL, "file-manager",
                                     SHELL_FORM_DESKTOP, NULL, 0));

    char user_conf[512];
    snprintf(user_conf, sizeof(user_conf), "%s/user.conf", dir);
    cat_write_text(user_conf,
                   "PinDesktop=settings\n"
                   "PinMobile=\n"
                   "Default.system-monitor=alpha\n",
                   0644);
    assert_eq(0, app_catalog_refresh(catalog, dir, user_conf));
    assert_eq(1u, app_catalog_pinned(catalog, SHELL_FORM_DESKTOP, pinned, 16));
    assert_eq(0, strcmp(pinned[0]->id, "settings"));
    assert_eq(0u, app_catalog_pinned(catalog, SHELL_FORM_MOBILE, NULL, 0));
    assert_eq(1u, app_catalog_pinned(catalog, SHELL_FORM_COMPACT, pinned, 16));
    /* Non-matching role target => invalid, multiple system-monitor candidates => NULL. */
    assert_null(app_catalog_default(catalog, "system-monitor"));
    /* Relative user config paths are ignored. */
    char rel_conf[64];
    snprintf(rel_conf, sizeof(rel_conf), "relative-applications.conf");
    assert_eq(0, app_catalog_refresh(catalog, dir, rel_conf));
    assert_eq(2u, app_catalog_pinned(catalog, SHELL_FORM_DESKTOP, pinned, 16));
    assert_eq(0, strcmp(pinned[0]->id, "pulse"));

    app_catalog_destroy(catalog);
    cat_rm_rf(dir);
}

static void test_catalog_icons(void)
{
    TEST_SUITE("app_catalog named glyph mapping and custom ARGB icon fallback");
    gfx_icon_id_t icon = GFX_ICON_APPS;
    assert_false(gfx_icon_from_name(NULL, &icon));
    assert_false(gfx_icon_from_name("", &icon));
    assert_false(gfx_icon_from_name("no-such-icon", &icon));
    assert_true(gfx_icon_from_name("terminal", &icon));
    assert_eq((int)GFX_ICON_TERMINAL, (int)icon);
    assert_true(gfx_icon_from_name("monitor", &icon));
    assert_eq((int)GFX_ICON_MONITOR, (int)icon);
    assert_true(gfx_icon_from_name("files", &icon));
    assert_eq((int)GFX_ICON_FILES, (int)icon);
    assert_true(gfx_icon_from_name("packages", &icon));
    assert_eq((int)GFX_ICON_PACKAGES, (int)icon);
    assert_true(gfx_icon_from_name("settings", &icon));
    assert_eq((int)GFX_ICON_SETTINGS, (int)icon);
    assert_true(gfx_icon_from_name("apps", &icon));
    assert_eq((int)GFX_ICON_APPS, (int)icon);
    assert_true(gfx_icon_from_name("editor", &icon));
    assert_eq((int)GFX_ICON_EDITOR, (int)icon);
    assert_true(gfx_icon_from_name("arrow-back", &icon));
    assert_eq((int)GFX_ICON_ARROW_BACK, (int)icon);

    char tmpl[] = "/tmp/os01-appcat-icons.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_true(dir != NULL);
    char prog[512];
    cat_make_exe(dir, "prog", prog, sizeof(prog));
    char icons_dir[512];
    snprintf(icons_dir, sizeof(icons_dir), "%s/icons", dir);
    cat_make_dir(icons_dir);

    uint8_t argb_file[4096];
    memset(argb_file, 0, sizeof(argb_file));
    /* Little-endian straight-alpha ARGB8888 words: 0xFF112233 and 0x80445566. */
    argb_file[0] = 0x33u; argb_file[1] = 0x22u; argb_file[2] = 0x11u; argb_file[3] = 0xFFu;
    argb_file[4092] = 0x66u; argb_file[4093] = 0x55u;
    argb_file[4094] = 0x44u; argb_file[4095] = 0x80u;

    cat_write_app(dir, "custom", "custom", "Custom", prog, "Icon=monitor\n");
    char ipath[512];
    snprintf(ipath, sizeof(ipath), "%s/custom.argb", icons_dir);
    cat_write_bytes(ipath, argb_file, sizeof(argb_file), 0644);

    cat_write_app(dir, "badicon", "badicon", "BadIcon", prog, "Icon=bogus\n");
    cat_write_app(dir, "noicon", "noicon", "NoIcon", prog, NULL);

    cat_write_app(dir, "shortargb", "shortargb", "ShortArgb", prog, "Icon=terminal\n");
    snprintf(ipath, sizeof(ipath), "%s/shortargb.argb", icons_dir);
    cat_write_bytes(ipath, argb_file, sizeof(argb_file) - 1u, 0644);

    cat_write_app(dir, "bigargb", "bigargb", "BigArgb", prog, "Icon=settings\n");
    snprintf(ipath, sizeof(ipath), "%s/bigargb.argb", icons_dir);
    {
        uint8_t big[4097];
        memset(big, 0, sizeof(big));
        cat_write_bytes(ipath, big, sizeof(big), 0644);
    }

    cat_write_app(dir, "dirargb", "dirargb", "DirArgb", prog, "Icon=files\n");
    snprintf(ipath, sizeof(ipath), "%s/dirargb.argb", icons_dir);
    cat_make_dir(ipath);

    cat_write_app(dir, "custombadname", "custombadname", "CustomBadName", prog,
                  "Icon=not-a-glyph\n");
    snprintf(ipath, sizeof(ipath), "%s/custombadname.argb", icons_dir);
    cat_write_bytes(ipath, argb_file, sizeof(argb_file), 0644);

    app_catalog_t *catalog = app_catalog_create();
    assert_not_null(catalog);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));

    const app_entry_t *custom = app_catalog_find(catalog, "custom");
    assert_not_null(custom);
    assert_true(custom->argb != NULL);
    assert_eq(0xFF112233u, (uint32_t)custom->argb[0]);
    assert_eq(0x80445566u, (uint32_t)custom->argb[1023]);
    assert_eq((int)GFX_ICON_MONITOR, (int)custom->icon);

    const app_entry_t *badicon = app_catalog_find(catalog, "badicon");
    assert_not_null(badicon);
    assert_true(badicon->argb == NULL);
    assert_eq((int)GFX_ICON_APPS, (int)badicon->icon);

    const app_entry_t *noicon = app_catalog_find(catalog, "noicon");
    assert_not_null(noicon);
    assert_true(noicon->argb == NULL);
    assert_eq((int)GFX_ICON_APPS, (int)noicon->icon);

    const app_entry_t *shortargb = app_catalog_find(catalog, "shortargb");
    assert_not_null(shortargb);
    assert_true(shortargb->argb == NULL);
    assert_eq((int)GFX_ICON_TERMINAL, (int)shortargb->icon);

    const app_entry_t *bigargb = app_catalog_find(catalog, "bigargb");
    assert_not_null(bigargb);
    assert_true(bigargb->argb == NULL);
    assert_eq((int)GFX_ICON_SETTINGS, (int)bigargb->icon);

    const app_entry_t *dirargb = app_catalog_find(catalog, "dirargb");
    assert_not_null(dirargb);
    assert_true(dirargb->argb == NULL);
    assert_eq((int)GFX_ICON_FILES, (int)dirargb->icon);

    const app_entry_t *custombadname = app_catalog_find(catalog, "custombadname");
    assert_not_null(custombadname);
    assert_true(custombadname->argb != NULL);
    assert_eq((int)GFX_ICON_APPS, (int)custombadname->icon);

    app_catalog_destroy(catalog);
    cat_rm_rf(dir);
}


/* ── GUI app catalog Task 4: descriptor argv launch and reaping ──── */

static void cat_chmod(const char *path, mode_t mode)
{
    assert_eq(0, chmod(path, mode));
}

static bool wait_until_reaped(bool *flag, int *total_reaped, int tries)
{
    bool seen = false;
    int sum = 0;
    for (int i = 0; i < tries; i++) {
        bool f = false;
        int r = shell_apps_reap_children(&f);
        if (f) seen = true;
        if (r > 0) sum += r;
        if (r == 0 && sum > 0) break;
        usleep(2000);
    }
    if (flag) *flag = seen;
    if (total_reaped) *total_reaped = sum;
    return sum > 0;
}

static void test_spawn_entry(void)
{
    TEST_SUITE("shell_launch_entry passes descriptor argv and isolated child env");
    char tmpl[] = "/tmp/os01-shell-spawn.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_true(dir != NULL);

    char script[512];
    snprintf(script, sizeof(script), "%s/record.sh", dir);
    cat_write_text(script,
        "#!/bin/sh\n"
        "out=\"$OS01_TEST_RECORD\"\n"
        "{\n"
        "  echo \"argc=$#\"\n"
        "  i=0\n"
        "  for a in \"$0\" \"$@\"; do echo \"argv$i=$a\"; i=$((i+1)); done\n"
        "  echo \"WM_SOCKET=${WM_SOCKET-unset}\"\n"
        "  echo \"OS01_SCALE=${OS01_SCALE-unset}\"\n"
        "  echo \"OS01_THEME_SEED=${OS01_THEME_SEED-unset}\"\n"
        "  echo \"OS01_THEME_DARK=${OS01_THEME_DARK-unset}\"\n"
        "  if [ \"${WM_SHELL_FD+x}\" = x ]; then echo \"WM_SHELL_FD=set\"; else echo \"WM_SHELL_FD=unset\"; fi\n"
        "  if [ -e \"/proc/self/fd/$OS01_TEST_FD\" ]; then echo \"EXTRA_FD=open\"; else echo \"EXTRA_FD=closed\"; fi\n"
        "} > \"$out\"\n",
        0755);
    char sleep_script[512];
    snprintf(sleep_script, sizeof(sleep_script), "%s/sleep.sh", dir);
    cat_write_text(sleep_script, "#!/bin/sh\nexec sleep 5\n", 0755);

    char extra[1024];
    int n = snprintf(extra, sizeof(extra),
                     "Arg=two words\nArg=\nArg=  spaced  \n");
    assert_true(n > 0 && (size_t)n < sizeof(extra));
    cat_write_app(dir, "probe", "probe", "Probe", script, extra);
    cat_write_app(dir, "sleeper", "sleeper", "Sleeper", sleep_script, NULL);

    app_catalog_t *catalog = app_catalog_create();
    assert_not_null(catalog);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));

    char record[512];
    snprintf(record, sizeof(record), "%s/record.txt", dir);
    (void)unlink(record);
    assert_eq(0, setenv("OS01_TEST_RECORD", record, 1));
    assert_eq(0, setenv("OS01_TEST_FD", "42", 1));
    assert_eq(0, setenv("WM_SHELL_FD", "42", 1));
    int probe_fd = open("/dev/null", O_RDONLY);
    assert_true(probe_fd >= 0);
    assert_eq(42, dup2(probe_fd, 42));
    if (probe_fd != 42) close(probe_fd);

    pid_t pid = -1;
    assert_eq(0, shell_launch_entry(catalog, "probe", "/tmp/os01-test.sock",
                                    150u, GFX_SEED_ORCHID, 1, &pid));
    assert_true(pid > 0);
    bool flag = true;
    int reaped = 0;
    for (int i = 0; i < 500; i++) {
        bool f = false;
        int r = shell_apps_reap_children(&f);
        if (r > 0) {
            reaped += r;
            flag = f;
            break;
        }
        usleep(2000);
    }
    assert_true(reaped > 0);

    FILE *rf = fopen(record, "r");
    assert_true(rf != NULL);
    char line[512];
    char argv0[256] = "", argv1[256] = "", argv2[256] = "", argv3[256] = "";
    char socket_v[128] = "", scale_v[64] = "", seed_v[64] = "", dark_v[64] = "";
    char shellfd_v[64] = "", extrafd_v[64] = "";
    int argc_v = -1;
    while (fgets(line, sizeof(line), rf) != NULL) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) {
            line[--l] = '\0';
        }
        if (strncmp(line, "argc=", 5) == 0) argc_v = atoi(line + 5);
        else if (strncmp(line, "argv0=", 6) == 0) snprintf(argv0, sizeof(argv0), "%s", line + 6);
        else if (strncmp(line, "argv1=", 6) == 0) snprintf(argv1, sizeof(argv1), "%s", line + 6);
        else if (strncmp(line, "argv2=", 6) == 0) snprintf(argv2, sizeof(argv2), "%s", line + 6);
        else if (strncmp(line, "argv3=", 6) == 0) snprintf(argv3, sizeof(argv3), "%s", line + 6);
        else if (strncmp(line, "WM_SOCKET=", 10) == 0) snprintf(socket_v, sizeof(socket_v), "%s", line + 10);
        else if (strncmp(line, "OS01_SCALE=", 11) == 0) snprintf(scale_v, sizeof(scale_v), "%s", line + 11);
        else if (strncmp(line, "OS01_THEME_SEED=", 16) == 0) snprintf(seed_v, sizeof(seed_v), "%s", line + 16);
        else if (strncmp(line, "OS01_THEME_DARK=", 16) == 0) snprintf(dark_v, sizeof(dark_v), "%s", line + 16);
        else if (strncmp(line, "WM_SHELL_FD=", 12) == 0) snprintf(shellfd_v, sizeof(shellfd_v), "%s", line + 12);
        else if (strncmp(line, "EXTRA_FD=", 9) == 0) snprintf(extrafd_v, sizeof(extrafd_v), "%s", line + 9);
    }
    fclose(rf);
    assert_eq(3, argc_v);
    assert_eq(0, strcmp(argv0, script));
    assert_eq(0, strcmp(argv1, "two words"));
    assert_eq(0, strcmp(argv2, ""));
    assert_eq(0, strcmp(argv3, "  spaced  "));
    assert_eq(0, strcmp(socket_v, "/tmp/os01-test.sock"));
    assert_eq(0, strcmp(scale_v, "150"));
    assert_eq(0, strcmp(seed_v, "orchid"));
    assert_eq(0, strcmp(dark_v, "1"));
    assert_eq(0, strcmp(shellfd_v, "unset"));
    assert_eq(0, strcmp(extrafd_v, "closed"));

    /* Missing/uninstalled entry and deleted program -> ENOENT. */
    errno = 0;
    assert_eq(-1, shell_launch_entry(catalog, "missing", "/tmp/s.sock", 100u,
                                     GFX_SEED_SAGE, 0, NULL));
    assert_eq(ENOENT, errno);
    assert_eq(0, unlink(script));
    errno = 0;
    assert_eq(-1, shell_launch_entry(catalog, "probe", "/tmp/s.sock", 100u,
                                     GFX_SEED_SAGE, 0, NULL));
    assert_eq(ENOENT, errno);

    /* Existing program without execute permission -> EACCES. */
    cat_write_text(script, "#!/bin/sh\nexit 0\n", 0644);
    errno = 0;
    assert_eq(-1, shell_launch_entry(catalog, "probe", "/tmp/s.sock", 100u,
                                     GFX_SEED_SAGE, 0, NULL));
    assert_eq(EACCES, errno);
    cat_chmod(script, 0755);

    /* Long-running child returns immediately from launch and stays alive. */
    pid_t sleep_pid = -1;
    assert_eq(0, shell_launch_entry(catalog, "sleeper", "/tmp/sleeper.sock",
                                    125u, GFX_SEED_CLAY, 0, &sleep_pid));
    assert_true(sleep_pid > 0);
    assert_eq(0, kill(sleep_pid, 0));
    assert_eq(0, kill(sleep_pid, SIGTERM));
    bool killer_flag = true;
    int killer_reaped = 0;
    assert_true(wait_until_reaped(&killer_flag, &killer_reaped, 500));
    assert_false(killer_flag);

    close(42);
    (void)unsetenv("OS01_TEST_RECORD");
    (void)unsetenv("OS01_TEST_FD");
    (void)unsetenv("WM_SHELL_FD");
    app_catalog_destroy(catalog);
    cat_rm_rf(dir);
    (void)flag;
}

static void test_reap_app_failure(void)
{
    TEST_SUITE("shell_apps_reap_children reports only app exit 127");
    char tmpl[] = "/tmp/os01-shell-reap.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_true(dir != NULL);

    char bad_elf[512];
    snprintf(bad_elf, sizeof(bad_elf), "%s/badelf", dir);
    const uint8_t bad_bytes[8] = { 0x7Fu, 'E', 'L', 'F', 0u, 1u, 2u, 3u };
    cat_write_bytes(bad_elf, bad_bytes, sizeof(bad_bytes), 0755);

    char exit127[512];
    snprintf(exit127, sizeof(exit127), "%s/exit127.sh", dir);
    cat_write_text(exit127, "#!/bin/sh\nexit 127\n", 0755);

    char exit0[512];
    snprintf(exit0, sizeof(exit0), "%s/exit0.sh", dir);
    cat_write_text(exit0, "#!/bin/sh\nexit 0\n", 0755);

    cat_write_app(dir, "badelf", "badelf", "BadELF", bad_elf, NULL);
    cat_write_app(dir, "app127", "app127", "App127", exit127, NULL);
    cat_write_app(dir, "app0", "app0", "App0", exit0, NULL);

    app_catalog_t *catalog = app_catalog_create();
    assert_not_null(catalog);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));

    /* Bad ELF: child execv fails and exits 127 -> notice flag set. */
    bool flag = false;
    int reaped = 0;
    pid_t pid = -1;
    assert_eq(0, shell_launch_entry(catalog, "badelf", "/tmp/s.sock", 100u,
                                    GFX_SEED_SAGE, 0, &pid));
    assert_true(wait_until_reaped(&flag, &reaped, 500));
    assert_true(flag);

    /* App may itself exit 127 -> notice flag set. */
    flag = false;
    reaped = 0;
    assert_eq(0, shell_launch_entry(catalog, "app127", "/tmp/s.sock", 100u,
                                    GFX_SEED_SAGE, 0, &pid));
    assert_true(wait_until_reaped(&flag, &reaped, 500));
    assert_true(flag);

    /* App normal exit 0 -> no notice. */
    flag = true;
    reaped = 0;
    assert_eq(0, shell_launch_entry(catalog, "app0", "/tmp/s.sock", 100u,
                                    GFX_SEED_SAGE, 0, &pid));
    assert_true(wait_until_reaped(&flag, &reaped, 500));
    assert_false(flag);

    /* Non-app child (wallpaper/shutdown analogue) exiting 127 -> no notice. */
    pid_t other = fork();
    assert_true(other >= 0);
    if (other == 0) {
        _exit(127);
    }
    flag = true;
    reaped = 0;
    assert_true(wait_until_reaped(&flag, &reaped, 500));
    assert_false(flag);

    app_catalog_destroy(catalog);
    cat_rm_rf(dir);
}


/* ── GUI app catalog Task 5: shell state / layout / policy integration ── */

static void state_open_launcher(shell_state_t *st)
{
    shell_intent_t tmp[SHELL_MAX_INTENTS];
    shell_state_handle_hotkey(st, WM_SHELL_HK_LAUNCHER, 1000ull);
    (void)shell_state_drain_intents(st, tmp, SHELL_MAX_INTENTS);
}

static shell_bar_slots_t state_bar_slots(const shell_state_t *st)
{
    shell_bar_slots_t slots;
    memset(&slots, 0, sizeof(slots));
    const app_entry_t *pinned[8];
    uint32_t form = (uint32_t)st->form_factor;
    size_t np = app_catalog_pinned(st->catalog, form, pinned, 8);
    if (st->form_factor == SHELL_FORM_MOBILE) {
        shell_layout_bar_slots(st->chrome_layout.chrome[SHELL_SURFACE_MOBILE_HOME].width,
                               st->chrome_layout.chrome[SHELL_SURFACE_MOBILE_HOME].height,
                               st->scale_pct, st->form_factor, np, &slots);
    } else {
        shell_layout_bar_slots(st->chrome_layout.chrome[SHELL_SURFACE_PRIMARY_BAR].width,
                               st->chrome_layout.chrome[SHELL_SURFACE_PRIMARY_BAR].height,
                               st->scale_pct, st->form_factor, np, &slots);
    }
    return slots;
}

static void click_rect(shell_state_t *st, shell_surface_slot_t slot, shell_rect_t r, uint64_t now)
{
    assert_true(r.w > 0 && r.h > 0);
    shell_state_handle_click(st, slot, r.x + r.w / 2, r.y + r.h / 2, now);
}

static uint32_t drain_kind_count(shell_state_t *st, shell_intent_kind_t kind,
                                 shell_intent_t *out, uint32_t max_out)
{
    shell_intent_t all[SHELL_MAX_INTENTS];
    uint32_t n = shell_state_drain_intents(st, all, SHELL_MAX_INTENTS);
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (all[i].kind == kind) {
            if (out && k < max_out) out[k] = all[i];
            k++;
        }
    }
    return k;
}

static void test_catalog_launcher_pages(void)
{
    TEST_SUITE("shell launcher catalog results, pagination, search reset and forms");
    char tmpl[] = "/tmp/os01-shell-pages.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_true(dir != NULL);
    char prog[512];
    cat_make_exe(dir, "prog", prog, sizeof(prog));

    char id[16];
    for (int i = 0; i < 14; i++) {
        snprintf(id, sizeof(id), "app%02d", i);
        char name[32];
        snprintf(name, sizeof(name), "应用%02d", i);
        cat_write_app_full(dir, id, prog, name, id, "apps", "");
    }
    app_catalog_t *catalog = app_catalog_create();
    assert_not_null(catalog);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));

    shell_state_t st;
    shell_state_init(&st, 1280u, 720u, 100u, GFX_SEED_SAGE, false, false, true);
    shell_state_set_catalog(&st, catalog);
    state_open_launcher(&st);
    assert_eq((int)SHELL_OVERLAY_LAUNCHER, (int)st.active_overlay);
    assert_eq(14u, st.launcher_item_count);

    shell_launcher_grid_t grid = shell_geom_launcher_grid(&st, st.launcher_item_count);
    assert_true(grid.cols >= 1);
    assert_true(grid.visible_rows >= 1);
    assert_true(grid.per_page >= 1);
    assert_true(grid.per_page < 14); /* fixture must span pages */
    int32_t expect_pages = (14 + grid.per_page - 1) / grid.per_page;
    assert_eq(expect_pages, grid.page_count);
    assert_eq(0u, st.launcher_page);

    /* Clicking the first cell launches the first item. */
    shell_rect_t c0 = shell_layout_launcher_cell(&grid, 0);
    assert_true(c0.w > 0 && c0.h > 0);
    click_rect(&st, SHELL_SURFACE_OVERLAY, c0, 1100ull);
    shell_intent_t intents[SHELL_MAX_INTENTS];
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_LAUNCH_APP, intents, SHELL_MAX_INTENTS));
    assert_eq(0, strcmp(intents[0].app_id, st.launcher_items[0]->id));
    assert_eq((int)SHELL_OVERLAY_NONE, (int)st.active_overlay);

    /* Next-page button switches pages and cell 0 launches index per_page. */
    state_open_launcher(&st);
    grid = shell_geom_launcher_grid(&st, st.launcher_item_count);
    click_rect(&st, SHELL_SURFACE_OVERLAY, grid.next_btn, 1200ull);
    assert_eq(1u, st.launcher_page);
    assert_eq((int)SHELL_OVERLAY_LAUNCHER, (int)st.active_overlay);
    c0 = shell_layout_launcher_cell(&grid, 0);
    click_rect(&st, SHELL_SURFACE_OVERLAY, c0, 1250ull);
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_LAUNCH_APP, intents, SHELL_MAX_INTENTS));
    assert_eq(0, strcmp(intents[0].app_id, st.launcher_items[grid.per_page]->id));

    /* Keyboard focus movement wraps across pages and Enter launches focus. */
    state_open_launcher(&st);
    for (int32_t i = 0; i < grid.per_page; i++) {
        shell_state_handle_key(&st, SHELL_KEY_TAB, 0u, true, 1300ull);
    }
    assert_eq(grid.per_page, st.launcher_focus_idx);
    assert_eq(1u, st.launcher_page);
    shell_state_handle_key(&st, SHELL_KEY_ENTER, 0u, true, 1310ull);
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_LAUNCH_APP, intents, SHELL_MAX_INTENTS));
    assert_eq(0, strcmp(intents[0].app_id, st.launcher_items[grid.per_page]->id));

    /* Search changes reset to page 0 and reset focus; page count follows results. */
    state_open_launcher(&st);
    click_rect(&st, SHELL_SURFACE_OVERLAY, grid.next_btn, 1400ull);
    assert_eq(1u, st.launcher_page);
    shell_state_handle_key(&st, 0u, (uint32_t)'a', true, 1410ull);
    shell_state_handle_key(&st, 0u, (uint32_t)'p', true, 1411ull);
    shell_state_handle_key(&st, 0u, (uint32_t)'p', true, 1412ull);
    shell_state_handle_key(&st, 0u, (uint32_t)'0', true, 1413ull);
    assert_eq(0u, st.launcher_page);
    assert_eq(0, st.launcher_focus_idx);
    assert_eq(0, strcmp(st.search_query, "app0"));
    assert_eq(10u, st.launcher_item_count); /* app00..app09 */
    grid = shell_geom_launcher_grid(&st, st.launcher_item_count);
    assert_eq(1, grid.page_count);
    shell_state_handle_key(&st, SHELL_KEY_ESC, 0u, true, 1420ull);
    assert_eq(0u, st.search_query[0]);
    assert_eq((int)SHELL_OVERLAY_LAUNCHER, (int)st.active_overlay);

    /* Zero-result catalog: no crashes, no launches, page count 0. */
    shell_state_handle_dismiss(&st);
    app_catalog_t *empty = app_catalog_create();
    assert_not_null(empty);
    shell_state_set_catalog(&st, empty);
    state_open_launcher(&st);
    assert_eq(0u, st.launcher_item_count);
    grid = shell_geom_launcher_grid(&st, 0);
    assert_eq(0, grid.page_count);
    shell_state_handle_key(&st, SHELL_KEY_TAB, 0u, true, 1500ull);
    shell_state_handle_key(&st, SHELL_KEY_ENTER, 0u, true, 1510ull);
    shell_state_handle_key(&st, SHELL_KEY_DOWN, 0u, true, 1520ull);
    assert_eq(0u, drain_kind_count(&st, SHELL_INTENT_LAUNCH_APP, NULL, 0));
    click_rect(&st, SHELL_SURFACE_OVERLAY, grid.prev_btn, 1530ull);
    assert_eq(0u, st.launcher_page);
    click_rect(&st, SHELL_SURFACE_OVERLAY, grid.next_btn, 1540ull);
    assert_eq(0u, st.launcher_page);
    assert_eq((int)SHELL_OVERLAY_LAUNCHER, (int)st.active_overlay);
    app_catalog_destroy(empty);

    /* Three forms and scales: grid dimensions and page navigation stay valid. */
    struct {
        uint32_t sw, sh, scale;
        shell_form_factor_t form;
    } cases[] = {
        { 1280u, 720u, 100u, SHELL_FORM_DESKTOP },
        { 1920u, 1080u, 200u, SHELL_FORM_COMPACT },
        { 390u, 844u, 100u, SHELL_FORM_MOBILE },
        { 390u, 844u, 150u, SHELL_FORM_MOBILE },
    };
    for (size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
        shell_state_t cs;
        shell_state_init(&cs, cases[k].sw, cases[k].sh, cases[k].scale,
                         GFX_SEED_SAGE, false, false, true);
        assert_eq((int)cases[k].form, (int)cs.form_factor);
        shell_state_set_catalog(&cs, catalog);
        state_open_launcher(&cs);
        shell_launcher_grid_t g2 = shell_geom_launcher_grid(&cs, cs.launcher_item_count);
        assert_eq(14u, cs.launcher_item_count);
        assert_true(g2.per_page >= 1);
        int32_t ep = (14 + g2.per_page - 1) / g2.per_page;
        assert_eq(ep, g2.page_count);
        if (g2.page_count > 1) {
            click_rect(&cs, SHELL_SURFACE_OVERLAY, g2.next_btn, 2000ull);
            assert_eq(1u, cs.launcher_page);
            click_rect(&cs, SHELL_SURFACE_OVERLAY, g2.prev_btn, 2010ull);
            assert_eq(0u, cs.launcher_page);
        }
    }

    app_catalog_destroy(catalog);
    cat_rm_rf(dir);
}

static void test_pinned_window_identity(void)
{
    TEST_SUITE("shell pinned slots use stable app IDs and MRU activation");
    char tmpl[] = "/tmp/os01-shell-pinned.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_true(dir != NULL);
    char prog[512];
    cat_make_exe(dir, "prog", prog, sizeof(prog));

    cat_write_app_full(dir, "terminal", prog, "终端", "terminal;sh", "terminal", "terminal");
    cat_write_app_full(dir, "pulse", prog, "系统监控", "monitor;cpu", "monitor", "system-monitor");
    cat_write_app_full(dir, "files", prog, "文件", "files;folder", "files", "file-manager");

    app_catalog_t *catalog = app_catalog_create();
    assert_not_null(catalog);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));

    shell_state_t st;
    shell_state_init(&st, 1280u, 720u, 100u, GFX_SEED_SAGE, false, false, true);
    shell_state_set_catalog(&st, catalog);

    wm_evt_shell_window_list_v2_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.generation = 1u;
    hdr.form_factor = SHELL_FORM_DESKTOP;
    hdr.scale_pct = 100u;
    hdr.focused_handle = 22u;
    hdr.count = 5u;
    wm_shell_window_info_v2_t wins[5];
    memset(wins, 0, sizeof(wins));
    wins[0].handle = 20u; wins[0].layer = WM_LAYER_NORMAL;
    snprintf(wins[0].app_id, sizeof(wins[0].app_id), "terminal");
    snprintf(wins[0].title, sizeof(wins[0].title), "Terminal");
    wins[1].handle = 21u; wins[1].layer = WM_LAYER_NORMAL;
    snprintf(wins[1].app_id, sizeof(wins[1].app_id), "terminal");
    snprintf(wins[1].title, sizeof(wins[1].title), "Terminal");
    wins[2].handle = 22u; wins[2].layer = WM_LAYER_NORMAL;
    snprintf(wins[2].app_id, sizeof(wins[2].app_id), "files");
    snprintf(wins[2].title, sizeof(wins[2].title), "sh");
    wins[3].handle = 23u; wins[3].layer = WM_LAYER_NORMAL;
    snprintf(wins[3].title, sizeof(wins[3].title), "sh");
    wins[4].handle = 24u; wins[4].layer = WM_LAYER_NORMAL;
    snprintf(wins[4].title, sizeof(wins[4].title), "Unknown");
    shell_state_apply_window_list_v2(&st, &hdr, wins, 5u);

    assert_eq(2u, shell_state_count_app_windows(&st, "terminal"));
    assert_eq(1u, shell_state_count_app_windows(&st, "files"));
    assert_eq(0u, shell_state_count_app_windows(&st, "sh"));
    assert_eq(0u, shell_state_count_app_windows(&st, "unknown"));
    assert_eq(0u, shell_state_count_app_windows(&st, ""));
    assert_eq(0u, shell_state_count_app_windows(&st, NULL));

    shell_bar_slots_t slots = state_bar_slots(&st);
    assert_true(slots.app_slots >= 3);
    shell_intent_t intents[SHELL_MAX_INTENTS];

    /* Clicking pinned terminal activates MRU handle 20 despite focused=files. */
    click_rect(&st, SHELL_SURFACE_PRIMARY_BAR, slots.apps[0], 1000ull);
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_WM_WINDOW_ACTION, intents, SHELL_MAX_INTENTS));
    assert_eq(WM_SHELL_ACT_ACTIVATE, intents[0].wm_action);
    assert_eq(20u, intents[0].target_handle);

    /* Focused MRU instance is still targeted (WM activation is idempotent). */
    hdr.focused_handle = 20u;
    shell_state_apply_window_list_v2(&st, &hdr, wins, 5u);
    click_rect(&st, SHELL_SURFACE_PRIMARY_BAR, slots.apps[0], 1100ull);
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_WM_WINDOW_ACTION, intents, SHELL_MAX_INTENTS));
    assert_eq(WM_SHELL_ACT_ACTIVATE, intents[0].wm_action);
    assert_eq(20u, intents[0].target_handle);

    /* Files window titled "sh" activates by app_id, not title substring. */
    hdr.focused_handle = 20u;
    shell_state_apply_window_list_v2(&st, &hdr, wins, 5u);
    click_rect(&st, SHELL_SURFACE_PRIMARY_BAR, slots.apps[2], 1200ull);
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_WM_WINDOW_ACTION, intents, SHELL_MAX_INTENTS));
    assert_eq(22u, intents[0].target_handle);
    assert_eq(WM_SHELL_ACT_ACTIVATE, intents[0].wm_action);

    /* Minimized MRU window still activates rather than toggling minimize. */
    wins[0].flags = WM_SHELL_WIN_MINIMIZED;
    hdr.focused_handle = 20u;
    shell_state_apply_window_list_v2(&st, &hdr, wins, 5u);
    click_rect(&st, SHELL_SURFACE_PRIMARY_BAR, slots.apps[0], 1300ull);
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_WM_WINDOW_ACTION, intents, SHELL_MAX_INTENTS));
    assert_eq(20u, intents[0].target_handle);
    assert_eq(WM_SHELL_ACT_ACTIVATE, intents[0].wm_action);
    wins[0].flags = 0u;

    /* No running windows: pinned click launches a new instance by ID. */
    wm_evt_shell_window_list_v2_t empty_hdr;
    memset(&empty_hdr, 0, sizeof(empty_hdr));
    empty_hdr.generation = 2u;
    empty_hdr.form_factor = SHELL_FORM_DESKTOP;
    empty_hdr.scale_pct = 100u;
    shell_state_apply_window_list_v2(&st, &empty_hdr, NULL, 0u);
    assert_eq(0u, shell_state_count_app_windows(&st, "terminal"));
    click_rect(&st, SHELL_SURFACE_PRIMARY_BAR, slots.apps[0], 1400ull);
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_LAUNCH_APP, intents, SHELL_MAX_INTENTS));
    assert_eq(0, strcmp(intents[0].app_id, "terminal"));

    /* Legacy snapshot conversion clears app IDs. */
    shell_state_apply_window_list_v2(&st, &hdr, wins, 5u);
    assert_eq(2u, shell_state_count_app_windows(&st, "terminal"));
    wm_evt_shell_window_list_t old_hdr;
    memset(&old_hdr, 0, sizeof(old_hdr));
    old_hdr.generation = 3u;
    old_hdr.form_factor = SHELL_FORM_DESKTOP;
    old_hdr.scale_pct = 100u;
    old_hdr.count = 2u;
    wm_shell_window_info_t old_wins[2];
    memset(old_wins, 0, sizeof(old_wins));
    old_wins[0].handle = 30u; old_wins[0].layer = WM_LAYER_NORMAL;
    snprintf(old_wins[0].title, sizeof(old_wins[0].title), "Terminal");
    old_wins[1].handle = 31u; old_wins[1].layer = WM_LAYER_NORMAL;
    snprintf(old_wins[1].title, sizeof(old_wins[1].title), "Files");
    shell_state_apply_window_list(&st, &old_hdr, old_wins, 2u);
    assert_eq(2u, st.window_count);
    assert_eq(0u, st.windows[0].app_id[0]);
    assert_eq(0u, st.windows[1].app_id[0]);
    assert_eq(0u, shell_state_count_app_windows(&st, "terminal"));
    assert_eq(0u, shell_state_count_app_windows(&st, "files"));

    app_catalog_destroy(catalog);
    cat_rm_rf(dir);
}

static void test_role_candidates(void)
{
    TEST_SUITE("role shortcuts resolve defaults, filter launcher or warn");
    char tmpl[] = "/tmp/os01-shell-roles.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_true(dir != NULL);
    char prog[512];
    cat_make_exe(dir, "prog", prog, sizeof(prog));

    cat_write_app_full(dir, "terminal", prog, "终端", "terminal;sh", "terminal", "terminal");
    cat_write_app_full(dir, "pulse", prog, "系统监控", "monitor;cpu", "monitor", "system-monitor");
    cat_write_app_full(dir, "pulse2", prog, "监控2", "monitor", "monitor", "system-monitor");
    cat_write_app_full(dir, "files", prog, "文件", "files", "files", "file-manager");
    cat_write_app_full(dir, "settings", prog, "设置", "settings", "settings", "settings");
    char conf[512];
    snprintf(conf, sizeof(conf), "%s/defaults.conf", dir);
    cat_write_text(conf, "Default.system-monitor=missing\n", 0644);

    app_catalog_t *catalog = app_catalog_create();
    assert_not_null(catalog);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));

    shell_state_t st;
    shell_state_init(&st, 390u, 844u, 100u, GFX_SEED_SAGE, false, false, true);
    shell_state_set_catalog(&st, catalog);

    /* Monitor card with two candidates + invalid default opens filtered Launcher. */
    shell_state_handle_click(&st, SHELL_SURFACE_MOBILE_HOME, 195, 195, 1000ull);
    assert_eq((int)SHELL_OVERLAY_LAUNCHER, (int)st.active_overlay);
    assert_eq(0, strcmp(st.launcher_role_filter, "system-monitor"));
    assert_eq(2u, st.launcher_item_count);
    shell_intent_t intents[SHELL_MAX_INTENTS];
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_SWITCH_OVERLAY, intents, SHELL_MAX_INTENTS));
    assert_eq((int)SHELL_OVERLAY_LAUNCHER, (int)intents[0].overlay_kind);
    shell_launcher_grid_t grid = shell_geom_launcher_grid(&st, st.launcher_item_count);
    shell_rect_t c0 = shell_layout_launcher_cell(&grid, 0);
    click_rect(&st, SHELL_SURFACE_OVERLAY, c0, 1100ull);
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_LAUNCH_APP, intents, SHELL_MAX_INTENTS));
    assert_eq(0, strcmp(intents[0].app_id, "pulse"));
    assert_eq((int)SHELL_OVERLAY_NONE, (int)st.active_overlay);

    /* Unique file-manager role: storage card launches directly. */
    shell_state_handle_click(&st, SHELL_SURFACE_MOBILE_HOME, 195, 310, 1200ull);
    assert_eq((int)SHELL_OVERLAY_NONE, (int)st.active_overlay);
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_LAUNCH_APP, intents, SHELL_MAX_INTENTS));
    assert_eq(0, strcmp(intents[0].app_id, "files"));

    /* Valid configured default wins over multiple candidates. */
    cat_write_text(conf, "Default.system-monitor=pulse2\n", 0644);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));
    shell_state_set_catalog(&st, catalog);
    shell_state_handle_click(&st, SHELL_SURFACE_MOBILE_HOME, 195, 195, 1300ull);
    assert_eq((int)SHELL_OVERLAY_NONE, (int)st.active_overlay);
    assert_eq(1u, drain_kind_count(&st, SHELL_INTENT_LAUNCH_APP, intents, SHELL_MAX_INTENTS));
    assert_eq(0, strcmp(intents[0].app_id, "pulse2"));

    /* Zero terminal candidates: Launcher footer terminal shortcut warns, no launch. */
    char tpath[512];
    snprintf(tpath, sizeof(tpath), "%s/terminal.app", dir);
    assert_eq(0, unlink(tpath));
    cat_write_text(conf, "", 0644);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));
    shell_state_set_catalog(&st, catalog);
    /* Desktop-sized state so the footer geometry has ample space. */
    shell_state_t dst;
    shell_state_init(&dst, 1280u, 720u, 100u, GFX_SEED_SAGE, false, false, true);
    shell_state_set_catalog(&dst, catalog);
    state_open_launcher(&dst);
    shell_launcher_grid_t dg = shell_geom_launcher_grid(&dst, dst.launcher_item_count);
    assert_true(dg.terminal_btn.w > 0 && dg.terminal_btn.h > 0);
    click_rect(&dst, SHELL_SURFACE_OVERLAY, dg.terminal_btn, 1400ull);
    assert_true(dst.snackbar_visible);
    assert_eq(0, strcmp(dst.snackbar_text, "应用不可用"));
    assert_eq(0u, drain_kind_count(&dst, SHELL_INTENT_LAUNCH_APP, NULL, 0));

    app_catalog_destroy(catalog);
    cat_rm_rf(dir);
}

static void test_refresh_pending_intent(void)
{
    TEST_SUITE("catalog refresh rebuilds launcher and pending intents re-lookup by ID");
    char tmpl[] = "/tmp/os01-shell-refresh.XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert_true(dir != NULL);
    char prog[512];
    cat_make_exe(dir, "prog", prog, sizeof(prog));
    cat_write_app_full(dir, "alpha", prog, "Alpha", "a", "apps", "");
    cat_write_app_full(dir, "beta", prog, "Beta", "b", "apps", "");
    cat_write_app_full(dir, "gamma", prog, "Gamma", "g", "apps", "");

    app_catalog_t *catalog = app_catalog_create();
    assert_not_null(catalog);
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));
    shell_state_t st;
    shell_state_init(&st, 1280u, 720u, 100u, GFX_SEED_SAGE, false, false, true);
    shell_state_set_catalog(&st, catalog);
    state_open_launcher(&st);
    assert_eq(3u, st.launcher_item_count);
    shell_launcher_grid_t grid = shell_geom_launcher_grid(&st, st.launcher_item_count);
    shell_rect_t cell1 = shell_layout_launcher_cell(&grid, 1);
    click_rect(&st, SHELL_SURFACE_OVERLAY, cell1, 1000ull);
    shell_intent_t intents[SHELL_MAX_INTENTS];
    uint32_t n = shell_state_drain_intents(&st, intents, SHELL_MAX_INTENTS);
    assert_eq(2u, n); /* SWITCH_OVERLAY + LAUNCH_APP */
    shell_intent_t pending;
    bool have_pending = false;
    for (uint32_t i = 0; i < n; i++) {
        if (intents[i].kind == SHELL_INTENT_LAUNCH_APP) {
            pending = intents[i];
            have_pending = true;
        }
    }
    assert_true(have_pending);
    assert_eq(0, strcmp(pending.app_id, "beta"));

    /* Uninstall beta, add delta; refresh while a Launcher view is open. */
    char bpath[512];
    snprintf(bpath, sizeof(bpath), "%s/beta.app", dir);
    assert_eq(0, unlink(bpath));
    cat_write_app_full(dir, "delta", prog, "Delta", "d", "apps", "");
    state_open_launcher(&st);
    st.launcher_focus_idx = 2;
    st.dirty_mask = 0u;
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));
    shell_state_set_catalog(&st, catalog);
    assert_null(app_catalog_find(catalog, "beta"));
    assert_not_null(app_catalog_find(catalog, "delta"));
    assert_eq(3u, st.launcher_item_count);
    assert_eq(0, strcmp(st.launcher_items[0]->id, "alpha"));
    assert_eq(0, strcmp(st.launcher_items[1]->id, "delta"));
    assert_eq(0, strcmp(st.launcher_items[2]->id, "gamma"));
    assert_true((st.dirty_mask & (1u << SHELL_SURFACE_OVERLAY)) != 0u);

    /* Removing more entries clamps stale focus/page indices safely. */
    snprintf(bpath, sizeof(bpath), "%s/delta.app", dir);
    assert_eq(0, unlink(bpath));
    snprintf(bpath, sizeof(bpath), "%s/gamma.app", dir);
    assert_eq(0, unlink(bpath));
    assert_eq(0, app_catalog_refresh(catalog, dir, NULL));
    st.launcher_focus_idx = 2;
    st.launcher_page = 3;
    shell_state_set_catalog(&st, catalog);
    assert_eq(1u, st.launcher_item_count);
    assert_eq(0, st.launcher_focus_idx);
    assert_eq(0u, st.launcher_page);

    /* Pending intent still names the old ID and cannot launch the new entry. */
    assert_null(app_catalog_find(catalog, pending.app_id));
    errno = 0;
    assert_eq(-1, shell_launch_entry(catalog, pending.app_id, "/tmp/s.sock",
                                    100u, GFX_SEED_SAGE, 0, NULL));
    assert_eq(ENOENT, errno);

    app_catalog_destroy(catalog);
    cat_rm_rf(dir);
}

HOST_CASE(HOSTTEST_SUITE_ID, catalog_launcher_pages, NULL, test_catalog_launcher_pages, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, pinned_window_identity, NULL, test_pinned_window_identity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, role_candidates, NULL, test_role_candidates, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, refresh_pending_intent, NULL, test_refresh_pending_intent, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, spawn_entry, NULL, test_spawn_entry, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, reap_app_failure, NULL, test_reap_app_failure, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, catalog_files, NULL, test_catalog_files, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, catalog_refresh, NULL, test_catalog_refresh, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, catalog_policy, NULL, test_catalog_policy, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, catalog_icons, NULL, test_catalog_icons, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, cli_privileged_fd_and_options, NULL, test_cli_privileged_fd_and_options, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, three_form_factors_layer_v2_validation, NULL, test_three_form_factors_layer_v2_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, memory_budget_and_oom_rejection, NULL, test_memory_budget_and_oom_rejection, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
