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
#include <fcntl.h>
#include <stdio.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <trace/event.h>
#include <trace/export.h>
#include <fs/procfs.h>
#include "../mock/event_trace/runtime.h"
#include "../mock/event_trace/procfs_runtime.h"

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
static int g_free_calls;
static int g_live_allocs;
static int g_fail_alloc;
static int g_kmalloc_fail_at;     /* 1-based call ordinal that fails, 0 = none */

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
    if (g_fail_alloc || g_alloc_calls == g_kmalloc_fail_at)
        return NULL;
    void *p = malloc(size ? size : 1);
    if (p)
        g_live_allocs++;
    return p;
}

size_t kfree(void *address)
{
    if (address) {
        g_free_calls++;
        g_live_allocs--;
        free(address);
    }
    return 0;
}

/* kernel/trace/export.c formats through snprintf (libc).  The link wraps
 * it so a case can make the Nth call report "did not fit", standing in
 * for a record or metadata line that overflows its reserved space. */
int __real_snprintf(char *buf, size_t size, const char *fmt, ...);
static int g_snprintf_fail_at = -1;
static int g_snprintf_calls;

int __wrap_snprintf(char *buf, size_t size, const char *fmt, ...)
{
    g_snprintf_calls++;
    if (g_snprintf_calls == g_snprintf_fail_at) {
        g_snprintf_fail_at = -1;
        return (int)size + 7;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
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
    g_free_calls = 0;
    g_live_allocs = 0;
    g_fail_alloc = 0;
    g_kmalloc_fail_at = 0;
    g_snprintf_calls = 0;
    g_snprintf_fail_at = -1;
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


/* ── snapshots ─────────────────────────────────────────────────── */
static const struct event_ring *g_table;
static uint32_t g_table_count;

/* Publish a fresh table of n CPUs; every ring is zeroed. */
static void table_publish(uint32_t n)
{
    event_trace_reset_for_test();
    ctx_reset();
    evt_set_num_cpus(n);
    assert(event_trace_init() == 0);
    assert(event_trace_table(&g_table, &g_table_count) == 0);
    assert(g_table_count == n);
}

static struct event_ring *ring_of(uint32_t cpu)
{
    return (struct event_ring *)&g_table[cpu];
}

/* Read a whole snapshot into a NUL-terminated heap buffer. */
static char *snapshot_text(const struct event_snapshot *snap, uint64_t *len_out)
{
    uint64_t cap = 8192, len = 0;
    char *buf = malloc(cap);
    assert(buf != NULL);
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap *= 2;
            buf = realloc(buf, cap);
            assert(buf != NULL);
        }
        int64_t n = event_snapshot_read(snap, len, 4096, buf + len);
        assert(n >= 0);
        if (n == 0)
            break;
        len += (uint64_t)n;
    }
    buf[len] = '\0';
    *len_out = len;
    return buf;
}

static size_t count_str(const char *hay, const char *needle)
{
    size_t n = 0;
    for (const char *p = strstr(hay, needle); p; p = strstr(p + 1, needle))
        n++;
    return n;
}

static bool text_has(const char *hay, const char *needle)
{
    return strstr(hay, needle) != NULL;
}

/* Document shape: one traceEvents array, per-CPU metadata then events. */
static void check_shape(const char *text, uint64_t len, uint32_t cpus, size_t events)
{
    assert(strncmp(text, "{\"traceEvents\":[\n", 17) == 0);
    assert(len >= 4 && strcmp(text + len - 3, "\n]}") == 0);
    assert(count_str(text, "\"name\":\"thread_name\"") == cpus);
    assert(count_str(text, "\"ph\":\"i\"") == events);
    assert(count_str(text, "\"traceEvents\"") == 1);
    /* No trailing comma before the array end. */
    assert(strstr(text, ",\n]}") == NULL);
    /* Metadata of every CPU precedes the events of that CPU. */
    const char *pos = text;
    for (uint32_t cpu = 0; cpu < cpus; cpu++) {
        char name[32];
        snprintf(name, sizeof(name), "\"name\":\"CPU %u\"", cpu);
        const char *meta = strstr(pos, name);
        assert(meta != NULL);
        pos = meta;
    }
}

static void test_snapshot_boundaries(void)
{
    /* CPU 0 empty, CPU 1 full: the document spans two blocks. */
    table_publish(2);
    fill(ring_of(1), 1, 256, 1);

    struct event_snapshot *snap = NULL;
    assert(event_snapshot_create(&snap) == 0 && snap != NULL);

    uint64_t len = 0;
    char *whole = snapshot_text(snap, &len);
    check_shape(whole, len, 2, 256);
    assert(text_has(whole, "\"name\":\"CPU 0\",\"version\":1,\"head\":\"0\",\"overwritten\":\"0\",\"missed\":\"0\",\"saturated\":false"));
    assert(text_has(whole, "\"name\":\"CPU 1\",\"version\":1,\"head\":\"256\",\"overwritten\":\"0\",\"missed\":\"0\",\"saturated\":false"));
    assert(text_has(whole, "\"timestamp\":\"256\",\"cpu\":1,\"event_id\":2,\"seq\":\"256\",\"arg0\":\"256\","));
    assert(text_has(whole, "\"ts\":0.256,"));

    /* The first block ends early (empty CPU): reads from offset 0 cross
     * into the second block.  Every window equals the same window of the
     * whole text, one byte and 8192 bytes at a time. */
    char *win = malloc(8192);
    assert(win != NULL);
    const uint64_t offsets[] = { 0, 1, 17, 100, 300, 1023, 4095, 4096, 8191, 8192,
                                 len / 2, len - 8192, len - 1, len, len + 1, UINT64_MAX };
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        uint64_t off = offsets[i];
        uint64_t want = (off >= len) ? 0 : (len - off < 8192 ? len - off : 8192);
        memset(win, 0xEE, 8192);
        int64_t n = event_snapshot_read(snap, off, 8192, win);
        assert(n >= 0 && (uint64_t)n == want);
        if (want)
            assert(memcmp(win, whole + off, (size_t)want) == 0);
        n = event_snapshot_read(snap, off, 1, win);
        assert(n >= 0 && (uint64_t)n == (want ? 1 : 0));
        if (want)
            assert(win[0] == whole[off]);
        assert(event_snapshot_read(snap, off, 0, win) == 0);
    }
    /* Byte-by-byte over the block boundary region and the tail. */
    for (uint64_t off = 0; off < 600; off++) {
        int64_t n = event_snapshot_read(snap, off, 1, win);
        assert(n == 1 && win[0] == whole[off]);
    }
    for (uint64_t off = len - 600; off < len; off++) {
        int64_t n = event_snapshot_read(snap, off, 1, win);
        assert(n == 1 && win[0] == whole[off]);
    }
    assert(event_snapshot_read(snap, 0, 8192, NULL) == 0);
    free(win);
    free(whole);
    event_snapshot_destroy(snap);
    assert(g_live_allocs == 1);   /* only the ring table remains */
}

struct create_arg {
    struct event_snapshot *snap;
    int rc;
};

static void *create_fn(void *p)
{
    struct create_arg *a = p;
    a->snap = NULL;
    a->rc = event_snapshot_create(&a->snap);
    return NULL;
}

static void test_snapshot_failures(void)
{
    struct event_snapshot *snap = (struct event_snapshot *)0x1;

    /* Nothing published yet. */
    event_trace_reset_for_test();
    ctx_reset();
    assert(event_snapshot_create(&snap) == -EAGAIN && snap == NULL);
    /* A failed table allocation reads as -ENOMEM, not -EAGAIN. */
    g_fail_alloc = 1;
    assert(event_trace_init() == -ENOMEM);
    assert(event_snapshot_create(&snap) == -ENOMEM && snap == NULL);
    event_trace_reset_for_test();
    ctx_reset();

    /* Two CPUs = two block allocations: failing each one in turn must
     * release every block allocated before it. */
    table_publish(2);
    fill(ring_of(0), 1, 3, 0);
    fill(ring_of(1), 1, 5, 1);
    for (int fail_at = 1; fail_at <= 2; fail_at++) {
        snap = (struct event_snapshot *)0x1;
        g_alloc_calls = g_free_calls = 0;
        g_kmalloc_fail_at = fail_at;
        assert(event_snapshot_create(&snap) == -ENOMEM);
        assert(snap == NULL);
        g_kmalloc_fail_at = 0;
        assert(g_alloc_calls == fail_at);
        assert(g_free_calls == fail_at - 1);
        assert(g_live_allocs == 1);   /* the ring table only */
    }

    /* Every formatting step, made to overflow in turn: -EOVERFLOW, no
     * snapshot, every block released. */
    g_snprintf_calls = 0;
    g_snprintf_fail_at = -1;
    assert(event_snapshot_create(&snap) == 0 && snap != NULL);
    event_snapshot_destroy(snap);
    int total = g_snprintf_calls;
    assert(total >= 10);   /* 2 metadata lines + 8 events at least */
    for (int fail_at = 1; fail_at <= total; fail_at++) {
        snap = (struct event_snapshot *)0x1;
        g_alloc_calls = g_free_calls = 0;
        g_snprintf_calls = 0;
        g_snprintf_fail_at = fail_at;
        assert(event_snapshot_create(&snap) == -EOVERFLOW);
        assert(snap == NULL);
        assert(g_snprintf_calls == fail_at);
        assert(g_free_calls == g_alloc_calls && g_alloc_calls >= 1);
        assert(g_live_allocs == 1);
    }
}

static void test_snapshot_race(void)
{
    struct pause_gate gate;
    pthread_t th;

    /* head is fixed at 300 (overwritten 44); the writer then rewrites the
     * whole window while the snapshot is copying its first record. */
    table_publish(1);
    fill(ring_of(0), 1, 300, 0);
    gate_init(&gate);
    gate_arm(&gate, EVENT_PAUSE_READER_FIRST_WORD);
    struct create_arg ca;
    assert(pthread_create(&th, NULL, create_fn, &ca) == 0);
    gate_wait_arrived(&gate);
    assert(event_ring_head(ring_of(0)) == 300);
    fill(ring_of(0), 301, 556, 0);
    gate_release(&gate);
    assert(pthread_join(th, NULL) == 0);
    gate_destroy(&gate);
    assert(ca.rc == 0 && ca.snap != NULL);

    uint64_t len = 0;
    char *text = snapshot_text(ca.snap, &len);
    check_shape(text, len, 1, 0);
    assert(text_has(text, "\"head\":\"300\",\"overwritten\":\"44\",\"missed\":\"256\""));
    event_snapshot_destroy(ca.snap);

    /* Partial: only the record being copied is rewritten. */
    memset(ring_of(0), 0, sizeof(*ring_of(0)));
    fill(ring_of(0), 1, 256, 0);
    gate_init(&gate);
    gate_arm(&gate, EVENT_PAUSE_READER_FIRST_WORD);
    assert(pthread_create(&th, NULL, create_fn, &ca) == 0);
    gate_wait_arrived(&gate);
    fill(ring_of(0), 257, 257, 0);
    gate_release(&gate);
    assert(pthread_join(th, NULL) == 0);
    gate_destroy(&gate);
    assert(ca.rc == 0 && ca.snap != NULL);
    text = snapshot_text(ca.snap, &len);
    check_shape(text, len, 1, 255);
    assert(text_has(text, "\"head\":\"256\",\"overwritten\":\"0\",\"missed\":\"1\""));
    /* seq 1 is the hole; the rest of the window is intact and ordered. */
    assert(!text_has(text, "\"seq\":\"1\","));
    assert(text_has(text, "\"seq\":\"2\",") && text_has(text, "\"seq\":\"256\","));
    assert(strstr(text, "\"seq\":\"2\",") < strstr(text, "\"seq\":\"256\","));
    free(text);
    event_snapshot_destroy(ca.snap);
    gate_disarm();
}

static void test_snapshot_max(void)
{
    table_publish(1);
    struct event_ring *ring = ring_of(0);
    __atomic_store_n(&ring->head, UINT64_MAX - 1, __ATOMIC_SEQ_CST);
    struct event_record rec = { .timestamp = UINT64_MAX, .cpu = 0,
                                .event_id = EVENT_WM_FRAME,
                                .arg0 = UINT64_MAX, .arg1 = UINT64_MAX };
    assert(event_ring_push(ring, &rec));

    struct event_snapshot *snap = NULL;
    assert(event_snapshot_create(&snap) == 0 && snap != NULL);
    uint64_t len = 0;
    char *text = snapshot_text(snap, &len);
    check_shape(text, len, 1, 1);
    assert(text_has(text, "\"head\":\"18446744073709551615\",\"overwritten\":\"18446744073709551359\","
                          "\"missed\":\"255\",\"saturated\":true"));
    assert(text_has(text, "\"name\":\"wm_frame\""));
    assert(text_has(text, "\"ts\":18446744073709551.615,"));
    assert(text_has(text, "\"timestamp\":\"18446744073709551615\",\"cpu\":0,\"event_id\":6,"
                          "\"seq\":\"18446744073709551615\",\"arg0\":\"18446744073709551615\","
                          "\"arg1\":\"18446744073709551615\""));
    free(text);
    event_snapshot_destroy(snap);
}

/* Not a test: with OS01_TRACE_FIXTURE set, write one real snapshot there
 * for scripts/trace_to_perfetto.py (make test-event-trace-export). */
static void test_snapshot_fixture(void)
{
    const char *path = getenv("OS01_TRACE_FIXTURE");
    if (!path)
        return;

    /* CPU 0: saturated ring holding the largest representable record.
     * CPU 1: 300 records, so 44 are overwritten; several share a
     * timestamp. */
    table_publish(2);
    struct event_ring *r0 = ring_of(0);
    __atomic_store_n(&r0->head, UINT64_MAX - 1, __ATOMIC_SEQ_CST);
    struct event_record max = { .timestamp = UINT64_MAX, .cpu = 0,
                                .event_id = EVENT_TLB_IPI,
                                .arg0 = UINT32_MAX, .arg1 = 0 };
    assert(event_ring_push(r0, &max));
    for (uint64_t n = 1; n <= 300; n++) {
        struct event_record rec = make_record(n, 1);
        rec.timestamp = (n % 3 == 0) ? 4000000 : 4000000 + n;
        rec.event_id = EVENT_SCHED_SWITCH + (uint32_t)(n % 5);
        assert(event_ring_push(ring_of(1), &rec));
    }

    struct event_snapshot *snap = NULL;
    assert(event_snapshot_create(&snap) == 0 && snap != NULL);
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    char buf[512];
    uint64_t off = 0;
    for (;;) {
        int64_t n = event_snapshot_read(snap, off, sizeof(buf), buf);
        assert(n >= 0);
        if (n == 0)
            break;
        assert(fwrite(buf, 1, (size_t)n, fp) == (size_t)n);
        off += (uint64_t)n;
    }
    assert(fclose(fp) == 0);
    event_snapshot_destroy(snap);
    printf("event_trace fixture: %s (%llu bytes)\n", path, (unsigned long long)off);
}


/* ── /proc/trace through the real procfs ───────────────────────── */
#define EVT_VFS_FILE 1

/* Whole text of an open trace file, through the real read_file hook. */
static char *handle_text(int slot, uint64_t *len_out)
{
    uint64_t cap = 8192, len = 0;
    char *buf = malloc(cap);
    assert(buf != NULL);
    for (;;) {
        if (len + 512 + 1 > cap) {
            cap *= 2;
            buf = realloc(buf, cap);
            assert(buf != NULL);
        }
        int64_t n = evt_procfs_read(slot, len, 512, buf + len);
        assert(n >= 0);
        if (n == 0)
            break;
        len += (uint64_t)n;
    }
    buf[len] = '\0';
    *len_out = len;
    return buf;
}

static void test_trace_node(void)
{
    static const char *const fixed[] = {
        "self", "meminfo", "stat", "thermal", "netstat", "devices", "platform",
        "boot_id", "block", "mounts", "dmesg", "usbstat", "cpuinfo", "cpufreq",
    };
    char name[64];
    int type;
    uint64_t size;

    evt_procfs_reset();
    /* The fourteen fixed entries keep their order; /proc/trace is 14. */
    for (uint64_t i = 0; i < 14; i++) {
        assert(evt_procfs_readdir(i, name, sizeof(name), &type, &size) == 0);
        assert(strcmp(name, fixed[i]) == 0);
    }
    assert(evt_procfs_readdir(14, name, sizeof(name), &type, &size) == 0);
    assert(strcmp(name, "trace") == 0 && type == EVT_VFS_FILE && size == 0);
    /* The per-process directories start at 15, and the scan is told so. */
    assert(evt_procfs_readdir(15, name, sizeof(name), &type, &size) == 0);
    assert(strcmp(name, "100") == 0 && type == 2);
    assert(evt_procfs_task_base() == 15);

    /* Lookup resolves it, and it is recognized by identity + type only. */
    assert(evt_procfs_lookup("trace") == 0);
    assert(evt_procfs_is_trace(evt_procfs_node()));
    evt_procfs_drop();
    assert(evt_procfs_lookup("dmesg") == 0);
    assert(!evt_procfs_is_trace(evt_procfs_node()));
    evt_procfs_drop();
    assert(evt_procfs_lookup("no-such-node") == -ENOENT);

    /* Another filesystem's node carrying the same fs_data value. */
    const struct vfs_node *foreign = evt_procfs_foreign_node();
    assert(!evt_procfs_is_trace(foreign));
    assert(procfs_trace_open_check(foreign, O_WRONLY) == 0);
    assert(procfs_trace_open_check(foreign, O_WRONLY | O_TRUNC) == 0);
    assert(procfs_trace_open_check(NULL, O_WRONLY) == 0);
}

static void test_trace_handles(void)
{
    char buf[128];                 /* holds the 77-byte segmented reads below */

    /* Before the ring table is published the open reports it. */
    event_trace_reset_for_test();
    ctx_reset();
    evt_procfs_reset();
    assert(evt_procfs_lookup("trace") == 0);
    assert(evt_procfs_open(0, O_RDONLY) == -EAGAIN && evt_procfs_private(0) == NULL);
    evt_procfs_release(0);
    g_fail_alloc = 1;
    assert(event_trace_init() == -ENOMEM);
    assert(evt_procfs_open(0, O_RDONLY) == -ENOMEM && evt_procfs_private(0) == NULL);
    evt_procfs_release(0);

    table_publish(1);
    evt_procfs_reset();
    assert(evt_procfs_lookup("trace") == 0);
    fill(ring_of(0), 1, 10, 0);

    /* Every writing or truncating mode is refused, nothing attached. */
    const int refused[] = { O_WRONLY, O_RDWR, O_RDONLY | O_TRUNC, O_WRONLY | O_TRUNC,
                            O_RDWR | O_TRUNC };
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        assert(procfs_trace_open_check(evt_procfs_node(), refused[i]) == -EACCES);
        assert(evt_procfs_open(0, refused[i]) == -EACCES);
        assert(evt_procfs_private(0) == NULL);
        evt_procfs_release(0);          /* release after a failed open */
    }
    assert(procfs_trace_open_check(evt_procfs_node(), O_RDONLY) == 0);

    /* Two read-only opens: each gets its own snapshot. */
    assert(evt_procfs_open(0, O_RDONLY) == 0 && evt_procfs_private(0) != NULL);
    uint64_t len0 = 0, len1 = 0, len2 = 0;
    char *first = handle_text(0, &len0);
    assert(count_str(first, "\"ph\":\"i\"") == 10);

    fill(ring_of(0), 11, 300, 0);
    assert(evt_procfs_open(1, O_RDONLY) == 0 && evt_procfs_private(1) != NULL);
    char *second = handle_text(1, &len1);
    assert(count_str(second, "\"ph\":\"i\"") == 256);
    assert(text_has(second, "\"head\":\"300\",\"overwritten\":\"44\",\"missed\":\"0\""));

    /* The old file reads back exactly as before. */
    char *again = handle_text(0, &len2);
    assert(len2 == len0 && memcmp(again, first, (size_t)len0) == 0);

    /* Segmented reads of the old file equal the whole text. */
    for (uint64_t off = 0; off < len0; off += 77) {
        int64_t n = evt_procfs_read(0, off, 77, buf);
        uint64_t want = (len0 - off < 77) ? len0 - off : 77;
        assert(n >= 0 && (uint64_t)n == want);
        assert(memcmp(buf, first + off, (size_t)want) == 0);
    }
    assert(evt_procfs_read(0, len0, 77, buf) == 0);
    free(again);
    free(first);
    free(second);

    /* The last release frees the snapshot; a repeated one is harmless. */
    evt_procfs_release(0);
    assert(evt_procfs_private(0) == NULL);
    evt_procfs_release(0);
    evt_procfs_release(1);
    assert(g_live_allocs == 1);         /* only the ring table remains */

    /* No file, no snapshot: a direct node read of non-zero length. */
    assert(evt_procfs_node_read(0, 16, buf) == -EOPNOTSUPP);
    assert(evt_procfs_node_read(0, 0, buf) == 0);
}

static void test_trace_seek(void)
{
    evt_procfs_reset();
    assert(evt_procfs_lookup("trace") == 0);
    const struct vfs_node *node = evt_procfs_node();

    int64_t r = 42;
    assert(procfs_trace_seek(node, 0, 10, SEEK_SET, &r) == 0 && r == 10);
    assert(procfs_trace_seek(node, 10, 5, SEEK_CUR, &r) == 0 && r == 15);
    assert(procfs_trace_seek(node, 40, -40, SEEK_CUR, &r) == 0 && r == 0);
    /* Past the end is a legal position (reads return 0). */
    assert(procfs_trace_seek(node, 0, 1 << 20, SEEK_SET, &r) == 0 && r == (1 << 20));

    /* Overflow, a base or result outside [0, INT64_MAX], SEEK_END: the
     * result keeps its value on every failure. */
    r = 15;
    assert(procfs_trace_seek(node, 10, 5, SEEK_CUR, &r) == 0 && r == 15);
    assert(procfs_trace_seek(node, (uint64_t)INT64_MAX, 1, SEEK_CUR, &r) == -EINVAL && r == 15);
    assert(procfs_trace_seek(node, (uint64_t)INT64_MAX + 1, 0, SEEK_CUR, &r) == -EINVAL && r == 15);
    assert(procfs_trace_seek(node, UINT64_MAX, -1, SEEK_CUR, &r) == -EINVAL && r == 15);
    assert(procfs_trace_seek(node, 0, -1, SEEK_CUR, &r) == -EINVAL && r == 15);
    assert(procfs_trace_seek(node, 0, INT64_MIN, SEEK_SET, &r) == -EINVAL && r == 15);
    assert(procfs_trace_seek(node, 0, 0, SEEK_END, &r) == -EINVAL && r == 15);
    assert(procfs_trace_seek(node, 0, -1, SEEK_END, &r) == -EINVAL && r == 15);
    assert(procfs_trace_seek(node, 0, 5, 99, &r) == -EINVAL && r == 15);
    assert(procfs_trace_seek(node, 0, INT64_MAX, SEEK_SET, &r) == 0 && r == INT64_MAX);

    /* Other nodes are not the trace node's business: result untouched. */
    r = 7;
    assert(procfs_trace_seek(evt_procfs_foreign_node(), 0, 5, SEEK_END, &r) == 0 && r == 7);
    assert(procfs_trace_seek(NULL, 0, 5, SEEK_SET, &r) == 0 && r == 7);
}

HOST_CASE(event_trace, test_layout, NULL, test_layout, NULL);
HOST_CASE(event_trace, test_empty_and_full, NULL, test_empty_and_full, NULL);
HOST_CASE(event_trace, test_wrap, NULL, test_wrap, NULL);
HOST_CASE(event_trace, test_saturation, NULL, test_saturation, NULL);
HOST_CASE(event_trace, test_overwrite_interleaving, NULL, test_overwrite_interleaving, NULL);
HOST_CASE(event_trace, test_parallel, NULL, test_parallel, NULL);
HOST_CASE(event_trace, test_emit_context, NULL, test_emit_context, trace_teardown);
HOST_CASE(event_trace, test_init_failure, NULL, test_init_failure, trace_teardown);
HOST_CASE(event_trace, test_snapshot_boundaries, NULL, test_snapshot_boundaries, trace_teardown);
HOST_CASE(event_trace, test_snapshot_failures, NULL, test_snapshot_failures, trace_teardown);
HOST_CASE(event_trace, test_snapshot_race, NULL, test_snapshot_race, trace_teardown);
HOST_CASE(event_trace, test_snapshot_max, NULL, test_snapshot_max, trace_teardown);
HOST_CASE(event_trace, test_snapshot_fixture, NULL, test_snapshot_fixture, trace_teardown);
HOST_CASE(event_trace, test_trace_node, NULL, test_trace_node, trace_teardown);
HOST_CASE(event_trace, test_trace_handles, NULL, test_trace_handles, trace_teardown);
HOST_CASE(event_trace, test_trace_seek, NULL, test_trace_seek, trace_teardown);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
