/*
 * hosttests/mock/fb_resolution_runtime.c
 *
 * Mock runtime implementation for fb_state and fb_map host testing.
 */
#include "fb_resolution_runtime.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sched.h>
#include <unistd.h>
#include <stdio.h>
#include <core/printk.h>       /* printk_fb_view_t */
#include <driver/fb_state.h>   /* struct fb_snapshot */

struct task_struct mock_current_task = {
    .wakeup_ns = 0,
    .pid = 1,
    .mm = NULL,
    .fault_jmp = NULL,
    .fault_cleanup = NULL,
    .fault_cleanup_arg = NULL,
};

uint64_t g_mock_clock_ns = 1000000000ULL;
uint64_t g_mock_clock_step_ns = 0;
bool     g_mock_use_real_clock = false;
bool     g_mock_yield_on_wait = false;
uint32_t g_mock_tlb_shootdown_count = 0;
uint32_t g_mock_flush_tlb_count = 0;
int      g_mock_alloc_table_fail_countdown = -1;
bool     g_mock_next_level_alloc_fail = false;
bool     g_mock_corrupt_pmd_entry = false;
uint32_t g_mock_hardware_call_count = 0;
uint32_t g_mock_fb_scroll_count = 0;
uint32_t g_mock_fb_last_scroll_shift = 0;
uint32_t g_mock_fb_clear_count = 0;

/* ── Mutex mock ── */
void mutex_init(mutex_t *m)
{
    m->owner = 0;
}

void mutex_lock(mutex_t *m)
{
    while (!__sync_bool_compare_and_swap(&m->owner, 0, 1)) {
        sched_yield();
    }
}

void mutex_unlock(mutex_t *m)
{
    __sync_lock_release(&m->owner);
}

int mutex_trylock(mutex_t *m)
{
    return __sync_bool_compare_and_swap(&m->owner, 0, 1) ? 1 : 0;
}

/* ── Clocksource mock ── */
uint64_t arch_clocksource_read_ns(void)
{
    if (g_mock_use_real_clock) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
    }
    return g_mock_clock_ns;
}

/* ── Blocker wait mock ── */
int blocker_wait(blocker_check_t check, int type, bool signal_can_wake)
{
    (void)type;
    (void)signal_can_wake;

    if (!g_mock_use_real_clock && g_mock_clock_step_ns > 0) {
        g_mock_clock_ns += g_mock_clock_step_ns;
    }

    if (g_mock_yield_on_wait) {
        sched_yield();
        usleep(200); /* 0.2 ms */
    }

    if (check) {
        (void)check(current);
    }
    return 0;
}

/* ── Page table mock for fb_map ── */
#define MOCK_PAGE_POOL_SIZE 64
static void *g_page_pool[MOCK_PAGE_POOL_SIZE];
static size_t g_page_pool_count = 0;

static uint64_t g_root_pgd[512] __attribute__((aligned(4096)));
uint64_t *kernel_map = g_root_pgd;

static void *alloc_mock_page_table(void)
{
    if (g_page_pool_count >= MOCK_PAGE_POOL_SIZE) {
        return NULL;
    }
    void *ptr = NULL;
    if (posix_memalign(&ptr, 4096, 4096) != 0) {
        return NULL;
    }
    memset(ptr, 0, 4096);
    g_page_pool[g_page_pool_count++] = ptr;
    return ptr;
}

int vmm_get_next_level_checked(uint64_t *current_level, size_t entry,
                               uint64_t flags, uint64_t *out_pa)
{
    if (!current_level || entry >= 512) {
        return -EINVAL;
    }

    if (g_mock_next_level_alloc_fail) {
        return -ENOMEM;
    }

    if (!(current_level[entry] & 1)) {
        if (g_mock_alloc_table_fail_countdown == 0) {
            return -ENOMEM;
        }
        if (g_mock_alloc_table_fail_countdown > 0) {
            g_mock_alloc_table_fail_countdown--;
        }

        void *table = alloc_mock_page_table();
        if (!table) {
            return -ENOMEM;
        }
        uint64_t pa = (uint64_t)(uintptr_t)table;
        current_level[entry] = pa | flags;
    }

    if (out_pa) {
        *out_pa = current_level[entry] & ~0xFFFULL;
    }
    return 0;
}

void tlb_shootdown(void)
{
    g_mock_tlb_shootdown_count++;
}

void flush_tlb(void)
{
    g_mock_flush_tlb_count++;
}

void fb_resolution_runtime_reset(void)
{
    mock_current_task.wakeup_ns = 0;
    mock_current_task.pid = 1;

    g_mock_clock_ns = 1000000000ULL;
    g_mock_clock_step_ns = 0;
    g_mock_use_real_clock = false;
    g_mock_yield_on_wait = false;
    g_mock_tlb_shootdown_count = 0;
    g_mock_flush_tlb_count = 0;
    g_mock_alloc_table_fail_countdown = -1;
    g_mock_corrupt_pmd_entry = false;
    g_mock_hardware_call_count = 0;
    g_mock_fb_scroll_count = 0;
    g_mock_fb_last_scroll_shift = 0;
    g_mock_fb_clear_count = 0;

    memset(g_root_pgd, 0, sizeof(g_root_pgd));
    for (size_t i = 0; i < g_page_pool_count; i++) {
        free(g_page_pool[i]);
        g_page_pool[i] = NULL;
    }
    g_page_pool_count = 0;
}

#include <core/printk.h>
#include <driver/bga.h>

__attribute__((weak)) position Pos;

__attribute__((weak)) uint32_t bga_filter_modes(const bga_caps_t *caps, uint64_t mapped_size,
                                                struct fb_info out[FB_MAX_MODES])
{
    (void)caps;
    (void)mapped_size;
    (void)out;
    return 0;
}

__attribute__((weak)) enum bga_result bga_apply_mode(const struct fb_info *target)
{
    (void)target;
    return BGA_FAILED;
}

__attribute__((weak)) void console_notify_resize_locked(void)
{
}

__attribute__((weak)) void console_force_enable_locked(void)
{
}

__attribute__((weak)) void console_set_active_locked(bool active)
{
    (void)active;
}

__attribute__((weak)) void fb_set_surrendered_locked(bool surrendered)
{
    (void)surrendered;
}

struct file;
struct devfs_ops;

__attribute__((weak)) struct file *files_get_file(struct files_struct *f, int fd)
{
    (void)f;
    (void)fd;
    return NULL;
}

__attribute__((weak)) void file_put(struct file *f)
{
    (void)f;
}

__attribute__((weak)) const struct devfs_ops *devfs_get_file_ops(struct file *f)
{
    (void)f;
    return NULL;
}

/* ── log / serial_printk stubs (production gfx.c + fb.c reference
 *  these even when the present path is never invoked). */
int g_log_level = 0;
void _log_write(int level, const char *fmt, ...)
{ (void)level; (void)fmt; }
int serial_printk(const char *fmt, ...) { (void)fmt; return 0; }

/* ── Console framebuffer view / scroll stubs ────────────────────
 *
 * kernel/tty/console.c resolves the framebuffer view from the writer
 * lease snapshot and calls the shared scroll entry point.  Both live
 * in kernel/core/printk.c, which the host regressions do not link, so
 * the link is closed here.
 *
 * The resolver below MIRRORS the production one
 * (kernel/core/printk.c: printk_fb_view_resolve) so the console keeps
 * the same geometry in the host tests.  The scroll itself is a no-op:
 * the scroll GEOMETRY is covered directly against
 * kernel/include/arch/x86_64/fb_copy.h in hosttests/cases/test_fb_writers.c.
 */
bool printk_fb_view_resolve(const struct fb_snapshot *snap, printk_fb_view_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    if (!snap || !snap->addr) return false;

    out->fb       = (uint8_t *)snap->addr;
    out->width    = snap->state.info.width;
    out->height   = snap->state.info.height;
    out->stride   = snap->state.info.stride;
    out->fb_bytes = snap->mapped_size;

    if (!out->fb || out->width == 0 || out->height == 0) return false;
    if (out->stride < out->width * 4u) out->stride = out->width * 4u;
    if (out->fb_bytes != 0) {
        uint64_t max_rows = out->fb_bytes / (uint64_t)out->stride;
        if (max_rows < out->height) out->height = (uint32_t)max_rows;
    }
    if (out->height == 0) return false;
    return true;
}

void printk_fb_scroll_view(const printk_fb_view_t *view, uint32_t shift_rows)
{
    (void)view;
    g_mock_fb_scroll_count++;
    g_mock_fb_last_scroll_shift = shift_rows;
}

void printk_fb_clear_view(const printk_fb_view_t *view)
{
    (void)view;
    g_mock_fb_clear_count++;
}

void fb_console_plan_scroll(int orig_col, int orig_row,
                            int max_cols, int max_rows,
                            enum fb_console_ctrl_mode mode,
                            const char *buf, size_t len,
                            struct fb_scroll_plan *out)
{
    if (!out) return;
    out->scroll_lines = 0;
    out->clear_all = false;
    out->fallback = false;

    if (!buf || len == 0 || max_cols <= 0 || max_rows <= 0)
        return;

    if (orig_col < 0 || orig_row < 0) {
        if (mode == FB_CONSOLE_CTRL_PRINTK)
            out->fallback = true;
        return;
    }

    int col = orig_col;
    int row = orig_row;
    int scroll_lines = 0;

    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (mode == FB_CONSOLE_CTRL_TTY) {
            switch (c) {
            case '\n':
                col = 0;
                row++;
                break;
            case '\r':
                col = 0;
                break;
            case '\b':
            case 0x7F:
                if (col > 0) col--;
                break;
            case '\t':
                col = (col + 8) & ~7;
                break;
            default:
                if (c >= ' ')
                    col++;
                break;
            }
            if (col >= max_cols) {
                col = 0;
                row++;
            }
            if (row >= max_rows) {
                scroll_lines++;
                row = max_rows - 1;
            }
        } else {
            if (c == '\n') {
                col = 0;
                row++;
            } else if (c == '\r') {
                col = 0;
            } else if (c == '\b') {
                if (col == 0) {
                    out->fallback = true;
                    return;
                }
                col--;
            } else if (c == '\t') {
                int spaces = ((col + 8) & ~7) - col;
                for (int k = 0; k < spaces; k++) {
                    col++;
                    if (col >= max_cols) {
                        col = 0;
                        row++;
                    }
                    if (row >= max_rows) {
                        scroll_lines++;
                        row = max_rows - 1;
                    }
                }
                continue;
            } else {
                col++;
            }
            if (col >= max_cols) {
                col = 0;
                row++;
            }
            if (row >= max_rows) {
                scroll_lines++;
                row = max_rows - 1;
            }
        }
    }

    out->scroll_lines = scroll_lines;
    out->clear_all = (scroll_lines >= max_rows);
}

uint8_t *printk_fb_shadow_get(const printk_fb_view_t *view)
{
    (void)view;
    return NULL;
}

void printk_fb_shadow_prepare(void) {}
void printk_fb_shadow_release(void) {}

void printk_fb_scroll_shadow_only(const printk_fb_view_t *view, uint8_t *shadow,
                                  uint32_t shift_rows)
{
    (void)view; (void)shadow; (void)shift_rows;
}

void printk_fb_clear_shadow_only(const printk_fb_view_t *view, uint8_t *shadow)
{
    (void)view; (void)shadow;
}

void printk_fb_flush_shadow(const printk_fb_view_t *view, const uint8_t *shadow)
{
    (void)view; (void)shadow;
}

void putchar_at_shadow_only(const printk_fb_view_t *view, uint8_t *shadow,
                            int col, int row, unsigned int FRcolor,
                            unsigned int BKcolor, unsigned char c)
{
    (void)view; (void)shadow; (void)col; (void)row;
    (void)FRcolor; (void)BKcolor; (void)c;
}

__attribute__((weak)) void *kmalloc(size_t size)
{
    return malloc(size ? size : 1);
}

__attribute__((weak)) void kfree(void *ptr)
{
    free(ptr);
}
