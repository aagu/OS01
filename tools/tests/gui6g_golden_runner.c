/*
 * tools/tests/gui6g_golden_runner.c
 *
 * Headless PPM golden renderer for GUI-6G /bin/settings.
 * Renders 4 deterministic scenes across all 3 form factors (Wide, Compact, Mobile),
 * all 4 sections (Appearance, Display, Services, System), Light/Dark, and Confirm Dialog.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "gfx_tokens.h"
#include "settings_layout.h"
#include "settings_model.h"
#include "settings_render.h"

static int write_ppm(const char *path, const uint32_t *pixels, uint32_t w, uint32_t h)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    if (fprintf(fp, "P6\n%u %u\n255\n", w, h) < 0) {
        fclose(fp);
        return -1;
    }
    uint8_t *row = (uint8_t *)malloc((size_t)w * 3u);
    if (!row) {
        fclose(fp);
        return -1;
    }
    for (uint32_t y = 0; y < h; y++) {
        const uint32_t *src = pixels + (size_t)y * w;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t c = src[x];
            row[x * 3u + 0u] = (uint8_t)((c >> 16) & 0xFFu);
            row[x * 3u + 1u] = (uint8_t)((c >> 8) & 0xFFu);
            row[x * 3u + 2u] = (uint8_t)(c & 0xFFu);
        }
        if (fwrite(row, 1u, (size_t)w * 3u, fp) != (size_t)w * 3u) {
            free(row);
            fclose(fp);
            return -1;
        }
    }
    free(row);
    if (fclose(fp) != 0) {
        return -1;
    }
    return 0;
}

static void populate_deterministic_system(settings_model_t *m)
{
    m->wallpaper_count = 2u;
    snprintf(m->wallpapers[0], sizeof(m->wallpapers[0]), "%s", "/usr/share/wallpapers/mountain.ppm");
    snprintf(m->wallpapers[1], sizeof(m->wallpapers[1]), "%s", "/usr/share/wallpapers/ocean.ppm");

    m->display_modes.count = 3u;
    m->display_modes.modes[0].width = 1280u;
    m->display_modes.modes[0].height = 720u;
    m->display_modes.modes[1].width = 1920u;
    m->display_modes.modes[1].height = 1080u;
    m->display_modes.modes[2].width = 2560u;
    m->display_modes.modes[2].height = 1440u;
    m->display_modes.current_w = 1280u;
    m->display_modes.current_h = 720u;
    m->display_modes.has_current = true;

    m->sysinfo.has_ip = true;
    snprintf(m->sysinfo.ip_addr, sizeof(m->sysinfo.ip_addr), "%s", "10.0.2.15");
    snprintf(m->sysinfo.sysname, sizeof(m->sysinfo.sysname), "%s", "OS01");
    snprintf(m->sysinfo.release, sizeof(m->sysinfo.release), "%s", "0.1.0");
    snprintf(m->sysinfo.machine, sizeof(m->sysinfo.machine), "%s", "x86_64");
    m->sysinfo.uptime_sec = 94530ull; /* 1d 02:15:30 */
    m->sysinfo.mem_total_kb = 524288ull;
    m->sysinfo.mem_avail_kb = 393216ull;
    m->sysinfo.wifi_available = false;

    m->ssh.running = true;
    m->ssh.pid = 42;

    m->mount_count = 2u;
    snprintf(m->mounts[0].device, sizeof(m->mounts[0].device), "%s", "/dev/sda1");
    snprintf(m->mounts[0].mountpoint, sizeof(m->mounts[0].mountpoint), "%s", "/mnt/usb0");
    snprintf(m->mounts[0].fstype, sizeof(m->mounts[0].fstype), "%s", "fat32");
    snprintf(m->mounts[1].device, sizeof(m->mounts[1].device), "%s", "/dev/vdb");
    snprintf(m->mounts[1].mountpoint, sizeof(m->mounts[1].mountpoint), "%s", "/mnt/data");
    snprintf(m->mounts[1].fstype, sizeof(m->mounts[1].fstype), "%s", "ext2");
}

static int setup_scene(const char *scene, settings_model_t *m, uint32_t *out_w, uint32_t *out_h)
{
    settings_cli_config_t cli;
    settings_cli_defaults(&cli);
    settings_model_init(m, &cli);
    populate_deterministic_system(m);

    if (strcmp(scene, "wide_appearance_light") == 0) {
        *out_w = 960u;
        *out_h = 640u;
        m->section = SETTINGS_SEC_APPEARANCE;
        m->cfg.theme_seed = (uint32_t)GFX_SEED_SAGE;
        m->cfg.dark_mode = false;
        m->cfg.scale_pct = 100u;
        m->cfg.focus_ring_dp = 2u;
        snprintf(m->cfg.wallpaper, sizeof(m->cfg.wallpaper), "%s",
                 "/usr/share/wallpapers/mountain.ppm");
        return 0;
    }
    if (strcmp(scene, "compact_display_dark_125") == 0) {
        *out_w = 640u;
        *out_h = 520u;
        m->section = SETTINGS_SEC_DISPLAY;
        m->cfg.theme_seed = (uint32_t)GFX_SEED_SLATE;
        m->cfg.dark_mode = true;
        m->cfg.scale_pct = 125u;
        m->cfg.tty_sync = true;
        return 0;
    }
    if (strcmp(scene, "wide_services_light") == 0) {
        *out_w = 960u;
        *out_h = 640u;
        m->section = SETTINGS_SEC_SERVICES;
        m->cfg.theme_seed = (uint32_t)GFX_SEED_ORCHID;
        m->cfg.dark_mode = false;
        m->cfg.scale_pct = 100u;
        return 0;
    }
    if (strcmp(scene, "mobile_system_dark_confirm") == 0) {
        *out_w = 390u;
        *out_h = 700u;
        m->section = SETTINGS_SEC_SYSTEM;
        m->cfg.theme_seed = (uint32_t)GFX_SEED_CLAY;
        m->cfg.dark_mode = true;
        m->cfg.scale_pct = 100u;
        m->confirm = SETTINGS_CONFIRM_REBOOT;
        settings_model_show_snackbar(m, "Bugreport ready: /tmp/bugreport.txt", 1000ull);
        return 0;
    }
    return -1;
}

int main(int argc, char **argv)
{
    const char *scene = NULL;
    const char *dump_ppm = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
            scene = argv[++i];
        } else if (strcmp(argv[i], "--dump-ppm") == 0 && i + 1 < argc) {
            dump_ppm = argv[++i];
        } else {
            fprintf(stderr, "usage: gui6g_golden_runner --scene <name> --dump-ppm <path>\n");
            return 1;
        }
    }
    if (!scene || !dump_ppm) {
        fprintf(stderr, "usage: gui6g_golden_runner --scene <name> --dump-ppm <path>\n");
        return 1;
    }

    settings_model_t model;
    uint32_t w = 0, h = 0;
    if (setup_scene(scene, &model, &w, &h) != 0) {
        fprintf(stderr, "unknown scene: %s\n", scene);
        return 1;
    }

    uint32_t *pixels = (uint32_t *)calloc((size_t)w * h, sizeof(uint32_t));
    if (!pixels) return 1;

    settings_layout_t lay;
    settings_layout_compute(&model, w, h, model.cfg.scale_pct, &lay);

    gfx_surface_t gs;
    gfx_surface_init(&gs, pixels, (int32_t)w, (int32_t)h, (int32_t)w);

    settings_render_frame(&gs, &model, &lay);

    int rc = write_ppm(dump_ppm, pixels, w, h);
    free(pixels);
    settings_model_shutdown(&model);
    if (rc != 0) {
        fprintf(stderr, "failed to write %s\n", dump_ppm);
        return 1;
    }
    return 0;
}
