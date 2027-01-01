#ifndef _KERNEL_PERCPU_H
#define _KERNEL_PERCPU_H

/* Single source of truth for percpu_t byte size.
 *
 * Why this header is structured with __ASSEMBLER__ guards:
 *   - The numeric literal is consumed by aarch64 head.S (via
 *     kernel/include/arch/aarch64/boot_offsets.h) which pre-processes
 *     with clang -S and cannot run sizeof() in asm context.
 *   - The struct definition + extern declarations + static inlines are
 *     C-only; pre-processing them under .S would fail with
 *     "unexpected token in argument list" on `typedef signed char int8_t;`.
 *
 * The accompanying _Static_assert (line below the struct, inside the
 * guard) pins sizeof(percpu_t) to this value: any field drift breaks
 * the build, forcing the asm site to be updated alongside the C
 * definition.
 *
 * Verified by `nm | grep percpu_data` (an 8-byte pointer variable since
 * the remove-nr-cpus P2 dynamic-table migration; the early slot it
 * starts at is percpu.c's static bsp_boot_percpu).
 */
#define PERCPU_DATA_SIZE  240
#define PERCPU_SYSCALL_RSP0_OFFSET     208
#define PERCPU_SYSCALL_USER_RSP_OFFSET 216
/* Assembly GS-relative logical CPU index; checked against the C layout. */
#define PERCPU_CPU_ID_OFFSET 16

#ifndef __ASSEMBLER__

#include <stdint.h>
#include <stddef.h>
#include <arch/spinlock.h>
#include <sched/task.h>
#include <arch/percpu.h>

// ──────────────────────────────────────────────
//  Per-CPU data structure
//
//  One instance per logical CPU.  Accessed via
//  GS segment base (IA32_GS_BASE MSR).
//
//  IMPORTANT: field offsets 0 and 8 are
//  hardcoded in kernel/arch/x86_64/intr/entry.S:
//    offset 0  → self pointer (GS:0)
//    offset 8  → need_resched (GS:8)
//  Do NOT reorder or insert fields before these
//  without updating entry.S.
// ──────────────────────────────────────────────

#define PERCPU_NEED_RESCHED_OFFSET  8

struct tss_struct;

/* One load-balance candidate (remove-nr-cpus P3 §3.3.1): sched_balance()
 * sorts candidate source CPUs into a per-CPU preallocated buffer of
 * these before pulling, so the scheduling path performs zero heap
 * allocation and its stack usage is independent of the CPU count. */
struct sched_balance_cand {
    uint32_t cpu;
    uint32_t nr;
    uint32_t cap;
    uint32_t _pad;
    uint64_t load;
};

typedef struct percpu {
    // ── Assembly-accessed fields ──
    uint64_t self;              // offset 0: self-pointer (GS:0 loads this)
    uint64_t need_resched;      // offset 8: per-CPU reschedule flag
    // ── C-only fields ──
    uint32_t cpu_id;            // logical CPU ID (0 .. num_cpus-1)
    uint32_t arch_processor_id; // APIC ID (x86) / MPIDR_EL1 (aarch64)
    uint32_t online;            // 1 when CPU is fully initialized
    uint32_t scheduler_ok;      // per-CPU scheduler_initialized guard
    struct tss_struct *tss;     // this CPU's TSS (in GDT slot 7)
    void *tss_hw;               // architecture task-state base (TSS64_Table for BSP,
                                // the AP's dynamic x86_ap_boot_state::tss for APs)
    // ── IPI / TLB shootdown ──
    // (the legacy shootdown flag+ack counter pair was REMOVED in M3
    // Task 12 — superseded by the tlb_ack_gen generation counter in the
    // struct tail)
    // superseded by the tlb_ack_gen generation counter in the tail.)
    rbtree_root_t run_queue;
    struct task_struct *idle;
    uint64_t schedule_count;    // number of times schedule() ran
    uint64_t min_vruntime;      // per-CPU tracking of minimum vruntime
    spinlock_T rq_lock;          // protects rbtree operations
    uint32_t nr_running;         // count of tasks on runqueue (excl. idle)
    uint32_t preempt_count;     // local nesting depth, including IRQ spinlocks
    uint64_t watchdog_counter;  // incremented each timer tick, reset by schedule()
    uint64_t tsc_boot;          // TSC value after AP startup (for warp check)
    uint64_t tsc_sync_go;       // BSP→AP：发起 TSC 握手采样
    uint64_t tsc_sampled;       // AP→BSP：采样完成
    int64_t  tsc_offset;        // bsp_tsc - ap_tsc（BSP=0），clocksource_read_ns 用
    // ── P3 per-CPU state consolidation（remove-nr-cpus §3.3.1）──
    // 以前散在各文件的 per-CPU 静态数组并入 percpu_t，容量随动态表
    // 一起按 num_cpus 分配。x86 上 aarch64 专属槽位保持未用。
    uint32_t slab_lock_depth;   // slab.c 递归锁深度（原 slab_lock_depth[]）
    uint32_t sched_tick_started;   // aarch64 sched_tick：本核 tick 已启动
    uint32_t idle_balance_ticks;  // aarch64 sched_tick：idle balance 计拍
    uint32_t idle_balance_pending; // aarch64 sched_tick：待拉标志
    uint32_t balance_active;       // sched_balance 同核重入保护（运行期置位）
    struct sched_balance_cand *balance_cands; // sched_balance 候选缓冲（sched_balance_init 预分配）
    uintptr_t unwind_stack_base;   // aarch64 unwind：已发布的任务栈基址
    uint16_t irq_depth;            // hard-IRQ nesting depth (x86_64/aarch64 SSOT)
    uint16_t softirq_depth;        // softirq nesting depth (do_softirq SSOT)
    uint64_t user_live_ttbr0;      // aarch64 user_task：本核 live TTBR0_EL1 值
    uint64_t user_live_root_pa;    // aarch64 user_task：live root PA
    uint32_t user_live_asid;       // aarch64 user_task：live ASID
    uint32_t user_live_root_is_user; // aarch64 user_task：live root 是否用户根
    uint64_t syscall_rsp0;           // x86_64 SYSCALL: ring-0 stack top (mirrors tss->rsp0)
    uint64_t syscall_user_rsp;       // x86_64 SYSCALL: scratch user RSP while IF=0
    uint32_t cpu_capacity;           // normalized CPU capacity [1..1024] (0 => 1024)
    uint32_t cpu_arch_id;            // AArch64 MIDR_EL1[31:0] (0 on x86_64)
    // ── M3 shootdown foundations（Task 7）──
    // 这两个字段是结构体尾部：percpu_init() 的 memset 刻意不覆盖它们
    // （ipi_ready 的单次发布语义 — caller 经
    // ipi_ready_publish_and_count() 显式置位），见 percpu.c 的
    // _Static_assert。
    uint32_t ipi_ready;         // 一次发布：本核 IPI 通道就绪（Task 16+ 消费）
    uint32_t tlb_ack_gen;       // TLB shootdown 代计数器（Task 16+ 消费）
} percpu_t;

_Static_assert(offsetof(percpu_t, cpu_id) == PERCPU_CPU_ID_OFFSET,
               "assembly CPU ID offset must match percpu_t");
_Static_assert(offsetof(percpu_t, syscall_rsp0) == PERCPU_SYSCALL_RSP0_OFFSET,
               "assembly syscall_rsp0 offset must match percpu_t");
_Static_assert(offsetof(percpu_t, syscall_user_rsp) == PERCPU_SYSCALL_USER_RSP_OFFSET,
               "assembly syscall_user_rsp offset must match percpu_t");

/* Pin the M3 tail fields: percpu.c's memset wipes only
 * sizeof(percpu_t) - 8 bytes, so these must be the last 8 bytes. */
_Static_assert(offsetof(percpu_t, ipi_ready) == sizeof(percpu_t) - 8,
               "ipi_ready/tlb_ack_gen must be the percpu_t tail (memset skip)");
_Static_assert(offsetof(percpu_t, tlb_ack_gen) == sizeof(percpu_t) - 4,
               "tlb_ack_gen must follow ipi_ready");

/* P0-3: pin percpu_t byte size to PERCPU_DATA_SIZE so head.S and other
 * asm consumers stay in sync with the C struct. If a field is added
 * here without bumping PERCPU_DATA_SIZE (and updating head.S stride
 * sites), the kernel fails to build — exactly the regression the old
 * code's 3-place hardcoded 144 was prone to.
 *
 * Update procedure on legitimate growth:
 *   1. Add the field.
 *   2. Recompute sizeof(percpu_t).
 *   3. Update PERCPU_DATA_SIZE above.
 *   4. Update any asm site that loads by stride (aarch64
 *      secondary_entry.S computes tpidr as percpu_data_va +
 *      cpu_id * PERCPU_DATA_SIZE; x86_64 uses GS-relative addressing
 *      and has no stride site — head.S only dereferences the pointer).
 *   5. Re-run `make clean` before rebuilding (Makefile has no header
 *      dependency tracking for struct layout — see AGENTS.md gotcha).
 */
_Static_assert(sizeof(percpu_t) == PERCPU_DATA_SIZE,
               "percpu_t size drift; update PERCPU_DATA_SIZE and asm stride sites");

// Dynamic per-CPU table (initially points to static 1-slot bsp_boot_percpu)
extern percpu_t *percpu_data;

// Number of CPUs actually discovered from the firmware topology.
// Published by x86_64_boot_percpu() (kernel/arch/x86_64/smp/boot.c)
// AFTER percpu_install_gs(0) on the BSP, so num_cpus != 0 doubles as
// the BSP GS-readiness gate used by kernel/driver/keyboard.c.  All
// runtime loops must iterate over num_cpus.
extern uint32_t num_cpus;

// ── Per-CPU accessors ──────────────────────────────

// Return the current CPU's runtime percpu_t. The architecture accessor
// reads GS:0 on x86_64 or TPIDR_EL1 on AArch64; on AArch64 that register
// points to percpu_data[], not the separate aarch64_boot_percpu[] slots.
// The pointer may be installed before percpu_init() initializes this entry;
// do not read its fields until percpu_init() has completed on this core.
static inline percpu_t *this_cpu(void)
{
    return (percpu_t *)arch_this_cpu_ptr();
}

// Convenience: logical CPU ID of the executing core. Valid only after
// percpu_init() has completed for this core and its runtime pointer is
// installed; an unset architecture pointer is not a supported BSP check.
static inline uint32_t cpu_id(void)
{
    percpu_t *cpu = this_cpu();
    return cpu ? cpu->cpu_id : 0;
}

// ── Initialisation ─────────────────────────────────

// Install the static 1-slot bsp_boot_percpu for early BSP execution
// (non-instrumented for KASAN boot).
void percpu_init_bsp_early(void);

// Allocate the dynamic percpu_data table for discovered_cpus, migrate
// early BSP fields (tlb_ack_gen), and switch BSP GS/TPIDR_EL1 to slot 0.
int percpu_alloc_table(uint32_t discovered_cpus);

// Return the current allocated capacity of percpu_data (1 in early BSP stage).
uint32_t percpu_table_capacity(void);

// Set up percpu_data[cpu] with the given APIC ID.
// Does not install the runtime per-CPU pointer; call percpu_install_gs().
void percpu_init(uint32_t cpu, uint32_t apic_id);

// Install this CPU's runtime per-CPU pointer (GS base on x86_64,
// TPIDR_EL1 on AArch64). This makes this_cpu() point at the entry; callers
// may read per-CPU fields only after percpu_init() completes on this core.
void percpu_install_gs(uint32_t cpu);

#endif /* __ASSEMBLER__ */

#endif // _KERNEL_PERCPU_H
