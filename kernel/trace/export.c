#include <trace/export.h>

#ifdef CONFIG_KERNEL_EVENT_TRACE

#include <errno.h>
#include <memory/slab.h>
#include <stdio.h>
#include <string.h>
#include <trace/event.h>

// One text block per CPU, in CPU order, chained for reading.  Each block
// reserves a gap for its CPU's metadata line, fills the events after the
// gap, then writes the metadata (whose counts are only known then) into
// the gap; reads skip whatever the line did not use of the gap.
//
//   block 0            text: {"traceEvents":[\n <gap> <events...>
//   block n > 0        text: <gap> <events...>
//   last block         ... <events...> \n]}
//
// Every element after the first is introduced by ",\n", so the last
// element never carries a trailing comma.
#define EVENT_SNAPSHOT_BLOCK_BYTES (128u * 1024u)
#define EVENT_SNAPSHOT_META_RESERVE 512u
#define EVENT_SNAPSHOT_EVENT_MAX 384u
#define EVENT_SNAPSHOT_SEPARATORS 256u
#define EVENT_SNAPSHOT_DOC_HEAD "{\"traceEvents\":[\n"
#define EVENT_SNAPSHOT_DOC_TAIL "\n]}"

_Static_assert(EVENT_SNAPSHOT_META_RESERVE + EVENT_RING_SLOTS * EVENT_SNAPSHOT_EVENT_MAX +
                   EVENT_SNAPSHOT_SEPARATORS <= EVENT_SNAPSHOT_BLOCK_BYTES,
               "one CPU's records must fit one block");

struct event_trace_block {
    struct event_trace_block *next;
    uint32_t prefix_len;   // document head before the metadata gap
    uint32_t meta_len;     // metadata bytes actually written into the gap
    uint32_t used;         // bytes written in total, the gap included
    char text[EVENT_SNAPSHOT_BLOCK_BYTES];
};

struct event_snapshot {
    struct event_trace_block *head;
    struct event_trace_block *tail;
    uint64_t length;       // bytes a reader sees: the unused gap is excluded
};

static const char *const g_event_names[EVENT_ID_MAX + 1] = {
    NULL, "sched_switch", "irq", "tlb_ipi", "futex_wait", "futex_wake", "wm_frame",
};

static void blocks_free(struct event_trace_block *head)
{
    while (head) {
        struct event_trace_block *next = head->next;
        (void)kfree(head);
        head = next;
    }
}

static uint64_t block_visible(const struct event_trace_block *block)
{
    return (uint64_t)block->used - (EVENT_SNAPSHOT_META_RESERVE - block->meta_len);
}

// Commit a formatted line to the block.  n is snprintf's result (the
// length it wanted); cap is the space it was given.  -EOVERFLOW when the
// line did not fit or the formatter failed.
static int block_commit(struct event_trace_block *block, int n, size_t cap)
{
    if (n < 0 || (size_t)n >= cap)
        return -EOVERFLOW;
    block->used += (uint32_t)n;
    return 0;
}

static struct event_trace_block *block_new(bool first)
{
    struct event_trace_block *block = kmalloc(sizeof(*block));
    if (!block)
        return NULL;
    block->next = NULL;
    block->prefix_len = 0;
    block->meta_len = 0;
    block->used = 0;
    if (first) {
        size_t head_len = strlen(EVENT_SNAPSHOT_DOC_HEAD);
        memcpy(block->text, EVENT_SNAPSHOT_DOC_HEAD, head_len);
        block->used = block->prefix_len = (uint32_t)head_len;
    }
    block->used += EVENT_SNAPSHOT_META_RESERVE;
    return block;
}

static int append_event(struct event_trace_block *block, uint64_t seq, const struct event_record *rec)
{
    uint64_t us = rec->timestamp / 1000u;
    unsigned sub_us = (unsigned)(rec->timestamp % 1000u);
    size_t cap = EVENT_SNAPSHOT_BLOCK_BYTES - block->used;

    /* Bounded by EVENT_SNAPSHOT_EVENT_MAX: six 20-digit values, a 3-digit
     * CPU id and the longest name leave ample room below 384 bytes. */
    int n = snprintf(block->text + block->used, cap,
                     ",\n{\"name\":\"%s\",\"cat\":\"os01\",\"ph\":\"i\",\"s\":\"t\","
                     "\"pid\":1,\"tid\":%u,\"ts\":%llu.%03u,"
                     "\"args\":{\"timestamp\":\"%llu\",\"cpu\":%u,\"event_id\":%u,"
                     "\"seq\":\"%llu\",\"arg0\":\"%llu\",\"arg1\":\"%llu\"}}",
                     g_event_names[rec->event_id], rec->cpu + 1u,
                     (unsigned long long)us, sub_us,
                     (unsigned long long)rec->timestamp, rec->cpu, rec->event_id,
                     (unsigned long long)seq,
                     (unsigned long long)rec->arg0, (unsigned long long)rec->arg1);
    return block_commit(block, n, cap);
}

// Copy one CPU's ring window into its block and fill in the metadata.
static int append_cpu(struct event_trace_block *block, uint32_t cpu,
                      const struct event_ring *ring, bool first_block)
{
    uint64_t head = event_ring_head(ring);
    uint64_t count = head < EVENT_RING_SLOTS ? head : EVENT_RING_SLOTS;
    uint64_t first = head - count + 1;
    uint64_t accepted = 0;

    /* Iterate by count: head may be UINT64_MAX. */
    for (uint64_t k = 0; k < count; k++) {
        uint64_t seq = first + k;
        struct event_record rec;
        /* A record is accepted only when both stamps matched and it is
         * this CPU's; anything else counts as missed. */
        if (!event_ring_read(ring, seq, &rec) ||
            rec.event_id == 0 || rec.event_id > EVENT_ID_MAX || rec.cpu != cpu)
            continue;
        int rc = append_event(block, seq, &rec);
        if (rc)
            return rc;
        accepted++;
    }

    uint64_t overwritten = head > EVENT_RING_SLOTS ? head - EVENT_RING_SLOTS : 0;
    uint64_t missed = count - accepted;
    bool saturated = head == UINT64_MAX;

    /* Into the gap reserved at block_new(). */
    size_t cap = EVENT_SNAPSHOT_META_RESERVE;
    int n = snprintf(block->text + block->prefix_len, cap,
                     "%s{\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":1,\"tid\":%u,"
                     "\"args\":{\"name\":\"CPU %u\",\"version\":1,\"head\":\"%llu\","
                     "\"overwritten\":\"%llu\",\"missed\":\"%llu\",\"saturated\":%s}}",
                     first_block ? "" : ",\n", cpu + 1u, cpu,
                     (unsigned long long)head, (unsigned long long)overwritten,
                     (unsigned long long)missed, saturated ? "true" : "false");
    if (n < 0 || (size_t)n >= cap)
        return -EOVERFLOW;
    block->meta_len = (uint32_t)n;
    return 0;
}

int event_snapshot_create(struct event_snapshot **out)
{
    if (!out)
        return -EINVAL;
    *out = NULL;

    const struct event_ring *rings = NULL;
    uint32_t count = 0;
    int rc = event_trace_table(&rings, &count);
    if (rc)
        return rc;

    struct event_snapshot *snap = kmalloc(sizeof(*snap));
    if (!snap)
        return -ENOMEM;
    snap->head = NULL;
    snap->tail = NULL;
    snap->length = 0;

    for (uint32_t cpu = 0; cpu < count; cpu++) {
        bool first = cpu == 0;
        struct event_trace_block *block = block_new(first);
        if (!block) {
            rc = -ENOMEM;
            goto fail;
        }
        if (snap->tail)
            snap->tail->next = block;
        else
            snap->head = block;
        snap->tail = block;

        rc = append_cpu(block, cpu, &rings[cpu], first);
        if (rc)
            goto fail;
        snap->length += block_visible(block);
    }

    if (snap->tail) {
        size_t tail_len = strlen(EVENT_SNAPSHOT_DOC_TAIL);
        if (EVENT_SNAPSHOT_BLOCK_BYTES - snap->tail->used <= tail_len) {
            rc = -EOVERFLOW;
            goto fail;
        }
        memcpy(snap->tail->text + snap->tail->used, EVENT_SNAPSHOT_DOC_TAIL, tail_len);
        snap->tail->used += (uint32_t)tail_len;
        snap->length += tail_len;
    }

    if (snap->length > (uint64_t)INT64_MAX) {
        rc = -EOVERFLOW;
        goto fail;
    }
    *out = snap;
    return 0;

fail:
    blocks_free(snap->head);
    (void)kfree(snap);
    return rc;
}

// Bytes [pos, end) of the visible text, where the gap maps onto the
// metadata line it holds.  Returns the number copied.
static uint64_t block_copy(const struct event_trace_block *block, uint64_t pos, uint64_t end,
                           char *dst)
{
    uint64_t meta_start = block->prefix_len;
    uint64_t meta_end = meta_start + block->meta_len;
    uint64_t events_start = meta_end;             // visible coordinate of the events
    uint64_t copied = 0;

    if (pos < meta_end) {
        uint64_t n = (end < meta_end ? end : meta_end) - pos;
        memcpy(dst, block->text + pos, (size_t)n);
        copied += n;
        pos += n;
    }
    if (pos < end && pos >= events_start) {
        uint64_t n = end - pos;
        /* Visible events_start maps to the end of the reserved gap. */
        memcpy(dst + copied,
               block->text + block->prefix_len + EVENT_SNAPSHOT_META_RESERVE +
                   (pos - events_start),
               (size_t)n);
        copied += n;
    }
    return copied;
}

int64_t event_snapshot_read(const struct event_snapshot *snap, uint64_t offset, uint64_t size, void *buf)
{
    if (!snap || !buf || size == 0 || offset >= snap->length)
        return 0;
    if (size > snap->length - offset)
        size = snap->length - offset;

    char *dst = buf;
    uint64_t done = 0;
    for (const struct event_trace_block *block = snap->head; block && done < size;
         block = block->next) {
        uint64_t visible = block_visible(block);
        if (offset >= visible) {
            offset -= visible;
            continue;
        }
        uint64_t end = visible < offset + (size - done) ? visible : offset + (size - done);
        done += block_copy(block, offset, end, dst + done);
        offset = 0;
    }
    return (int64_t)done;
}

void event_snapshot_destroy(struct event_snapshot *snap)
{
    if (!snap)
        return;
    blocks_free(snap->head);
    (void)kfree(snap);
}

#endif /* CONFIG_KERNEL_EVENT_TRACE */
