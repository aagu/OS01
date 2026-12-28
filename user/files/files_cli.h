/*
 * user/files/files_cli.h — CLI & environment configuration for /bin/files (GUI-6F)
 */
#ifndef OS01_FILES_CLI_H
#define OS01_FILES_CLI_H

#include <stdbool.h>
#include <stdint.h>
#include <gfx_tokens.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FILES_DEFAULT_WIDTH      640u
#define FILES_DEFAULT_HEIGHT     440u
#define FILES_DEFAULT_SCALE_PCT  100u
#define FILES_MIN_WIDTH          320u
#define FILES_MIN_HEIGHT         240u
#define FILES_MAX_WIDTH          3840u
#define FILES_MAX_HEIGHT         2160u

typedef struct files_cli_config {
    const char *socket_path;
    const char *title;
    const char *probe_path;
    const char *start_dir;
    gfx_seed_t  seed;
    int         dark_mode;
    uint32_t    scale_pct;
    uint32_t    width;
    uint32_t    height;
    uint32_t    instance;
} files_cli_config_t;

void files_cli_defaults(files_cli_config_t *cfg);
bool files_cli_parse_seed(const char *name, gfx_seed_t *out);
const char *files_cli_seed_name(gfx_seed_t seed);
int  files_cli_parse(int argc, char **argv, files_cli_config_t *cfg);
void files_cli_format_title(const files_cli_config_t *cfg, char *out, uint32_t cap);

#ifdef __cplusplus
}
#endif

#endif /* OS01_FILES_CLI_H */
