#include <arch/x86_64/trampoline.h>
#include <arch/x86_64/smp/boot_sync.h>
#include <arch/smp.h>
#include <errno.h>
#include <percpu/percpu.h>
#include <arch/x86_64/apic.h>
#include <intr/ipi.h>
#include <sched/task.h>
#include <sched/internal.h>
#include <sched/resource.h>
#include <arch/cpu.h>
#include <arch/x86_64/tss.h>
#include <arch/irq.h>
#include <arch/x86_64/gate.h>
#include <arch/x86_64/msr.h>
#include <arch/x86_64/segment.h>
#include <sched/accounting.h>
#include <core/debug.h>
#include <core/panic.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/vmm.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <string.h>
#include <stdlib.h>
#include <arch/x86_64/mmu.h>
#include <arch/x86_64/pat.h>

// Forward declaration from lapic_timer.c
extern bool lapic_timer_start(uint32_t freq_hz);

// 两侧握手自旋的统一上限（BSP 等 AP、AP 等 BSP 用同一宏）。
#define SYNC_SPIN_LIMIT 1000000u

#include <selftest/ktest.h>

// ── BOOT-1 fault-matrix injection ────────────────────────────────
// Active under compile-time X86_SMP_BOOT_TEST_* OR runtime
// KTEST_FAILPOINT("boot.lifecycle.*") in OS01_SELFTEST / OS01_TEST_FAULT
// builds.  Normal production builds emit zero code and zero marker strings.
#if defined(OS01_SELFTEST) || defined(OS01_TEST_FAULT) || \
    defined(X86_SMP_BOOT_TEST_DELAY_ONLINE) || \
    defined(X86_SMP_BOOT_TEST_NO_ONLINE) || \
    defined(X86_SMP_BOOT_TEST_NO_SCHEDULER)
static void boot1_fault_variant_identity(void)
{
    if (KTEST_FAILPOINT("boot.lifecycle.delay_online")
#if defined(X86_SMP_BOOT_TEST_DELAY_ONLINE)
        || 1
#endif
    ) {
        log_info("[boot-1] variant=boot-lifecycle-delay-online\n");
    } else if (KTEST_FAILPOINT("boot.lifecycle.no_online")
#if defined(X86_SMP_BOOT_TEST_NO_ONLINE)
        || 1
#endif
    ) {
        log_info("[boot-1] variant=boot-lifecycle-no-online\n");
    } else if (KTEST_FAILPOINT("boot.lifecycle.no_scheduler")
#if defined(X86_SMP_BOOT_TEST_NO_SCHEDULER)
        || 1
#endif
    ) {
        log_info("[boot-1] variant=boot-lifecycle-no-scheduler\n");
    }
}

/* Called on the AP immediately BEFORE the online publication. */
static void boot1_fault_before_online(uint32_t cpu)
{
    if (cpu != 1)
        return;
    if (KTEST_FAILPOINT("boot.lifecycle.delay_online")
#ifdef X86_SMP_BOOT_TEST_DELAY_ONLINE
        || 1
#endif
    ) {
        log_info("[boot-1] delay cpu=1 spins=100000\n");
        for (volatile uint32_t d = 0; d < 100000; d++)
            arch_cpu_pause();
    }
    if (KTEST_FAILPOINT("boot.lifecycle.no_online")
#ifdef X86_SMP_BOOT_TEST_NO_ONLINE
        || 1
#endif
    ) {
        /* Never publish online: the BSP's required wait must time out. */
        for (;;)
            arch_cpu_pause();
    }
}

/* Called on the AP immediately AFTER ipi_ready_publish_ap. */
static void boot1_fault_after_ipi_ready(uint32_t cpu)
{
    if ((KTEST_FAILPOINT("boot.lifecycle.no_scheduler")
#ifdef X86_SMP_BOOT_TEST_NO_SCHEDULER
         || 1
#endif
        ) && cpu == 1) {
        /* online/TSC/IPI all published; scheduler_ok never follows. */
        for (;;)
            arch_cpu_pause();
    }
}
#else
static inline void boot1_fault_variant_identity(void) {}
static inline void boot1_fault_before_online(uint32_t cpu) { (void)cpu; }
static inline void boot1_fault_after_ipi_ready(uint32_t cpu) { (void)cpu; }
#endif

static void ap_init_lapic(void)
{
    uint32_t id = lapic_read(LAPIC_ID) >> 24;
    lapic_write(LAPIC_SVR, APIC_SPURIOUS_VAL);
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_DFR, 0xFFFFFFFF);
    lapic_write(LAPIC_LDR, (id << 24));
    lapic_write(LAPIC_LVT_TIMER,   LVT_MASK);
    lapic_write(LAPIC_LVT_LINT0,   LVT_MASK | LVT_DELIVERY_EXTINT);
    lapic_write(LAPIC_LVT_LINT1, LVT_MASK);
    lapic_write(LAPIC_LVT_ERROR,   LVT_MASK);
    lapic_write(LAPIC_LVT_PERF,    LVT_MASK);
    lapic_write(LAPIC_LVT_THERMAL, LVT_MASK);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_EOI, 0);
}

// ── Unified arch/smp.h status snapshot ─────────────────────

static struct arch_smp_boot_status x86_smp_status;

/* Record a failed AP bring-up and hand the negative errno to the
 * caller; the unified Fail-Closed stop (log + boot_failure_stop) is
 * owned by kernel/core/smp.c::smp_boot_fail.
 *
 * The three progress fields (requested / online / online_mask) are
 * left exactly as the caller observed them — they already carry the
 * real state at the failure point.  The failure triple goes through
 * the arch-neutral helper so both architectures record a failure the
 * same way. */
static int x86_smp_fail(uint32_t cpu, enum smp_boot_stage stage,
                        int32_t arch_rc, int ret)
{
    arch_smp_status_fail(&x86_smp_status, cpu, stage, arch_rc);
    return ret;
}

const struct arch_smp_boot_status *arch_smp_last_status(void)
{
    return &x86_smp_status;
}

/* ── AP lifecycle hooks (strong overrides, called only by
 * kernel/core/smp.c::smp_ap_common_entry) ─────────────────── */

void arch_smp_ap_cpu_init(uint32_t cpu_id, struct percpu *cpu)
{
    x86_pat_init();

    debug_sched("SMP: AP %u (APIC ID %u) reported\n",
                  cpu_id, cpu->arch_processor_id);

    uint64_t apic_msr = rdmsr(IA32_APIC_BASE);
    if (lapic_validate_xapic_mode(apic_msr) < 0) {
        kpanic("SMP: AP %u entered with x2APIC mode enabled; unsupported\n",
               cpu_id);
    }
    if (!(apic_msr & APIC_BASE_ENABLE)) {
        wrmsr(IA32_APIC_BASE, apic_msr | APIC_BASE_ENABLE);
    }
    ap_init_lapic();

    // ── Load this AP's own GDT and the shared IDT ──────
    // The trampoline loaded its own local GDT and never set up IDTR.
    // Each AP owns an independent GDT/TSS/IST block (allocated by the
    // BSP before the SIPI), so no shared-GDT slot budget exists and no
    // two CPUs share a TSS or IST stack.
    struct x86_ap_boot_state *apst =
        x86_ap_boot_state_from_tss(cpu->tss);
    if (!apst || apst->cpu_id != cpu_id || cpu->tss != cpu->tss_hw) {
        kpanic("SMP: AP %u has no valid per-CPU GDT/TSS state\n", cpu_id);
    }
    {
        struct { uint16_t limit; uint64_t base; }
            __attribute__((packed)) gdtr;
        gdtr.limit = sizeof(apst->gdt) - 1;
        gdtr.base  = (uint64_t)(uintptr_t)apst->gdt;
        __asm__ __volatile__("lgdt %0" :: "m"(gdtr) : "memory");
    }
    {
        struct { uint16_t limit; uint64_t base; }
            __attribute__((packed)) idtr;
        extern struct gate_struct IDT_Table[];
        idtr.limit = 512 * 16 - 1;
        idtr.base  = (uint64_t)IDT_Table;
        __asm__ __volatile__("lidt %0" :: "m"(idtr) : "memory");
    }
    // Reload segment selectors to use the kernel GDT.
    // The trampoline used CS=0x18 and DS=0x20, which map to
    // uninitialised NULL entries in the kernel GDT.  We must
    // switch all of them before enabling interrupts.
    __asm__ __volatile__(
        "movw %0, %%ds \n\t"
        "movw %0, %%es \n\t"
        "movw %0, %%ss \n\t"
        // Reload CS via far return — push selector:RIP and lretq
        "pushq $0x08 \n\t"              // KERNEL_CS
        "leaq   1f(%%rip), %%rax \n\t"
        "pushq  %%rax \n\t"
        "lretq \n\t"
        "1: \n\t"
        :: "r"((uint16_t)KERNEL_DS) : "memory", "rax"
    );

    // Initialise the idle task's thread (allocated by arch_smp_boot_aps).
    // current = idle task (get_current_task via RSP masking).
    memset(cpu->idle->thread, 0, sizeof(thread_t));
    cpu->idle->thread->rsp0 = (uint64_t)cpu->idle + STACK_SIZE;
    cpu->idle->thread->rsp  = (uint64_t)cpu->idle + STACK_SIZE - sizeof(pt_regs_t);
    cpu->idle->thread->fs   = KERNEL_DS;
    cpu->idle->thread->gs   = KERNEL_DS;
    cpu->idle->thread->cr3  = (uint64_t)init_mm.pgdir;

    // Seed this AP's TSS with its idle-task ring-0 stack.  rsp1/rsp2 are
    // the unused ring-1/ring-2 stacks; IST1..7 already point at this AP's
    // dedicated stacks from x86_ap_boot_state_build().
    /* Publish the TSS fields through the same writer the context-switch
     * path uses.  The argument MUST be &apst->tss (the hardware TSS base,
     * offset 8 inside the state block), never apst — set_tss64() writes
     * raw TSS offsets from the pointer it is given. */
    x86_ap_tss_install(apst, cpu->idle->thread->rsp0);

    // Load this AP's Task Register: its own TSS descriptor sits at the
    // fixed index 8 of the AP GDT (same selector 0x40 as the BSP), so
    // every CPU's context switches write only its own ring-0 stack.
    load_TR(X86_AP_TSS_INDEX);

    // NMI ignores IF. Keep LINT inputs masked until the kernel GDT/IDT,
    // selectors and per-CPU TSS/IST are usable (GS was set by trampoline).
    // Publish online readiness only after firmware NMI routing is active.
    lapic_configure_nmi();

    // Start per-CPU scheduling tick.  Monitor plan Task 2: the AP's
    // accounting lifecycle is published HERE, exactly once, from the
    // REAL lapic_timer_start() return value — a failed AP timer stays
    // valid=0 (unavailable) and must never be flipped to valid by any
    // other per-cpu callback (the BSP-side subsys callback skips the
    // publish entirely).
    {
        bool tick_started = lapic_timer_start(100);
        sched_accounting_cpu_start(cpu_id, 100, tick_started);
    }

    /* BOOT-1: everything the AP publishes online AFTER is complete here
     * (LAPIC, GDT/IDT, selectors, idle/thread, TSS/TR, NMI routing and
     * the local tick attempt).  The online=1 publication itself is the
     * common entry's job.  Fault injection sits at the very end so the
     * delay-online / no-online variants block precisely before it. */
    boot1_fault_before_online(cpu_id);
}

void arch_smp_ap_post_online(uint32_t cpu_id, struct percpu *cpu)
{
    (void)cpu_id;

    uint32_t w = 0;
    while (w++ < SYNC_SPIN_LIMIT &&
           !__atomic_load_n(&cpu->tsc_sync_go, __ATOMIC_ACQUIRE))  // 2. 有界等 BSP
        arch_cpu_pause();
    if (__atomic_load_n(&cpu->tsc_sync_go, __ATOMIC_ACQUIRE)) {
        cpu->tsc_boot = rdtsc();         // 3. 先写采样值 …
        __atomic_store_n(&cpu->tsc_sampled, 1, __ATOMIC_RELEASE);  // 4. … 再发布完成
    }
}

void arch_smp_ap_publish_ipi_ready(uint32_t cpu_id, struct percpu *cpu)
{
    (void)cpu;
    /* M3 Task 12: AP publishes ipi_ready after IDT/handler are live
     * (lidt in arch_smp_ap_cpu_init) and IRQs are unmasked
     * (arch_local_irq_enable in the common entry).  No smp_starting
     * gate on x86 (aarch64-only sequencing device). */
    ipi_ready_publish_ap(cpu_id);
    boot1_fault_after_ipi_ready(cpu_id);
}

void arch_smp_ap_enter_idle(uint32_t cpu_id, struct percpu *cpu)
{
    (void)cpu_id;   /* only the (NDEBUG-eliminated) debug line uses it */
    debug_sched("SMP: AP %u online (idle pid=%d), entering idle\n",
                  cpu_id, cpu->idle->pid);

    /* AP ticks start before scheduler_ok is published and that timer
     * handler increments watchdog_counter.  Reset it here so the AP's
     * first schedule() does not report the pre-scheduler boot interval
     * as a hang. */
    __atomic_store_n(&cpu->watchdog_counter, 0, __ATOMIC_RELAXED);

    /* RELEASE: paired with the acquire loads in the constructor /
     * placement / balance / schedule readers (P1 spec §6). */
    __atomic_store_n(&cpu->scheduler_ok, 1, __ATOMIC_RELEASE);

    sched_idle_loop();
}

// ── Allocate idle task for an AP ────────────────────────────

static task_t *create_idle_task(uint32_t cpu_num)
{
    void *raw = malloc(sizeof(union task_union) + STACK_SIZE);
    if (!raw) return NULL;

    task_t *tsk = (task_t *)(((uint64_t)raw + STACK_SIZE - 1) & ~(STACK_SIZE - 1));
    memset(tsk, 0, sizeof(task_t));
    task_nofile_init(tsk);
    tsk->stack_alloc_base = raw;
    tsk->state    = TASK_RUNNING;
    tsk->flags    = PF_KTHREAD;
    tsk->pid      = 0;
    tsk->priority = 2;
    tsk->counter  = 2;
    tsk->cpu      = cpu_num;
    /* Thermal plan Task 2: AP idle may only run on its own CPU.
     * Pre-publication channel ensures the picker can't place it
     * on any other cpu even if the runqueue mask is briefly empty.
     */
    if (cpumask_alloc(&tsk->allowed_cpus) != 0) {
        kfree(raw);
        return NULL;
    }
    cpumask_set(cpu_num, &tsk->allowed_cpus);
    tsk->addr_limit = 0xffff800000000000UL;

    thread_t *thd = (thread_t *)calloc(1, sizeof(thread_t));
    if (!thd) { cpumask_free(&tsk->allowed_cpus); kfree(raw); return NULL; }
    tsk->thread = thd;
    list_init(&tsk->list);
    return tsk;
}

int arch_smp_boot_aps(uint32_t cpu_count, arch_smp_ap_entry_t entry,
                      struct percpu *per_cpu_data)
{
    /* The attempt is described from its very first statement: `requested`
     * says how many CPUs were asked for, and a request that never starts
     * reports zero CPUs online.  Both are reset here so a second call
     * cannot inherit the previous attempt's progress — the aarch64 side
     * resets the same way (a64_smp_status_progress(cpu_count, 0, 0)). */
    x86_smp_status.requested = cpu_count;
    x86_smp_status.online = 0;
    if (x86_smp_status.online_mask.bits == NULL && cpu_count > 0u) {
        if (cpumask_alloc_n(&x86_smp_status.online_mask, cpu_count) != 0)
            return x86_smp_fail(0, SMP_STAGE_PREPARE, -ENOMEM, -ENOMEM);
    }
    if (x86_smp_status.online_mask.bits != NULL)
        cpumask_zero(&x86_smp_status.online_mask);

    /* The assembly/runtime paths index the global percpu_data[] — a
     * non-global percpu base is a boot protocol error (spec §4.1.2). */
    if (!entry || per_cpu_data != percpu_data ||
        cpu_count == 0u || cpu_count > percpu_table_capacity())
        return x86_smp_fail(0, SMP_STAGE_INVARIANT, -EINVAL, -EINVAL);

    /* BSP counts as online from the start; each AP adds itself. */
    x86_smp_status.online = 1;
    cpumask_set(0, &x86_smp_status.online_mask);

    boot1_fault_variant_identity();
    ipi_init();
    /* M3 Task 12: BSP publishes ipi_ready only after the TLB IPI handler
     * is registered (ipi_init above) and before any AP exists to target.
     * See ipi_ready_publish_bsp() in smp/boot.c. */
    ipi_ready_publish_bsp();
    uint64_t bsp_cr3 = (uint64_t)arch_get_page_table();

    uintptr_t tramp_size = (uintptr_t)_binary_arch_x86_64_trampoline_bin_end
                         - (uintptr_t)_binary_arch_x86_64_trampoline_bin_start;
    debug_sched("SMP: copying trampoline (%u bytes) to %#010lx\n",
                  (unsigned)tramp_size, (uint64_t)TRAMPOLINE_BASE);
    memcpy((void *)Phy_To_Virt(TRAMPOLINE_BASE),
           _binary_arch_x86_64_trampoline_bin_start, tramp_size);

    trampoline_data_t *tdata = (trampoline_data_t *)Phy_To_Virt(TRAMPOLINE_DATA_BASE);

    for (uint32_t i = 1; i < cpu_count; i++) {
        uint32_t ap_id = per_cpu_data[i].arch_processor_id;
        debug_sched("SMP: booting AP %u (APIC ID %u)\n", i, ap_id);

        /* BOOT-1 stage 1: the target must start with no publication.
         * Residual online/scheduler_ok is a boot protocol error — it is
         * never cleared to mask it (spec §6 step 1). */
        if (__atomic_load_n(&per_cpu_data[i].online, __ATOMIC_ACQUIRE) != 0 ||
            __atomic_load_n(&per_cpu_data[i].scheduler_ok, __ATOMIC_ACQUIRE) != 0)
            return x86_smp_fail(i, SMP_STAGE_INVARIANT, -EINVAL, -EINVAL);

        // Create the AP's idle task — the AP runs the unified C entry on
        // this task's kernel stack, so get_current_task() = idle.
        // Allocation failure happens BEFORE the SIPI, so nothing was
        // exposed to the AP yet; fatal here is safe (spec §6).
        task_t *idle = create_idle_task(i);
        if (!idle)
            return x86_smp_fail(i, SMP_STAGE_PREPARE, -ENOMEM, -ENOMEM);
        per_cpu_data[i].idle = idle;
        // Add to the global task list so schedule() can find it.
        // Must use task_list_add() which holds task_list_lock:
        // previously-booted APs may already be running schedule()
        // and scanning this list concurrently.
        task_list_add(idle);

        // ── Independent per-AP GDT + TSS + IST stacks ─────────
        // Mirrors the BSP's first eight descriptors and places this
        // AP's own TSS at the fixed selector 0x40.  Allocation happens
        // BEFORE the SIPI, so the AP always finds a complete descriptor
        // set; failure stops the boot before any CPU_ON.
        struct x86_ap_boot_state *apst = calloc(1, sizeof(*apst));
        if (!apst)
            return x86_smp_fail(i, SMP_STAGE_PREPARE, -ENOMEM, -ENOMEM);
        x86_ap_boot_state_build(apst, i,
                                (const uint64_t *)(const void *)GDT_Table,
                                &init_tss);
        per_cpu_data[i].tss = &apst->tss;
        per_cpu_data[i].tss_hw = &apst->tss;

        /* Trampoline data fill — the ONLY fill site.  BOOT-1: the next
         * AP's fill happens at the top of the next iteration, i.e. only
         * after this AP published scheduler_ok (stage 3 below), so the
         * still-running trampoline handshake can never be overwritten. */
        tdata->cr3     = bsp_cr3;
        tdata->gs_base = (uint64_t)&per_cpu_data[i];
        tdata->stack   = (uint64_t)idle + STACK_SIZE;
        tdata->entry   = (uint64_t)(uintptr_t)entry;
        tdata->apic_id = ap_id;
        tdata->cpu_id  = i;
        __sync_synchronize();

        // INIT-SIPI-SIPI
        uint32_t icr_high = ap_id << 24;
        lapic_write(LAPIC_ICR_HIGH, icr_high);
        lapic_write(LAPIC_ICR_LOW, ICR_DELIVERY_INIT | ICR_LEVEL_ASSERT);
        for (volatile uint32_t d = 0; d < 100000; d++) arch_cpu_pause();
        lapic_write(LAPIC_ICR_HIGH, icr_high);
        lapic_write(LAPIC_ICR_LOW, ICR_DELIVERY_INIT);
        for (volatile uint32_t d = 0; d < 100000; d++) arch_cpu_pause();

        lapic_write(LAPIC_ICR_HIGH, icr_high);
        lapic_write(LAPIC_ICR_LOW, ICR_DELIVERY_STARTUP | ((uint32_t)TRAMPOLINE_BASE >> 12));
        for (volatile uint32_t d = 0; d < 2000; d++) arch_cpu_pause();

        lapic_write(LAPIC_ICR_HIGH, icr_high);
        lapic_write(LAPIC_ICR_LOW, ICR_DELIVERY_STARTUP | ((uint32_t)TRAMPOLINE_BASE >> 12));

        /* BOOT-1 stage 2: bounded acquire wait for the AP's OWN online
         * publication.  A constructed CPU is not a running CPU, so the
         * pre-SIPI construction cannot satisfy this wait.  The helper's
         * budget is a polling budget, not a wall-clock deadline. */
        if (!x86_smp_wait_u32_acquire(&per_cpu_data[i].online,
                                      X86_SMP_READY_SPIN_LIMIT))
            return x86_smp_fail(i, SMP_STAGE_ONLINE, -ETIMEDOUT, -ETIMEDOUT);

        debug_sched("SMP: AP %u (APIC ID %u) booted successfully\n", i, ap_id);

        // TSC 握手采样：BSP release 发起、acquire 等 AP 回写，算跨核偏移。
        // tsc_boot 在 sampled 之前由 AP 写入；超时仍按既有策略 offset=0
        // 并告警 —— 采样超时不是启动失败（spec §6 step 4）。
        __atomic_store_n(&per_cpu_data[i].tsc_sync_go, 1, __ATOMIC_RELEASE);
        uint64_t bsp_tsc = rdtsc();
        {
            /* tsc_sampled is a u64 word, so this advisory wait keeps its
             * own bounded acquire loop (the u32 helper is for the two
             * REQUIRED waits).  Timeout keeps the existing policy:
             * offset=0 + warning — sampling timeout is not a boot
             * failure (spec §6 step 4). */
            uint32_t w = 0;
            while (w++ < SYNC_SPIN_LIMIT &&
                   !__atomic_load_n(&per_cpu_data[i].tsc_sampled,
                                    __ATOMIC_ACQUIRE))
                arch_cpu_pause();
        }
        if (!__atomic_load_n(&per_cpu_data[i].tsc_sampled, __ATOMIC_ACQUIRE)) {
            debug_sched("SMP: TSC sync AP%u timeout, offset unset\n", i);
            per_cpu_data[i].tsc_offset = 0;
        } else {
            uint64_t ap_tsc = per_cpu_data[i].tsc_boot;
            per_cpu_data[i].tsc_offset = (int64_t)(bsp_tsc - ap_tsc);
            debug_sched("SMP: TSC sync AP%u: offset=%+ld\n", i,
                        (long)per_cpu_data[i].tsc_offset);
        }

        /* BOOT-1 stage 3: scheduler_ok gates trampoline reuse — the next
         * AP's trampoline fill only happens after this publication is
         * acquire-observed (spec §4 invariant 6). */
        if (!x86_smp_wait_u32_acquire(&per_cpu_data[i].scheduler_ok,
                                      X86_SMP_READY_SPIN_LIMIT))
            return x86_smp_fail(i, SMP_STAGE_SCHEDULER, -ETIMEDOUT, -ETIMEDOUT);

        /* Invariant re-check under acquire: once scheduler_ok was
         * observed, online ∧ ipi_ready must both hold (spec §6 step 5). */
        if (__atomic_load_n(&per_cpu_data[i].online, __ATOMIC_ACQUIRE) != 1 ||
            __atomic_load_n(&per_cpu_data[i].ipi_ready, __ATOMIC_ACQUIRE) != 1)
            return x86_smp_fail(i, SMP_STAGE_INVARIANT, -EIO, -EIO);

        x86_smp_status.online++;
        cpumask_set(i, &x86_smp_status.online_mask);

        log_info("[boot-1] ready cpu=%u online=1 ipi_ready=1 scheduler_ok=1\n",
                 i);

        for (volatile uint32_t d = 0; d < 10000; d++) arch_cpu_pause();
    }

    /* BOOT-1: all APs satisfied the boot contract.  The unified
     * completion marker and the post-boot hook / subsys_prepare_cpus()
     * ordering are owned by kernel/core/smp.c::arch_boot_aps. */
    return 0;
}
