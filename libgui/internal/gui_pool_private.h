#ifndef _GUI_POOL_PRIVATE_H
#define _GUI_POOL_PRIVATE_H

/*
 * gui_pool_private.h — 每平台原生匿名 mmap 内存池（内部头，不进 sysroot）
 *
 * 取代原 LVGL 4 MiB 静态 BSS 池：每个平台按需 mmap 1 MiB 独立内存池，
 * 平台销毁时 munmap 归还操作系统。严格满足 pool_used + pool_free == pool_total。
 */

#include <stddef.h>
#include <stdint.h>

#include <gui/gui_platform.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 默认每平台内存池大小：1 MiB */
#define GUI_NATIVE_POOL_BYTES (1024u * 1024u)

typedef struct gui_pool gui_pool_t;

typedef struct {
    uint64_t total;
    uint64_t used;
    uint64_t free_bytes;
    uint64_t max_used;
} gui_pool_stats_t;

gui_pool_t *gui_pool_create(size_t total_bytes);
void        gui_pool_destroy(gui_pool_t *pool);

void *gui_pool_alloc(gui_pool_t *pool, size_t size);
void  gui_pool_free(gui_pool_t *pool, void *ptr);
void  gui_pool_get_stats(const gui_pool_t *pool, gui_pool_stats_t *out);

/* 平台便捷封装（供内部模块与 test_gui_fault --oom 使用） */
void *gui_platform_pool_alloc(gui_platform_t *platform, size_t size);
void  gui_platform_pool_free(gui_platform_t *platform, void *ptr);
void  gui_platform_pool_stats(const gui_platform_t *platform, gui_pool_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_POOL_PRIVATE_H */
