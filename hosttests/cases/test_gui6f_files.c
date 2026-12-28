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
    const char *sample =
        "ext2 / ext2 rw 0 0\n"
        "proc /proc procfs rw 0 0\n"
        "devfs /dev devfs rw 0 0\n"
        "/dev/usb0 /mnt/usb0 vfat rw 0 0\n"
        "/dev/sda2 /data ext2 rw 0 0\n";
    FILE *fp = tmpfile();
    assert_true(fp != NULL);
    fwrite(sample, 1, strlen(sample), fp);
    rewind(fp);

    files_mount_t mounts[FILES_MAX_MOUNTS];
    size_t cnt = 0u;
    assert_eq(0, files_fs_parse_mounts_stream(fp, mounts, FILES_MAX_MOUNTS, &cnt));
    fclose(fp);

    assert_eq(2u, (unsigned)cnt);
    assert_true(strcmp(mounts[0].mountpoint, "/mnt/usb0") == 0);
    assert_true(mounts[0].external);
    assert_true(strcmp(mounts[1].mountpoint, "/data") == 0);
    assert_true(!mounts[1].external);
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
    char d2_path[FILES_PATH_MAX], ren_path[FILES_PATH_MAX];
    (void)files_path_join(root, "d2", d2_path, sizeof(d2_path));
    (void)files_path_join(sub_path, "renamed.txt", ren_path, sizeof(ren_path));
    (void)unlink(ren_path);
    (void)rmdir(sub_path);
    (void)rmdir(d2_path);
    (void)unlink(sym_path);
    (void)unlink(bin_path);
    (void)unlink(big_path);
    (void)unlink(txt_path);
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
}

HOST_CASE(HOSTTEST_SUITE_ID, cli_defaults_and_overrides, NULL, test_cli_defaults_and_overrides, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, path_normalize_and_bounds, NULL, test_path_normalize_and_bounds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, mounts_parser, NULL, test_mounts_parser, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fs_ops_copy_preview_and_model, NULL, test_fs_ops_copy_preview_and_model, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, three_form_factor_layout_invariants, NULL, test_three_form_factor_layout_invariants, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
