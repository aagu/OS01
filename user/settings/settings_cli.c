/*
 * user/settings/settings_cli.c — CLI argument parser for /bin/settings (GUI-6G)
 */
#include "settings_cli.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void settings_cli_defaults(settings_cli_config_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    snprintf(out->socket_path, sizeof(out->socket_path), "/tmp/wm.sock");
    out->width = 860u;
    out->height = 560u;
    out->scale_pct = 100u;
    out->seed = GFX_SEED_SAGE;
    out->dark_mode = false;
    out->initial_section = SETTINGS_SEC_APPEARANCE;
}

const char *settings_section_name(settings_section_t sec)
{
    switch (sec) {
    case SETTINGS_SEC_APPEARANCE: return "appearance";
    case SETTINGS_SEC_DISPLAY:    return "display";
    case SETTINGS_SEC_SERVICES:   return "services";
    case SETTINGS_SEC_SYSTEM:     return "system";
    default:                      return "appearance";
    }
}

static bool parse_u32(const char *s, uint32_t *out)
{
    if (!s || s[0] < '0' || s[0] > '9' || !out) return false;
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (errno == ERANGE || !end || *end != '\0' || v > (unsigned long)UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

int settings_cli_parse(int argc, char **argv, settings_cli_config_t *out)
{
    if (!out) return -1;
    settings_cli_defaults(out);

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--socket") == 0) {
            if (i + 1 >= argc) return -1;
            const char *v = argv[++i];
            if (strncmp(v, "unix://", 7) == 0) v += 7;
            if (v[0] == '\0' || strlen(v) >= sizeof(out->socket_path)) return -1;
            snprintf(out->socket_path, sizeof(out->socket_path), "%s", v);
            out->socket_explicit = true;
        } else if (strcmp(arg, "--probe") == 0) {
            if (i + 1 >= argc) return -1;
            const char *v = argv[++i];
            if (v[0] == '\0' || strlen(v) >= sizeof(out->probe_path)) return -1;
            snprintf(out->probe_path, sizeof(out->probe_path), "%s", v);
            out->probe_explicit = true;
        } else if (strcmp(arg, "--config") == 0) {
            if (i + 1 >= argc) return -1;
            const char *v = argv[++i];
            if (v[0] == '\0' || strlen(v) >= sizeof(out->config_path)) return -1;
            snprintf(out->config_path, sizeof(out->config_path), "%s", v);
            out->config_explicit = true;
        } else if (strcmp(arg, "--width") == 0) {
            uint32_t w = 0u;
            if (i + 1 >= argc || !parse_u32(argv[++i], &w) || w < 240u || w > 3840u) return -1;
            out->width = w;
        } else if (strcmp(arg, "--height") == 0) {
            uint32_t h = 0u;
            if (i + 1 >= argc || !parse_u32(argv[++i], &h) || h < 240u || h > 2160u) return -1;
            out->height = h;
        } else if (strcmp(arg, "--scale") == 0) {
            uint32_t sc = 0u;
            if (i + 1 >= argc || !parse_u32(argv[++i], &sc) || !desktop_config_scale_is_valid(sc)) {
                return -1;
            }
            out->scale_pct = sc;
            out->scale_explicit = true;
        } else if (strcmp(arg, "--seed") == 0) {
            uint32_t sd = 0u;
            if (i + 1 >= argc || !desktop_config_parse_seed(argv[++i], &sd)) return -1;
            out->seed = (gfx_seed_t)sd;
            out->seed_explicit = true;
        } else if (strcmp(arg, "--dark") == 0) {
            out->dark_mode = true;
            out->dark_explicit = true;
        } else if (strcmp(arg, "--light") == 0) {
            out->dark_mode = false;
            out->dark_explicit = true;
        } else if (strcmp(arg, "--section") == 0) {
            if (i + 1 >= argc) return -1;
            const char *sec = argv[++i];
            if (strcmp(sec, "appearance") == 0) {
                out->initial_section = SETTINGS_SEC_APPEARANCE;
            } else if (strcmp(sec, "display") == 0) {
                out->initial_section = SETTINGS_SEC_DISPLAY;
            } else if (strcmp(sec, "services") == 0) {
                out->initial_section = SETTINGS_SEC_SERVICES;
            } else if (strcmp(sec, "system") == 0) {
                out->initial_section = SETTINGS_SEC_SYSTEM;
            } else {
                return -1;
            }
        } else {
            return -1;
        }
    }
    return 0;
}
