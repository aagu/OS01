#ifndef _KERNEL_LOG_KLOG_RING_H
#define _KERNEL_LOG_KLOG_RING_H

#include <stddef.h>
#include <stdint.h>

/*
 * Static .bss kernel log ring buffer (Phase 1 bugreport spec §3.1).
 *
 * - Zero dynamic allocation during early boot; safe as soon as .bss is zeroed.
 * - Protected by a dedicated leaf spinlock (spin_lock_irqsave); never calls
 *   out to other subsystems or acquires any other lock while held.
 * - Readers hold an O(1) cursor (struct klog_reader) snapshotted at open().
 */
#ifndef KLOG_RING_SIZE
#define KLOG_RING_SIZE (64u * 1024u)
#endif

#define KLOG_READ_CHUNK_MAX 4096u

struct klog_reader {
    uint64_t next_seq;
    uint64_t end_seq;
};

/* Append formatted bytes into the kernel ring buffer (leaf-locked, no heap). */
void klog_ring_append(const char *data, size_t len);

/* Snapshot current ring bounds into a newly opened reader cursor. */
void klog_reader_init(struct klog_reader *r);

/* Read next chunk into caller-supplied buffer; returns bytes copied or 0 on EOF. */
int64_t klog_reader_read(struct klog_reader *r, char *out, size_t size);

#ifdef OS01_HOST_TEST
void klog_ring_reset_for_test(void);
uint64_t klog_ring_write_seq_for_test(void);
#endif

#endif /* _KERNEL_LOG_KLOG_RING_H */
