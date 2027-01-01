/* @os01-test
 * id: test_gui6g_sys_service
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: gui6g-sys-service
 * framework: none
 * scenarios: [gui.gui6g.desktop_config_and_services]
 */
#define HOSTTEST_SUITE_ID gui6g_sys_service
#include "test_framework.h"

#include "app_cli.h"
#include "desktop_config.h"
#include "sys_service.h"
#include "wm/wm_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void test_desktop_config_roundtrip_and_watch(void)
{
    char dir[] = "/tmp/os01-gui6g-cfg.XXXXXX";
    assert_true(mkdtemp(dir) != NULL);

    char path[256];
    snprintf(path, sizeof(path), "%s/os01-desktop.conf", dir);

    desktop_config_t cfg;
    assert_true(desktop_config_load(path, &cfg) == -1);
    assert_true(cfg.scale_pct == 100u);
    assert_true(cfg.theme_seed == 0u);
    assert_true(!cfg.dark_mode);
    assert_true(cfg.focus_ring_dp == 2u);
    assert_true(strcmp(cfg.wallpaper, DESKTOP_CONF_DEFAULT_WP) == 0);

    desktop_config_watch_t watch;
    desktop_config_watch_init(&watch, path, &cfg);
    desktop_config_t polled;
    assert_true(!desktop_config_watch_poll(&watch, &polled));

    /* External save -> watcher detects */
    cfg.scale_pct = 150u;
    cfg.theme_seed = 2u; /* orchid */
    cfg.dark_mode = true;
    cfg.focus_ring_dp = 1u;
    cfg.tty_sync = true;
    snprintf(cfg.wallpaper, sizeof(cfg.wallpaper), "/usr/share/wallpapers/custom.jpg");
    assert_true(desktop_config_save(path, &cfg) == 0);

    assert_true(desktop_config_watch_poll(&watch, &polled));
    assert_true(desktop_config_equals(&polled, &cfg));
    assert_true(polled.scale_pct == 150u);
    assert_true(polled.theme_seed == 2u);
    assert_true(polled.dark_mode);
    assert_true(polled.focus_ring_dp == 1u);
    assert_true(polled.tty_sync);
    assert_true(strcmp(polled.wallpaper, "/usr/share/wallpapers/custom.jpg") == 0);

    /* Unchanged poll returns false */
    assert_true(!desktop_config_watch_poll(&watch, &polled));

    /* Same-second, same-size atomic edit (dark=1 -> dark=0) MUST be detected via inode */
    cfg.dark_mode = false;
    assert_true(desktop_config_save(path, &cfg) == 0);
    assert_true(desktop_config_watch_poll(&watch, &polled));
    assert_true(!polled.dark_mode);

    /* Self-write suppression via mark_saved() */
    cfg.theme_seed = 3u; /* clay */
    snprintf(cfg.wallpaper, sizeof(cfg.wallpaper), "none");
    assert_true(desktop_config_save(path, &cfg) == 0);
    desktop_config_watch_mark_saved(&watch, &cfg);
    assert_true(!desktop_config_watch_poll(&watch, &polled));

    /* Explicit wallpaper=none is preserved on load */
    assert_true(desktop_config_load(path, &polled) == 0);
    assert_true(strcmp(polled.wallpaper, "none") == 0);

    /* Invalid values in file fall back safely */
    FILE *fp = fopen(path, "w");
    assert_true(fp != NULL);
    fprintf(fp, "scale=999\nseed=invalid\ndark=1\nfocus_ring=9\nwallpaper=relative.jpg\n");
    fclose(fp);

    assert_true(desktop_config_load(path, &polled) == 0);
    assert_true(polled.scale_pct == 100u);
    assert_true(polled.theme_seed == 0u);
    assert_true(polled.dark_mode);
    assert_true(polled.focus_ring_dp == 2u);
    assert_true(strcmp(polled.wallpaper, DESKTOP_CONF_DEFAULT_WP) == 0);

    /* Trailing garbage, invalid tty_sync, '..' wallpaper, and oversized line (>384 B) */
    fp = fopen(path, "w");
    assert_true(fp != NULL);
    fprintf(fp, "tty_sync=1\nscale=100abc\nfocus_ring=abc\ntty_sync=invalid\n"
                "wallpaper=/usr/share/wallpapers/../etc/passwd\n");
    fprintf(fp, "# ");
    for (int i = 0; i < 420; i++) {
        fputc('x', fp);
    }
    fprintf(fp, "dark=0\nscale=200\n");
    fclose(fp);

    assert_true(desktop_config_load(path, &polled) == 0);
    assert_true(polled.scale_pct == 200u);
    assert_true(polled.focus_ring_dp == 2u);
    assert_true(polled.tty_sync);
    assert_true(!polled.dark_mode); /* default false, oversized line tail discarded */
    assert_true(strcmp(polled.wallpaper, DESKTOP_CONF_DEFAULT_WP) == 0);

    /* Oversized line where tail looks like a key=value must be discarded */
    fp = fopen(path, "w");
    assert_true(fp != NULL);
    fprintf(fp, "wallpaper=/");
    for (int i = 0; i < 420; i++) {
        fputc('a', fp);
    }
    fprintf(fp, "scale=150\ndark=1\n");
    fclose(fp);

    assert_true(desktop_config_load(path, &polled) == 0);
    assert_true(polled.scale_pct == 100u);
    assert_true(polled.dark_mode);
    assert_true(strcmp(polled.wallpaper, DESKTOP_CONF_DEFAULT_WP) == 0);

    (void)unlink(path);
    (void)rmdir(dir);
}

static void test_sys_service_parsers_and_probes(void)
{
    /* 1a. Fake /proc with OS01 /proc/<pid>/status (Name:\tdropbear) */
    char proc_dir[] = "/tmp/os01-gui6g-proc.XXXXXX";
    assert_true(mkdtemp(proc_dir) != NULL);

    char pid_dir[256];
    char status_path[256];
    char cmdline_path[256];
    snprintf(pid_dir, sizeof(pid_dir), "%s/4242", proc_dir);
    assert_true(mkdir(pid_dir, 0755) == 0);
    snprintf(status_path, sizeof(status_path), "%s/status", pid_dir);
    FILE *fp = fopen(status_path, "w");
    assert_true(fp != NULL);
    fprintf(fp, "Name:\tdropbear\nPid:\t4242\nState:\tS (sleeping)\n");
    fclose(fp);

    sys_ssh_status_t ssh = sys_service_probe_ssh_in(proc_dir);
    assert_true(ssh.running);
    assert_true(ssh.pid == 4242);

    /* 1a-zombie. Zombie dropbear must NOT be reported as running */
    fp = fopen(status_path, "w");
    assert_true(fp != NULL);
    fprintf(fp, "Name:\tdropbear\nPid:\t4242\nState:\tZ (zombie)\n");
    fclose(fp);
    ssh = sys_service_probe_ssh_in(proc_dir);
    assert_true(!ssh.running);

    /* sys_service_stop_ssh rejects pid <= 1 */
    assert_true(sys_service_stop_ssh(0) == -1);
    assert_true(sys_service_stop_ssh(-1) == -1);

    /* 1b. Fallback to /proc/<pid>/cmdline when status is absent */
    (void)unlink(status_path);
    snprintf(cmdline_path, sizeof(cmdline_path), "%s/cmdline", pid_dir);
    fp = fopen(cmdline_path, "wb");
    assert_true(fp != NULL);
    const char cmd[] = "/bin/dropbear\0-R\0-F\0";
    assert_true(fwrite(cmd, 1u, sizeof(cmd) - 1u, fp) == sizeof(cmd) - 1u);
    fclose(fp);

    ssh = sys_service_probe_ssh_in(proc_dir);
    assert_true(ssh.running);
    assert_true(ssh.pid == 4242);

    (void)unlink(cmdline_path);
    (void)rmdir(pid_dir);
    ssh = sys_service_probe_ssh_in(proc_dir);
    assert_true(!ssh.running);
    (void)rmdir(proc_dir);

    /* 2. External mounts parser (including oversized line >512 B) */
    FILE *mf = tmpfile();
    assert_true(mf != NULL);
    fprintf(mf,
            "/dev/vda1 / ext2 rw 0 0\n"
            "proc /proc proc rw 0 0\n"
            "/dev/sda1 /mnt/usb0 fat32 rw 0 0\n");
    for (int i = 0; i < 550; i++) {
        fputc('z', mf);
    }
    fprintf(mf, " /dev/sdc1 /mnt/ghost ext2 rw 0 0\n"
                "/dev/sdb1 /mnt/backup ext2 ro 0 0\n");
    rewind(mf);
    sys_mount_entry_t mounts[4];
    size_t mc = sys_service_parse_external_mounts(mf, mounts, 4);
    fclose(mf);
    assert_true(mc == 2u);
    assert_true(strcmp(mounts[0].mountpoint, "/mnt/usb0") == 0);
    assert_true(strcmp(mounts[1].fstype, "ext2") == 0);

    /* 3. meminfo parser + MemFree fallback + live sysinfo snapshot (CLOCK_MONOTONIC) */
    FILE *memf = tmpfile();
    assert_true(memf != NULL);
    fprintf(memf, "MemTotal:       524288 kB\nMemFree:        100000 kB\nMemAvailable:   312000 kB\n");
    rewind(memf);
    uint64_t total_kb = 0, avail_kb = 0;
    sys_service_parse_meminfo(memf, &total_kb, &avail_kb);
    fclose(memf);
    assert_true(total_kb == 524288ULL);
    assert_true(avail_kb == 312000ULL);

    memf = tmpfile();
    assert_true(memf != NULL);
    fprintf(memf, "MemTotal:       262144 kB\nMemFree:        123456 kB\n");
    rewind(memf);
    sys_service_parse_meminfo(memf, &total_kb, &avail_kb);
    fclose(memf);
    assert_true(total_kb == 262144ULL);
    assert_true(avail_kb == 123456ULL);

    sys_info_snapshot_t snap;
    sys_service_read_sysinfo(&snap);
    assert_true(snap.sysname[0] != '\0');
    assert_true(!snap.wifi_available);

    /* 4. setres -l parser: overflow token, deduplication, and SYS_SVC_MAX_MODES cap */
    const char *setres_out =
        "Supported modes:\n"
        "  99999999999999999999999999999999999x720\n"
        "  1280x99999999999999999999999999999999999\n"
        "  800x600\n"
        "  800x600\n"
        "  1024x768\n"
        "  1280x720 *\n"
        "  1920x1080\n"
        "Current: 1280x720\n";
    sys_display_modes_t dm;
    sys_service_parse_setres_list(setres_out, &dm);
    assert_true(dm.count == 4u);
    assert_true(dm.has_current);
    assert_true(dm.current_w == 1280u);
    assert_true(dm.current_h == 720u);
    assert_true(dm.modes[3].width == 1920u);
    assert_true(dm.modes[3].height == 1080u);

    char many_modes[1024];
    size_t pos = 0u;
    for (uint32_t i = 0; i < SYS_SVC_MAX_MODES + 4u; i++) {
        pos += (size_t)snprintf(many_modes + pos, sizeof(many_modes) - pos,
                                "  %ux%u\n", 640u + i * 16u, 480u + i * 12u);
    }
    sys_service_parse_setres_list(many_modes, &dm);
    assert_true(dm.count == SYS_SVC_MAX_MODES);

    /* 5. Wallpaper enumerator: sorting, hidden files, cap truncation, NULL out_paths */
    char wp_dir[] = "/tmp/os01-gui6g-wp.XXXXXX";
    assert_true(mkdtemp(wp_dir) != NULL);
    char f1[256], f2[256], f3[256], f4[256];
    snprintf(f1, sizeof(f1), "%s/b_wall.jpg", wp_dir);
    snprintf(f2, sizeof(f2), "%s/a_wall.ppm", wp_dir);
    snprintf(f3, sizeof(f3), "%s/notes.txt", wp_dir);
    snprintf(f4, sizeof(f4), "%s/.hidden.jpg", wp_dir);
    FILE *w1 = fopen(f1, "w"); assert_true(w1 != NULL); fclose(w1);
    FILE *w2 = fopen(f2, "w"); assert_true(w2 != NULL); fclose(w2);
    FILE *w3 = fopen(f3, "w"); assert_true(w3 != NULL); fclose(w3);
    FILE *w4 = fopen(f4, "w"); assert_true(w4 != NULL); fclose(w4);

    char wps[4][SYS_SVC_PATH_MAX];
    size_t wc = sys_service_list_wallpapers(wp_dir, wps, 4);
    assert_true(wc == 2u);
    assert_true(strstr(wps[0], "a_wall.ppm") != NULL);
    assert_true(strstr(wps[1], "b_wall.jpg") != NULL);

    assert_true(sys_service_list_wallpapers(wp_dir, wps, 1) == 1u);
    assert_true(sys_service_list_wallpapers(wp_dir, NULL, 0) == 2u);

    (void)unlink(f1); (void)unlink(f2); (void)unlink(f3); (void)unlink(f4);
    (void)rmdir(wp_dir);
}

static void test_app_cli_helpers(void)
{
    assert_true(strcmp(app_cli_default_socket(), WM_DEFAULT_SOCKET_PATH) == 0);

    /* Strict unsigned range parser */
    uint32_t v = 0u;
    assert_true(app_cli_parse_u32("150", 100u, 300u, &v) && v == 150u);
    assert_true(!app_cli_parse_u32("99", 100u, 300u, &v));
    assert_true(!app_cli_parse_u32("301", 100u, 300u, &v));
    assert_true(!app_cli_parse_u32("-1", 0u, 300u, &v));
    assert_true(!app_cli_parse_u32("+150", 0u, 300u, &v));
    assert_true(!app_cli_parse_u32(" 150", 0u, 300u, &v));
    assert_true(!app_cli_parse_u32("150x", 0u, 300u, &v));
    assert_true(!app_cli_parse_u32("4294967296", 0u, UINT32_MAX, &v));
    assert_true(!app_cli_parse_u32("", 0u, 300u, &v));
    assert_true(!app_cli_parse_u32(NULL, 0u, 300u, &v));

    /* Theme seed names + numeric aliases */
    uint32_t seed = 9u;
    assert_true(app_cli_parse_seed("sage", &seed) && seed == 0u);
    assert_true(app_cli_parse_seed("SLATE", &seed) && seed == 1u);
    assert_true(app_cli_parse_seed("Orchid", &seed) && seed == 2u);
    assert_true(app_cli_parse_seed("clay", &seed) && seed == 3u);
    assert_true(app_cli_parse_seed("2", &seed) && seed == 2u);
    assert_true(!app_cli_parse_seed("neon", &seed));
    assert_true(!app_cli_parse_seed("4", &seed));
    assert_true(strcmp(app_cli_seed_name(0u), "sage") == 0);
    assert_true(strcmp(app_cli_seed_name(1u), "slate") == 0);
    assert_true(strcmp(app_cli_seed_name(2u), "orchid") == 0);
    assert_true(strcmp(app_cli_seed_name(3u), "clay") == 0);
    assert_true(strcmp(app_cli_seed_name(99u), "sage") == 0);

    /* Socket normalization and resolution precedence */
    char path[APP_CLI_PATH_MAX];
    assert_eq(0, app_cli_normalize_socket("unix:///tmp/a.sock", path, sizeof(path)));
    assert_true(strcmp(path, "/tmp/a.sock") == 0);
    assert_eq(0, app_cli_normalize_socket("/tmp/b.sock", path, sizeof(path)));
    assert_true(strcmp(path, "/tmp/b.sock") == 0);
    assert_eq(-1, app_cli_normalize_socket("tcp://127.0.0.1:1", path, sizeof(path)));
    assert_eq(-1, app_cli_normalize_socket("", path, sizeof(path)));
    assert_eq(-1, app_cli_normalize_socket(NULL, path, sizeof(path)));
    assert_eq(0, app_cli_resolve_socket("/tmp/x.sock", "/tmp/env.sock", path, sizeof(path)));
    assert_true(strcmp(path, "/tmp/x.sock") == 0);
    assert_eq(0, app_cli_resolve_socket(NULL, "unix:///tmp/env.sock", path, sizeof(path)));
    assert_true(strcmp(path, "/tmp/env.sock") == 0);
    assert_eq(0, app_cli_resolve_socket(NULL, NULL, path, sizeof(path)));
    assert_true(strcmp(path, WM_DEFAULT_SOCKET_PATH) == 0);

    bool b = false;
    assert_true(app_cli_parse_bool("1", &b) && b);
    assert_true(app_cli_parse_bool("true", &b) && b);
    assert_true(app_cli_parse_bool("0", &b) && !b);
    assert_true(app_cli_parse_bool("false", &b) && !b);
    assert_true(!app_cli_parse_bool("yes", &b));

    /* Shared common-option parser */
    static const app_cli_rules_t rules = {
        .allow_size = true,
        .allow_scale = true,
        .dark_optional_value = false,
        .width_min = 320u, .width_max = 1024u,
        .height_min = 240u, .height_max = 768u,
        .scale_min = 100u, .scale_max = 300u,
    };
    app_cli_option_t opt;
    int i = 1;
    char *a1[] = { "app", "--socket", "unix:///tmp/c.sock" };
    assert_eq(1, app_cli_parse_common_option(3, a1, &i, &rules, &opt, NULL, 0));
    assert_eq((int)APP_CLI_OPT_SOCKET, (int)opt.kind);
    assert_true(strcmp(opt.value, "/tmp/c.sock") == 0 && i == 2);
    i = 1;
    char *a2[] = { "app", "--width", "640" };
    assert_eq(1, app_cli_parse_common_option(3, a2, &i, &rules, &opt, NULL, 0));
    assert_eq((int)APP_CLI_OPT_WIDTH, (int)opt.kind);
    assert_eq(640u, opt.u32);
    i = 1;
    char *a3[] = { "app", "--scale", "125" };
    assert_eq(1, app_cli_parse_common_option(3, a3, &i, &rules, &opt, NULL, 0));
    assert_eq((int)APP_CLI_OPT_SCALE, (int)opt.kind);
    assert_eq(125u, opt.u32);
    i = 1;
    char *a4[] = { "app", "--seed", "orchid" };
    assert_eq(1, app_cli_parse_common_option(3, a4, &i, &rules, &opt, NULL, 0));
    assert_eq((int)APP_CLI_OPT_SEED, (int)opt.kind);
    assert_eq(2u, opt.u32);
    i = 1;
    char *a5[] = { "app", "--dark" };
    assert_eq(1, app_cli_parse_common_option(2, a5, &i, &rules, &opt, NULL, 0));
    assert_eq((int)APP_CLI_OPT_DARK, (int)opt.kind);
    assert_true(opt.flag);
    i = 1;
    char *a6[] = { "app", "--light" };
    assert_eq(1, app_cli_parse_common_option(2, a6, &i, &rules, &opt, NULL, 0));
    assert_eq((int)APP_CLI_OPT_LIGHT, (int)opt.kind);
    assert_true(!opt.flag);
    i = 1;
    char *a7[] = { "app", "--bogus" };
    assert_eq(0, app_cli_parse_common_option(2, a7, &i, &rules, &opt, NULL, 0));
    i = 1;
    char *a8[] = { "app", "--width", "10" };
    assert_eq(-1, app_cli_parse_common_option(3, a8, &i, &rules, &opt, NULL, 0));
    i = 1;
    char *a9[] = { "app", "--width" };
    assert_eq(-1, app_cli_parse_common_option(2, a9, &i, &rules, &opt, NULL, 0));

    /* app_cli_seed_name / config use canonical seed names */
    desktop_config_t dcfg;
    desktop_config_defaults(&dcfg);
    assert_true(desktop_config_parse_seed("clay", &dcfg.theme_seed));
    assert_true(dcfg.theme_seed == 3u);
    assert_true(strcmp(desktop_config_seed_to_str(2u), "orchid") == 0);
}

HOST_CASE(HOSTTEST_SUITE_ID, desktop_config_roundtrip_and_watch, NULL, test_desktop_config_roundtrip_and_watch, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sys_service_parsers_and_probes, NULL, test_sys_service_parsers_and_probes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, app_cli_helpers, NULL, test_app_cli_helpers, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
