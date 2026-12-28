/* @os01-test
 * id: test_gui6f_files
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: gui6f-files
 * framework: none
 * scenarios: [gui.gui6f.files_model_and_fs]
 */
#define HOSTTEST_SUITE_ID gui6f_files
#include "test_framework.h"

#include "files_cli.h"
#include "files_fs.h"
#include "files_layout.h"
#include "files_model.h"
#include "wm/wm_proto.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void test_cli_defaults_and_overrides(void)
{
    unsetenv("WM_SOCKET");
    unsetenv("OS01_THEME_SEED");
    unsetenv("OS01_THEME_DARK");
    unsetenv("OS01_SCALE");

    files_cli_config_t cfg;
    char *argv_def[] = { "files" };
    assert_eq(0, files_cli_parse(1, argv_def, &cfg));
    assert_true(strcmp(cfg.socket_path, WM_DEFAULT_SOCKET_PATH) == 0);
    assert_eq((int)GFX_SEED_SAGE, (int)cfg.seed);
    assert_eq(1, cfg.dark_mode);
    assert_eq(100u, cfg.scale_pct);

    char *argv_cli[] = {
        "files", "--seed", "orchid", "--light", "--scale", "150",
        "--instance", "2", "--probe", "/tmp/f.probe", "/etc"
    };
    assert_eq(0, files_cli_parse(11, argv_cli, &cfg));
    assert_eq((int)GFX_SEED_ORCHID, (int)cfg.seed);
    assert_eq(0, cfg.dark_mode);
    assert_eq(150u, cfg.scale_pct);
    assert_eq(2u, cfg.instance);
    assert_true(strcmp(cfg.start_dir, "/etc") == 0);

    char title[64];
    files_cli_format_title(&cfg, title, sizeof(title));
    assert_true(strstr(title, "#2") != NULL);

    /* Error paths: unknown flag, missing values, out-of-range args, extra pos arg */
    char *bad_unknown[] = { "files", "--nope" };
    assert_eq(-1, files_cli_parse(2, bad_unknown, &cfg));
    char *bad_seed_miss[] = { "files", "--seed" };
    assert_eq(-1, files_cli_parse(2, bad_seed_miss, &cfg));
    char *bad_seed_val[] = { "files", "--seed", "neon" };
    assert_eq(-1, files_cli_parse(3, bad_seed_val, &cfg));
    char *bad_scale_lo[] = { "files", "--scale", "99" };
    assert_eq(-1, files_cli_parse(3, bad_scale_lo, &cfg));
    char *bad_scale_hi[] = { "files", "--scale", "301" };
    assert_eq(-1, files_cli_parse(3, bad_scale_hi, &cfg));
    char *bad_scale_miss[] = { "files", "--scale" };
    assert_eq(-1, files_cli_parse(2, bad_scale_miss, &cfg));
    char *bad_width[] = { "files", "--width", "10" };
    assert_eq(-1, files_cli_parse(3, bad_width, &cfg));
    char *bad_height[] = { "files", "--height", "99999" };
    assert_eq(-1, files_cli_parse(3, bad_height, &cfg));
    char *bad_sock[] = { "files", "--socket", "" };
    assert_eq(-1, files_cli_parse(3, bad_sock, &cfg));
    char *bad_inst[] = { "files", "--instance", "10000" };
    assert_eq(-1, files_cli_parse(3, bad_inst, &cfg));
    char *bad_extra[] = { "files", "/etc", "/tmp" };
    assert_eq(-1, files_cli_parse(3, bad_extra, &cfg));
}

static void test_path_normalize_and_bounds(void)
{
    char out[FILES_PATH_MAX];
    assert_eq(0, files_path_normalize("///a//b/../c/./", out, sizeof(out)));
    assert_true(strcmp(out, "/a/c") == 0);
    assert_eq(0, files_path_normalize("/../../", out, sizeof(out)));
    assert_true(strcmp(out, "/") == 0);

    assert_eq(0, files_path_parent("/a/b/c", out, sizeof(out)));
    assert_true(strcmp(out, "/a/b") == 0);
    assert_eq(0, files_path_parent("/", out, sizeof(out)));
    assert_true(strcmp(out, "/") == 0);

    assert_true(!files_name_is_valid(""));
    assert_true(!files_name_is_valid("."));
    assert_true(!files_name_is_valid(".."));
    assert_true(!files_name_is_valid("a/b"));
    assert_true(files_name_is_valid("notes.txt"));

    char huge[300];
    memset(huge, 'a', sizeof(huge) - 1u);
    huge[sizeof(huge) - 1u] = '\0';
    assert_eq(-ENAMETOOLONG, files_path_join("/", huge, out, sizeof(out)));
}

static void test_mounts_parser(void)
{
    char long_line[600];
    memset(long_line, 'x', sizeof(long_line) - 2u);
    memcpy(long_line, "/dev/long /mnt/long vfat ", 25u);
    long_line[sizeof(long_line) - 2u] = '\n';
    long_line[sizeof(long_line) - 1u] = '\0';

    const char *sample =
        "ext2 / ext2 rw 0 0\n"
        "proc /proc procfs rw 0 0\n"
        "sys /sys sysfs rw 0 0\n"
        "devtmp /dev devtmpfs rw 0 0\n"
        "pts /dev/pts devpts rw 0 0\n"
        "devfs /dev devfs rw 0 0\n"
        "malformed_only_two_fields /mnt/bad\n"
        "/dev/usb0 /mnt/usb0 vfat rw 0 0\n"
        "/dev/sda2 /data ext2 rw 0 0\n";
    FILE *fp = tmpfile();
    assert_true(fp != NULL);
    fwrite(sample, 1, strlen(sample), fp);
    fwrite(long_line, 1, strlen(long_line), fp);
    fputs("/dev/usb1 /mnt/usb1 vfat rw 0 0\n", fp);
    rewind(fp);

    files_mount_t mounts[FILES_MAX_MOUNTS];
    size_t cnt = 0u;
    assert_eq(0, files_fs_parse_mounts_stream(fp, mounts, FILES_MAX_MOUNTS, &cnt));
    fclose(fp);

    assert_eq(3u, (unsigned)cnt);
    assert_true(strcmp(mounts[0].mountpoint, "/mnt/usb0") == 0);
    assert_true(mounts[0].external);
    assert_true(strcmp(mounts[1].mountpoint, "/data") == 0);
    assert_true(!mounts[1].external);
    assert_true(strcmp(mounts[2].mountpoint, "/mnt/usb1") == 0);
    assert_true(mounts[2].external);
}

static void test_sniff_and_fmt_size(void)
{
    /* Empty buffer is not binary */
    assert_true(!files_fs_sniff_binary(NULL, 0u));
    const uint8_t ascii[] = "hello\tworld\r\n";
    assert_true(!files_fs_sniff_binary(ascii, sizeof(ascii) - 1u));

    /* NUL byte triggers binary immediately */
    const uint8_t with_nul[] = { 'a', 'b', 0x00u, 'c' };
    assert_true(files_fs_sniff_binary(with_nul, sizeof(with_nul)));

    /* Exact 15% control boundary on 100-byte buffer: 15 -> text, 16 -> binary */
    uint8_t buf[100];
    memset(buf, 'A', sizeof(buf));
    for (size_t i = 0; i < 15u; i++) {
        buf[i] = 0x01u;
    }
    assert_true(!files_fs_sniff_binary(buf, sizeof(buf)));
    buf[15] = 0x01u;
    assert_true(files_fs_sniff_binary(buf, sizeof(buf)));

    /* Size formatting boundaries */
    char sz[32];
    files_fmt_size(0u, sz, sizeof(sz));
    assert_true(strcmp(sz, "0 B") == 0);
    files_fmt_size(1023u, sz, sizeof(sz));
    assert_true(strcmp(sz, "1023 B") == 0);
    files_fmt_size(1024u, sz, sizeof(sz));
    assert_true(strcmp(sz, "1.0 KiB") == 0);
    files_fmt_size(1024u * 1024u, sz, sizeof(sz));
    assert_true(strcmp(sz, "1.0 MiB") == 0);
    files_fmt_size(1024u * 1024u * 1024u, sz, sizeof(sz));
    assert_true(strcmp(sz, "1.0 GiB") == 0);
}

static void test_fs_ops_copy_preview_and_model(void)
{
    char tmpl[] = "/tmp/os01-gui6f-files.XXXXXX";
    char *root = mkdtemp(tmpl);
    assert_true(root != NULL);

    /* Create subdirs and regular/hidden/binary/large files */
    assert_eq(0, files_fs_mkdir(root, "sub"));
    assert_eq(-EEXIST, files_fs_mkdir(root, "sub"));

    char txt_path[FILES_PATH_MAX];
    assert_eq(0, files_path_join(root, "hello.txt", txt_path, sizeof(txt_path)));
    FILE *f = fopen(txt_path, "wb");
    assert_true(f != NULL);
    fputs("Hello OS01 GUI-6F!\n", f);
    fclose(f);

    /* Large text file (> 32 KiB) to test preview truncation */
    char big_path[FILES_PATH_MAX];
    assert_eq(0, files_path_join(root, "big.txt", big_path, sizeof(big_path)));
    f = fopen(big_path, "wb");
    assert_true(f != NULL);
    for (size_t i = 0; i < 40000u; i++) {
        fputc('A' + (int)(i % 26u), f);
    }
    fclose(f);

    /* Binary file */
    char bin_path[FILES_PATH_MAX];
    assert_eq(0, files_path_join(root, "bin.dat", bin_path, sizeof(bin_path)));
    f = fopen(bin_path, "wb");
    assert_true(f != NULL);
    const uint8_t raw[8] = { 0x7Fu, 'E', 'L', 'F', 0x00u, 0x01u, 0x02u, 0x03u };
    fwrite(raw, 1, sizeof(raw), f);
    fclose(f);

    /* Symlink copy must be rejected with -ENOTSUP */
    char sym_path[FILES_PATH_MAX];
    assert_eq(0, files_path_join(root, "link.txt", sym_path, sizeof(sym_path)));
    assert_eq(0, symlink(txt_path, sym_path));
    assert_eq(-ENOTSUP, files_fs_copy_file(sym_path, root, "link_copy.txt"));

    /* Regular file copy + rename + delete */
    char sub_path[FILES_PATH_MAX];
    assert_eq(0, files_path_join(root, "sub", sub_path, sizeof(sub_path)));
    assert_eq(0, files_fs_copy_file(txt_path, sub_path, "hello.txt"));
    assert_eq(-EEXIST, files_fs_copy_file(txt_path, sub_path, "hello.txt"));
    assert_eq(0, files_fs_rename(sub_path, "hello.txt", "renamed.txt"));

    /* Non-empty dir delete must fail with -ENOTEMPTY */
    assert_eq(-ENOTEMPTY, files_fs_delete(sub_path, true));
    /* Root & unnormalized root / empty deletes must be rejected */
    assert_eq(-EINVAL, files_fs_delete("/", true));
    assert_eq(-EINVAL, files_fs_delete("", false));
    assert_eq(-EINVAL, files_fs_delete("///", true));
    assert_eq(-EINVAL, files_fs_delete("/.", false));

    /* Move entry: same-dir rename, cross-dir move, -EEXIST, moving onto itself */
    char ren_path[FILES_PATH_MAX];
    assert_eq(0, files_path_join(sub_path, "renamed.txt", ren_path, sizeof(ren_path)));
    assert_eq(0, files_fs_move_entry(ren_path, sub_path, "renamed.txt"));
    assert_eq(0, files_fs_move_entry(ren_path, sub_path, "moved_same.txt"));
    char moved_same[FILES_PATH_MAX];
    assert_eq(0, files_path_join(sub_path, "moved_same.txt", moved_same, sizeof(moved_same)));
    assert_eq(-EEXIST, files_fs_move_entry(moved_same, root, "hello.txt"));
    assert_eq(0, files_fs_move_entry(moved_same, root, "moved_top.txt"));
    char moved_top[FILES_PATH_MAX];
    assert_eq(0, files_path_join(root, "moved_top.txt", moved_top, sizeof(moved_top)));
    assert_eq(0, files_fs_move_entry(moved_top, sub_path, "renamed.txt"));

    /* Hidden file & overlong filename listing checks */
    char hid_path[FILES_PATH_MAX];
    assert_eq(0, files_path_join(root, ".secret", hid_path, sizeof(hid_path)));
    f = fopen(hid_path, "wb");
    assert_true(f != NULL);
    fclose(f);

    char long_name[FILES_NAME_MAX + 8u];
    memset(long_name, 'z', FILES_NAME_MAX + 4u);
    long_name[FILES_NAME_MAX + 4u] = '\0';
    char long_path[FILES_PATH_MAX];
    bool created_long = false;
    if (files_path_join(root, long_name, long_path, sizeof(long_path)) == 0) {
        f = fopen(long_path, "wb");
        if (f) {
            fclose(f);
            created_long = true;
        }
    }

    files_entry_t list[32];
    size_t lcnt = 0u;
    assert_eq(0, files_fs_list_dir(root, false, list, 32u, &lcnt));
    for (size_t i = 0; i < lcnt; i++) {
        assert_true(strcmp(list[i].name, ".secret") != 0);
        assert_true(strlen(list[i].name) < FILES_NAME_MAX);
    }
    size_t lcnt_hid = 0u;
    bool found_hid = false;
    assert_eq(0, files_fs_list_dir(root, true, list, 32u, &lcnt_hid));
    for (size_t i = 0; i < lcnt_hid; i++) {
        if (strcmp(list[i].name, ".secret") == 0) {
            found_hid = true;
        }
        assert_true(strlen(list[i].name) < FILES_NAME_MAX);
    }
    assert_true(found_hid);
    if (created_long) {
        assert_eq(lcnt_hid, lcnt + 1u);
    }

    /* Preview checks */
    files_preview_t prev;
    assert_eq(0, files_fs_read_preview(big_path, &prev));
    assert_true(!prev.is_binary);
    assert_true(prev.truncated);
    assert_eq((unsigned)FILES_PREVIEW_MAX_BYTES, (unsigned)prev.len);

    assert_eq(0, files_fs_read_preview(bin_path, &prev));
    assert_true(prev.is_binary);
    assert_eq(0u, (unsigned)prev.len);

    /* Model navigation & dialog flow */
    files_model_t m;
    files_model_init(&m, root);
    assert_true(m.visible_count >= 5u);
    /* First visible entry must be directory "sub" */
    assert_true(strcmp(m.entries[m.visible_idx[0]].name, "sub") == 0);

    files_model_open_dialog(&m, FILES_DIALOG_MKDIR);
    assert_true(files_model_handle_key(&m, 0u, 0u, 'd', true, 100u));
    assert_true(files_model_handle_key(&m, 0u, 0u, '2', true, 110u));
    assert_true(files_model_handle_key(&m, FILES_KEY_ENTER, 0u, 0u, true, 120u));
    assert_eq((int)FILES_DIALOG_NONE, (int)m.dialog_kind);

    /* Cleanup temp directory */
    char d2_path[FILES_PATH_MAX];
    (void)files_path_join(root, "d2", d2_path, sizeof(d2_path));
    assert_eq(0, files_fs_delete(d2_path, false)); /* lstat detects dir even with is_dir=false */
    (void)unlink(ren_path);
    (void)unlink(hid_path);
    if (created_long) {
        (void)unlink(long_path);
    }
    (void)rmdir(sub_path);
    (void)unlink(sym_path);
    (void)unlink(bin_path);
    (void)unlink(big_path);
    (void)unlink(txt_path);
    (void)rmdir(root);
}

static void test_model_keyboard_history_and_unmount_guard(void)
{
    /* Unmount prefix guard */
    assert_true(files_model_cwd_under("/mnt/usb", "/mnt/usb"));
    assert_true(files_model_cwd_under("/mnt/usb/sub", "/mnt/usb"));
    assert_true(!files_model_cwd_under("/mnt/usb2", "/mnt/usb"));
    assert_true(!files_model_cwd_under("/mnt/usb2/sub", "/mnt/usb"));
    assert_true(files_model_cwd_under("/home", "/"));

    char tmpl[] = "/tmp/os01-gui6f-kbd.XXXXXX";
    char *root = mkdtemp(tmpl);
    assert_true(root != NULL);
    assert_eq(0, files_fs_mkdir(root, "dirA"));
    assert_eq(0, files_fs_mkdir(root, "dirB"));
    char dir_a[FILES_PATH_MAX], dir_b[FILES_PATH_MAX];
    assert_eq(0, files_path_join(root, "dirA", dir_a, sizeof(dir_a)));
    assert_eq(0, files_path_join(root, "dirB", dir_b, sizeof(dir_b)));
    for (int i = 0; i < 12; i++) {
        char fname[32], fpath[FILES_PATH_MAX];
        snprintf(fname, sizeof(fname), "f%02d.txt", i);
        assert_eq(0, files_path_join(root, fname, fpath, sizeof(fpath)));
        FILE *f = fopen(fpath, "wb");
        assert_true(f != NULL);
        fclose(f);
    }

    files_model_t m;
    files_model_init(&m, root);
    m.visible_rows = 4;
    assert_eq(14u, (unsigned)m.visible_count);

    /* search_focused blocks global shortcuts; Esc clears query then exits focus */
    m.search_focused = true;
    assert_true(!files_model_handle_key(&m, FILES_KEY_DELETE, 0u, 0u, true, 10u));
    assert_eq((int)FILES_DIALOG_NONE, (int)m.dialog_kind);
    assert_true(!files_model_handle_key(&m, FILES_KEY_F2, 0u, 0u, true, 11u));
    assert_eq((int)FILES_DIALOG_NONE, (int)m.dialog_kind);
    assert_true(!files_model_handle_key(&m, FILES_KEY_C, FILES_MOD_CTRL_MASK, 0u, true, 12u));
    assert_eq((int)FILES_CLIP_NONE, (int)m.clip_mode);
    assert_true(!files_model_handle_key(&m, FILES_KEY_H, FILES_MOD_CTRL_MASK, 0u, true, 13u));
    assert_true(!m.show_hidden);
    assert_true(files_model_handle_key(&m, 0u, 0u, 'a', true, 14u));
    assert_true(strcmp(m.search_query, "a") == 0);
    assert_true(files_model_handle_key(&m, FILES_KEY_ESC, 0u, 0u, true, 15u));
    assert_true(m.search_focused);
    assert_true(m.search_query[0] == '\0');
    assert_true(files_model_handle_key(&m, FILES_KEY_ESC, 0u, 0u, true, 16u));
    assert_true(!m.search_focused);

    /* Keyboard navigation & auto-scroll */
    assert_eq(0, m.selected);
    assert_eq(0, m.scroll_row);
    assert_true(files_model_handle_key(&m, FILES_KEY_DOWN, 0u, 0u, true, 20u));
    assert_eq(1, m.selected);
    assert_true(files_model_handle_key(&m, FILES_KEY_PAGEDOWN, 0u, 0u, true, 21u));
    assert_eq(9, m.selected);
    assert_eq(6, m.scroll_row);
    assert_true(files_model_handle_key(&m, FILES_KEY_PAGEUP, 0u, 0u, true, 22u));
    assert_eq(1, m.selected);
    assert_eq(1, m.scroll_row);
    assert_true(files_model_handle_key(&m, FILES_KEY_UP, 0u, 0u, true, 23u));
    assert_eq(0, m.selected);
    assert_eq(0, m.scroll_row);

    /* Esc closes preview before anything else */
    m.preview_open = true;
    assert_true(files_model_handle_key(&m, FILES_KEY_ESC, 0u, 0u, true, 24u));
    assert_true(!m.preview_open);

    /* Clipboard Ctrl+C / Ctrl+X / Ctrl+V */
    files_model_select(&m, 2); /* f00.txt */
    assert_true(files_model_handle_key(&m, FILES_KEY_C, FILES_MOD_CTRL_MASK, 0u, true, 30u));
    assert_eq((int)FILES_CLIP_COPY, (int)m.clip_mode);
    assert_eq(0, files_model_open_dir(&m, dir_a, true));
    assert_true(files_model_handle_key(&m, FILES_KEY_V, FILES_MOD_CTRL_MASK, 0u, true, 31u));
    assert_eq(1u, (unsigned)m.visible_count);

    assert_true(files_model_handle_key(&m, FILES_KEY_X, FILES_MOD_CTRL_MASK, 0u, true, 32u));
    assert_eq((int)FILES_CLIP_CUT, (int)m.clip_mode);
    assert_true(files_model_go_back(&m));
    assert_true(strcmp(m.cwd, root) == 0);
    assert_eq(0, files_model_open_dir(&m, dir_b, true));
    /* Forward history truncated: hist_count should be 2 (root, dirB) */
    assert_eq(2u, m.hist_count);
    assert_eq(1u, m.hist_pos);
    assert_true(files_model_handle_key(&m, FILES_KEY_V, FILES_MOD_CTRL_MASK, 0u, true, 33u));
    assert_eq((int)FILES_CLIP_NONE, (int)m.clip_mode);
    assert_eq(1u, (unsigned)m.visible_count);

    /* Backspace goes up */
    assert_true(files_model_handle_key(&m, FILES_KEY_BACKSPACE, 0u, 0u, true, 34u));
    assert_true(strcmp(m.cwd, root) == 0);

    /* Cleanup */
    char moved[FILES_PATH_MAX];
    (void)files_path_join(dir_b, "f00.txt", moved, sizeof(moved));
    (void)unlink(moved);
    (void)rmdir(dir_a);
    (void)rmdir(dir_b);
    for (int i = 0; i < 12; i++) {
        char fname[32], fpath[FILES_PATH_MAX];
        snprintf(fname, sizeof(fname), "f%02d.txt", i);
        (void)files_path_join(root, fname, fpath, sizeof(fpath));
        (void)unlink(fpath);
    }
    (void)rmdir(root);
}

static void test_three_form_factor_layout_invariants(void)
{
    files_model_t m;
    memset(&m, 0, sizeof(m));
    snprintf(m.cwd, sizeof(m.cwd), "/home");
    m.preview_open = true;
    m.dialog_kind = FILES_DIALOG_MKDIR;
    m.snackbar_visible = true;

    /* Wide: 640x440 @ 100% */
    files_layout_t lay;
    files_layout_compute(&m, 640, 440, 100u, &lay);
    assert_eq((int)FILES_FF_WIDE, (int)lay.ff);
    assert_true(lay.sidebar.w > 0);
    assert_true(lay.preview_panel.w > 0);
    assert_true(lay.list_body.x >= lay.sidebar.w);
    assert_true(lay.list_body.x + lay.list_body.w <= lay.preview_panel.x);
    assert_true(lay.dialog_input.w > 0);

    /* Compact: 480x400 @ 100% */
    files_layout_compute(&m, 480, 400, 100u, &lay);
    assert_eq((int)FILES_FF_COMPACT, (int)lay.ff);
    assert_eq(0, lay.sidebar.w);
    assert_true(lay.btn_places.w > 0);

    /* Mobile: 360x640 @ 100% -> touch targets >= 44 dp */
    files_layout_compute(&m, 360, 640, 100u, &lay);
    assert_eq((int)FILES_FF_MOBILE, (int)lay.ff);
    assert_true(lay.btn_back.h >= 44);
    assert_true(lay.row_h >= 44);
    assert_true(lay.dialog_confirm.h >= 44);

    /* Drawer open on compact/mobile + populated mounts[] unmount rects + HiDPI */
    m.places_drawer_open = true;
    m.mount_count = 1u;
    snprintf(m.mounts[0].mountpoint, sizeof(m.mounts[0].mountpoint), "/mnt/usb0");
    m.mounts[0].external = true;

    files_layout_compute(&m, 480, 400, 100u, &lay);
    assert_true(lay.sidebar.w > 0);
    assert_eq(1u, (unsigned)lay.mount_rect_count);
    assert_true(lay.unmount_rects[0].w > 0);

    files_layout_compute(&m, 360, 640, 100u, &lay);
    assert_true(lay.sidebar.w > 0);
    assert_eq(1u, (unsigned)lay.mount_rect_count);
    assert_true(lay.unmount_rects[0].h >= 44);

    files_layout_compute(&m, 1280, 880, 200u, &lay);
    assert_eq((int)FILES_FF_WIDE, (int)lay.ff);
    assert_true(lay.sidebar.w > 0);
    assert_true(lay.unmount_rects[0].w > 0);

    files_layout_compute(&m, 1920, 1320, 300u, &lay);
    assert_eq((int)FILES_FF_WIDE, (int)lay.ff);
    assert_true(lay.sidebar.w > 0);
    assert_true(lay.unmount_rects[0].w > 0);
}

HOST_CASE(HOSTTEST_SUITE_ID, cli_defaults_and_overrides, NULL, test_cli_defaults_and_overrides, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, path_normalize_and_bounds, NULL, test_path_normalize_and_bounds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mounts_parser, NULL, test_mounts_parser, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sniff_and_fmt_size, NULL, test_sniff_and_fmt_size, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fs_ops_copy_preview_and_model, NULL, test_fs_ops_copy_preview_and_model, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, model_keyboard_history_and_unmount_guard, NULL, test_model_keyboard_history_and_unmount_guard, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, three_form_factor_layout_invariants, NULL, test_three_form_factor_layout_invariants, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
