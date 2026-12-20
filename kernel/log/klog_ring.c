#include <log/klog_ring.h>
#include <arch/spinlock.h>
#include <stdio.h>
#include <string.h>

_Static_assert((KLOG_RING_SIZE & (KLOG_RING_SIZE - 1u)) == 0u,
               "KLOG_RING_SIZE must be a power of 2");
_Static_assert(KLOG_RING_SIZE >= 64u,
               "KLOG_RING_SIZE must be at least 64 bytes");

#ifndef SPINLOCK_INIT
#define SPINLOCK_INIT {1}
#endif

static char g_klog_buf[KLOG_RING_SIZE];
static uint64_t g_klog_write_seq = 0;
static spinlock_T g_klog_lock = SPINLOCK_INIT;

void klog_ring_append(const char *data, size_t len)
{
    if (!data || len == 0)
        return;

    uint64_t flags = spin_lock_irqsave(&g_klog_lock);

    if (len >= KLOG_RING_SIZE) {
        size_t skip = len - KLOG_RING_SIZE;
        data += skip;
        g_klog_write_seq += (uint64_t)skip;
        len = KLOG_RING_SIZE;
    }

    size_t pos = (size_t)(g_klog_write_seq & (uint64_t)(KLOG_RING_SIZE - 1u));
    size_t first = KLOG_RING_SIZE - pos;
    if (first > len)
        first = len;

    memcpy(g_klog_buf + pos, data, first);
    if (len > first)
        memcpy(g_klog_buf, data + first, len - first);

    g_klog_write_seq += (uint64_t)len;

    spin_unlock_irqrestore(&g_klog_lock, flags);
}

void klog_reader_init(struct klog_reader *r)
{
    if (!r)
        return;

    uint64_t flags = spin_lock_irqsave(&g_klog_lock);
    uint64_t cur = g_klog_write_seq;
    spin_unlock_irqrestore(&g_klog_lock, flags);

    r->end_seq = cur;
    r->next_seq = (cur > KLOG_RING_SIZE) ? (cur - KLOG_RING_SIZE) : 0;
}

int64_t klog_reader_read(struct klog_reader *r, char *out, size_t size)
{
    if (!r || !out)
        return -22; /* -EINVAL */
    if (size == 0 || r->next_seq >= r->end_seq)
        return 0;

    uint64_t dropped = 0;
    size_t copied = 0;

    uint64_t flags = spin_lock_irqsave(&g_klog_lock);

    uint64_t cur = g_klog_write_seq;
    uint64_t oldest = (cur > KLOG_RING_SIZE) ? (cur - KLOG_RING_SIZE) : 0;

    if (r->next_seq < oldest) {
        dropped = oldest - r->next_seq;
        r->next_seq = oldest;
    }

    if (dropped == 0 && r->next_seq < r->end_seq) {
        uint64_t avail = r->end_seq - r->next_seq;
        size_t want = size;
        if (want > KLOG_READ_CHUNK_MAX)
            want = KLOG_READ_CHUNK_MAX;
        if ((uint64_t)want > avail)
            want = (size_t)avail;

        size_t pos = (size_t)(r->next_seq & (uint64_t)(KLOG_RING_SIZE - 1u));
        size_t first = KLOG_RING_SIZE - pos;
        if (first > want)
            first = want;

        memcpy(out, g_klog_buf + pos, first);
        if (want > first)
            memcpy(out + first, g_klog_buf, want - first);

        r->next_seq += (uint64_t)want;
        copied = want;
    }

    spin_unlock_irqrestore(&g_klog_lock, flags);

    if (dropped > 0) {
        char notice[64];
        int n = snprintf(notice, sizeof(notice),
                         "[klog: %llu bytes dropped]\n",
                         (unsigned long long)dropped);
        if (n > 0) {
            size_t out_n = (size_t)n;
            if (out_n >= sizeof(notice))
                out_n = sizeof(notice) - 1u;
            if (out_n > size)
                out_n = size;
            memcpy(out, notice, out_n);
            return (int64_t)out_n;
        }
    }

    return (int64_t)copied;
}

#ifdef OS01_HOST_TEST
void klog_ring_reset_for_test(void)
{
    uint64_t flags = spin_lock_irqsave(&g_klog_lock);
    memset(g_klog_buf, 0, sizeof(g_klog_buf));
    g_klog_write_seq = 0;
    spin_unlock_irqrestore(&g_klog_lock, flags);
}

uint64_t klog_ring_write_seq_for_test(void)
{
    uint64_t flags = spin_lock_irqsave(&g_klog_lock);
    uint64_t cur = g_klog_write_seq;
    spin_unlock_irqrestore(&g_klog_lock, flags);
    return cur;
}
#endif
