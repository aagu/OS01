#ifndef _KERNEL_TRACE_EVENT_H
#define _KERNEL_TRACE_EVENT_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Per-CPU fixed-size lock-free binary event ring.
//
// Each CPU owns one struct event_ring and is its only writer.  The writer
// runs with local IRQs disabled and publishes a record with a fixed
// sequence of 64-bit seq_cst stores; readers never write shared state and
// never wait: they detect an in-flight overwrite by comparing the slot
// stamp before and after copying the four data words.
//
// Record order inside a ring is the per-CPU sequence number.  Timestamps
// are for display only and imply nothing across CPUs.

// Event IDs accepted by event_trace_emit(); only these are valid.
enum {
    EVENT_SCHED_SWITCH = 1,
    EVENT_IRQ = 2,
    EVENT_TLB_IPI = 3,
    EVENT_FUTEX_WAIT = 4,
    EVENT_FUTEX_WAKE = 5,
    EVENT_WM_FRAME = 6,
    EVENT_ID_MAX = EVENT_WM_FRAME,
};

#define EVENT_RING_SLOTS 256u

// 32 bytes.  Never copied concurrently as a struct: it crosses the
// writer/reader boundary through struct event_slot.
struct event_record {
    uint64_t timestamp;   // ns from clocksource_read_ns(), kept as-is
    uint32_t cpu;         // logical CPU id
    uint32_t event_id;
    uint64_t arg0;
    uint64_t arg1;
};

// 40 bytes of naturally aligned u64: the only words shared between the
// writer and readers.  words[1] is (uint64_t)event_id << 32 | cpu.
struct event_slot {
    uint64_t stamp;       // 0 while the slot is being rewritten, else its seq
    uint64_t words[4];
};

// 10240 bytes of slots plus the commit counter.  head is a committed
// record count (1 for the first record) and sits on its own cache line.
struct event_ring {
    _Alignas(64) struct event_slot slots[EVENT_RING_SLOTS];
    _Alignas(64) uint64_t head;
};

_Static_assert(sizeof(struct event_record) == 32, "event_record must stay 32 bytes");
_Static_assert(offsetof(struct event_record, timestamp) == 0, "timestamp at offset 0");
_Static_assert(offsetof(struct event_record, cpu) == 8, "cpu at offset 8");
_Static_assert(offsetof(struct event_record, event_id) == 12, "event_id at offset 12");
_Static_assert(offsetof(struct event_record, arg0) == 16, "arg0 at offset 16");
_Static_assert(offsetof(struct event_record, arg1) == 24, "arg1 at offset 24");
_Static_assert(sizeof(struct event_slot) == 40, "event_slot must stay 40 bytes");
_Static_assert(__atomic_always_lock_free(8, 0), "u64 atomics must be lock-free");
_Static_assert((EVENT_RING_SLOTS & (EVENT_RING_SLOTS - 1u)) == 0,
               "EVENT_RING_SLOTS must be a power of two");

// Single writer (the owning CPU, local IRQs disabled by the caller).
// Appends record as the next sequence number.  Returns false without
// touching the ring once head has reached UINT64_MAX: sequence numbers
// never wrap.
bool event_ring_push(struct event_ring *ring, const struct event_record *record);

// Committed record count of this ring.  The live window is
// max(0, head - EVENT_RING_SLOTS) + 1 .. head; iterate it by count, not by
// comparing against head, so head == UINT64_MAX terminates.
uint64_t event_ring_head(const struct event_ring *ring);

// Copies sequence number seq into *out.  Returns false, leaving *out
// untouched, when seq is 0, was never written, was overwritten, or is
// being overwritten right now.  One attempt, no waiting.
bool event_ring_read(const struct event_ring *ring, uint64_t seq, struct event_record *out);

#ifdef CONFIG_KERNEL_EVENT_TRACE

// Boot-time setup, called once after the CPU topology is published:
// allocate one zeroed ring per logical CPU (num_cpus, read once) and
// publish the table.  Returns 0, or -ENOMEM when the table cannot be
// allocated; the kernel keeps booting either way.
int event_trace_init(void);

// Record one event on the current CPU.  Valid from task context (under
// locks, preemption disabled) and from ordinary IRQ/IPI context.  Never
// call it from NMI, FIQ, exception or panic paths.  Returns at once,
// without touching any per-CPU state, until the table is published.
// The write path allocates nothing, takes no lock, never waits.
void event_trace_emit(uint32_t id, uint64_t arg0, uint64_t arg1);

// Read-only view of the published table.  Returns 0, -EAGAIN before
// publication, -ENOMEM when the table allocation failed.
int event_trace_table(const struct event_ring **rings, uint32_t *count);

#ifdef OS01_HOST_TEST
// Host tests only: drop the table and its state so the next case starts
// unpublished and re-initializes.
void event_trace_reset_for_test(void);
#endif

#ifdef CONFIG_EVENT_TRACE_TESTD
// OS01_TESTD + tracing kernels only: run one real cross-CPU TLB
// shootdown against CPU 1 while the system is still quiet and report the
// target and its ack generation on the test channel.  Skipped on a
// single CPU.  Records nothing that the ordinary handlers do not.
void event_trace_testd_probe(void);
#endif

#else

// Tracing compiled out: nothing is recorded and no argument is evaluated.
#define event_trace_emit(id, arg0, arg1) ((void)0)
static inline int event_trace_init(void) { return 0; }
static inline int event_trace_table(const struct event_ring **rings, uint32_t *count)
{
    (void)rings;
    (void)count;
    return -ENOENT;
}

#endif

#ifdef OS01_HOST_TEST
// Deterministic pause points.  They exist only in host-test builds of
// kernel/trace/event.c and are implemented by the host test case.
enum event_pause_point {
    EVENT_PAUSE_WRITER_STAMP_CLEARED = 1,   // stamp cleared, data words not yet written
    EVENT_PAUSE_READER_FIRST_WORD = 2,      // reader copied words[0] only
};
void event_ring_test_pause(int point);
#endif

#endif
