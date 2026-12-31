// kernel/arch/x86_64/smp/boot.c
//
// x86_64 SMP bring-up helpers — extracted from kernel/core/main.c
// as part of the kernel-main refactor (Task 5).
//
// Owns the per-CPU construction phase that previously lived inline in
// kernel_main:
//
//   x86_64_boot_percpu() — single-CPU MADT traversal over the COMPLETE
//                          bootable candidate set, percpu_init() per
//                          enabled APIC entry, BSP (cpu_idx==0) TSS/
//                          tss_hw/GS/online writes in that exact order,
//                          and the num_cpus publication only AFTER the
//                          loop completes.  The "publish at end" ordering
//                          matters: AP spin-ups in the next stage read
//                          num_cpus to know how many APs to start.
//                          Capacity is bounded by the xAPIC ID space
//                          (IDs 0..254 are addressable; >= 0xFF is
//                          rejected by the MADT parser), never by a
//                          compile-time CPU-count macro.
//
// The stage-8 AP bring-up is the unified kernel/core/smp.c
// arch_boot_aps() since the SMP boot unification (spec 2026-11-19);
// the x86_64 side of it lives in smp/smp.c (arch/smp.h strong
// overrides).

#include <arch/x86_64/smp_boot.h>
#include <arch/boot.h>
#include <selftest/result.h>
#include <core/selftest.h>

#include <stdint.h>

#include <percpu/percpu.h>
#include <core/panic.h>
#include <arch/x86_64/tss.h>
#include <arch/x86_64/apic.h>
#include <intr/ipi.h>         /* IPI_VECTOR_TLB */
#include <driver/serial.h>
#include <core/printk.h>
#include <sync/lockdep.h>
#include <log/log.h>
#include <arch/x86_64/task_arch.h>
#include <time/clockevent.h>
#include <sched/accounting.h>
#include <sched/internal.h>
#include <memory/tlb.h>
#include <arch/x86_64/vmm.h>
#include <core/boot_failure.h>
#include <subsys/subsys.h>
#include <arch/subsys.h>
#include <arch/x86_64/platform/boot_irq.h>
#include <arch/cpu.h>
#include <arch/irq.h>
#include <core/assert.h>

// ── M3 Task 12: ipi_ready publication (x86 side) ─────────
// Mirrors aarch64's ipi_ready_publish_and_count (vmm_gate.c): a CPU must
// only be a TLB-shootdown target (ipi_ready ∧ online in
// build_target_mask_excl_self) after its IDT carries the IPI handler and
// its IRQs are unmasked — otherwise a broadcast IPI would arrive with
// IF=0, never be acked, and the initiator would spin to its FATAL
// timeout.  x86 has NO smp_starting gate: publication happens directly
// at the two points below.

static int x86_irqs_enabled(void)
{
    arch_irq_state_t flags = arch_local_irq_save();
    arch_local_irq_restore(flags);
    return (flags & (1UL << 9)) != 0;   /* RFLAGS.IF */
}

void ipi_ready_publish_bsp(void)
{
    /* Handler table entry for vector 0x40 is written by ipi_init()
     * (smp_boot_aps) — publishing before that would ack nothing. */
    ASSERT(intr_handler_table[IPI_VECTOR_TLB] != 0);
    ASSERT(this_cpu() == &percpu_data[0]);
    /* BOOT-1: ipi_ready=1 ⇒ online=1 (spec §4 invariant 4). */
    ASSERT(__atomic_load_n(&percpu_data[0].online, __ATOMIC_ACQUIRE) == 1);
    ASSERT(x86_irqs_enabled());
    __atomic_store_n(&percpu_data[0].ipi_ready, 1, __ATOMIC_RELEASE);
}

void ipi_ready_publish_ap(uint32_t cpu)
{
    ASSERT(cpu < num_cpus);
    /* BOOT-1: ipi_ready=1 ⇒ online=1 (spec §4 invariant 4). */
    ASSERT(__atomic_load_n(&percpu_data[cpu].online, __ATOMIC_ACQUIRE) == 1);
    ASSERT(x86_irqs_enabled());
    __atomic_store_n(&percpu_data[cpu].ipi_ready, 1, __ATOMIC_RELEASE);
}

void x86_64_boot_percpu(void)
{
    /* BOOT-2: construct exactly once.  The x86 boot calls this right
     * after phase 3 (before any device IRQ can be enabled); any later
     * call must go through the verify-only late facade. */
    if (num_cpus != 0) {
        log_warn("percpu: already constructed (num_cpus=%u); ignoring "
                 "repeat call\n", num_cpus);
        return;
    }
    uint32_t bsp_apic_id = lapic_read(LAPIC_ID) >> 24;
    uint32_t bsp_idx = UINT32_MAX;
    for (uint32_t i = 0; i < apic_info.lapic_count; i++) {
        if (!madt_lapic_bootable(apic_info.lapics[i].flags))
            continue;
        if (apic_info.lapics[i].apic_id == bsp_apic_id) {
            bsp_idx = i;
            break;
        }
    }
    if (bsp_idx == UINT32_MAX) {
        kpanic("percpu: BSP LAPIC ID %u not found in MADT\n", bsp_apic_id);
    }

    /* xAPIC IDs are 8-bit and 0xFF is the broadcast/reserved value, so at
     * most 255 distinct logical CPUs are addressable (spec §4 P4 row).
     * Accept the complete bootable MADT set; the parser already rejected
     * duplicates and IDs >= 0xFF. */
    enum { X86_XAPIC_MAX_BOOT_CPUS = 255u };
    uint32_t boot_cpus = 1u;
    for (uint32_t i = 0; i < apic_info.lapic_count; i++) {
        if (i == bsp_idx || !madt_lapic_bootable(apic_info.lapics[i].flags))
            continue;
        boot_cpus++;
    }
    if (boot_cpus > X86_XAPIC_MAX_BOOT_CPUS) {
        kpanic("SMP: bootable CPU count %u exceeds xAPIC capacity %u\n",
               boot_cpus, (unsigned)X86_XAPIC_MAX_BOOT_CPUS);
    }
    if (percpu_alloc_table(boot_cpus) != 0) {
        kpanic("SMP: failed to allocate percpu_data\n");
    }

    percpu_init(0, apic_info.lapics[bsp_idx].apic_id);
    percpu_data[0].tss = &init_tss;
    percpu_data[0].tss_hw = x86_task_boot_state();
    /* percpu_alloc_table() above already installed the BSP GS base at
     * the table switch — the single install of BOOT-1 construction
     * (pinned as "exactly once" by test_boot_irq_context). */
    /* BOOT-1: the BSP's own runtime online publication is the
     * ONLY place besides the AP paths where online is written.
     * percpu_init() deliberately leaves it 0 — a constructed
     * CPU is not a running CPU (spec §5.1). */
    __atomic_store_n(&percpu_data[0].online, 1, __ATOMIC_RELEASE);
    log_info("percpu: BSP  (cpu=%u, apic_id=%u) online\n",
             0U, apic_info.lapics[bsp_idx].apic_id);

    uint32_t cpu_idx = 1;
    for (uint32_t i = 0; i < apic_info.lapic_count; i++) {
        if (i == bsp_idx || !madt_lapic_bootable(apic_info.lapics[i].flags))
            continue;

        /* boot_cpus was counted from the same bootable set above, so this
         * guard is purely defensive (never truncates a valid topology). */
        if (cpu_idx >= boot_cpus)
            break;

        percpu_init(cpu_idx, apic_info.lapics[i].apic_id);
        log_info("percpu: AP   (cpu=%u, apic_id=%u) registered\n",
                 cpu_idx, apic_info.lapics[i].apic_id);
        cpu_idx++;
    }
    log_info("percpu: %u CPU(s) registered (%u in MADT)\n",
             cpu_idx, apic_info.lapic_count);
    num_cpus = cpu_idx;
    if (sched_init_bsp_cpumask(num_cpus) != 0)
        kpanic("SMP: failed to allocate BSP cpumask\n");
    if (tlb_shootdown_init(num_cpus) != 0)
        kpanic("SMP: failed to allocate TLB shootdown buffers\n");
    if (sched_balance_init(num_cpus) != 0)
        kpanic("SMP: failed to allocate balance buffers\n");
}

void arch_boot_smp_prepare(void)
{
    // Monitor plan Task 2: initialize the per-CPU tick accounting ONCE,
    // here, BEFORE tick_start(): GS/percpu are already usable (BSP's
    // percpu_install_gs(0) ran in x86_64_boot_percpu) and the APs are
    // not up yet.  Until sched_accounting_init() release-publishes
    // accounting_ready, early tick interrupts (the PIT may already be
    // armed) stay inert in sched_account_tick() and never touch the
    // still-zeroed usage spinlocks.
    sched_accounting_init();

    // 显式启动 tick 源：GS base 已装（x86_64_boot_percpu 中的
    // percpu_install_gs(0)），this_cpu() 可用。tick_start 先掩 PIT
    // 再启 LAPIC，失败回退 PIT。
    tick_start();
}

/* arch_boot_aps() (stage 8 AP bring-up + subsys_prepare_cpus) is the
 * unified kernel/core/smp.c orchestrator since the SMP boot unification
 * (spec 2026-11-19); the x86_64 backend implements the arch/smp.h
 * strong overrides in smp/smp.c. */

// ── Boot Facade Strong Overrides ─────────────────────────────

void arch_boot_percpu(void)
{
    if (num_cpus != 0) {
        if (__atomic_load_n(&percpu_data[0].online, __ATOMIC_ACQUIRE) != 1 ||
            percpu_data[0].self != (uint64_t)&percpu_data[0]) {
            kpanic("BOOT-2: late percpu verify failed\n");
        }
        return;
    }
    x86_64_boot_percpu();
    x86_boot_irq_context_prepare();
}

void arch_boot_runtime(void)
{
    int rc = x86_vmm_unmap_low_identity();
    if (rc != 0)
        boot_failure_stop("runtime", "vmm-low-unmap", rc, 4, 0);
    log_info("[vmm] low identity map cleared\n");
}

void arch_post_smp_selftest(void)
{
#ifdef CONFIG_KERNEL_LOCKDEP
    (void)lockdep_run_boot_selftest();
#endif
#ifdef OS01_SELFTEST
    serial_printk("[selftest] running built-in tests...\n");
    /* The SMP-only late cases (x86_fork_truncate, sched_scan_wake)
     * register at num_cpus >= 2; P4 Task 12b's last-CPU producer
     * registers itself only above the historical 8-core gate; the
     * declared selection must follow. */
    unsigned int expected_late = arch_selftest_expected_late();
    if (num_cpus >= 2U)
        expected_late += 2;
    if (num_cpus > 8U)
        expected_late++;
    selftest_begin_run(expected_late);
    selftest_run_all();
    serial_printk("[selftest] done\n");
#endif
}

