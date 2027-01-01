/*
 * hosttests/mock/serial_sink_stub.c — the host-side console sink.
 *
 * The production console path (kernel/fs/devfs.c serial_write) emits a
 * WHOLE buffer under the console lock (serial_lock) through
 * write_serial_unlocked(), so that a console write reaches the wire
 * contiguously and another console writer cannot inject bytes in the
 * middle of a line or a protocol record.
 *
 * The host build has no UART, so the two symbols the production object
 * references must exist here.  The host spinlock is a no-op (the host
 * tests drive this path single-threaded), so the sink simply discards
 * the bytes — exactly like the write_serial() stub that each host test
 * TU already provides.
 */
#include <stddef.h>
#include <driver/serial.h>

spinlock_T serial_lock = SPINLOCK_INIT;

void write_serial_unlocked(char c) { (void)c; }

__attribute__((weak)) void _log_err_impl(const char *fmt, ...) { (void)fmt; }
__attribute__((weak)) void _log_warn_impl(const char *fmt, ...) { (void)fmt; }

struct vfs_node;
__attribute__((weak)) void shared_backing_truncate(
    struct vfs_node *node, uint64_t new_size)
{
    (void)node; (void)new_size;
}
__attribute__((weak)) void shared_backing_read_overlay(
    struct vfs_node *node, uint64_t offset, uint64_t size, void *buf)
{
    (void)node; (void)offset; (void)size; (void)buf;
}
__attribute__((weak)) void shared_backing_write_overlay(
    struct vfs_node *node, uint64_t offset, uint64_t size, const void *buf)
{
    (void)node; (void)offset; (void)size; (void)buf;
}

__attribute__((weak)) uint32_t shared_backing_writable_count(struct vfs_node *node)
{
    (void)node;
    return 0;
}
