/* BSP publication for firmware-managed PSCI secondaries.
 *
 * All per-CPU metadata uses its low identity VA, before and after MMU-on.
 * Initialize and clean once before the first CPU_ON; afterward the coherent
 * online/go fields belong to the release/acquire ACK/command protocol.
 *
 * Unified SMP boot (spec 2026-11-19): this file implements the
 * arch/smp.h strong overrides for aarch64 — arch_smp_boot_aps (single
 * entry, Fail-Closed, no degraded continuation), arch_smp_last_status,
 * and the four AP lifecycle hooks driven by kernel/core/smp.c's
 * smp_ap_common_entry state machine.
 */
#include <stdint.h>
#include <errno.h>
#include <string.h>
#include <selftest/ktest.h>
#include <memory/slab.h>
#include <memory/pmm.h>
#include <memory/memory.h>
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/ap_boot_plan.h>
#include <arch/aarch64/page_table_selftest.h>
#include <stdbool.h>
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/psci.h>
#include <arch/smp.h>
#include <arch/aarch64/smp.h>
#include <arch/aarch64/smp_boot_core.h>
#include <arch/aarch64/ap_work.h>
#include <arch/aarch64/ap_sched.h>
#include <arch/aarch64/ipi.h>     /* gic_target_bit_init (M3 Task 8) */
#include <arch/aarch64/vmm_gate.h>/* ipi_ready_publish_and_count (Task 7) */
#include <arch/irq.h>
#include <arch/aarch64/boot_log.h>
#include <arch/aarch64/boot_percpu.h>
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/reg.h>
#include <arch/aarch64/capacity.h>
#include <percpu/percpu.h>

static bool boot_published;

/* Recent arch_smp_boot_aps() diagnostic snapshot (arch/smp.h contract). */
static struct arch_smp_boot_status a64_smp_status;

const struct arch_smp_boot_status *arch_smp_last_status(void)
{
    return &a64_smp_status;
}

/* Fill the progress fields (requested / online / online_mask) with the
 * real state observed at this point.  The failure triple is written by
 * arch_smp_status_fail() and never resets these three.
 *
 * online counts the CPUs this bring-up attempt confirmed online: the
 * BSP anchors the attempt (online=1, bit 0) once the request passed
 * validation, and each AP is counted once its boot ACK is observed by
 * the BSP.  A request rejected before the attempt started reports
 * online=0 — nothing was brought up by it. */
static void a64_smp_status_progress(uint32_t requested,
                                    uint32_t online, uint64_t online_mask)
{
    a64_smp_status.requested = requested;
    a64_smp_status.online = online;
    if (a64_smp_status.online_mask.bits != NULL) {
        cpumask_zero(&a64_smp_status.online_mask);
        for (uint32_t id = 0; id < 64u && id < num_cpus; ++id) {
            if (online_mask & (1ULL << id))
                cpumask_set(id, &a64_smp_status.online_mask);
        }
    }
}

static void a64_smp_status_progress_mask(uint32_t requested,
                                         uint32_t online,
                                         const cpumask_t *mask)
{
    a64_smp_status.requested = requested;
    a64_smp_status.online = online;
    if (a64_smp_status.online_mask.bits != NULL && mask && mask->bits != NULL)
        cpumask_copy(&a64_smp_status.online_mask, mask);
}

/* Record a failed AP bring-up and hand the negative errno to the
 * caller; the unified Fail-Closed stop (log + boot_failure_stop) is
 * owned by kernel/core/smp.c::smp_boot_fail.
 *
 * The three progress fields keep the values the caller observed at the
 * failure point — they already carry the real state.  The failure
 * triple goes through the arch-neutral helper so both architectures
 * record a failure the same way. */
static int a64_smp_fail(uint32_t cpu, enum smp_boot_stage stage,
                        int32_t arch_rc, int ret)
{
    arch_smp_status_fail(&a64_smp_status, cpu, stage, arch_rc);
    return ret;
}

static void clean_to_poc(uint64_t start, uint64_t end, uint64_t line_size)
{
    if (start < (uint64_t)ARCH_PAGE_OFFSET) {
        start = (uint64_t)(uintptr_t)Phy_To_Virt(start);
        end = (uint64_t)(uintptr_t)Phy_To_Virt(end);
    }
    uint64_t line = start & ~(line_size - 1);
    for (; line < end; line += line_size) {
        __asm__ __volatile__("dc cvac, %0" :: "r"(line) : "memory");
    }
}

/* One 2 MiB PMM frame holds every boot slot plus the MPIDR table; a
 * second holds the contiguous AP boot stacks (4 KiB stride).  Both are
 * requested inside the TTBR0 boot identity map [0, BOOT_MAP_END), so an
 * AP with the MMU off can read them through their physical address. */
static int boot_meta_alloc(uint32_t cpu_count, uint64_t *meta_pa,
                           uint64_t *stacks_pa)
{
    if (!aarch64_ap_meta_fits(cpu_count))
        return -1;

    struct Page *meta = alloc_pages_in_range(ZONE_NORMAL, 1, 0, 0,
                                             AARCH64_BOOT_MAP_END);
    if (!meta)
        return -1;
    struct Page *stacks = alloc_pages_in_range(ZONE_NORMAL, 1, 0, 0,
                                               AARCH64_BOOT_MAP_END);
    if (!stacks) {
        free_pages(meta, 1);
        return -1;
    }
    /* The allocator bound is not enough on its own: verify the returned
     * frames really are inside the boot identity map before publishing
     * any physical address to an MMU-off AP. */
    if (!aarch64_ap_identity_range_ok(meta->phy_address,
                                      AARCH64_AP_META_FRAME_SIZE) ||
        !aarch64_ap_identity_range_ok(stacks->phy_address,
                                      AARCH64_AP_META_FRAME_SIZE)) {
        free_pages(stacks, 1);
        free_pages(meta, 1);
        return -1;
    }
    *meta_pa = meta->phy_address;
    *stacks_pa = stacks->phy_address;
    return 0;
}

int aarch64_smp_publish_boot(const struct aarch64_topology *topology,
                             uint64_t entry_va)
{
    uint64_t bsp, ctr;
    __asm__ __volatile__("mrs %0, mpidr_el1" : "=r"(bsp));
    bsp &= AARCH64_MPIDR_AFFINITY_MASK;
    if (boot_published || !entry_va || !topology || !topology->cpu_count ||
        topology->mpidr[0] != bsp) {
        return -1;
    }

    uint32_t count = topology->cpu_count;
    uint64_t slots_pa = 0, stacks_pa = 0;
    if (boot_meta_alloc(count, &slots_pa, &stacks_pa) != 0)
        return -1;

    size_t slot_bytes = (size_t)count * sizeof(aarch64_boot_percpu_t);
    uint64_t mpidr_pa = aarch64_ap_mpidr_pa(slots_pa, count);
    size_t mpidr_bytes = (size_t)count * sizeof(uint64_t);

    aarch64_boot_percpu_t *slots =
        (aarch64_boot_percpu_t *)(uintptr_t)Phy_To_Virt(slots_pa);
    uint64_t *mpidrs = (uint64_t *)(uintptr_t)Phy_To_Virt(mpidr_pa);
    memset((void *)slots, 0, slot_bytes);
    memset(mpidrs, 0, mpidr_bytes);

    /* The parser already put the BSP first.  Assembly consumes this same
     * order and verifies context_id against both the slot and MPIDR
     * table.  Slots are never repurposed after publication. */
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t mpidr = topology->mpidr[i];
        slots[i].self_pa = aarch64_ap_slot_pa(slots_pa, i);
        slots[i].cpu_id = i;
        slots[i].pad0 = 0;
        slots[i].mpidr = mpidr;
        slots[i].stack_pa = i == 0
            ? aarch64_bsp_boot_stack_top_addr()
            : aarch64_ap_stack_top_pa(stacks_pa, i);
        slots[i].online = i == 0 ? 1 : 0;
        slots[i].go = AARCH64_BOOT_GO_WAIT;
        slots[i].entry_va = entry_va;
        mpidrs[i] = mpidr;
    }

    /* Publish the one descriptor the AP reads with the MMU off. */
    uint64_t desc_pa = aarch64_ap_boot_desc_addr();
    aarch64_ap_boot_desc_t *desc =
        (aarch64_ap_boot_desc_t *)(uintptr_t)Phy_To_Virt(desc_pa);
    uint64_t runtime_root =
        *(uint64_t *)(uintptr_t)Phy_To_Virt(aarch64_runtime_root_address());
    if (!runtime_root || (runtime_root & 0xfffu))
        return -1;
    desc->cpu_count = count;
    desc->reserved = 0;
    desc->mpidr_table_pa = mpidr_pa;
    desc->boot_percpu_pa = slots_pa;
    desc->boot_stacks_pa = stacks_pa;
    desc->percpu_data_va = (uint64_t)(uintptr_t)percpu_data;
    desc->runtime_ttbr1_pa = runtime_root;

    /* CTR_EL0.DminLine gives log2(words per smallest data cache line).
     * APs begin with caches/MMU off, so release stores alone cannot publish
     * these initial writes to them. Clean actual ranges to PoC, then DSB
     * SY before the caller is allowed to issue its first CPU_ON. */
    __asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr));
    uint64_t line_size = UINT64_C(4) << ((ctr >> 16) & 0xf);
    clean_to_poc(aarch64_boot_page_tables_addr(),
                 aarch64_boot_page_tables_end_addr(), line_size);
    clean_to_poc(desc_pa, desc_pa + sizeof(*desc), line_size);
    clean_to_poc(slots_pa, slots_pa + slot_bytes, line_size);
    clean_to_poc(mpidr_pa, mpidr_pa + mpidr_bytes, line_size);
    clean_to_poc(stacks_pa,
                 stacks_pa + (uint64_t)count * AARCH64_BOOT_STACK_SIZE,
                 line_size);
    uint64_t empty_ttbr0 = aarch64_empty_ttbr0_pa();
    clean_to_poc(empty_ttbr0, empty_ttbr0 + 4096u, line_size);
    aarch64_publish_cache_ranges(clean_to_poc,line_size);
    __asm__ __volatile__("dsb sy" ::: "memory");
    boot_published = true;
    return 0;
}

/* Preserve the frozen result for post-boot debugger diagnostics too. */
static struct smp_boot_result boot_result;
static cpumask_t a64_accepted_mask_storage;
static const cpumask_t *a64_accepted_mask_published;

/* The frozen boot ACK mask.  arch_smp_boot_aps publishes it exactly once
 * (release store) BEFORE any AP can poll the release gate; readers
 * acquire.  There is deliberately no lazy-init fallback: an unwritten
 * static result must never be returned. */
const cpumask_t *aarch64_smp_accepted_mask(void)
{
    return __atomic_load_n(&a64_accepted_mask_published, __ATOMIC_ACQUIRE);
}

static uint64_t boot_counter(void *ctx)
{
    (void)ctx;
    return arch_cycle_counter();
}

static int32_t boot_cpu_on(void *ctx, uint64_t mpidr, uint64_t entry, uint64_t id)
{
    (void)ctx;
    return psci_cpu_on(mpidr, entry, id);
}

static uint32_t boot_online(void *ctx, uint32_t id)
{
    (void)ctx;
    return boot_online_get(id);
}

static void boot_command(void *ctx, uint32_t id, uint32_t command)
{
    (void)ctx;
    boot_go_set(id, command);
}

static void boot_relax(void *ctx)
{
    (void)ctx;
    arch_cpu_pause();
}

/* Success-only summary; the unified Fail-Closed policy has no DEGRADED
 * shape to report (spec 2026-11-19 §4.2.3). */
static void log_summary(uint32_t requested, uint32_t online)
{
    log_info("[smp] requested=");
    kputu(requested);
    log_info(" online=");
    kputu(online);
    log_info(" status=PASS\n");
}

/* Start-sequence seam (P4 Task 10): the pre-PSCI reservation, the
 * low-address publication and the runner that may issue CPU_ON are
 * driven through aarch64_smp_start_sequence() so the host fixture can
 * assert that a reservation/publication failure never reaches CPU_ON. */
struct a64_start_ctx {
    const struct aarch64_topology *topology;
    uint64_t entry;
    uint64_t hz;
    const struct smp_boot_ops *ops;
    struct smp_boot_result *result;
    struct smp_boot_topology_view *topo_view;
};

static uint32_t a64_no_ack_cpu(void)
{
    return KTEST_FAILPOINT("aarch64.smp.no_ack") ? 1u : 0u;
}

static int a64_start_publish(void *ctx, uint32_t cpu_count)
{
    struct a64_start_ctx *c = ctx;
    (void)cpu_count;
    if (aarch64_smp_publish_boot(c->topology, c->entry) != 0)
        return -EIO;
    if (KTEST_FAILPOINT("aarch64.m1.ap_bad_root")) {
        /* Deliberate fault: the AP must come up on a broken runtime root. */
        uint64_t root_cell = aarch64_runtime_root_address();
        *(volatile uint64_t *)(uintptr_t)Phy_To_Virt(root_cell) = 0;
        uint64_t ctr;
        __asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr));
        uint64_t line_size = UINT64_C(4) << ((ctr >> 16) & 0xf);
        clean_to_poc(root_cell, root_cell + sizeof(uint64_t), line_size);
        __asm__ __volatile__("dsb sy" ::: "memory");
    }
    return 0;
}

static int a64_start_boot_run(void *ctx)
{
    struct a64_start_ctx *c = ctx;
    return smp_boot_run(c->topo_view, secondary_start_addr(), c->hz, c->ops,
                        c->result);
}

int arch_smp_boot_aps(uint32_t cpu_count, arch_smp_ap_entry_t entry,
                      struct percpu *per_cpu_data)
{
    /* The secondary entry and kernel/percpu/percpu.c index the global
     * percpu_data[] — a non-global percpu base is a boot protocol error
     * (spec §4.2.3).  Everything else here is the same Fail-Closed
     * precondition family as kernel/core/smp.c::arch_boot_aps. */
    const struct aarch64_topology *topology = dtb_topology();
    uint64_t hz = cntfrq_el0();

    /* A rejected request brought nothing up: record what was asked for
     * and that zero CPUs came online, so the snapshot never reads as an
     * unexplained zero. */
    if (a64_smp_status.online_mask.bits == NULL && cpu_count > 0u) {
        if (cpumask_alloc_n(&a64_smp_status.online_mask, cpu_count) != 0)
            return a64_smp_fail(0, SMP_STAGE_PREPARE, -ENOMEM, -ENOMEM);
    }

    if (!entry || per_cpu_data != percpu_data ||
        cpu_count == 0u || cpu_count > percpu_table_capacity() ||
        boot_published || !topology || topology->cpu_count != cpu_count ||
        !hz || hz > UINT64_MAX / 2) {
        a64_smp_status_progress(cpu_count, 0, 0ULL);
        return a64_smp_fail(0, SMP_STAGE_INVARIANT, -EINVAL, -EINVAL);
    }

    /* From here on the BSP anchors the attempt: it is online before any
     * AP is started, so every failure below reports at least the BSP. */
    a64_smp_status_progress(cpu_count, 1, 1ULL);

    /* Before the one-shot publication, initialize all shared test data.
     * Nothing may reset slots, stacks or test state after CPU_ON. */
    spin_init(&bench_lock);
    benchmark_total = 0;
    if (benchmark_state_init(cpu_count) != 0)
        return a64_smp_fail(0, SMP_STAGE_PREPARE, -ENOMEM, -ENOMEM);
    for (uint32_t id = 0; id < benchmark_capacity; ++id)
        bench_done_set(id, 0);

    uint64_t el;
    __asm__ __volatile__("mrs %0, CurrentEL" : "=r"(el));
    log_info("[smp] boot el=");
    kputu(el >> 2);
    log_info(" conduit=");
    log_info(topology->cpu_count == 1 ? "none" :
             topology->conduit == PSCI_CONDUIT_HVC ? "hvc" : "smc");
    log_info("\n");
    log_info("[smp-test] no_ack_cpu=");
    kputu(a64_no_ack_cpu());
    log_info("\n");

    /* A valid uniprocessor platform needs no PSCI transport for SMP,
     * though we still initialize PSCI if DTB advertises it so
     * SYSTEM_OFF / SYSTEM_RESET work in -smp 1. A multiprocessor
     * platform without one FAILS CLOSED — the old degraded "boot with
     * the BSP alone" continuation is gone. */
    if (cpu_count > 1) {
        if (psci_init(topology->conduit) != 0) {
            log_warn("[smp] reason=psci-unavailable\n");
            return a64_smp_fail(1, SMP_STAGE_ACTIVATE, -ENODEV, -ENODEV);
        }
    } else if (topology->psci_compatible &&
               topology->conduit != PSCI_CONDUIT_NONE) {
        if (psci_init(topology->conduit) != 0)
            log_warn("[smp] reason=psci-unavailable (uniprocessor)\n");
    }

    const struct smp_boot_ops ops = {
        .ctx = 0, .counter = boot_counter, .cpu_on = boot_cpu_on,
        .online_acquire = boot_online, .command_release = boot_command,
        .relax = boot_relax,
    };
    if ((boot_result.online_mask.bits == NULL &&
         cpumask_alloc_n(&boot_result.online_mask, cpu_count) != 0) ||
        (boot_result.psci_rc == NULL &&
         (boot_result.psci_rc = kzalloc((size_t)cpu_count * sizeof(int32_t))) == NULL) ||
        (boot_result.failure == NULL &&
         (boot_result.failure = kzalloc((size_t)cpu_count * sizeof(enum smp_failure))) == NULL) ||
        (a64_accepted_mask_storage.bits == NULL &&
         cpumask_alloc_n(&a64_accepted_mask_storage, cpu_count) != 0)) {
        return a64_smp_fail(0, SMP_STAGE_PREPARE, -ENOMEM, -ENOMEM);
    }

    struct smp_boot_result result = {0};
    if (cpumask_alloc_n(&result.online_mask, cpu_count) != 0 ||
        (result.psci_rc = kzalloc((size_t)cpu_count * sizeof(int32_t))) == NULL ||
        (result.failure = kzalloc((size_t)cpu_count * sizeof(enum smp_failure))) == NULL) {
        cpumask_free(&result.online_mask);
        kfree(result.psci_rc);
        kfree(result.failure);
        return a64_smp_fail(0, SMP_STAGE_PREPARE, -ENOMEM, -ENOMEM);
    }

    struct smp_boot_topology_view topo_view = {
        .mpidr = topology->mpidr,
        .cpu_count = topology->cpu_count,
    };
    struct a64_start_ctx start_ctx = {
        .topology = topology,
        .entry = (uint64_t)(uintptr_t)entry,
        .hz = hz,
        .ops = &ops,
        .result = &result,
        .topo_view = &topo_view,
    };
    const struct aarch64_smp_start_ops start_ops = {
        .storage_prepare = aarch64_ap_sched_storage_prepare,
        .publish = a64_start_publish,
        .boot_run = a64_start_boot_run,
    };
    int status = aarch64_smp_start_sequence(cpu_count, &start_ops, &start_ctx);
    if (status < 0) {
        cpumask_free(&result.online_mask);
        kfree(result.psci_rc);
        kfree(result.failure);
        /* No CPU_ON was issued: the storage/publication stage failed, or
         * smp_boot_run() rejected invalid input before filling @result.
         * The only state known here is the BSP-anchored attempt. */
        if (status == -ENOMEM)
            return a64_smp_fail(0, SMP_STAGE_PREPARE, -ENOMEM, -ENOMEM);
        if (status == -EIO)
            return a64_smp_fail(0, SMP_STAGE_PREPARE, -EINVAL, -EINVAL);
        return a64_smp_fail(0, SMP_STAGE_INVARIANT, -EINVAL, -EINVAL);
    }

    /* @result is filled from here on: it carries the CPUs whose boot
     * ACK the BSP actually observed.  Publish that as the attempt's
     * progress before any failure below is reported. */
    a64_smp_status_progress_mask(cpu_count, result.online, &result.online_mask);

    for (uint32_t id = 0; id < result.requested; ++id) {
        log_info("[smp] cpu=");
        kputu(id);
        if (cpumask_test(id, &result.online_mask)) {
            log_info(" online mpidr=0x");
            kputx(topology->mpidr[id]);
        } else {
            log_warn(result.failure[id] == SMP_FAILURE_TIMEOUT ?
                     " reason=online-timeout" : " reason=cpu-on-error");
            log_warn("\n[smp] cpu=");
            kputu(id);
            log_warn(" target_mpidr=0x");
            kputx(topology->mpidr[id]);
            log_warn(" rc=");
            int64_t rc = result.psci_rc[id];
            if (rc < 0) { log_warn("-"); rc = -rc; }
            kputu((uint64_t)rc);
        }
        log_info("\n");
    }

    /* Any AP failure (CPU_ON rejected or boot-ACK timeout) FAILS CLOSED:
     * record the first failing CPU and hand the negative errno to the
     * unified orchestrator.  No degraded online_mask freeze, no
     * page-table probe downgrade, no continuation with fewer cores. */
    if (status != 0) {
        for (uint32_t id = 0; id < result.requested; ++id) {
            if (result.failure[id] == SMP_FAILURE_CPU_ON) {
                int32_t psci_rc = result.psci_rc[id];
                cpumask_free(&result.online_mask);
                kfree(result.psci_rc);
                kfree(result.failure);
                return a64_smp_fail(id, SMP_STAGE_ACTIVATE, psci_rc, -EIO);
            }
            if (result.failure[id] == SMP_FAILURE_TIMEOUT) {
                cpumask_free(&result.online_mask);
                kfree(result.psci_rc);
                kfree(result.failure);
                return a64_smp_fail(id, SMP_STAGE_ONLINE,
                                    -ETIMEDOUT, -ETIMEDOUT);
            }
        }
        cpumask_free(&result.online_mask);
        kfree(result.psci_rc);
        kfree(result.failure);
        return a64_smp_fail(0, SMP_STAGE_INVARIANT, -EINVAL, -EINVAL);
    }

    boot_result.requested = result.requested;
    boot_result.online = result.online;
    cpumask_copy(&boot_result.online_mask, &result.online_mask);
    memcpy(boot_result.psci_rc, result.psci_rc,
           (size_t)cpu_count * sizeof(int32_t));
    memcpy(boot_result.failure, result.failure,
           (size_t)cpu_count * sizeof(enum smp_failure));

    cpumask_copy(&a64_accepted_mask_storage, &result.online_mask);
    __atomic_store_n(&a64_accepted_mask_published, &a64_accepted_mask_storage,
                     __ATOMIC_RELEASE);

    cpumask_free(&result.online_mask);
    kfree(result.psci_rc);
    kfree(result.failure);

    aarch64_page_table_probe_finish(true);
    log_summary(cpu_count, boot_result.online);
    return 0;
}

/* ── AP lifecycle hooks (strong overrides, called only by
 * kernel/core/smp.c::smp_ap_common_entry) ─────────────────── */

void arch_smp_ap_cpu_init(uint32_t cpu_id, struct percpu *cpu)
{
    (void)cpu;
    __asm__ __volatile__("msr daifclr, #4\n\tisb" ::: "memory");
#if defined(OS01_SELFTEST)
    {
        extern void aarch64_serror_test_record_daif(uint32_t cpu_id, uint64_t daif);
        uint64_t daif = 0;
        __asm__ __volatile__("mrs %0, daif" : "=r"(daif));
        aarch64_serror_test_record_daif(cpu_id, daif);
    }
#endif
    /* Per-CPU tick ownership (per-CPU tick accounting, Task 2).
     *
     * The GLOBAL time base still belongs to the BSP alone: the timer
     * core (kernel/time/timer.c) and the softirq path
     * (kernel/intr/softirq.c) have no per-CPU split, so jiffies and the
     * timer list are global BSS objects.  An AP therefore never runs
     * tick_handler() and never touches the global clock.
     *
     * What an ADMITTED AP does own is its OWN private CNTP
     * interrupt, which is used ONLY for the local scheduler tick
     * (per-CPU / per-task accounting and the tick-driven vruntime).
     * That counter is armed later, from the AP idle handoff, through
     * aarch64_sched_tick_start() -> aarch64_timer_start_local(), using
     * the configuration the BSP froze and published.
     *
     * The defensive write below is therefore still correct: the
     * counter is cleared here, while the AP is still in its pre-
     * admission work loop, so no path can leave a half-armed timer
     * running before the AP is admitted.  The AP's real arm happens
     * in the admission handoff, never here. */
    /* Immediately revoke the AP's TTBR0 boot identity map now that PC and SP
     * are both in the TTBR1 high-half direct map. */
    aarch64_install_ttbr0(aarch64_empty_ttbr0_pa());
    cntp_ctl_el0_write(0);
    /* Task 11 (spec §3.4.3 point 2): the entry-validated logical CPU id is
     * passed explicitly — this runs BEFORE percpu_init() populates the
     * per-CPU slot, so no path may derive it from TPIDR_EL1/percpu yet. */
    gic_cpu_init_for(cpu_id);
    gic_target_bit_init(cpu_id);
    /* Phase 2 #3: install real per-CPU data for AP. head.S:649
     * already set TPIDR_EL1 = &percpu_data[cpu_id]; percpu_install_gs
     * re-confirms (idempotent) and percpu_init populates
     * self/cpu_id/arch_processor_id/rq_lock (BOOT-1: percpu_init does
     * NOT publish online — the common entry does that itself next, after
     * the page-table verify and before the boot ACK). Inline asm
     * 'mrs xN, mpidr_el1' (no helper function — does not exist
     * in codebase, R3 NIT-2). */
    uint32_t mpidr_ap;
    __asm__ __volatile__("mrs %0, mpidr_el1" : "=r"(mpidr_ap));
    percpu_install_gs(cpu_id);
    percpu_init(cpu_id, mpidr_ap);
    aarch64_cpu_capacity_record_self(cpu_id);
    if (aarch64_page_table_ap_verify(cpu_id))
        for (;;)
            arch_cpu_halt();
}

void arch_smp_ap_post_online(uint32_t cpu_id, struct percpu *cpu)
{
    (void)cpu;
    /* Boot-slot ACK: the AP's runtime online is already published by the
     * common entry; the ACK is this AP's own slot publication.  The
     * NO_ACK injection suppresses only the ACK, never runtime online,
     * and grants no scheduler admission. */
    if (cpu_id != a64_no_ack_cpu())
        boot_online_set(cpu_id);
    uint32_t command;
    do {
        command = boot_go_get(cpu_id);
        if (command == AARCH64_BOOT_GO_WAIT) arch_cpu_pause();
    } while (command == AARCH64_BOOT_GO_WAIT);
    if (command == AARCH64_BOOT_GO_TEST)
        smp_bench_iter(cpu_id, benchmark_iterations);
}

void arch_smp_ap_publish_ipi_ready(uint32_t cpu_id, struct percpu *cpu)
{
    (void)cpu;
    /* M3 (Task 10): the common entry has already unmasked IRQs
     * (arch_local_irq_enable) before calling this hook.  ISB then
     * publish: handler registered (gic_cpu_init_for) + GIC target bit
     * validated + IRQ unmasked + ISB → ipi_ready_publish_and_count
     * (BSP/AP same function). */
    __asm__ __volatile__("isb" ::: "memory");
    ipi_ready_publish_and_count(cpu_id);
}

void arch_smp_ap_enter_idle(uint32_t cpu_id, struct percpu *cpu)
{
    (void)cpu;
    /* Work loop: run at most one ap_work item per iteration, then
     * check the P1 release gate.  An ACCEPTED AP whose gate is open
     * leaves this loop for good through the validating trampoline
     * (aarch64_ap_sched_enter); a late or never-ACKed AP never passes
     * released() and stays here forever — the pre-P1 behaviour. */
    for (;;) {
        ap_work_run_one(cpu_id);
        if (aarch64_ap_sched_released(cpu_id))
            aarch64_ap_sched_enter(cpu_id);
        arch_cpu_pause();
    }
}

/* BSP post-boot hook: the SMP spinlock selftest runs after the unified
 * complete marker and before subsys_prepare_cpus(). */
void arch_smp_post_boot_hook(uint32_t online_cpus)
{
    /* The complete admitted candidate topology must be admitted.  Above the historical 8-core gate emit
     * an explicit high-core handshake row (including the full-width bit
     * for CPU 64/65) so the acceptance matrix does not infer it from
     * boot-side debug lines. */
    if (online_cpus > 8u) {
        const cpumask_t *accepted = aarch64_smp_accepted_mask();
        uint32_t last = online_cpus - 1u;
        log_info("[dynamic-smp] handshake cpus=");
        kputu(online_cpus);
        log_info(" last=");
        kputu(last);
        log_info(" bit_last=");
        kputu(accepted && cpumask_test(last, accepted) ? 1u : 0u);
        log_info(" bit64=");
        kputu((online_cpus > 64u && accepted && cpumask_test(64u, accepted))
              ? 1u : 0u);
        log_info("\n");
    }
    (void)test_spinlock_smp(online_cpus);
}
