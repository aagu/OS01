/* libui/src/ui_arena.c — Frame-scoped linear bump allocator.
 *
 * Zero per-frame malloc/free, O(1) reset, 8-byte minimum alignment,
 * overflow-checked bounds, and guaranteed NUL-terminated strndup.
 */
#include "ui_internal.h"

#include <stdlib.h>
#include <string.h>

static size_t clamp_arena_cap(size_t cap_bytes)
{
    if (cap_bytes == 0) return UI_DEFAULT_ARENA_BYTES;
    if (cap_bytes < UI_MIN_ARENA_BYTES) return UI_MIN_ARENA_BYTES;
    if (cap_bytes > UI_MAX_ARENA_BYTES) return UI_MAX_ARENA_BYTES;
    return cap_bytes;
}

bool ui_arena_init(ui_arena_t *a, size_t cap_bytes)
{
    if (!a) return false;
    memset(a, 0, sizeof(*a));
    size_t cap = clamp_arena_cap(cap_bytes);
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) {
        a->oom = true;
        return false;
    }
    a->base = buf;
    a->cap = cap;
    a->used = 0;
    a->peak = 0;
    a->oom = false;
    return true;
}

void ui_arena_destroy(ui_arena_t *a)
{
    if (!a) return;
    free(a->base);
    memset(a, 0, sizeof(*a));
}

void ui_arena_reset(ui_arena_t *a)
{
    if (!a) return;
    a->used = 0;
    a->oom = false;
}

void *ui_arena_alloc(ui_arena_t *a, size_t size, size_t align)
{
    if (!a || !a->base || a->oom) {
        if (a) a->oom = true;
        return NULL;
    }

    /* Enforce power-of-2 alignment >= 8 */
    if (align < 8u) {
        align = 8u;
    } else if ((align & (align - 1u)) != 0u) {
        size_t p = 8u;
        while (p < align && p < (SIZE_MAX >> 1)) {
            p <<= 1;
        }
        align = p;
    }

    size_t mask = align - 1u;
    if (a->used > SIZE_MAX - mask) {
        a->oom = true;
        return NULL;
    }
    size_t aligned = (a->used + mask) & ~mask;
    if (aligned < a->used || aligned > a->cap || size > a->cap - aligned) {
        a->oom = true;
        return NULL;
    }

    void *ptr = a->base + aligned;
    a->used = aligned + size;
    if (a->used > a->peak) {
        a->peak = a->used;
    }
    return ptr;
}

void *ui_arena_alloc_zero(ui_arena_t *a, size_t size, size_t align)
{
    void *ptr = ui_arena_alloc(a, size, align);
    if (ptr && size > 0) {
        memset(ptr, 0, size);
    }
    return ptr;
}

char *ui_arena_strndup(ui_arena_t *a, const char *s, size_t len)
{
    if (!a) return NULL;
    if (!s) len = 0;
    if (len == SIZE_MAX) {
        a->oom = true;
        return NULL;
    }
    char *dst = (char *)ui_arena_alloc(a, len + 1u, 1u);
    if (!dst) return NULL;
    if (len > 0 && s) {
        memcpy(dst, s, len);
    }
    dst[len] = '\0';
    return dst;
}
