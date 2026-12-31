#ifdef CONFIG_KERNEL_LOCKDEP

#include <sync/lockdep.h>
#include <sched/preempt.h>
#include <arch/spinlock.h>
#include <arch/irq.h>

#ifdef OS01_HOST_TEST
#include <stdio.h>
#include <string.h>
#else
#include <percpu/percpu.h>
#include <arch/context.h>
#include <core/printk.h>
#endif

typedef struct lockdep_class_info {
    const char *name;
    const char *file;
    uint32_t    line;
    uint8_t     kind;
    uint8_t     used_in_irq;
    uint8_t     used_irq_unsafe;
    uint8_t     in_use;
} lockdep_class_info_t;

typedef struct lockdep_edge_info {
    uint16_t    from_class;
    uint16_t    to_class;
    const char *from_file;
    uint32_t    from_line;
    const char *to_file;
    uint32_t    to_line;
} lockdep_edge_info_t;

typedef struct lockdep_inst_entry {
    uintptr_t addr;
    uint16_t  class_id;
    uint8_t   kind;
    uint8_t   reserved;
} lockdep_inst_entry_t;

typedef struct lockdep_range_entry {
    uintptr_t start;
    uintptr_t end;
    uint16_t  class_id;
    uint8_t   kind;
    uint8_t   in_use;
} lockdep_range_entry_t;

_Static_assert((LOCKDEP_INST_BUCKETS & (LOCKDEP_INST_BUCKETS - 1)) == 0,
               "LOCKDEP_INST_BUCKETS must be a power of two");
_Static_assert((LOCKDEP_MAX_CLASSES % 64) == 0,
               "LOCKDEP_MAX_CLASSES must be a multiple of 64");

/* Internal lockdep state — all static .bss, zero heap allocation. */
static spinlock_T g_lockdep_raw_lock = SPINLOCK_INIT;

static lockdep_class_info_t  g_classes[LOCKDEP_MAX_CLASSES];
static lockdep_class_key_t  *g_class_keys[LOCKDEP_MAX_CLASSES];
static uint16_t              g_num_classes;

static uint64_t              g_adj[LOCKDEP_MAX_CLASSES][LOCKDEP_MAX_CLASSES / 64];
static lockdep_edge_info_t   g_edges[LOCKDEP_MAX_EDGES];
static uint32_t              g_num_edges;

static lockdep_inst_entry_t  g_inst_table[LOCKDEP_INST_BUCKETS];
static uint32_t              g_inst_count;

static lockdep_range_entry_t g_ranges[LOCKDEP_MAX_RANGES];
static uint32_t              g_num_ranges;

/* Static BFS scratchpad protected by g_lockdep_raw_lock (-Wframe-larger-than=512). */
static uint16_t g_bfs_queue[LOCKDEP_MAX_CLASSES];
static uint16_t g_bfs_parent[LOCKDEP_MAX_CLASSES];
static uint8_t  g_bfs_visited[LOCKDEP_MAX_CLASSES];

static uint64_t               g_violation_count;
static uint32_t               g_overflow_flags;
static lockdep_violation_cb_t g_violation_cb;

#ifdef OS01_HOST_TEST
static lockdep_ctx_t  g_default_ctx;
static lockdep_ctx_t *g_host_ctx;
static uint32_t       g_host_irq_depth;
static uint32_t       g_host_softirq_depth;
static bool           g_host_in_irq_override;
#else
static lockdep_ctx_t  g_boot_ctx[LOCKDEP_MAX_CPUS];
static lockdep_ctx_t  g_irq_ctx[LOCKDEP_MAX_CPUS];
static lockdep_ctx_t  g_task_ctx[LOCKDEP_MAX_TASKS];
#endif

static void lockdep_zero_mem(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; i++) {
        b[i] = 0;
    }
}

static inline uint32_t inst_hash(uintptr_t addr)
{
    uint64_t x = (uint64_t)(addr >> 3);
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (uint32_t)(x & (LOCKDEP_INST_BUCKETS - 1));
}

static uint16_t range_lookup_locked(uintptr_t addr, uint8_t *out_kind)
{
    for (uint32_t i = 0; i < g_num_ranges; i++) {
        if (g_ranges[i].in_use && addr >= g_ranges[i].start && addr < g_ranges[i].end) {
            if (out_kind) {
                *out_kind = g_ranges[i].kind;
            }
            return g_ranges[i].class_id;
        }
    }
    return 0;
}

static uint16_t inst_lookup_locked(uintptr_t addr, uint8_t *out_kind)
{
    uint16_t r = range_lookup_locked(addr, out_kind);
    if (r != 0) {
        return r;
    }
    uint32_t mask = LOCKDEP_INST_BUCKETS - 1;
    uint32_t idx = inst_hash(addr);
    for (uint32_t step = 0; step < LOCKDEP_INST_BUCKETS; step++) {
        lockdep_inst_entry_t *e = &g_inst_table[idx];
        if (e->addr == 0) {
            return 0;
        }
        if (e->addr == addr) {
            if (out_kind) {
                *out_kind = e->kind;
            }
            return e->class_id;
        }
        idx = (idx + 1) & mask;
    }
    return 0;
}

static void inst_upsert_locked(uintptr_t addr, uint16_t class_id, uint8_t kind)
{
    if (addr == 0 || class_id == 0) {
        return;
    }
    /* Skip hash insertion if covered by a range with the same class. */
    uint8_t rkind = 0;
    uint16_t rcls = range_lookup_locked(addr, &rkind);
    if (rcls == class_id) {
        return;
    }

    uint32_t mask = LOCKDEP_INST_BUCKETS - 1;
    uint32_t idx = inst_hash(addr);
    for (uint32_t step = 0; step < LOCKDEP_INST_BUCKETS; step++) {
        lockdep_inst_entry_t *e = &g_inst_table[idx];
        if (e->addr == addr) {
            e->class_id = class_id;
            e->kind = kind;
            return;
        }
        if (e->addr == 0) {
            /* Keep at least 1 empty slot so linear probing always terminates. */
            if (g_inst_count + 1 >= LOCKDEP_INST_BUCKETS) {
                g_overflow_flags |= LOCKDEP_OVF_INST;
                return;
            }
            e->addr = addr;
            e->class_id = class_id;
            e->kind = kind;
            g_inst_count++;
            return;
        }
        idx = (idx + 1) & mask;
    }
    g_overflow_flags |= LOCKDEP_OVF_INST;
}

/* Knuth Algorithm R backward-shift deletion — no tombstones. */
static void inst_delete_locked(uintptr_t addr)
{
    if (addr == 0) {
        return;
    }
    uint32_t mask = LOCKDEP_INST_BUCKETS - 1;
    uint32_t idx = inst_hash(addr);
    uint32_t found = LOCKDEP_INST_BUCKETS;

    for (uint32_t step = 0; step < LOCKDEP_INST_BUCKETS; step++) {
        if (g_inst_table[idx].addr == 0) {
            return;
        }
        if (g_inst_table[idx].addr == addr) {
            found = idx;
            break;
        }
        idx = (idx + 1) & mask;
    }
    if (found == LOCKDEP_INST_BUCKETS) {
        return;
    }

    uint32_t hole = found;
    uint32_t cur = (hole + 1) & mask;
    while (g_inst_table[cur].addr != 0) {
        uint32_t natural = inst_hash(g_inst_table[cur].addr);
        uint32_t dist_cur = (cur - natural) & mask;
        uint32_t dist_hole = (hole - natural) & mask;
        if (dist_hole < dist_cur) {
            g_inst_table[hole] = g_inst_table[cur];
            hole = cur;
        }
        cur = (cur + 1) & mask;
    }
    g_inst_table[hole].addr = 0;
    g_inst_table[hole].class_id = 0;
    g_inst_table[hole].kind = 0;
    if (g_inst_count > 0) {
        g_inst_count--;
    }
}

static uint16_t register_class_locked(lockdep_class_key_t *key,
                                      const char *name,
                                      const char *file,
                                      uint32_t line,
                                      uint8_t kind)
{
    if (key && key->class_id != 0 && key->class_id < LOCKDEP_MAX_CLASSES &&
        g_classes[key->class_id].in_use) {
        return key->class_id;
    }
    if (g_num_classes + 1 >= LOCKDEP_MAX_CLASSES) {
        g_overflow_flags |= LOCKDEP_OVF_CLASSES;
        return 0;
    }
    uint16_t id = (uint16_t)(++g_num_classes);
    g_classes[id].name = name ? name : "<anon>";
    g_classes[id].file = file ? file : "<unknown>";
    g_classes[id].line = line;
    g_classes[id].kind = kind;
    g_classes[id].used_in_irq = 0;
    g_classes[id].used_irq_unsafe = 0;
    g_classes[id].in_use = 1;
    g_class_keys[id] = key;
    if (key) {
        key->class_id = id;
    }
    return id;
}

static uint16_t resolve_class_locked(const void *lock,
                                     lockdep_kind_t kind,
                                     const char *name,
                                     const char *file,
                                     uint32_t line)
{
    uintptr_t addr = (uintptr_t)lock;
    uint8_t existing_kind = 0;
    uint16_t cls = inst_lookup_locked(addr, &existing_kind);
    if (cls != 0) {
        return cls;
    }
    /* Static lock never passed through spin_init(): lazily assign a unique class. */
    cls = register_class_locked(NULL, name, file, line, (uint8_t)kind);
    if (cls != 0) {
        inst_upsert_locked(addr, cls, (uint8_t)kind);
    }
    return cls;
}

static inline bool adj_has(uint16_t u, uint16_t v)
{
    return (g_adj[u][v >> 6] & (1ULL << (v & 63))) != 0;
}

static inline void adj_set(uint16_t u, uint16_t v)
{
    g_adj[u][v >> 6] |= (1ULL << (v & 63));
}

static void record_edge_locked(uint16_t u, uint16_t v,
                               const char *from_file, uint32_t from_line,
                               const char *to_file, uint32_t to_line)
{
    adj_set(u, v);
    if (g_num_edges < LOCKDEP_MAX_EDGES) {
        lockdep_edge_info_t *e = &g_edges[g_num_edges++];
        e->from_class = u;
        e->to_class = v;
        e->from_file = from_file;
        e->from_line = from_line;
        e->to_file = to_file;
        e->to_line = to_line;
    } else {
        g_overflow_flags |= LOCKDEP_OVF_EDGES;
    }
}

/* Iterative BFS from start=v to target=u in g_adj.
 * Returns true if u is reachable from v, filling cycle_out[0..*len_out-1]
 * with path v -> ... -> u. */
static bool bfs_find_path_locked(uint16_t start, uint16_t target,
                                 uint16_t *cycle_out, uint16_t *len_out)
{
    lockdep_zero_mem(g_bfs_visited, sizeof(g_bfs_visited));
    uint32_t head = 0, tail = 0;

    g_bfs_visited[start] = 1;
    g_bfs_parent[start] = 0;
    g_bfs_queue[tail++] = start;

    while (head < tail) {
        uint16_t cur = g_bfs_queue[head++];
        for (uint32_t w = 0; w < (LOCKDEP_MAX_CLASSES / 64); w++) {
            uint64_t bits = g_adj[cur][w];
            while (bits != 0) {
                uint32_t bit = (uint32_t)__builtin_ctzll(bits);
                bits &= bits - 1;
                uint16_t nxt = (uint16_t)((w << 6) + bit);
                if (g_bfs_visited[nxt]) {
                    continue;
                }
                g_bfs_visited[nxt] = 1;
                g_bfs_parent[nxt] = cur;
                if (nxt == target) {
                    /* Reconstruct path target -> ... -> start, then reverse. */
                    uint16_t tmp[LOCKDEP_MAX_DEPTH];
                    uint16_t n = 0;
                    uint16_t p = target;
                    while (p != 0 && n < LOCKDEP_MAX_DEPTH) {
                        tmp[n++] = p;
                        if (p == start) {
                            break;
                        }
                        p = g_bfs_parent[p];
                    }
                    uint16_t out_n = 0;
                    for (uint16_t i = n; i > 0; i--) {
                        cycle_out[out_n++] = tmp[i - 1];
                    }
                    *len_out = out_n;
                    return true;
                }
                if (tail < LOCKDEP_MAX_CLASSES) {
                    g_bfs_queue[tail++] = nxt;
                }
            }
        }
    }
    return false;
}

static lockdep_ctx_t *lockdep_current_ctx_locked(bool *out_in_irq)
{
#ifdef OS01_HOST_TEST
    if (out_in_irq) {
        *out_in_irq = (g_host_irq_depth > 0) || g_host_in_irq_override;
    }
    return g_host_ctx ? g_host_ctx : &g_default_ctx;
#else
    /* Stage 1: Early BSP boot before percpu GS/TPIDR is live. */
    if (!num_cpus || !percpu_data || !percpu_data[0].online) {
        if (out_in_irq) {
            *out_in_irq = false;
        }
        return &g_boot_ctx[0];
    }

    percpu_t *cpu_p = this_cpu();
    uint32_t cpu = cpu_p->cpu_id;
    if (cpu >= LOCKDEP_MAX_CPUS) {
        g_overflow_flags |= LOCKDEP_OVF_CPUS;
        if (out_in_irq) {
            *out_in_irq = false;
        }
        return NULL;
    }

    /* Stage 2: Hard-IRQ context isolated from interrupted task. */
    if (in_hardirq()) {
        if (out_in_irq) {
            *out_in_irq = true;
        }
        return &g_irq_ctx[cpu];
    }
    if (out_in_irq) {
        *out_in_irq = false;
    }

    /* Stage 3: BSP/AP bringup before scheduler_ok (still on boot stack). */
    if (!cpu_p->scheduler_ok) {
        return &g_boot_ctx[cpu];
    }

    /* Stage 4: Normal task context keyed by (uintptr_t)current. */
    uint64_t key = (uint64_t)(uintptr_t)current;
    int free_slot = -1;
    for (int i = 0; i < LOCKDEP_MAX_TASKS; i++) {
        if (g_task_ctx[i].in_use) {
            if (g_task_ctx[i].ctx_key == key) {
                return &g_task_ctx[i];
            }
        } else if (free_slot < 0) {
            free_slot = i;
        }
    }
    if (free_slot >= 0) {
        lockdep_zero_mem(&g_task_ctx[free_slot], sizeof(g_task_ctx[free_slot]));
        g_task_ctx[free_slot].in_use = 1;
        g_task_ctx[free_slot].ctx_key = key;
        return &g_task_ctx[free_slot];
    }
    g_overflow_flags |= LOCKDEP_OVF_TASKS;
    return NULL;
#endif
}

static const char *err_to_str(lockdep_err_t err)
{
    switch (err) {
    case LOCKDEP_ERR_SELF_DEADLOCK:   return "SELF_DEADLOCK";
    case LOCKDEP_ERR_ABBA:            return "ABBA_CYCLE";
    case LOCKDEP_ERR_SLEEP_IN_ATOMIC: return "SLEEP_IN_ATOMIC";
    case LOCKDEP_ERR_UNLOCK_MISMATCH: return "UNLOCK_MISMATCH";
    case LOCKDEP_ERR_IRQ_INVERSION:   return "IRQ_INVERSION";
    case LOCKDEP_ERR_SCHEDULE_IN_ATOMIC: return "SCHEDULE_IN_ATOMIC";
    case LOCKDEP_ERR_STACK_OVERFLOW:  return "STACK_OVERFLOW";
    default:                          return "UNKNOWN";
    }
}

static void emit_violation(const lockdep_violation_t *v,
                           lockdep_violation_cb_t cb)
{
    if (cb) {
        cb(v);
        return;
    }
#ifdef OS01_HOST_TEST
    fprintf(stderr,
            "[lockdep] VIOLATION %s at %s:%u (held=%s[%u] new=%s[%u])\n",
            err_to_str(v->err),
            v->file ? v->file : "?", v->line,
            v->held_name ? v->held_name : "-", v->held_class,
            v->new_name ? v->new_name : "-", v->new_class);
#else
    serial_printk("[lockdep] VIOLATION %s at %s:%u (held=%s[%u] new=%s[%u])\n",
                  err_to_str(v->err),
                  v->file ? v->file : "?", v->line,
                  v->held_name ? v->held_name : "-", v->held_class,
                  v->new_name ? v->new_name : "-", v->new_class);
#endif
}

void lockdep_init_lock(const void *lock, lockdep_class_key_t *key)
{
    if (!lock || !key) {
        return;
    }
    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    uint16_t cls = register_class_locked(key, key->name, key->file,
                                         key->line, key->kind);
    if (cls != 0) {
        inst_upsert_locked((uintptr_t)lock, cls, key->kind);
    }
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
}

void lockdep_register_range(const void *base, size_t len,
                            lockdep_class_key_t *key)
{
    if (!base || len == 0 || !key) {
        return;
    }
    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    uint16_t cls = register_class_locked(key, key->name, key->file,
                                         key->line, key->kind);
    if (cls != 0) {
        uintptr_t start = (uintptr_t)base;
        uintptr_t end = start + (uintptr_t)len;
        bool updated = false;
        for (uint32_t i = 0; i < g_num_ranges; i++) {
            if (g_ranges[i].in_use && g_ranges[i].start == start &&
                g_ranges[i].end == end) {
                g_ranges[i].class_id = cls;
                g_ranges[i].kind = key->kind;
                updated = true;
                break;
            }
        }
        if (!updated) {
            if (g_num_ranges < LOCKDEP_MAX_RANGES) {
                lockdep_range_entry_t *r = &g_ranges[g_num_ranges++];
                r->start = start;
                r->end = end;
                r->class_id = cls;
                r->kind = key->kind;
                r->in_use = 1;
            } else {
                g_overflow_flags |= LOCKDEP_OVF_RANGES;
            }
        }
    }
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
}

void lockdep_destroy_lock(const void *lock)
{
    if (!lock) {
        return;
    }
    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    inst_delete_locked((uintptr_t)lock);
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
}

static bool atomic_context_reason_locked(const lockdep_ctx_t *ctx,
                                         bool in_irq,
                                         lockdep_violation_t *v)
{
    if (ctx->spin_depth > 0) {
        for (unsigned i = ctx->depth; i > 0; --i) {
            const lockdep_held_entry_t *held = &ctx->stack[i - 1];
            if (held->kind != LOCKDEP_KIND_SPIN) {
                continue;
            }
            if (!v->lock_ptr) {
                v->lock_ptr = held->lock_ptr;
            }
            v->held_class = held->class_id;
            v->held_name = g_classes[v->held_class].name;
            break;
        }
        if (!v->held_name) {
            v->held_name = "<spinlock>";
        }
        return true;
    }
    if (in_irq) {
        v->held_name = "<hardirq>";
        return true;
    }
    if (in_softirq()) {
        v->held_name = "<softirq>";
        return true;
    }
    if (preempt_count() > 0) {
        v->held_name = "<preempt_disabled>";
        return true;
    }
    return false;
}

void lockdep_pre_acquire(const void *lock, lockdep_kind_t kind,
                         uint8_t subclass, uint8_t irq_saved,
                         const char *name, const char *file, uint32_t line)
{
    if (!lock) {
        return;
    }
    bool irqs_off = arch_irqs_disabled();

    lockdep_violation_t v;
    bool has_violation = false;
    lockdep_violation_cb_t cb = NULL;
    lockdep_ctx_t *ctx = NULL;

    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    bool in_irq = false;
    ctx = lockdep_current_ctx_locked(&in_irq);
    if (!ctx || ctx->reentrant_guard) {
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
        return;
    }

    uint16_t new_cls = resolve_class_locked(lock, kind, name, file, line);
    if (new_cls == 0) {
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
        return;
    }

    /* Check 1: Sleep in atomic context (acquiring a mutex in atomic context). */
    if (kind == LOCKDEP_KIND_MUTEX) {
        lockdep_zero_mem(&v, sizeof(v));
        v.lock_ptr = lock;
        if (atomic_context_reason_locked(ctx, in_irq, &v)) {
            v.err = LOCKDEP_ERR_SLEEP_IN_ATOMIC;
            v.new_class = new_cls;
            v.new_name = g_classes[new_cls].name;
            v.file = file;
            v.line = line;
            has_violation = true;
        }
    }

    /* Check 2: Self-deadlock / invalid same-class nesting. */
    if (!has_violation) {
        for (uint8_t i = 0; i < ctx->depth; i++) {
            const lockdep_held_entry_t *e = &ctx->stack[i];
            if (e->lock_ptr == lock ||
                (e->class_id == new_cls &&
                 (subclass >= LOCKDEP_MAX_SUBCLASS || e->subclass >= subclass))) {
                lockdep_zero_mem(&v, sizeof(v));
                v.err = LOCKDEP_ERR_SELF_DEADLOCK;
                v.lock_ptr = lock;
                v.held_class = e->class_id;
                v.held_subclass = e->subclass;
                v.held_name = g_classes[e->class_id].name;
                v.new_class = new_cls;
                v.new_subclass = subclass;
                v.new_name = g_classes[new_cls].name;
                v.file = file;
                v.line = line;
                has_violation = true;
                break;
            }
        }
    }

    /* Check 3: Cross-class DAG edge & AB-BA cycle detection (single class_id node). */
    if (!has_violation) {
        for (uint8_t i = 0; i < ctx->depth; i++) {
            const lockdep_held_entry_t *e = &ctx->stack[i];
            uint16_t u = e->class_id;
            if (u == 0 || u == new_cls) {
                continue;
            }
            if (!adj_has(u, new_cls)) {
                uint16_t cycle[LOCKDEP_MAX_DEPTH];
                uint16_t clen = 0;
                if (bfs_find_path_locked(new_cls, u, cycle, &clen)) {
                    lockdep_zero_mem(&v, sizeof(v));
                    v.err = LOCKDEP_ERR_ABBA;
                    v.lock_ptr = lock;
                    v.held_class = u;
                    v.held_subclass = e->subclass;
                    v.held_name = g_classes[u].name;
                    v.new_class = new_cls;
                    v.new_subclass = subclass;
                    v.new_name = g_classes[new_cls].name;
                    v.file = file;
                    v.line = line;
                    v.cycle_len = clen;
                    for (uint16_t k = 0; k < clen && k < LOCKDEP_MAX_DEPTH; k++) {
                        v.cycle_classes[k] = cycle[k];
                    }
                    has_violation = true;
                    break;
                } else {
                    record_edge_locked(u, new_cls, e->file, e->line, file, line);
                }
            }
        }
    }

    /* Check 4: IRQ-safety inversion for spinlocks. */
    if (!has_violation && kind == LOCKDEP_KIND_SPIN) {
        lockdep_class_info_t *ci = &g_classes[new_cls];
        if (in_irq) {
            ci->used_in_irq = 1;
        } else if (!irq_saved && !irqs_off) {
            ci->used_irq_unsafe = 1;
        }
        if (ci->used_in_irq && ci->used_irq_unsafe) {
            lockdep_zero_mem(&v, sizeof(v));
            v.err = LOCKDEP_ERR_IRQ_INVERSION;
            v.lock_ptr = lock;
            v.new_class = new_cls;
            v.new_name = ci->name;
            v.file = file;
            v.line = line;
            has_violation = true;
        }
    }

    if (has_violation) {
        g_violation_count++;
        cb = g_violation_cb;
        ctx->reentrant_guard = 1;
    }
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);

    if (has_violation) {
        emit_violation(&v, cb);
        flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
        ctx->reentrant_guard = 0;
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
    }
}

void lockdep_post_acquire(const void *lock, lockdep_kind_t kind,
                          uint8_t subclass, uint8_t irq_saved,
                          const char *name, const char *file, uint32_t line)
{
    if (!lock) {
        return;
    }
    lockdep_violation_t v;
    bool has_violation = false;
    lockdep_violation_cb_t cb = NULL;
    lockdep_ctx_t *ctx = NULL;

    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    bool in_irq = false;
    ctx = lockdep_current_ctx_locked(&in_irq);
    if (!ctx || ctx->reentrant_guard) {
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
        return;
    }

    uint16_t cls = resolve_class_locked(lock, kind, name, file, line);
    if (ctx->depth >= LOCKDEP_MAX_DEPTH) {
        lockdep_zero_mem(&v, sizeof(v));
        v.err = LOCKDEP_ERR_STACK_OVERFLOW;
        v.lock_ptr = lock;
        v.new_class = cls;
        v.new_name = (cls < LOCKDEP_MAX_CLASSES) ? g_classes[cls].name : name;
        v.file = file;
        v.line = line;
        g_violation_count++;
        cb = g_violation_cb;
        ctx->reentrant_guard = 1;
        has_violation = true;
    } else {
        lockdep_held_entry_t *e = &ctx->stack[ctx->depth++];
        e->lock_ptr = lock;
        e->file = file;
        e->line = line;
        e->class_id = cls;
        e->subclass = subclass;
        e->kind = (uint8_t)kind;
        e->irq_saved = irq_saved;
        if (kind == LOCKDEP_KIND_SPIN) {
            ctx->spin_depth++;
        }
    }
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);

    if (has_violation) {
        emit_violation(&v, cb);
        flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
        ctx->reentrant_guard = 0;
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
    }
}

void lockdep_release(const void *lock, lockdep_kind_t kind,
                     const char *file, uint32_t line)
{
    if (!lock) {
        return;
    }
    lockdep_violation_t v;
    bool has_violation = false;
    lockdep_violation_cb_t cb = NULL;
    lockdep_ctx_t *ctx = NULL;

    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    bool in_irq = false;
    ctx = lockdep_current_ctx_locked(&in_irq);
    if (!ctx || ctx->reentrant_guard) {
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
        return;
    }

    int found = -1;
    for (int i = (int)ctx->depth - 1; i >= 0; i--) {
        if (ctx->stack[i].lock_ptr == lock) {
            found = i;
            break;
        }
    }

    if (found < 0) {
        uint8_t k = (uint8_t)kind;
        uint16_t cls = inst_lookup_locked((uintptr_t)lock, &k);
        lockdep_zero_mem(&v, sizeof(v));
        v.err = LOCKDEP_ERR_UNLOCK_MISMATCH;
        v.lock_ptr = lock;
        v.new_class = cls;
        v.new_name = (cls != 0 && cls < LOCKDEP_MAX_CLASSES)
                         ? g_classes[cls].name : "<unheld>";
        v.file = file;
        v.line = line;
        g_violation_count++;
        cb = g_violation_cb;
        ctx->reentrant_guard = 1;
        has_violation = true;
    } else {
        if (ctx->stack[found].kind == LOCKDEP_KIND_SPIN && ctx->spin_depth > 0) {
            ctx->spin_depth--;
        }
        for (int j = found; j + 1 < (int)ctx->depth; j++) {
            ctx->stack[j] = ctx->stack[j + 1];
        }
        ctx->depth--;
    }
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);

    if (has_violation) {
        emit_violation(&v, cb);
        flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
        ctx->reentrant_guard = 0;
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
    }
}

static void check_atomic_context(lockdep_err_t err, const char *file, uint32_t line)
{
    lockdep_violation_t v;
    bool has_violation = false;
    lockdep_violation_cb_t cb = NULL;
    lockdep_ctx_t *ctx = NULL;

    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    bool in_irq = false;
    ctx = lockdep_current_ctx_locked(&in_irq);
    if (!ctx || ctx->reentrant_guard) {
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
        return;
    }
    lockdep_zero_mem(&v, sizeof(v));
    if (atomic_context_reason_locked(ctx, in_irq, &v)) {
        v.err = err;
        v.file = file;
        v.line = line;
        v.new_name = err == LOCKDEP_ERR_SCHEDULE_IN_ATOMIC ? "<schedule>" : "<sleep>";
        g_violation_count++;
        cb = g_violation_cb;
        ctx->reentrant_guard = 1;
        has_violation = true;
    }
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);

    if (has_violation) {
        emit_violation(&v, cb);
        flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
        ctx->reentrant_guard = 0;
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
    }
}

void lockdep_check_may_sleep(const char *file, uint32_t line)
{
    check_atomic_context(LOCKDEP_ERR_SLEEP_IN_ATOMIC, file, line);
}

void lockdep_check_schedule(const char *file, uint32_t line)
{
    check_atomic_context(LOCKDEP_ERR_SCHEDULE_IN_ATOMIC, file, line);
}

void lockdep_assert_no_locks(const void *task_ptr, const char *file, uint32_t line)
{
    (void)task_ptr;
    lockdep_violation_t v;
    bool has_violation = false;
    lockdep_violation_cb_t cb = NULL;
    lockdep_ctx_t *ctx = NULL;

    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    bool in_irq = false;
    ctx = lockdep_current_ctx_locked(&in_irq);
    if (!ctx || ctx->reentrant_guard) {
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
        return;
    }
    if (ctx->depth > 0) {
        lockdep_zero_mem(&v, sizeof(v));
        v.err = LOCKDEP_ERR_UNLOCK_MISMATCH;
        v.lock_ptr = ctx->stack[ctx->depth - 1].lock_ptr;
        v.held_class = ctx->stack[ctx->depth - 1].class_id;
        v.held_name = g_classes[v.held_class].name;
        v.new_name = "<task_exit_with_held_lock>";
        v.file = file;
        v.line = line;
        g_violation_count++;
        cb = g_violation_cb;
        ctx->reentrant_guard = 1;
        has_violation = true;
    }
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);

    if (has_violation) {
        emit_violation(&v, cb);
        flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
        ctx->reentrant_guard = 0;
        raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
    }
}

void lockdep_task_free(const void *task_ptr)
{
#ifdef OS01_HOST_TEST
    (void)task_ptr;
#else
    if (!task_ptr) {
        return;
    }
    uint64_t key = (uint64_t)(uintptr_t)task_ptr;
    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    for (int i = 0; i < LOCKDEP_MAX_TASKS; i++) {
        if (g_task_ctx[i].in_use && g_task_ctx[i].ctx_key == key) {
            lockdep_zero_mem(&g_task_ctx[i], sizeof(g_task_ctx[i]));
            break;
        }
    }
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
#endif
}

void lockdep_irq_enter(void)
{
    irq_enter();
}

void lockdep_irq_exit(void)
{
    irq_exit();
}

void lockdep_set_violation_cb(lockdep_violation_cb_t cb)
{
    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    g_violation_cb = cb;
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
}

uint64_t lockdep_violation_count(void)
{
    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    uint64_t cnt = g_violation_count;
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
    return cnt;
}

uint32_t lockdep_overflow_flags(void)
{
    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    uint32_t ovf = g_overflow_flags;
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
    return ovf;
}

void lockdep_reset(void)
{
    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    for (uint16_t i = 1; i <= g_num_classes && i < LOCKDEP_MAX_CLASSES; i++) {
        if (g_class_keys[i]) {
            g_class_keys[i]->class_id = 0;
        }
    }
    lockdep_zero_mem(g_classes, sizeof(g_classes));
    lockdep_zero_mem(g_class_keys, sizeof(g_class_keys));
    g_num_classes = 0;
    lockdep_zero_mem(g_adj, sizeof(g_adj));
    lockdep_zero_mem(g_edges, sizeof(g_edges));
    g_num_edges = 0;
    lockdep_zero_mem(g_inst_table, sizeof(g_inst_table));
    g_inst_count = 0;
    lockdep_zero_mem(g_ranges, sizeof(g_ranges));
    g_num_ranges = 0;
    g_violation_count = 0;
    g_overflow_flags = 0;
    g_violation_cb = NULL;
#ifdef OS01_HOST_TEST
    lockdep_zero_mem(&g_default_ctx, sizeof(g_default_ctx));
    g_host_ctx = NULL;
    g_host_irq_depth = 0;
    g_host_softirq_depth = 0;
    g_host_in_irq_override = false;
#else
    lockdep_zero_mem(g_boot_ctx, sizeof(g_boot_ctx));
    lockdep_zero_mem(g_irq_ctx, sizeof(g_irq_ctx));
    lockdep_zero_mem(g_task_ctx, sizeof(g_task_ctx));
#endif
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);
}

#ifdef OS01_HOST_TEST
void lockdep_host_set_ctx(lockdep_ctx_t *ctx)
{
    g_host_ctx = ctx;
}

void lockdep_host_set_in_irq(bool in_irq)
{
    g_host_in_irq_override = in_irq;
}

lockdep_ctx_t *lockdep_host_get_ctx(void)
{
    return g_host_ctx ? g_host_ctx : &g_default_ctx;
}

void preempt_disable(void)
{
    lockdep_host_get_ctx()->host_preempt_count++;
}

void preempt_enable(void)
{
    lockdep_ctx_t *ctx = lockdep_host_get_ctx();
    if (ctx->host_preempt_count > 0) {
        ctx->host_preempt_count--;
    }
}

uint32_t preempt_count(void)
{
    return lockdep_host_get_ctx()->host_preempt_count;
}

void irq_enter(void)
{
    g_host_irq_depth++;
}

void irq_exit(void)
{
    if (g_host_irq_depth > 0) {
        g_host_irq_depth--;
    }
}

uint32_t irq_depth(void)
{
    return g_host_irq_depth;
}

void softirq_enter(void)
{
    g_host_softirq_depth++;
}

void softirq_exit(void)
{
    if (g_host_softirq_depth > 0) {
        g_host_softirq_depth--;
    }
}

uint32_t softirq_depth(void)
{
    return g_host_softirq_depth;
}
#endif

int lockdep_run_boot_selftest(void)
{
    uint64_t flags = raw_spin_lock_irqsave(&g_lockdep_raw_lock);
    uint64_t viols = g_violation_count;
    uint16_t classes = g_num_classes;
    uint32_t edges = g_num_edges;
    uint32_t ovf = g_overflow_flags;
    raw_spin_unlock_irqrestore(&g_lockdep_raw_lock, flags);

#ifdef OS01_HOST_TEST
    printf("[lockdep] boot_violations=%llu classes=%u edges=%u overflow=0x%x\n",
           (unsigned long long)viols, (unsigned)classes,
           (unsigned)edges, (unsigned)ovf);
#else
    serial_printk("[lockdep] boot_violations=%llu classes=%u edges=%u overflow=0x%x\n",
                  (unsigned long long)viols, (unsigned)classes,
                  (unsigned)edges, (unsigned)ovf);
#endif
    return (viols == 0) ? 0 : -1;
}

#endif /* CONFIG_KERNEL_LOCKDEP */
