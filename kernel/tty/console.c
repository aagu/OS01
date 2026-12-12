#include <tty/console.h>
#include <tty/tty.h>
#include <core/printk.h>
#include <driver/font.h>
#include <driver/fb_state.h>
#include <driver/serial.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

struct uart_port;

/* Weak hooks into serial_core so minimal FB hosttests that link only
 * write_serial_unlocked() still link cleanly without serial_core.c. */
extern struct uart_port *serial_core_console_port(void) __attribute__((weak));
extern void serial_core_putc_raw(struct uart_port *port, char c) __attribute__((weak));
extern size_t serial_core_write_raw(struct uart_port *port, const char *buf, size_t len) __attribute__((weak));

// font is a global in kernel/core/printk.c
extern psf2_t *font;

// Terminal cursor state
static int term_cursor_row = 0;
static int term_cursor_col = 0;
static unsigned int term_fg = WHITE;
static unsigned int term_bg = BLACK;
static bool term_initialized = false;
static bool console_fb_active = true;

// Registered output sinks (zero heap allocation)
static console_sink_t *s_console_sinks[CONSOLE_MAX_SINKS];
static unsigned        s_console_sink_count = 0;
static bool            s_default_sinks_wired = false;

// ── Built-in Serial Sink ──────────────────────────────────────────────────

static void serial_sink_putc(console_sink_t *sink, char c)
{
    (void)sink;
    if (serial_core_console_port && serial_core_putc_raw) {
        struct uart_port *port = serial_core_console_port();
        if (port) {
            serial_core_putc_raw(port, c);
            return;
        }
    }
    write_serial_unlocked(c);
}

static void serial_sink_write(console_sink_t *sink, const char *buf, size_t len)
{
    (void)sink;
    if (!buf || len == 0)
        return;
    if (serial_core_console_port && serial_core_write_raw) {
        struct uart_port *port = serial_core_console_port();
        if (port) {
            (void)serial_core_write_raw(port, buf, len);
            return;
        }
    }
    for (size_t i = 0; i < len; ++i)
        write_serial_unlocked(buf[i]);
}

static console_sink_t s_serial_sink = {
    .name    = "serial",
    .putc    = serial_sink_putc,
    .write   = serial_sink_write,
    .priv    = NULL,
    .enabled = true,
};

// ── Built-in Framebuffer Text Sink ────────────────────────────────────────

// Scroll the entire framebuffer up by one character row.
//
// The geometry comes from the SAME view the glyph writer uses, so the
// console addresses the framebuffer by its real byte pitch (a real
// panel's pitch is larger than width*4) and never touches the row
// padding.
static void console_scroll_snap(const fb_snapshot_t *snap)
{
    if (!font || font->height == 0) return;
    printk_fb_view_t view;
    if (!printk_fb_view_resolve(snap, &view)) return;
    int rows = (int)(view.height / font->height);
    if (rows <= 0) return;
    printk_fb_scroll_view(&view, font->height);
    term_cursor_row = rows - 1;
}

static void fb_sink_putc_locked(char c)
{
    if (!term_initialized || !console_fb_active || !font ||
        font->width == 0 || font->height == 0)
        return;

    fb_lease_t lease;
    int lrc = fb_writer_begin(&lease, 0);
    if (lrc < 0)
        return;

    /* ONE geometry for the glyph and for the cursor advance. */
    printk_fb_view_t view;
    bool have_view = printk_fb_view_resolve(&lease.snapshot, &view);

    switch (c) {
    case '\n':
        term_cursor_col = 0;
        term_cursor_row++;
        break;
    case '\r':
        term_cursor_col = 0;
        break;
    case '\b': case 0x7F:
        if (term_cursor_col > 0) term_cursor_col--;
        break;
    case '\t':
        term_cursor_col = (term_cursor_col + 8) & ~7;
        break;
    default:
        if ((unsigned char)c >= ' ') {
            putchar_at_snap((const struct fb_snapshot *)&lease.snapshot,
                            term_cursor_col, term_cursor_row,
                            term_fg, term_bg, c);
            term_cursor_col++;
        }
        break;
    }

    uint32_t cur_xres = have_view ? view.width
                                  : (uint32_t)(Pos.XResolution > 0 ? Pos.XResolution : 0);
    uint32_t cur_yres = have_view ? view.height
                                  : (uint32_t)(Pos.YResolution > 0 ? Pos.YResolution : 0);
    int max_cols = (int)(cur_xres / font->width);
    if (max_cols > 0 && term_cursor_col >= max_cols) {
        term_cursor_col = 0;
        term_cursor_row++;
    }
    int max_rows = (int)(cur_yres / font->height);
    if (max_rows > 0 && term_cursor_row >= max_rows)
        console_scroll_snap(&lease.snapshot);

    fb_writer_end(&lease);
}

static void fb_sink_putc(console_sink_t *sink, char c)
{
    (void)sink;
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    fb_sink_putc_locked(c);
    spin_unlock_irqrestore(&Pos.lock, flags);
}

static void fb_sink_write(console_sink_t *sink, const char *buf, size_t len)
{
    (void)sink;
    if (!buf || len == 0)
        return;
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    if (!term_initialized || !console_fb_active || !font ||
        font->width == 0 || font->height == 0) {
        spin_unlock_irqrestore(&Pos.lock, flags);
        return;
    }

    fb_lease_t lease;
    if (fb_writer_begin(&lease, 0) < 0) {
        spin_unlock_irqrestore(&Pos.lock, flags);
        return;
    }

    printk_fb_view_t view;
    bool have_view = printk_fb_view_resolve(&lease.snapshot, &view);
    uint32_t cur_xres = have_view ? view.width
                                  : (uint32_t)(Pos.XResolution > 0 ? Pos.XResolution : 0);
    uint32_t cur_yres = have_view ? view.height
                                  : (uint32_t)(Pos.YResolution > 0 ? Pos.YResolution : 0);
    int max_cols = (int)(cur_xres / font->width);
    int max_rows = (int)(cur_yres / font->height);

    struct fb_scroll_plan plan;
    fb_console_plan_scroll(term_cursor_col, term_cursor_row,
                           max_cols, max_rows,
                           FB_CONSOLE_CTRL_TTY,
                           buf, len, &plan);

    uint8_t *batch_shadow = NULL;
    if (have_view && plan.scroll_lines > 0 && max_rows > 0) {
        batch_shadow = printk_fb_shadow_get(&view);
        if (batch_shadow) {
            if (plan.clear_all)
                printk_fb_clear_shadow_only(&view, batch_shadow);
            else
                printk_fb_scroll_shadow_only(&view, batch_shadow,
                                             (uint32_t)plan.scroll_lines * font->height);
        } else {
            if (plan.clear_all)
                printk_fb_clear_view(&view);
            else
                printk_fb_scroll_view(&view, (uint32_t)plan.scroll_lines * font->height);
        }
    }

    int col = term_cursor_col;
    int row = term_cursor_row - plan.scroll_lines;

    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)buf[i];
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
            if (c >= ' ') {
                if (row >= 0 && row < max_rows && col >= 0 && col < max_cols) {
                    if (batch_shadow) {
                        putchar_at_shadow_only(&view, batch_shadow,
                                               col, row, term_fg, term_bg, c);
                    } else {
                        putchar_at_snap((const struct fb_snapshot *)&lease.snapshot,
                                        col, row, term_fg, term_bg, c);
                    }
                }
                col++;
            }
            break;
        }
        if (max_cols > 0 && col >= max_cols) {
            col = 0;
            row++;
        }
    }

    if (batch_shadow)
        printk_fb_flush_shadow(&view, batch_shadow);

    if (max_rows > 0) {
        if (row < 0) row = 0;
        if (row >= max_rows) row = max_rows - 1;
    }
    term_cursor_col = col;
    term_cursor_row = row;

    fb_writer_end(&lease);
    spin_unlock_irqrestore(&Pos.lock, flags);
}

static console_sink_t s_fb_sink = {
    .name    = "fb",
    .putc    = fb_sink_putc,
    .write   = fb_sink_write,
    .priv    = NULL,
    .enabled = true,
};

// ── Sink Registry & Dispatch ──────────────────────────────────────────────

static void console_ensure_default_sinks(void)
{
    if (s_default_sinks_wired)
        return;
    s_default_sinks_wired = true;
    (void)console_register_sink(&s_serial_sink);
    (void)console_register_sink(&s_fb_sink);
}

int console_register_sink(console_sink_t *sink)
{
    if (!sink || (!sink->putc && !sink->write))
        return -EINVAL;
    for (unsigned i = 0; i < s_console_sink_count; ++i) {
        if (s_console_sinks[i] == sink)
            return 0;
    }
    if (s_console_sink_count >= CONSOLE_MAX_SINKS)
        return -ENOSPC;
    s_console_sinks[s_console_sink_count++] = sink;
    return 0;
}

void console_unregister_sink(console_sink_t *sink)
{
    if (!sink)
        return;
    for (unsigned i = 0; i < s_console_sink_count; ++i) {
        if (s_console_sinks[i] == sink) {
            for (unsigned j = i + 1; j < s_console_sink_count; ++j)
                s_console_sinks[j - 1] = s_console_sinks[j];
            s_console_sinks[--s_console_sink_count] = NULL;
            return;
        }
    }
}

void console_putchar(char c)
{
    console_ensure_default_sinks();
    for (unsigned i = 0; i < s_console_sink_count; ++i) {
        console_sink_t *sink = s_console_sinks[i];
        if (!sink || !sink->enabled)
            continue;
        if (sink->putc)
            sink->putc(sink, c);
        else if (sink->write)
            sink->write(sink, &c, 1);
    }
}

void console_write(const char *buf, size_t len)
{
    if (!buf || len == 0)
        return;
    console_ensure_default_sinks();
    for (unsigned i = 0; i < s_console_sink_count; ++i) {
        console_sink_t *sink = s_console_sinks[i];
        if (!sink || !sink->enabled)
            continue;
        if (sink->write) {
            sink->write(sink, buf, len);
        } else if (sink->putc) {
            for (size_t j = 0; j < len; ++j)
                sink->putc(sink, buf[j]);
        }
    }
}

// ── TTY driver ops binding for the system console ─────────────────────────

static int console_tty_write(struct tty_struct *tty, const char *buf, size_t len)
{
    (void)tty;
    console_write(buf, len);
    return (int)len;
}

static void console_tty_putc(struct tty_struct *tty, char c)
{
    (void)tty;
    console_putchar(c);
}

static const tty_driver_ops_t s_console_tty_ops = {
    .write       = console_tty_write,
    .putc        = console_tty_putc,
    .set_termios = NULL,
    .get_winsize = NULL,
};

const struct tty_driver_ops *console_tty_ops_get(void)
{
    return &s_console_tty_ops;
}

// ── Lifecycle & Framebuffer Surrender Control ─────────────────────────────

void console_init(void)
{
    console_ensure_default_sinks();
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    term_cursor_row = Pos.YPosition + 1;
    if (font && font->height > 0 && Pos.YResolution > 0) {
        int max_rows = (int)(Pos.YResolution / font->height);
        if (max_rows > 0 && term_cursor_row >= max_rows)
            term_cursor_row = max_rows - 1;
        if (term_cursor_row < 0)
            term_cursor_row = 0;
    } else {
        term_cursor_row = 0;
    }
    term_cursor_col = 0;
    term_fg = WHITE;
    term_bg = BLACK;
    term_initialized = true;
    console_fb_active = true;
    spin_unlock_irqrestore(&Pos.lock, flags);
}

void console_surrender_fb(void)
{
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    console_fb_active = false;
    spin_unlock_irqrestore(&Pos.lock, flags);
#if !defined(OS01_HOST_TEST) && defined(FB_SHADOW) && FB_SHADOW
    printk_fb_shadow_release();
#endif
}

void console_force_enable_locked(void)
{
    console_fb_active = true;
}

void console_set_active_locked(bool active)
{
    console_fb_active = active;
}

void console_force_enable(void)
{
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    console_force_enable_locked();
    spin_unlock_irqrestore(&Pos.lock, flags);
}

void console_notify_resize_locked(void)
{
    term_cursor_row = 0;
    term_cursor_col = 0;
    Pos.XPosition = 0;
    Pos.YPosition = 0;
}
