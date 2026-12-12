/* Early boot metadata.
 *
 * The BSP owns a single static boot stack in `.boot.bss`.  Everything
 * indexed by CPU (boot slots, MPIDR table, AP boot stacks) is allocated
 * by aarch64_smp_publish_boot() in the TTBR0 identity map and published
 * through the low-address aarch64_ap_boot_desc (P4 Task 10); no
 * compile-time CPU-capacity arrays remain on this path.
 *
 * Benchmark shared state stays in high-half .bss: it is only touched by
 * code running with the MMU on.
 */

#include <arch/cpu.h>
#include <arch/aarch64/boot_percpu.h>
#include <memory/slab.h>               /* kzalloc: dynamic benchmark state */

__attribute__((section(".boot.bss"), aligned(16)))
uint8_t aarch64_bsp_boot_stack[AARCH64_BOOT_STACK_SIZE];

/* The low-address AP boot descriptor: filled exactly once by the BSP
 * before the first PSCI CPU_ON.  `.boot.data` keeps VMA = LMA in the
 * boot segment, so the identity-mapped physical address the AP reads is
 * this object's link address. */
__attribute__((section(".boot.data"), aligned(8)))
aarch64_ap_boot_desc_t aarch64_ap_boot_desc;

/* M1 runtime root PA and the page-table probe scratch values: low
 * `.boot.bss` so the low-path asm helpers can address them with a
 * literal load (high-half C would be out of ADRP range). */
__attribute__((section(".boot.bss"), aligned(8)))
uint64_t runtime_ttbr1_pa;
__attribute__((section(".boot.bss"), aligned(8)))
uint64_t pt_probe_pa;
__attribute__((section(".boot.bss"), aligned(8)))
uint64_t pt_probe_expected;

/* ── Benchmark shared state (spec §2.1 v11) ──────────────────────────
 *
 * All four cores increment benchmark_total INSIDE bench_lock (the
 * critical-section contents of an exclusive acquire/release cycle).
 * `volatile` alone does NOT give cross-core release/acquire — the
 * boot_go_set / bench_done_set / bench_done_get helpers in
 * arch/aarch64/boot_percpu.h use stlr / ldar for that.
 *
 * These variables live in NORMAL `.bss` (high half), NOT `.boot.bss`,
 * because they are only read/written by code running with MMU ON.  The
 * compiler can therefore reference them with the standard adrp/add
 * sequence from high-half C code; no asm helpers needed.
 */
__attribute__((aligned(8)))
spinlock_T bench_lock;

/* Storage is allocated for the ADMITTED CPU count once the topology is
 * frozen (P4 Task 12); nothing reads it before benchmark_state_init(). */
volatile uint32_t *benchmark_done;
uint32_t benchmark_capacity;

__attribute__((aligned(4)))
volatile uint32_t benchmark_total;

int benchmark_state_init(uint32_t cpus)
{
    if (cpus == 0u) return -1;
    if (benchmark_capacity >= cpus && benchmark_done != NULL)
        return 0;
    volatile uint32_t *slot = kzalloc((size_t)cpus * sizeof(*slot));
    if (slot == NULL) return -1;
    volatile uint32_t *old = benchmark_done;
    benchmark_done = slot;
    benchmark_capacity = cpus;
    if (old != NULL)
        kfree((void *)old);
    return 0;
}
