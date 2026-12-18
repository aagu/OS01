#ifndef _DRIVER_TESTCHAN_H
#define _DRIVER_TESTCHAN_H

#include <stddef.h>
#include <stdint.h>

struct testchan_backend {
    const char *name;
    int (*write_bytes)(const void *buf, size_t len);
    /* Optional lockless/best-effort write used during panic.
     * Falls back to write_bytes if NULL. */
    int (*write_panic)(const void *buf, size_t len);
    /* Optional non-blocking host->guest RX read for interactive testd RPC.
     * Returns bytes read (>= 0) or negative errno. */
    int (*read_bytes)(void *buf, size_t max_len);
};

/* Register an output backend (e.g. debugcon on x86_64, virtio-console on aarch64).
 * Atomically replays the 16 KiB early BSS ring buffer to the new backend.
 * Returns 0 on success, negative errno on error. */
int testchan_register_backend(const struct testchan_backend *backend);

/* Returns 1 if a backend is currently registered, 0 otherwise. */
int testchan_has_backend(void);

/* Register /dev/testchan in devfs. Call after devfs is initialized. */
int testchan_devfs_init(void);

/* Emit a raw JSON payload (without @OS01EV framing or trailing LF).
 * Assigns the next global monotonic seq, computes CRC-16/CCITT-FALSE,
 * and writes the framed line to the active backend (or early buffer).
 * Returns 0 on success, -EINVAL, -EMSGSIZE, or -ENODEV. */
int testchan_emit_json(const char *json, size_t len);

/* Best-effort panic-context emitter using trylock (never deadlocks). */
int testchan_emit_panic_json(const char *json, size_t len);

/* Convenience helper for formatted raw JSON payloads (uses static buffer
 * under lock to respect -Wframe-larger-than=512). */
int testchan_emit_event(const char *ev_type, const char *kv_json);

/* Current sequence number counter (next seq to be assigned). */
uint64_t testchan_current_seq(void);

#ifdef OS01_HOST_TEST
/* Reset global state for host unit tests. */
void testchan_reset_for_test(void);
#endif

/* Architecture-specific backend probes (safe no-op if device absent). */
void debugcon_init(void);
void virtio_console_init(void);

#endif /* _DRIVER_TESTCHAN_H */
