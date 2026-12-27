#ifndef _KERNEL_TTY_H
#define _KERNEL_TTY_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <list.h>
#include <arch/spinlock.h>
#include <tty/canon.h>
struct poll_table;  /* forward declaration — full definition in kernel/include/fs/poll.h */
struct vfs_node;    /* forward declaration — full definition in fs/vfs.h */
struct winsize;     /* forward declaration — full definition in sys/ioctl.h */
#include <termios.h>

#define TTY_BUF_SIZE  256

struct tty_struct;

// ── TTY backend driver ops (Phase 3 decoupling) ────
// Each backend owns its own TX locking; tty_write() handles
// OPOST|ONLCR line discipline and delegates raw bytes here.
typedef struct tty_driver_ops {
    int  (*write)(struct tty_struct *tty, const char *buf, size_t len);
    void (*putc)(struct tty_struct *tty, char c);
    int  (*set_termios)(struct tty_struct *tty, const struct termios *term);
    int  (*get_winsize)(struct tty_struct *tty, struct winsize *ws);
} tty_driver_ops_t;

// ── TTY structure ──────────────────────────────────
typedef struct tty_struct {
    // ── Input ring buffer ───────────────────────
    // Producer: IRQ context (keyboard handler), task context (tty_read poll)
    // Consumer: task context (tty_read)
    spinlock_T  ring_lock;
    char        ring[TTY_BUF_SIZE];
    volatile int   head;           // producer index
    volatile int   tail;           // consumer index

    // ── Canonical line discipline (ICANON mode) ──
    // Pure-logic buffer (kernel/include/tty/canon.h); host-testable.
    canon_buf_t canon;

    // ── termios (honest storage) ─────────────────
    // TCSETS/TCSETSW store here; TCGETS reports it back.
    // Default is raw (c_lflag == 0) — matches the actual ring behavior.
    struct termios term;

    // ── Read wait queue ─────────────────────────
    // Tasks blocked in tty_read() wait here.
    // Protected by read_wait_lock (IRQ-safe).
    spinlock_T  read_wait_lock;
    list_t      read_wait;

    // ── Poll wait list ──────────────────────────
    // Poll entries (poll_wait_entry_t.node) wait here.
    // Also protected by ring_lock.
    list_t      read_poll;

    // ── Backend driver ops (preferred over legacy single-char callbacks) ──
    const tty_driver_ops_t *ops;
    void                   *driver_data;

    // ── Legacy output callbacks (used when ops == NULL) ──
    void (*output_char)(char c);   // primary output
    void (*echo_char)(char c);     // echo output (usually same as output_char)

    // ── Foreground process group (foreground pgrp) ──
    // Set by TIOCSPGRP ioctl; defaults to 0 (no foreground pgrp).
    // Protected by fg_pgrp_lock (IRQ-safe).
    pid_t       fg_pgrp;         // 前台进程组 ID（§4.1.1 / TIOCSPGRP / §3.4 写入）
    spinlock_T  fg_pgrp_lock;    // 保护 fg_pgrp，IRQ-safe
} tty_t;

// ── API ────────────────────────────────────────────

// Allocate and initialize a TTY with legacy single-char callbacks.
tty_t *tty_alloc(void (*output_char)(char), void (*echo_char)(char));

// Allocate and initialize a TTY backed by tty_driver_ops.
tty_t *tty_alloc_ops(const tty_driver_ops_t *ops, void *driver_data);

// Bind or replace backend driver ops on an existing TTY.
void tty_set_ops(tty_t *tty, const tty_driver_ops_t *ops, void *driver_data);

// Push one character into the TTY input buffer.
// Called from IRQ context (keyboard / serial handlers).
// Wakes any task blocked in tty_read().
void tty_push_input(tty_t *tty, char c);

// Read up to `size` bytes from the TTY.  Blocks until data is available.
// Returns number of bytes copied, or -EINTR if interrupted by a signal.
// buf is a trusted kernel buffer; fd_read owns copying to user memory.
int tty_read(tty_t *tty, char *buf, int size, bool nonblock);

// Write `size` bytes to the TTY output (applying OPOST|ONLCR when enabled).
int tty_write(tty_t *tty, const char *buf, int size);

// Set and get the console TTY singleton — used by devfs, ioctl, and main.c.
void tty_set_dev_tty(tty_t *tty);
tty_t *get_dev_tty(void);

// TTY ioctl — physical TTY ioctl callback for devfs_ops.ioctl.
// Resolves node->private_data (falling back to get_dev_tty()).
// Handles TCGETS/TCSETS/TIOCGWINSZ/TIOCGPGRP/TIOCSPGRP/FIONREAD.
int tty_phys_ioctl(struct vfs_node *node, int cmd, void *arg);

// Check whether a background process is allowed to perform a controlling-terminal
// operation (SIGTTIN for read, SIGTTOU for TOSTOP write, TCSETS-family
// parameter-setting calls, or TIOCSPGRP).
// Returns 0 if allowed, -EIO if blocked/ignored (SIGTTIN) or orphaned pgrp,
// or -EINTR after posting sig to current->pgrp.
// Scope note: callers pass the task's controlling-terminal type/pointer and
// the check matches on both.  Only the PTY paths (TIOCSCTTY, ptsN open)
// assign a ctty today, so enforcement is effectively PTY-scoped; the
// CTTY_PHYS call sites stay as pass-through until a kernel path starts
// assigning the physical console as a controlling terminal.
int tty_check_bg_access(int ctty_type, void *ctty_ptr, pid_t fg_pgrp, int sig);

// TTY poll — check if input is available.  Returns POLLIN/POLLOUT mask.
// If not ready, registers a poll_wait_entry on read_poll.
uint32_t tty_poll(tty_t *tty, uint32_t requested, struct poll_table *pt);

#endif
