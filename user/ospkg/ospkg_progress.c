#include "ospkg.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Single-line dynamic progress display on stderr.
 * Disabled by default when stderr is not a TTY, and always disabled by
 * -q/--quiet.  Kept out of stdout so machine-readable command output stays
 * untouched when progress is enabled. */

#define PROGRESS_LINE_MAX 128
#define PROGRESS_BAR_WIDTH 20

static bool g_enabled = false;
static bool g_drawn = false;
static char g_last_line[PROGRESS_LINE_MAX];
static size_t g_last_len = 0;

static bool g_dl_active = false;
static uint64_t g_dl_total = 0;
static uint64_t g_dl_last_bucket = 0;
static char g_dl_label[PROGRESS_LINE_MAX];

#ifdef OS01_HOST_TEST
static bool g_test_force_set = false;
static bool g_test_force_enabled = false;

void ospkg_progress_test_force(bool enabled)
{
    g_test_force_set = true;
    g_test_force_enabled = enabled;
}

void ospkg_progress_test_clear_force(void)
{
    g_test_force_set = false;
    g_test_force_enabled = false;
}
#endif

static void draw_line(const char *line)
{
    if (!g_enabled) return;
    if (g_drawn && strcmp(g_last_line, line) == 0) return;

    size_t len = strlen(line);
    if (len >= PROGRESS_LINE_MAX) len = PROGRESS_LINE_MAX - 1;

    fputc('\r', stderr);
    fwrite(line, 1, len, stderr);
    if (g_last_len > len) {
        for (size_t i = len; i < g_last_len; i++) fputc(' ', stderr);
    }
    fflush(stderr);

    memcpy(g_last_line, line, len);
    g_last_line[len] = '\0';
    if (len > g_last_len) g_last_len = len;
    g_drawn = true;
}

static void format_bar_line(char *out, size_t cap, const char *label, int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int fill = (pct * PROGRESS_BAR_WIDTH) / 100;
    char bar[PROGRESS_BAR_WIDTH + 1];
    for (int i = 0; i < PROGRESS_BAR_WIDTH; i++) {
        bar[i] = (i < fill) ? '#' : '-';
    }
    bar[PROGRESS_BAR_WIDTH] = '\0';
    snprintf(out, cap, "ospkg: [%s] %3d%%  %.40s", bar, pct, label);
}

void ospkg_progress_init(bool quiet)
{
    if (g_drawn) {
        ospkg_progress_clear();
    }
#ifdef OS01_HOST_TEST
    bool tty = g_test_force_set ? g_test_force_enabled
                                : (isatty(STDERR_FILENO) == 1);
#else
    bool tty = (isatty(STDERR_FILENO) == 1);
#endif
    g_enabled = !quiet && tty;
    g_drawn = false;
    g_last_line[0] = '\0';
    g_last_len = 0;
    g_dl_active = false;
    g_dl_total = 0;
    g_dl_last_bucket = 0;
    g_dl_label[0] = '\0';
}

bool ospkg_progress_enabled(void)
{
    return g_enabled;
}

void ospkg_progress_clear(void)
{
    g_dl_active = false;
    if (!g_drawn) return;
    fputc('\r', stderr);
    for (size_t i = 0; i < g_last_len; i++) fputc(' ', stderr);
    fputc('\r', stderr);
    fflush(stderr);
    g_drawn = false;
    g_last_line[0] = '\0';
    g_last_len = 0;
}

void ospkg_progress_stage(const char *fmt, ...)
{
    if (!g_enabled) return;
    char label[PROGRESS_LINE_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(label, sizeof(label), fmt, ap);
    va_end(ap);

    g_dl_active = false;
    char line[PROGRESS_LINE_MAX];
    snprintf(line, sizeof(line), "ospkg: %.68s...", label);
    draw_line(line);
}

void ospkg_progress_download_begin(const char *fmt, uint64_t total, ...)
{
    g_dl_active = false;
    if (!g_enabled) return;

    va_list ap;
    va_start(ap, total);
    vsnprintf(g_dl_label, sizeof(g_dl_label), fmt, ap);
    va_end(ap);

    g_dl_total = total;
    g_dl_last_bucket = UINT64_MAX;
    g_dl_active = true;
    char line[PROGRESS_LINE_MAX];
    if (total > 0) {
        format_bar_line(line, sizeof(line), g_dl_label, 0);
    } else {
        snprintf(line, sizeof(line), "ospkg: %.68s...", g_dl_label);
    }
    draw_line(line);
}

void ospkg_progress_download_update(uint64_t received)
{
    if (!g_enabled || !g_dl_active) return;

    char line[PROGRESS_LINE_MAX];
    if (g_dl_total > 0) {
        if (received > g_dl_total) received = g_dl_total;
        int pct = (int)((received * 100ULL) / g_dl_total);
        format_bar_line(line, sizeof(line), g_dl_label, pct);
        draw_line(line);
    } else {
        /* Unknown total: throttle by 4 KiB buckets and show bytes instead. */
        uint64_t bucket = received / 4096ULL;
        if (bucket == g_dl_last_bucket) return;
        g_dl_last_bucket = bucket;
        char bytes[32];
        if (received < 1024) {
            snprintf(bytes, sizeof(bytes), "%llu B", (unsigned long long)received);
        } else {
            snprintf(bytes, sizeof(bytes), "%llu KiB",
                     (unsigned long long)((received + 512ULL) / 1024ULL));
        }
        snprintf(line, sizeof(line), "ospkg: %.48s... %s", g_dl_label, bytes);
        draw_line(line);
    }
}

void ospkg_progress_work(const char *label, size_t done, size_t total)
{
    if (!g_enabled || total == 0) return;
    g_dl_active = false;
    if (done > total) done = total;
    int pct = (int)((done * 100ULL) / total);
    char line[PROGRESS_LINE_MAX];
    format_bar_line(line, sizeof(line), label, pct);
    draw_line(line);
}
