#ifndef OS01_WM_SHELL_APP_CATALOG_H
#define OS01_WM_SHELL_APP_CATALOG_H

#include "gfx_icon.h"
#include "shell_layout.h"
#include "wm/wm_proto_wire_gen.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct app_catalog app_catalog_t;

typedef struct app_entry {
    char id[WM_APP_ID_MAX];
    const char *name;
    const char *keywords;
    const char *role;          /* NULL when undeclared */
    char **argv;               /* [exec_path, arg1, ..., NULL], catalog-owned */
    gfx_icon_id_t icon;        /* named glyph or GFX_ICON_APPS fallback */
    const uint32_t *argb;      /* optional 32x32 straight-alpha ARGB8888 */
} app_entry_t;

/* Creates an empty catalog with the built-in desktop policy defaults. */
app_catalog_t *app_catalog_create(void);
void app_catalog_destroy(app_catalog_t *catalog);

/* Rescans directory (and optional absolute user_config override). On success
 * replaces the catalog atomically and returns 0. On directory read or
 * allocation failure the previous successful catalog is preserved and -1 is
 * returned; a missing directory is treated as an empty catalog. */
int app_catalog_refresh(app_catalog_t *catalog, const char *directory,
                        const char *user_config);

/* Lookup by exact application ID; returns NULL when absent. */
const app_entry_t *app_catalog_find(const app_catalog_t *catalog, const char *id);

/* Returns the full number of matching entries and writes at most capacity
 * pointers to out (out may be NULL when capacity is 0). Pinned entries for the
 * form come first in pin order, followed by remaining entries sorted by ID.
 * An empty/NULL role matches every entry. */
size_t app_catalog_filter(const app_catalog_t *catalog, const char *query,
                          const char *role, uint32_t form,
                          const app_entry_t **out, size_t capacity);

/* Returns the full pinned-entry count for the form. */
size_t app_catalog_pinned(const app_catalog_t *catalog, uint32_t form,
                          const app_entry_t **out, size_t capacity);

/* Resolves the default entry for a known role; returns NULL when there is no
 * candidate or when multiple candidates have no valid configured default. */
const app_entry_t *app_catalog_default(const app_catalog_t *catalog,
                                       const char *role);

#endif /* OS01_WM_SHELL_APP_CATALOG_H */
