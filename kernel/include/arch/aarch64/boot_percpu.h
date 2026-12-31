/* Minimal AArch64 boot per-CPU ABI, independent of runtime percpu_t and
 * scheduler state. These 48-byte slots are boot/SMP coordination records;
 * they are not the runtime percpu_data[] array installed in TPIDR_EL1.
 * The low .boot.bss slots are readable before MMU-on and retain their
 * identity VA afterward. Benchmark state lives in high-half .bss and
 * is only accessed after MMU-on.
 */

#ifndef _ARCH_AARCH64_BOOT_PERCPU_H
#define _ARCH_AARCH64_BOOT_PERCPU_H

#include <stdint.h>
#include <stddef.h>
#include <arch/cpu.h>   /* arch_this_cpu_ptr */
#include <arch/aarch64/boot_offsets.h>
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/spinlock.h> /* spinlock_T */

/* Per-CPU data used from boot through SMP bring-up (see spec §2.6).
 * Use plain unsigned types so the layout matches the C ABI the assembler
 * (head.S) expects: 64-bit self pointer, 32-bit cpu_id, then mpidr, etc. */
typedef struct aarch64_boot_percpu {
    uint64_t self_pa;    /* offset 0:  this slot's physical address    */
    uint32_t cpu_id;     /* offset 8:  logical CPU id (BSP=0)         */
    uint32_t pad0;
    uint64_t mpidr;      /* offset 16: full MPIDR_EL1 (PSCI target)   */
    uint64_t stack_pa;   /* offset 24: top of this CPU's boot stack   */
    uint32_t online;     /* offset 32: AP-only init ACK (BSP excepted) */
    uint32_t go;         /* offset 36: BSP command, 0 wait/1 test/2 idle */
    uint64_t entry_va;   /* offset 40: unified AP C entry (high half) */
} aarch64_boot_percpu_t;

_Static_assert(sizeof(aarch64_boot_percpu_t) == AARCH64_BOOT_PERCPU_SIZE,
               "boot slot stride differs from assembly");
#define BOOT_OFFSET_ASSERT(field, constant) \
    _Static_assert(offsetof(aarch64_boot_percpu_t, field) == constant, \
                   "boot slot " #field " differs from assembly")
BOOT_OFFSET_ASSERT(self_pa, AARCH64_BOOT_SELF_OFFSET);
BOOT_OFFSET_ASSERT(cpu_id, AARCH64_BOOT_CPU_ID_OFFSET);
BOOT_OFFSET_ASSERT(mpidr, AARCH64_BOOT_MPIDR_OFFSET);
BOOT_OFFSET_ASSERT(stack_pa, AARCH64_BOOT_STACK_OFFSET);
BOOT_OFFSET_ASSERT(online, AARCH64_BOOT_ONLINE_OFFSET);
BOOT_OFFSET_ASSERT(go, AARCH64_BOOT_GO_OFFSET);
BOOT_OFFSET_ASSERT(entry_va, AARCH64_BOOT_ENTRY_OFFSET);
#undef BOOT_OFFSET_ASSERT

/* Low-address boot descriptor published once by the BSP before the
 * first PSCI CPU_ON (P4 Task 10).  The AP dereferences it with the MMU
 * off; every pointer field is a physical address in the TTBR0 boot
 * identity map.  Defines the admitted CPU capacity explicitly, so no
 * compile-time capacity alias is needed. */
typedef struct aarch64_ap_boot_desc {
    uint32_t cpu_count;
    uint32_t reserved;
    uint64_t mpidr_table_pa;
    uint64_t boot_percpu_pa;
    uint64_t boot_stacks_pa;
    uint64_t percpu_data_va;
    uint64_t runtime_ttbr1_pa;
} aarch64_ap_boot_desc_t;

_Static_assert(sizeof(aarch64_ap_boot_desc_t) == AARCH64_AP_DESC_SIZE,
               "AP boot descriptor size differs from assembly");
#define AP_DESC_ASSERT(field, constant) \
    _Static_assert(offsetof(aarch64_ap_boot_desc_t, field) == constant, \
                   "AP boot descriptor " #field " differs from assembly")
AP_DESC_ASSERT(cpu_count, AARCH64_AP_DESC_CPU_COUNT_OFF);
AP_DESC_ASSERT(mpidr_table_pa, AARCH64_AP_DESC_MPIDR_TABLE_OFF);
AP_DESC_ASSERT(boot_percpu_pa, AARCH64_AP_DESC_BOOT_PERCPU_OFF);
AP_DESC_ASSERT(boot_stacks_pa, AARCH64_AP_DESC_BOOT_STACKS_OFF);
AP_DESC_ASSERT(percpu_data_va, AARCH64_AP_DESC_PERCPU_DATA_VA_OFF);
AP_DESC_ASSERT(runtime_ttbr1_pa, AARCH64_AP_DESC_RUNTIME_TTBR1_OFF);
#undef AP_DESC_ASSERT

_Static_assert(AARCH64_BOOT_AFFINITY_MASK == AARCH64_MPIDR_AFFINITY_MASK,
               "boot affinity mask mismatch");
_Static_assert(AARCH64_BOOT_STACK_SIZE == (1U << AARCH64_BOOT_STACK_SHIFT),
               "boot stack stride mismatch");

/* Low identity addresses for the boot slots: use in high-half C without a
 * VA alias. These are boot-coordination addresses, never the runtime
 * TPIDR_EL1 per-CPU pointer. */
uint64_t aarch64_percpu_slot_addr(uint32_t cpu_id);
uint64_t aarch64_boot_stack_top_addr(uint32_t cpu_id);
uint64_t aarch64_bsp_boot_stack_top_addr(void);
uint64_t aarch64_ap_boot_desc_addr(void);
uint64_t aarch64_boot_page_tables_addr(void);
uint64_t aarch64_boot_page_tables_end_addr(void);
uint64_t secondary_start_addr(void);

/* BSP-only, once, after shared test initialization and before any CPU_ON.
 * Allocates the boot slot/MPIDR/stack pages in the TTBR0 identity map,
 * fills the descriptor and every slot, cleans to PoC and DSBs before the
 * caller may issue CPU_ON.  Returns -1 for invalid input, allocation
 * failure, out-of-window metadata or repeated publication; none of those
 * paths issues a CPU_ON. */
int aarch64_smp_publish_boot(const struct aarch64_topology *topology,
                             uint64_t entry_va);

/* The one low-address descriptor the BSP fills and every AP reads. */
extern aarch64_ap_boot_desc_t aarch64_ap_boot_desc;

/* The BSP's own boot stack, decoupled from the dynamically allocated AP
 * boot stacks.  Lives in `.boot.bss` (low VMA = LMA, identity mapped). */
extern uint8_t aarch64_bsp_boot_stack[AARCH64_BOOT_STACK_SIZE];

/* Slot in `.boot.bss` where BSP parks `dtb_base` after clearing .bss.
 * head.S writes x19 here so that the kernel_main boot path can reload it (x0 is
 * clobbered by the high-half C trampoline). */
extern uint64_t aarch64_dtb_slot;

/* ── Benchmark shared state (spec §2.1 v11) ─────────────────────
 *
 * The participating CPUs access this state in high-half .bss after
 * MMU-on. Release/acquire ordering on
 * per-slot online/go and benchmark_done[] is provided by stlr/ldar (see
 * the accessor helpers below), not by `volatile` alone.
 */
extern spinlock_T        bench_lock;
/* Storage follows the admitted topology (P4 Task 12): allocated once by
 * the BSP before the first CPU_ON, never indexed past benchmark_capacity. */
extern volatile uint32_t *benchmark_done;  /* each core writes 1 */
extern uint32_t           benchmark_capacity;
extern volatile uint32_t benchmark_total;  /* non-atomic counter */
int benchmark_state_init(uint32_t cpus);   /* BSP-only, before CPU_ON */

static inline void bench_done_set(uint32_t cpu_id, uint32_t v) {
    __asm__ __volatile__("stlr %w0, [%1]" :: "r"(v), "r"(&benchmark_done[cpu_id]) : "memory");
}
static inline uint32_t bench_done_get(uint32_t cpu_id) {
    uint32_t v;
    __asm__ __volatile__("ldar %w0, [%1]" : "=r"(v) : "r"(&benchmark_done[cpu_id]) : "memory");
    return v;
}

/* Release-store / acquire-load helpers (spec §2.1: must NOT be plain
 * volatile writes; need stlr / ldar for cross-core memory ordering). */
/* Boot/SMP protocol access only. The returned low-identity pointer addresses
 * aarch64_boot_percpu_t, never the runtime percpu_t selected by TPIDR_EL1.
 * Keep accesses phase-appropriate; install/use this_cpu() for runtime state. */
static inline aarch64_boot_percpu_t *boot_slot(uint32_t cpu_id) {
    uint64_t pa = aarch64_percpu_slot_addr(cpu_id);
#ifdef __aarch64__
    if (pa < UINT64_C(0xffff000000000000))
        pa += UINT64_C(0xffff000000000000);
#endif
    return (aarch64_boot_percpu_t *)(uintptr_t)pa;
}
static inline void boot_online_set(uint32_t cpu_id) {
    __asm__ __volatile__("stlr %w0, [%1]" :: "r"(1U), "r"(&boot_slot(cpu_id)->online) : "memory");
}
static inline uint32_t boot_online_get(uint32_t cpu_id) {
    uint32_t v;
    __asm__ __volatile__("ldar %w0, [%1]" : "=r"(v) : "r"(&boot_slot(cpu_id)->online) : "memory");
    return v;
}
static inline void boot_go_set(uint32_t cpu_id, uint32_t v) {
    __asm__ __volatile__("stlr %w0, [%1]" :: "r"(v), "r"(&boot_slot(cpu_id)->go) : "memory");
}
static inline uint32_t boot_go_get(uint32_t cpu_id) {
    uint32_t v;
    __asm__ __volatile__("ldar %w0, [%1]" : "=r"(v) : "r"(&boot_slot(cpu_id)->go) : "memory");
    return v;
}

#endif /* _ARCH_AARCH64_BOOT_PERCPU_H */
