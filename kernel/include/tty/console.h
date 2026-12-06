#ifndef _KERNEL_CONSOLE_H
#define _KERNEL_CONSOLE_H

#include <stdbool.h>
#include <stddef.h>

struct tty_driver_ops;

#define CONSOLE_MAX_SINKS 8U

typedef struct console_sink {
    const char *name;
    void (*putc)(struct console_sink *sink, char c);
    void (*write)(struct console_sink *sink, const char *buf, size_t len);
    void *priv;
    bool enabled;
} console_sink_t;

// Register / unregister an output sink with the arch-neutral console router.
int  console_register_sink(console_sink_t *sink);
void console_unregister_sink(console_sink_t *sink);

// Initialize the software console (registers default serial + framebuffer sinks).
void console_init(void);

// Feed one output character or buffer to all enabled console sinks.
// Only handles \n \r \b \t and printable characters on the framebuffer sink.
// After surrender, output goes to serial (and any other active sinks) only.
void console_putchar(char c);
void console_write(const char *buf, size_t len);

// Return the tty_driver_ops backend wired to console_write / console_putchar.
const struct tty_driver_ops *console_tty_ops_get(void);

// Surrender the framebuffer to userspace (terminal.elf).
// Called by /dev/fb FBIOSURRENDER ioctl.
void console_surrender_fb(void);

// Force re-enable framebuffer output for kernel panic.
void console_force_enable(void);

// Force re-enable framebuffer output while Pos.lock is already held.
void console_force_enable_locked(void);

// Set console active while Pos.lock is already held.
void console_set_active_locked(bool active);

// Notify console of mode resize while holding Pos.lock.
// Resets term_cursor_row/col and Pos.XPosition/YPosition to 0.
void console_notify_resize_locked(void);

#endif
