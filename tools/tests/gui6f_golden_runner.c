/* tools/tests/gui6f_golden_runner.c — GUI-6F Headless 6-Scene Golden PPM Renderer.
 *
 * Renders 3 deterministic /bin/files scenes and 3 deterministic /bin/packages scenes
 * using the real production layout + M3 renderers onto XRGB8888 surfaces and writes
 * P6 PPM files for SHA-256 visual regression testing.
 */
#include "files_layout.h"
#include "files_model.h"
#include "files_render.h"
#include "pkg_layout.h"
#include "pkg_model.h"
#include "pkg_render.h"

#include <gui/gui_m3_widgets.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void write_ppm(const char *path, const uint32_t *pixels,
                      uint32_t w, uint32_t h)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        fprintf(stderr, "failed to open %s for writing\n", path);
        exit(2);
    }
    if (fprintf(fp, "P6\n%u %u\n255\n", (unsigned)w, (unsigned)h) < 0) {
        fclose(fp);
        exit(2);
    }
    size_t row_bytes = (size_t)w * 3u;
    uint8_t *row = (uint8_t *)malloc(row_bytes);
    if (!row) {
        fclose(fp);
        exit(2);
    }
    for (uint32_t y = 0; y < h; y++) {
        const uint32_t *src = pixels + (size_t)y * (size_t)w;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t px = src[x];
            row[x * 3u + 0u] = (uint8_t)((px >> 16) & 0xFFu);
            row[x * 3u + 1u] = (uint8_t)((px >> 8) & 0xFFu);
            row[x * 3u + 2u] = (uint8_t)(px & 0xFFu);
        }
        if (fwrite(row, 1, row_bytes, fp) != row_bytes) {
            free(row);
            fclose(fp);
            exit(2);
        }
    }
    free(row);
    if (fclose(fp) != 0) {
        exit(2);
    }
}

static void populate_files_fixture(files_model_t *m, bool dark_scene)
{
    memset(m, 0, sizeof(*m));
    snprintf(m->cwd, sizeof(m->cwd), "/home/docs");
    m->selected = 2;
    m->scroll_row = 0;
    m->sort_mode = FILES_SORT_NAME;

    /* Deterministic synthetic entries */
    static const struct {
        const char *name;
        files_entry_kind_t kind;
        uint64_t size;
        uint32_t mode;
    } k_entries[] = {
        { "notes",       FILES_KIND_DIR,     4096u,  0755u },
        { "wallpapers",  FILES_KIND_DIR,     4096u,  0755u },
        { "README.md",   FILES_KIND_FILE, 1482u,  0644u },
        { "roadmap.txt", FILES_KIND_FILE, 8192u,  0644u },
        { "init.sh",     FILES_KIND_FILE, 512u,   0755u },
        { "os01.bin",    FILES_KIND_FILE, 65536u, 0644u },
    };
    m->entry_count = sizeof(k_entries) / sizeof(k_entries[0]);
    for (size_t i = 0; i < m->entry_count; i++) {
        snprintf(m->entries[i].name, sizeof(m->entries[i].name), "%s", k_entries[i].name);
        m->entries[i].kind = k_entries[i].kind;
        m->entries[i].size = k_entries[i].size;
        m->entries[i].mode = k_entries[i].mode;
        m->entries[i].mtime = 1735344000;
        m->visible_idx[i] = (uint16_t)i;
    }
    m->visible_count = m->entry_count;

    /* Deterministic mounts */
    m->mount_count = 2u;
    snprintf(m->mounts[0].device, sizeof(m->mounts[0].device), "/dev/vda1");
    snprintf(m->mounts[0].mountpoint, sizeof(m->mounts[0].mountpoint), "/");
    snprintf(m->mounts[0].fstype, sizeof(m->mounts[0].fstype), "ext2");
    m->mounts[0].external = false;

    snprintf(m->mounts[1].device, sizeof(m->mounts[1].device), "/dev/sda1");
    snprintf(m->mounts[1].mountpoint, sizeof(m->mounts[1].mountpoint), "/mnt/usb0");
    snprintf(m->mounts[1].fstype, sizeof(m->mounts[1].fstype), "fat32");
    m->mounts[1].external = true;

    /* Deterministic read-only text preview */
    m->preview_open = true;
    m->preview_entry = m->entries[2];
    m->preview.total_size = m->entries[2].size;
    snprintf(m->preview.text, sizeof(m->preview.text),
             "# Craton OS01\n\n"
             "Material Design 3 Files application.\n"
             "- Dynamic /proc/mounts sidebar\n"
             "- Safe copy/move with EXDEV fallback\n"
             "- 32 KiB read-only text preview\n");
    m->preview.len = strlen(m->preview.text);
    m->preview.is_binary = false;
    m->preview.truncated = false;

    if (dark_scene) {
        m->snackbar_visible = true;
        snprintf(m->snackbar_msg, sizeof(m->snackbar_msg),
                 "Copied path: /home/docs/README.md");
    }
}

static void populate_packages_fixture(pkg_model_t *m, bool with_log_job, bool with_dialog)
{
    pkg_model_init(m);

    static const char *k_list_out =
        "NAME       INSTALLED   AVAILABLE   STATUS\n"
        "busybox    1.36.1-1    1.36.1-1    installed\n"
        "desktop    0.1.0-1     0.1.0-2     upgradable\n"
        "dropbear   2024.85-1   2024.85-1   installed\n"
        "libgui     0.2.0-1     0.2.0-1     installed\n"
        "lua        -           5.4.6-1     available\n"
        "tinycc     -           0.9.27-1    available\n";

    pkg_model_on_proc_done(m, PKG_JOB_LIST, "", 0, k_list_out, 1000ULL);
    pkg_model_select_row(m, 1); /* desktop (upgradable) */
    m->has_pending_job = false;

    static const char *k_files_out =
        "/bin/files\n"
        "/bin/packages\n"
        "/bin/terminal\n"
        "/bin/wm\n"
        "/bin/wm_shell\n"
        "/usr/share/wallpapers/default.jpg\n";
    pkg_model_on_proc_done(m, PKG_JOB_FILES, "desktop", 0, k_files_out, 1050ULL);
    m->snackbar_text[0] = '\0';

    if (with_log_job) {
        pkg_model_on_proc_started(m, PKG_JOB_UPGRADE, "ospkg upgrade desktop");
        pkg_model_on_proc_line(m, "Fetching desktop 0.1.0-2...", false);
        pkg_model_on_proc_line(m, "Verifying SHA-256 signature...", false);
        pkg_model_on_proc_line(m, "warn: /bin/files already exists, staging atomic swap", true);
        pkg_model_on_proc_line(m, "Extracting 6 files into /bin...", false);
        m->log_expanded = true;
        m->anim_tick = 7u;
    }

    if (with_dialog) {
        pkg_model_open_dialog(m, PKG_DIALOG_CONFIRM_REMOVE, "desktop");
    }
}

int main(int argc, char **argv)
{
    const char *scene = NULL;
    const char *out_ppm = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
            scene = argv[++i];
        } else if (strcmp(argv[i], "--dump-ppm") == 0 && i + 1 < argc) {
            out_ppm = argv[++i];
        }
    }
    if (!scene || !out_ppm) {
        fprintf(stderr, "Usage: gui6f_golden_runner --scene <name> --dump-ppm <path>\n");
        return 2;
    }

    uint32_t w = 840u;
    uint32_t h = 560u;
    uint32_t scale_pct = 100u;
    gfx_seed_t seed = GFX_SEED_SAGE;
    int dark = 0;
    bool is_packages = false;

    if (strcmp(scene, "files_wide_light") == 0) {
        w = 840u; h = 560u; dark = 0; seed = GFX_SEED_SAGE; is_packages = false;
    } else if (strcmp(scene, "files_wide_dark") == 0) {
        w = 840u; h = 560u; dark = 1; seed = GFX_SEED_SLATE; is_packages = false;
    } else if (strcmp(scene, "files_mobile_light") == 0) {
        w = 380u; h = 640u; dark = 0; seed = GFX_SEED_SAGE; is_packages = false;
    } else if (strcmp(scene, "packages_wide_light") == 0) {
        w = 840u; h = 560u; dark = 0; seed = GFX_SEED_SAGE; is_packages = true;
    } else if (strcmp(scene, "packages_wide_dark_log") == 0) {
        w = 840u; h = 560u; dark = 1; seed = GFX_SEED_ORCHID; is_packages = true;
    } else if (strcmp(scene, "packages_mobile_dialog") == 0) {
        w = 380u; h = 640u; dark = 0; seed = GFX_SEED_CLAY; is_packages = true;
    } else {
        fprintf(stderr, "unknown scene: %s\n", scene);
        return 2;
    }

    uint32_t *pixels = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!pixels) {
        fprintf(stderr, "OOM\n");
        return 2;
    }

    gfx_surface_t surf;
    gfx_surface_init(&surf, pixels, (int32_t)w, (int32_t)h, (int32_t)w);

    gui_m3_theme_t theme;
    gui_m3_theme_init(&theme, seed, dark, scale_pct);

    if (!is_packages) {
        files_model_t *m = (files_model_t *)calloc(1, sizeof(*m));
        if (!m) {
            free(pixels);
            return 2;
        }
        files_layout_t lay;
        populate_files_fixture(m, dark != 0);
        if (w < 420u) {
            m->preview_open = false;
        }
        files_layout_compute(m, (int32_t)w, (int32_t)h, scale_pct, &lay);
        files_render(&surf, &theme, m, &lay);
        free(m);
    } else {
        pkg_model_t *m = (pkg_model_t *)calloc(1, sizeof(*m));
        if (!m) {
            free(pixels);
            return 2;
        }
        pkg_layout_t lay;
        bool with_log = (strcmp(scene, "packages_wide_dark_log") == 0);
        bool with_dlg = (strcmp(scene, "packages_mobile_dialog") == 0);
        populate_packages_fixture(m, with_log, with_dlg);
        pkg_layout_compute(&lay, w, h, scale_pct, m->log_expanded, m->mobile_show_detail);
        pkg_render_frame(&surf, &theme, m, &lay);
        free(m);
    }

    write_ppm(out_ppm, pixels, w, h);
    free(pixels);
    return 0;
}
