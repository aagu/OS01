/* @os01-test
 * id: test_event_trace
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: event-trace
 * framework: none
 * scenarios: [trace.percpu.host]
 */

#include <assert.h>
#include "../include/test_framework.h"
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <trace/event.h>
#include "../mock/event_trace/runtime.h"

/* The record and slot layout is a protocol: the writer publishes the four
 * slot words one u64 at a time, so the offsets are part of the contract. */
_Static_assert(sizeof(struct event_record) == 32, "event_record must stay 32 bytes");
_Static_assert(offsetof(struct event_record, timestamp) == 0, "timestamp at 0");
_Static_assert(offsetof(struct event_record, cpu) == 8, "cpu at 8");
_Static_assert(offsetof(struct event_record, event_id) == 12, "event_id at 12");
_Static_assert(offsetof(struct event_record, arg0) == 16, "arg0 at 16");
_Static_assert(offsetof(struct event_record, arg1) == 24, "arg1 at 24");
_Static_assert(sizeof(struct event_slot) == 40, "event_slot must stay 40 bytes");
_Static_assert(__atomic_always_lock_free(8, 0), "u64 atomics must be lock-free");
_Static_assert(EVENT_RING_SLOTS == 256u, "256 slots per CPU");
_Static_assert((EVENT_RING_SLOTS & (EVENT_RING_SLOTS - 1u)) == 0, "power-of-two capacity");

/* ── deterministic pause gate ─────────────────────────────────────
 * Production code calls event_ring_test_pause(point) only in host-test
 * builds.  A gate armed for that point parks the arriving thread until the
 * controlling thread releases it; the controller blocks until the arrival.
 * No sleeps: the interleaving is fixed by the handshake. */
struct pause_gate {
    pthread_mutex_t mu;
    pthread_cond_t arrived;
    pthread_cond_t released;
    int has_arrived;
    int do_release;
};

static pthread_mutex_t g_arm_mu = PTHREAD_MUTEX_INITIALIZER;
static struct pause_gate *g_armed_gate;
static int g_armed_point;

static void gate_init(struct pause_gate *g)
{
    pthread_mutex_init(&g->mu, NULL);
    pthread_cond_init(&g->arrived, NULL);
    pthread_cond_init(&g->released, NULL);
    g->has_arrived = 0;
    g->do_release = 0;
}

static void gate_destroy(struct pause_gate *g)
{
    pthread_mutex_destroy(&g->mu);
    pthread_cond_destroy(&g->arrived);
    pthread_cond_destroy(&g->released);
}

static void gate_arm(struct pause_gate *g, int point)
{
    pthread_mutex_lock(&g_arm_mu);
    g_armed_gate = g;
    g_armed_point = point;
    pthread_mutex_unlock(&g_arm_mu);
}

static void gate_disarm(void)
{
    pthread_mutex_lock(&g_arm_mu);
    g_armed_gate = NULL;
    pthread_mutex_unlock(&g_arm_mu);
}

static void gate_wait_arrived(struct pause_gate *g)
{
    pthread_mutex_lock(&g->mu);
    while (!g->has_arrived)
        pthread_cond_wait(&g->arrived, &g->mu);
    pthread_mutex_unlock(&g->mu);
}

static void gate_release(struct pause_gate *g)
{
    pthread_mutex_lock(&g->mu);
    g->do_release = 1;
    pthread_cond_broadcast(&g->released);
    pthread_mutex_unlock(&g->mu);
}

/* One-shot: the first thread to reach the armed point parks here. */
void event_ring_test_pause(int point)
{
    pthread_mutex_lock(&g_arm_mu);
    struct pause_gate *g = (point == g_armed_point) ? g_armed_gate : NULL;
    if (g)
        g_armed_gate = NULL;
    pthread_mutex_unlock(&g_arm_mu);
    if (!g)
        return;

    pthread_mutex_lock(&g->mu);
    g->has_arrived = 1;
    pthread_cond_broadcast(&g->arrived);
    while (!g->do_release)
        pthread_cond_wait(&g->released, &g->mu);
    pthread_mutex_unlock(&g->mu);
}

/* ── helpers ────────────────────────────────────────────────────── */
static struct event_ring g_ring;

static struct event_record make_record(uint64_t seq, uint32_t cpu)
{
    struct event_record rec;
    rec.timestamp = seq;
    rec.cpu = cpu;
    rec.event_id = EVENT_IRQ;
    rec.arg0 = seq;
    rec.arg1 = ~seq;
    return rec;
}

static struct event_record make_sentinel(void)
{
    struct event_record rec;
    rec.timestamp = 0x5A5A5A5A5A5A5A5AULL;
    rec.cpu = 0x5A5A5A5AU;
    rec.event_id = 0xA5A5A5A5U;
    rec.arg0 = 0xA5A5A5A5A5A5A5A5ULL;
    rec.arg1 = 0xC3C3C3C3C3C3C3C3ULL;
    return rec;
}

static bool record_matches(const struct event_record *rec, uint64_t seq, uint32_t cpu)
{
    struct event_record want = make_record(seq, cpu);
    return rec->timestamp == want.timestamp && rec->cpu == want.cpu &&
           rec->event_id == want.event_id && rec->arg0 == want.arg0 &&
           rec->arg1 == want.arg1;
}

/* Every sequence number in [first, last] must read back intact. */
static bool range_intact(struct event_ring *ring, uint64_t first, uint64_t last, uint32_t cpu)
{
    struct event_record out;
    for (uint64_t n = first;; n++) {
        if (!event_ring_read(ring, n, &out) || !record_matches(&out, n, cpu))
            return false;
        if (n == last)
            return true;
    }
}

/* No sequence number in [first, last] may read back. */
static bool range_gone(struct event_ring *ring, uint64_t first, uint64_t last)
{
    struct event_record out;
    for (uint64_t n = first;; n++) {
        if (event_ring_read(ring, n, &out))
            return false;
        if (n == last)
            return true;
    }
}

static void fill(struct event_ring *ring, uint64_t first, uint64_t last, uint32_t cpu)
{
    for (uint64_t n = first;; n++) {
        struct event_record rec = make_record(n, cpu);
        assert(event_ring_push(ring, &rec));
        if (n == last)
            return;
    }
}

static void test_layout(void)
{
    assert(sizeof(struct event_record) == 32);
    assert(sizeof(struct event_slot) == 40);
    /* 10240 bytes of slots, then head on its own cache line; the control
     * area is padded to the ring's 64-byte alignment. */
    assert(EVENT_RING_SLOTS * sizeof(struct event_slot) == 10240);
    assert(offsetof(struct event_ring, head) == 10240);
    assert(sizeof(struct event_ring) == 10240 + 64);
    assert(offsetof(struct event_slot, words) == 8);
}

static void test_empty_and_full(void)
{
    struct event_record out;
    memset(&g_ring, 0, sizeof(g_ring));

    /* 0 records */
    assert(event_ring_head(&g_ring) == 0);
    assert(!event_ring_read(&g_ring, 0, &out));
    assert(!event_ring_read(&g_ring, 1, &out));

    /* 1 record */
    fill(&g_ring, 1, 1, 0);
    assert(event_ring_head(&g_ring) == 1);
    assert(event_ring_read(&g_ring, 1, &out));
    assert(record_matches(&out, 1, 0));
    assert(!event_ring_read(&g_ring, 2, &out));
    assert(!event_ring_read(&g_ring, 0, &out));

    /* 256 records: exactly full, nothing overwritten */
    memset(&g_ring, 0, sizeof(g_ring));
    fill(&g_ring, 1, 256, 0);
    assert(event_ring_head(&g_ring) == 256);
    assert(range_intact(&g_ring, 1, 256, 0));
    assert(!event_ring_read(&g_ring, 257, &out));
    assert(!event_ring_read(&g_ring, 0, &out));

    /* 257 records: seq 1 is gone, 2..257 intact */
    fill(&g_ring, 257, 257, 0);
    assert(event_ring_head(&g_ring) == 257);
    assert(!event_ring_read(&g_ring, 1, &out));
    assert(range_intact(&g_ring, 2, 257, 0));
}

static void test_wrap(void)
{
    struct event_record out;
    memset(&g_ring, 0, sizeof(g_ring));
    fill(&g_ring, 1, 769, 0);

    assert(event_ring_head(&g_ring) == 769);
    assert(!event_ring_read(&g_ring, 513, &out));
    assert(event_ring_read(&g_ring, 514, &out));
    assert(out.timestamp == 514 && out.arg1 == ~UINT64_C(514));
    assert(out.cpu == 0 && out.event_id == EVENT_IRQ && out.arg0 == 514);
    assert(range_gone(&g_ring, 1, 513));
    assert(range_intact(&g_ring, 514, 769, 0));
    assert(!event_ring_read(&g_ring, 770, &out));
}

static void test_saturation(void)
{
    struct event_record out;
    memset(&g_ring, 0, sizeof(g_ring));
    __atomic_store_n(&g_ring.head, UINT64_MAX - 1, __ATOMIC_SEQ_CST);

    struct event_record rec = make_record(UINT64_MAX, 0);
    assert(event_ring_push(&g_ring, &rec));
    assert(!event_ring_push(&g_ring, &rec));
    assert(event_ring_head(&g_ring) == UINT64_MAX);

    /* The last sequence number is readable; the rest of the window was
     * never written in this ring. */
    assert(event_ring_read(&g_ring, UINT64_MAX, &out));
    assert(out.timestamp == UINT64_MAX && out.arg1 == 0);
    for (uint64_t k = 1; k < EVENT_RING_SLOTS; k++)
        assert(!event_ring_read(&g_ring, UINT64_MAX - k, &out));
}

struct writer_arg {
    struct event_ring *ring;
    struct event_record rec;
    bool ok;
};

static void *writer_fn(void *p)
{
    struct writer_arg *a = p;
    a->ok = event_ring_push(a->ring, &a->rec);
    return NULL;
}

struct reader_arg {
    struct event_ring *ring;
    uint64_t seq;
    struct event_record out;
    bool ok;
};

static void *reader_fn(void *p)
{
    struct reader_arg *a = p;
    a->ok = event_ring_read(a->ring, a->seq, &a->out);
    return NULL;
}

static void test_overwrite_interleaving(void)
{
    struct event_record out;
    struct pause_gate gate;
    pthread_t th;

    /* A. The writer has cleared the stamp of seq 1 (slot of the incoming
     *    seq 257) and is parked before the data words. */
    memset(&g_ring, 0, sizeof(g_ring));
    fill(&g_ring, 1, 256, 0);
    gate_init(&gate);
    gate_arm(&gate, EVENT_PAUSE_WRITER_STAMP_CLEARED);

    struct writer_arg wa = { .ring = &g_ring, .rec = make_record(257, 0), .ok = false };
    assert(pthread_create(&th, NULL, writer_fn, &wa) == 0);
    gate_wait_arrived(&gate);

    assert(!event_ring_read(&g_ring, 1, &out));
    assert(event_ring_head(&g_ring) == 256);
    assert(range_intact(&g_ring, 2, 256, 0));

    gate_release(&gate);
    assert(pthread_join(th, NULL) == 0);
    assert(wa.ok);
    assert(event_ring_head(&g_ring) == 257);
    assert(!event_ring_read(&g_ring, 1, &out));
    assert(range_intact(&g_ring, 2, 257, 0));
    gate_destroy(&gate);

    /* B. The reader has copied the first word of seq 1 and is parked.  The
     *    writer completes the overwrite; the reader must reject it and
     *    leave *out untouched. */
    memset(&g_ring, 0, sizeof(g_ring));
    fill(&g_ring, 1, 256, 0);
    gate_init(&gate);
    gate_arm(&gate, EVENT_PAUSE_READER_FIRST_WORD);

    struct reader_arg ra = { .ring = &g_ring, .seq = 1, .out = make_sentinel(), .ok = true };
    assert(pthread_create(&th, NULL, reader_fn, &ra) == 0);
    gate_wait_arrived(&gate);

    assert(event_ring_head(&g_ring) == 256);
    struct event_record rec257 = make_record(257, 0);
    assert(event_ring_push(&g_ring, &rec257));
    assert(event_ring_head(&g_ring) == 257);

    gate_release(&gate);
    assert(pthread_join(th, NULL) == 0);
    assert(!ra.ok);
    struct event_record sentinel = make_sentinel();
    assert(memcmp(&ra.out, &sentinel, sizeof(sentinel)) == 0);
    gate_destroy(&gate);

    /* Nothing is left armed for the later cases. */
    gate_disarm();
}

/* ── four independent rings, concurrent writers and readers ─────── */
#define PAR_RINGS 4u
#define PAR_WRITES 10000u
#define PAR_READERS 2u
#define PAR_SAMPLES 16u
#define PAR_MAX_SPINS (1u << 24)

struct par_ctx {
    struct event_ring rings[PAR_RINGS];
    pthread_barrier_t start;
    int done;
};

static struct par_ctx g_par;

struct par_writer_arg {
    struct par_ctx *ctx;
    uint32_t cpu;
    bool ok;
};

static void *par_writer_fn(void *p)
{
    struct par_writer_arg *a = p;
    a->ok = true;
    pthread_barrier_wait(&a->ctx->start);
    for (uint64_t n = 1; n <= PAR_WRITES; n++) {
        struct event_record rec = make_record(n, a->cpu);
        if (!event_ring_push(&a->ctx->rings[a->cpu], &rec)) {
            a->ok = false;
            break;
        }
        if ((n & 1023u) == 0)
            sched_yield();
    }
    return NULL;
}

struct par_reader_arg {
    struct par_ctx *ctx;
    uint64_t seed;
    uint64_t accepted;
    uint64_t rejected;
    bool bad;
    bool exhausted;
};

static void *par_reader_fn(void *p)
{
    struct par_reader_arg *a = p;
    uint64_t seed = a->seed;
    a->accepted = 0;
    a->rejected = 0;
    a->bad = false;
    a->exhausted = false;
    pthread_barrier_wait(&a->ctx->start);

    for (uint64_t spins = 0;; spins++) {
        if (__atomic_load_n(&a->ctx->done, __ATOMIC_ACQUIRE))
            break;
        if (spins >= PAR_MAX_SPINS) {
            a->exhausted = true;
            break;
        }
        for (uint32_t r = 0; r < PAR_RINGS; r++) {
            uint64_t h = event_ring_head(&a->ctx->rings[r]);
            if (h == 0)
                continue;
            for (uint32_t k = 0; k < PAR_SAMPLES; k++) {
                seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
                uint64_t n = 1 + (seed >> 33) % h;
                struct event_record out;
                if (event_ring_read(&a->ctx->rings[r], n, &out)) {
                    if (!record_matches(&out, n, r))
                        a->bad = true;
                    a->accepted++;
                } else {
                    a->rejected++;
                }
            }
        }
    }
    a->seed = seed;
    return NULL;
}

static void test_parallel(void)
{
    memset(&g_par, 0, sizeof(g_par));
    assert(pthread_barrier_init(&g_par.start, NULL, PAR_RINGS + PAR_READERS) == 0);
    __atomic_store_n(&g_par.done, 0, __ATOMIC_SEQ_CST);

    struct par_writer_arg wargs[PAR_RINGS];
    struct par_reader_arg rargs[PAR_READERS];
    pthread_t writers[PAR_RINGS], readers[PAR_READERS];
    for (uint32_t r = 0; r < PAR_RINGS; r++) {
        wargs[r] = (struct par_writer_arg){ .ctx = &g_par, .cpu = r, .ok = false };
        assert(pthread_create(&writers[r], NULL, par_writer_fn, &wargs[r]) == 0);
    }
    for (uint32_t r = 0; r < PAR_READERS; r++) {
        rargs[r] = (struct par_reader_arg){ .ctx = &g_par, .seed = 0x9E3779B97F4A7C15ULL * (r + 1) };
        assert(pthread_create(&readers[r], NULL, par_reader_fn, &rargs[r]) == 0);
    }

    for (uint32_t r = 0; r < PAR_RINGS; r++)
        assert(pthread_join(writers[r], NULL) == 0);
    __atomic_store_n(&g_par.done, 1, __ATOMIC_SEQ_CST);
    for (uint32_t r = 0; r < PAR_READERS; r++)
        assert(pthread_join(readers[r], NULL) == 0);

    for (uint32_t r = 0; r < PAR_RINGS; r++)
        assert(wargs[r].ok);

    uint64_t accepted = 0;
    for (uint32_t r = 0; r < PAR_READERS; r++) {
        assert(!rargs[r].bad);
        assert(!rargs[r].exhausted);
        accepted += rargs[r].accepted;
    }
    /* The readers must have actually raced the writers. */
    assert(accepted > 0);

    /* Each ring holds exactly its last 256 records, intact. */
    for (uint32_t r = 0; r < PAR_RINGS; r++) {
        assert(event_ring_head(&g_par.rings[r]) == PAR_WRITES);
        assert(range_intact(&g_par.rings[r], PAR_WRITES - (EVENT_RING_SLOTS - 1), PAR_WRITES, r));
        struct event_record out;
        assert(!event_ring_read(&g_par.rings[r], PAR_WRITES - EVENT_RING_SLOTS, &out));
    }
    pthread_barrier_destroy(&g_par.start);
}

/* ── emit context doubles ────────────────────────────────────────
 * kernel/trace/event.c is compiled for the host with OS01_CONC_TEST, so
 * arch/irq.h routes the IRQ primitives to the det_sched_irq_* names below.
 * The current CPU comes from mock/event_trace/runtime.c (a thread-local
 * pointer answering arch_this_cpu_ptr on the production percpu layout).
 * Every double counts its calls. */
#define TEST_CPUS EVT_MAX_CPUS

static int g_irq_enabled = 1;
static int g_irq_saves;
static int g_irq_restores;
static int g_migrate_on_save;

static uint64_t g_now_ns;
static int g_clock_calls;

static int g_alloc_calls;
static int g_live_allocs;
static int g_fail_alloc;

bool det_sched_irqs_disabled(void) { return !g_irq_enabled; }
void det_sched_irq_enable(void) { g_irq_enabled = 1; }
void det_sched_irq_disable(void) { g_irq_enabled = 0; }

/* Saving the IRQ state is the point after which the kernel cannot migrate
 * the task any more; the migration double moves it right before that. */
uint64_t det_sched_irq_save(void)
{
    uint64_t flags = (uint64_t)g_irq_enabled;
    g_irq_saves++;
    g_irq_enabled = 0;
    if (g_migrate_on_save) {
        g_migrate_on_save = 0;
        evt_cpu_select(1);
    }
    return flags;
}

void det_sched_irq_restore(uint64_t flags)
{
    g_irq_restores++;
    g_irq_enabled = (int)(flags & 1u);
}

uint64_t clocksource_read_ns(void)
{
    g_clock_calls++;
    return g_now_ns++;
}

void *kmalloc(size_t size)
{
    g_alloc_calls++;
    if (g_fail_alloc)
        return NULL;
    void *p = malloc(size ? size : 1);
    if (p)
        g_live_allocs++;
    return p;
}

size_t kfree(void *address)
{
    if (address) {
        g_live_allocs--;
        free(address);
    }
    return 0;
}
static void ctx_reset(void)
{
    evt_cpu_reset();
    evt_set_num_cpus(TEST_CPUS);
    g_irq_enabled = 1;
    g_irq_saves = 0;
    g_irq_restores = 0;
    g_migrate_on_save = 0;
    g_now_ns = 5000;
    g_clock_calls = 0;
    g_alloc_calls = 0;
    g_live_allocs = 0;
    g_fail_alloc = 0;
}

static uint64_t total_heads(const struct event_ring *rings, uint32_t count)
{
    uint64_t total = 0;
    for (uint32_t i = 0; i < count; i++)
        total += event_ring_head(&rings[i]);
    return total;
}

static void trace_teardown(void)
{
    event_trace_reset_for_test();
    assert(g_live_allocs == 0);
}

static void test_emit_context(void)
{
    const struct event_ring *rings = NULL;
    uint32_t count = 0;
    struct event_record out;

    /* Before publication nothing is touched at all. */
    event_trace_reset_for_test();
    ctx_reset();
    event_trace_emit(EVENT_IRQ, 1, 1);
    event_trace_emit(0, 1, 1);
    assert(evt_this_cpu_calls() == 0);
    assert(g_irq_saves == 0 && g_irq_restores == 0);
    assert(g_clock_calls == 0);
    assert(event_trace_table(&rings, &count) == -EAGAIN);

    assert(event_trace_init() == 0);
    assert(event_trace_table(&rings, &count) == 0);
    assert(rings != NULL && count == TEST_CPUS);
    assert(total_heads(rings, count) == 0);

    /* IRQs enabled on entry: record lands on the running CPU only, the
     * IRQ state comes back enabled. */
    evt_cpu_select(0);
    g_irq_enabled = 1;
    g_now_ns = 4242;
    event_trace_emit(EVENT_SCHED_SWITCH, 11, 22);
    assert(event_ring_head(&rings[0]) == 1);
    assert(total_heads(rings, count) == 1);
    assert(event_ring_read(&rings[0], 1, &out));
    assert(out.timestamp == 4242 && out.cpu == 0 && out.event_id == EVENT_SCHED_SWITCH);
    assert(out.arg0 == 11 && out.arg1 == 22);
    assert(g_irq_saves == 1 && g_irq_restores == 1);
    assert(g_irq_enabled == 1);
    assert(g_clock_calls == 1);

    /* IRQs already disabled on entry: stay disabled on exit. */
    g_irq_enabled = 0;
    event_trace_emit(EVENT_IRQ, 0x20, 1);
    assert(event_ring_head(&rings[0]) == 2);
    assert(g_irq_saves == 2 && g_irq_restores == 2);
    assert(g_irq_enabled == 0);
    g_irq_enabled = 1;

    /* Migrated between the state check and the IRQ save: only the CPU the
     * task runs on with IRQs disabled gets the record. */
    evt_cpu_select(0);
    g_migrate_on_save = 1;
    event_trace_emit(EVENT_TLB_IPI, 7, 0);
    assert(event_ring_head(&rings[0]) == 2);
    assert(event_ring_head(&rings[1]) == 1);
    assert(total_heads(rings, count) == 3);
    assert(event_ring_read(&rings[1], 1, &out) && out.cpu == 1 && out.event_id == EVENT_TLB_IPI);
    assert(g_irq_enabled == 1);

    /* Invalid IDs: no CPU lookup, no IRQ touch, no clock, no write. */
    uint64_t before = total_heads(rings, count);
    uint32_t cpus = evt_this_cpu_calls();
    int saves = g_irq_saves, clocks = g_clock_calls;
    evt_cpu_select(0);
    event_trace_emit(0, 1, 1);
    event_trace_emit(EVENT_ID_MAX + 1, 1, 1);
    event_trace_emit(0xFFFFFFFFu, 1, 1);
    assert(total_heads(rings, count) == before);
    assert(evt_this_cpu_calls() == cpus && g_irq_saves == saves && g_clock_calls == clocks);
    assert(g_irq_enabled == 1);

    /* No per-CPU pointer. */
    evt_cpu_select(-1);
    saves = g_irq_saves;
    event_trace_emit(EVENT_IRQ, 1, 1);
    assert(total_heads(rings, count) == before);
    assert(evt_this_cpu_calls() == cpus + 1);
    assert(g_irq_saves == saves + 1 && g_irq_restores == saves + 1);
    assert(g_clock_calls == clocks);

    /* CPU offline. */
    evt_cpu_select(2);
    evt_cpu_set(2, 2, 0);
    saves = g_irq_saves;
    event_trace_emit(EVENT_IRQ, 1, 1);
    assert(total_heads(rings, count) == before);
    assert(g_irq_saves == saves + 1 && g_irq_restores == saves + 1);
    assert(g_clock_calls == clocks);
    evt_cpu_set(2, 2, 1);

    /* CPU id outside the table: at the boundary and far beyond. */
    evt_cpu_select(3);
    evt_cpu_set(3, count, 1);
    saves = g_irq_saves;
    event_trace_emit(EVENT_IRQ, 1, 1);
    assert(total_heads(rings, count) == before);
    assert(g_irq_saves == saves + 1 && g_irq_restores == saves + 1);
    evt_cpu_set(3, 0xFFFFFFFFu, 1);
    saves = g_irq_saves;
    event_trace_emit(EVENT_IRQ, 1, 1);
    assert(total_heads(rings, count) == before);
    assert(g_irq_saves == saves + 1 && g_irq_restores == saves + 1);
    assert(g_clock_calls == clocks);
}

static void test_init_failure(void)
{
    const struct event_ring *rings = NULL;
    uint32_t count = 0;

    /* Allocation failure: distinguishable from "not initialized". */
    event_trace_reset_for_test();
    ctx_reset();
    g_fail_alloc = 1;
    assert(event_trace_init() == -ENOMEM);
    assert(g_alloc_calls == 1 && g_live_allocs == 0);
    assert(event_trace_table(&rings, &count) == -ENOMEM);
    assert(rings == NULL);
    event_trace_emit(EVENT_IRQ, 1, 1);
    assert(evt_this_cpu_calls() == 0);

    /* The product of the CPU count and the ring size must fit the 1 MiB
     * kmalloc limit; an oversized table is rejected before any allocation. */
    const uint32_t max_cpus = (uint32_t)(1048576u / sizeof(struct event_ring));
    assert(max_cpus >= 1);
    g_fail_alloc = 0;
    evt_set_num_cpus(max_cpus + 1u);
    assert(event_trace_init() == -ENOMEM);
    assert(g_alloc_calls == 1);
    evt_set_num_cpus(0xFFFFFFFFu);
    assert(event_trace_init() == -ENOMEM);
    assert(g_alloc_calls == 1);
    assert(event_trace_table(&rings, &count) == -ENOMEM);
    evt_set_num_cpus(0u);
    assert(event_trace_init() == -ENOMEM);
    assert(g_alloc_calls == 1);

    /* A later attempt can still succeed and publishes the whole table. */
    evt_set_num_cpus(max_cpus);
    assert(event_trace_init() == 0);
    assert(g_alloc_calls == 2 && g_live_allocs == 1);
    assert(event_trace_table(&rings, &count) == 0 && count == max_cpus);
    assert(total_heads(rings, count) == 0);
    evt_cpu_select(0);
    event_trace_emit(EVENT_IRQ, 1, 1);
    assert(event_ring_head(&rings[0]) == 1);

    /* Initialization is idempotent: no second table. */
    assert(event_trace_init() == 0);
    assert(g_alloc_calls == 2 && g_live_allocs == 1);

    evt_set_num_cpus(TEST_CPUS);
}

HOST_CASE(event_trace, test_layout, NULL, test_layout, NULL);
HOST_CASE(event_trace, test_empty_and_full, NULL, test_empty_and_full, NULL);
HOST_CASE(event_trace, test_wrap, NULL, test_wrap, NULL);
HOST_CASE(event_trace, test_saturation, NULL, test_saturation, NULL);
HOST_CASE(event_trace, test_overwrite_interleaving, NULL, test_overwrite_interleaving, NULL);
HOST_CASE(event_trace, test_parallel, NULL, test_parallel, NULL);
HOST_CASE(event_trace, test_emit_context, NULL, test_emit_context, trace_teardown);
HOST_CASE(event_trace, test_init_failure, NULL, test_init_failure, trace_teardown);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
