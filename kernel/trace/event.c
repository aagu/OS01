#include <trace/event.h>

// Every concurrent access to head, stamp and the four data words is a
// 64-bit seq_cst atomic.  The total order they form is the whole protocol:
// between two equal non-zero stamps of one slot there is no overwrite, and
// the unique sequence number rules out ABA.

#ifdef OS01_HOST_TEST
#define EVENT_RING_PAUSE(point) event_ring_test_pause(point)
#else
#define EVENT_RING_PAUSE(point) ((void)0)
#endif

bool event_ring_push(struct event_ring *ring, const struct event_record *record)
{
    uint64_t n = __atomic_load_n(&ring->head, __ATOMIC_SEQ_CST);
    if (n == UINT64_MAX)
        return false;
    n++;

    struct event_slot *slot = &ring->slots[(n - 1) & (EVENT_RING_SLOTS - 1u)];

    // Invalidate, fill, then publish the record and finally the count.
    __atomic_store_n(&slot->stamp, 0, __ATOMIC_SEQ_CST);
    EVENT_RING_PAUSE(EVENT_PAUSE_WRITER_STAMP_CLEARED);
    __atomic_store_n(&slot->words[0], record->timestamp, __ATOMIC_SEQ_CST);
    __atomic_store_n(&slot->words[1], ((uint64_t)record->event_id << 32) | record->cpu,
                     __ATOMIC_SEQ_CST);
    __atomic_store_n(&slot->words[2], record->arg0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&slot->words[3], record->arg1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&slot->stamp, n, __ATOMIC_SEQ_CST);
    __atomic_store_n(&ring->head, n, __ATOMIC_SEQ_CST);
    return true;
}

uint64_t event_ring_head(const struct event_ring *ring)
{
    return __atomic_load_n(&ring->head, __ATOMIC_SEQ_CST);
}

bool event_ring_read(const struct event_ring *ring, uint64_t seq, struct event_record *out)
{
    // Sequence numbers start at 1; a zeroed slot must never read as seq 0.
    if (seq == 0)
        return false;

    const struct event_slot *slot = &ring->slots[(seq - 1) & (EVENT_RING_SLOTS - 1u)];

    if (__atomic_load_n(&slot->stamp, __ATOMIC_SEQ_CST) != seq)
        return false;

    // Copy word by word into private variables, then confirm the stamp.
    uint64_t w0 = __atomic_load_n(&slot->words[0], __ATOMIC_SEQ_CST);
    EVENT_RING_PAUSE(EVENT_PAUSE_READER_FIRST_WORD);
    uint64_t w1 = __atomic_load_n(&slot->words[1], __ATOMIC_SEQ_CST);
    uint64_t w2 = __atomic_load_n(&slot->words[2], __ATOMIC_SEQ_CST);
    uint64_t w3 = __atomic_load_n(&slot->words[3], __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&slot->stamp, __ATOMIC_SEQ_CST) != seq)
        return false;

    out->timestamp = w0;
    out->cpu = (uint32_t)w1;
    out->event_id = (uint32_t)(w1 >> 32);
    out->arg0 = w2;
    out->arg1 = w3;
    return true;
}
