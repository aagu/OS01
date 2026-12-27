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

#ifdef CONFIG_KERNEL_EVENT_TRACE

#include <arch/irq.h>
#include <memory/slab.h>
#include <percpu/percpu.h>
#include <string.h>
#include <time/clocksource.h>

// kmalloc() refuses anything larger (kernel/memory/slab.c).
#define EVENT_TRACE_KMALLOC_MAX 1048576u

// The table pointer is the only publication word: stored with release
// once the whole table is zeroed, loaded with acquire on every access.
// g_event_ring_count is written before that release and read after the
// acquire, so it never needs an atomic of its own.
static struct event_ring *g_event_rings;
static uint32_t g_event_ring_count;
static int g_event_trace_failed;

// Reachable from early IRQ entry: before publication the only work is an
// acquire load and a compare, with no stack-canary dependency.
__attribute__((no_stack_protector))
int event_trace_init(void)
{
    struct event_ring *rings = __atomic_load_n(&g_event_rings, __ATOMIC_ACQUIRE);
    if (rings)
        return 0;

    uint32_t n = num_cpus;
    if (n == 0 || (size_t)n > SIZE_MAX / sizeof(struct event_ring) ||
        (uint64_t)n * sizeof(struct event_ring) > EVENT_TRACE_KMALLOC_MAX)
        goto fail;

    rings = kmalloc((size_t)n * sizeof(struct event_ring));
    if (!rings)
        goto fail;
    memset(rings, 0, (size_t)n * sizeof(struct event_ring));

    g_event_ring_count = n;
    __atomic_store_n(&g_event_trace_failed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_event_rings, rings, __ATOMIC_RELEASE);
    return 0;

fail:
    __atomic_store_n(&g_event_trace_failed, 1, __ATOMIC_RELEASE);
    return -ENOMEM;
}

__attribute__((no_stack_protector))
void event_trace_emit(uint32_t id, uint64_t arg0, uint64_t arg1)
{
    struct event_ring *rings = __atomic_load_n(&g_event_rings, __ATOMIC_ACQUIRE);
    // Before publication (and for unknown ids) no per-CPU state is read.
    if (!rings || id == 0 || id > EVENT_ID_MAX)
        return;

    // The CPU is picked with local IRQs disabled: no migration can move
    // the writer between here and the restore, so the ring stays
    // single-writer.
    arch_irq_state_t flags = arch_local_irq_save();

    percpu_t *cpu = this_cpu();
    if (cpu) {
        uint32_t cpuid = __atomic_load_n(&cpu->cpu_id, __ATOMIC_ACQUIRE);
        uint32_t online = __atomic_load_n(&cpu->online, __ATOMIC_ACQUIRE);
        if (online && cpuid < g_event_ring_count) {
            struct event_record rec = {
                .timestamp = clocksource_read_ns(),
                .cpu = cpuid,
                .event_id = id,
                .arg0 = arg0,
                .arg1 = arg1,
            };
            event_ring_push(&rings[cpuid], &rec);
        }
    }

    arch_local_irq_restore(flags);
}

int event_trace_table(const struct event_ring **rings, uint32_t *count)
{
    if (!rings || !count)
        return -EINVAL;

    struct event_ring *table = __atomic_load_n(&g_event_rings, __ATOMIC_ACQUIRE);
    if (!table) {
        return __atomic_load_n(&g_event_trace_failed, __ATOMIC_ACQUIRE) ? -ENOMEM : -EAGAIN;
    }
    *rings = table;
    *count = g_event_ring_count;
    return 0;
}

#ifdef OS01_HOST_TEST
void event_trace_reset_for_test(void)
{
    struct event_ring *rings = __atomic_load_n(&g_event_rings, __ATOMIC_ACQUIRE);
    if (rings) {
        __atomic_store_n(&g_event_rings, NULL, __ATOMIC_SEQ_CST);
        (void)kfree(rings);
    }
    g_event_ring_count = 0;
    __atomic_store_n(&g_event_trace_failed, 0, __ATOMIC_SEQ_CST);
}
#endif

#ifdef CONFIG_EVENT_TRACE_TESTD

#include <arch/cpu.h>
#include <driver/testchan.h>
#include <memory/tlb.h>
#include <stdio.h>

// Everything reported here comes from the real paths: the shootdown's
// IPI completes in the ordinary handler on CPU 1, which traces it; this
// function never writes into a ring itself.
void event_trace_testd_probe(void)
{
    if (num_cpus < 2)
        return;

    uint32_t gen = 0;
    bool ok = false;
    uint64_t freq = arch_cycle_freq();
    if (freq != 0) {
        // Bounded: at most one second of cycles for CPU 1 to come online
        // with its IPI channel up.
        uint64_t start = arch_cycle_counter();
        for (;;) {
            if (__atomic_load_n(&percpu_data[1].online, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&percpu_data[1].ipi_ready, __ATOMIC_ACQUIRE)) {
                uint32_t old = __atomic_load_n(&percpu_data[1].tlb_ack_gen, __ATOMIC_ACQUIRE);
                tlb_shootdown();
                gen = __atomic_load_n(&percpu_data[1].tlb_ack_gen, __ATOMIC_ACQUIRE);
                ok = gen == (uint32_t)(old + 1u);
                break;
            }
            if (arch_cycle_counter() - start >= freq)
                break;              // not ready in time: report the failure
        }
    }

    char kv[64];
    snprintf(kv, sizeof(kv), "\"cpu\":1,\"gen\":%u,\"ok\":%s", gen, ok ? "true" : "false");
    (void)testchan_emit_event("event_trace_tlb", kv);
}

#endif /* CONFIG_EVENT_TRACE_TESTD */

#endif /* CONFIG_KERNEL_EVENT_TRACE */
