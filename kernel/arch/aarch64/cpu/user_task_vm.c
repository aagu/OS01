/* kernel/arch/aarch64/cpu/user_task_vm.c
 *
 * AArch64 M4 user-task VM hardware boundary: TTBR0/ASID root switching,
 * TLS save/restore, frame validation, and per-CPU runtime initialization.
 */

#include <arch/context.h>
#include <arch/process.h>
#include <arch/cpu.h>
#include <arch/irq.h>
#include <arch/spinlock.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/mmu.h>
#include <arch/aarch64/regs.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <arch/aarch64/user_vm_policy.h>
#include <arch/aarch64/vmm_gate.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/mm.h>
#include <memory/pmm.h>
#include <percpu/percpu.h>
#include <sched/internal.h>
#include <sched/task.h>
#ifdef AARCH64_USER_RUNTIME_TEST
#include <selftest/aarch64_user_runtime.h>
#endif

/* Shared immutable zero-entry runtime ASID-0 TTBR0 root initialized by
 * BSP aarch64_user_runtime_init() and published before APs enable. */
static uint64_t g_kernel_root_pa;

uint64_t aarch64_user_kernel_root_pa(void)
{
    return __atomic_load_n(&g_kernel_root_pa, __ATOMIC_ACQUIRE);
}
/* P3 (remove-nr-cpus §3.3.1): the per-CPU live TTBR0_EL1 state moved
 * into percpu_t (user_live_ttbr0 / user_live_root_pa / user_live_asid
 * / user_live_root_is_user), so address-space switching works on any
 * CPU the dynamic per-CPU table covers, including high CPU IDs. */

void aarch64_user_clear_tls(void)
{
    /* The first increment has no TLS: every user entry starts from a
     * clean slate. */
    __asm__ volatile("msr tpidr_el0, xzr\n\tmsr tpidrro_el0, xzr" ::: "memory");
}

uint32_t aarch64_user_vm_cpu_id(void)
{
    percpu_t *cpu = this_cpu();
    /* Sentinel: UINT32_MAX — rejected by both `cpu >= num_cpus` and
     * `cpu >= g_irq_depth_capacity` even when the two capacities differ. */
    if (!cpu || cpu->cpu_id >= num_cpus)
        return UINT32_MAX;
    return cpu->cpu_id;
}

__attribute__((no_stack_protector))
static bool user_frame_is_valid_impl(const struct pt_regs *regs,
                                     bool allow_detached)
{
    if (!regs)
        return false;
    /* Current CPU must have its percpu pointer installed and be fully
     * admitted (online, ipi_ready, scheduler_ok). */
    percpu_t *cpu = this_cpu();
    if (!cpu || cpu->cpu_id >= num_cpus)
        return false;
    if (!__atomic_load_n(&cpu->online, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&cpu->ipi_ready, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&cpu->scheduler_ok, __ATOMIC_ACQUIRE))
        return false;
    /* The current task must be a real user task ... */
    task_t *t = arch_current_task();
    if (!aarch64_user_task_is_user(t))
        return false;
    /* ... a real process eligible to run on this CPU ... */
    if (!(t->flags & PF_PROCESS))
        return false;
    if (t->cpu != cpu->cpu_id || !cpumask_test(cpu->cpu_id, &t->allowed_cpus))
        return false;
    /* ... with a private mm that is the image's own mm ... */
    const struct aarch64_user_task *owner = t->thread->user_task;
    if (!owner || !owner->image)
        return false;
    struct mm_struct *mm = t->mm;
    if (!mm || mm != aarch64_user_image_mm(owner->image))
        return false;
    /* ... and the TTBR0_EL1 value (PA + ASID) actually installed must
     * match that task's mm (or g_kernel_root_pa when detached is allowed). */
    uint64_t expected_ttbr0 = aarch64_user_ttbr0_value(mm);
    if (!expected_ttbr0)
        return false;

    arch_irq_state_t irq = arch_local_irq_save();
    uint64_t installed;
    __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(installed));
    uint32_t is_user = __atomic_load_n(&cpu->user_live_root_is_user,
                                       __ATOMIC_ACQUIRE);
    arch_local_irq_restore(irq);

    uint64_t match_root_pa = 0;
    if (installed == expected_ttbr0 && is_user) {
        match_root_pa = installed & AARCH64_TTBR_BASE_MASK;
    } else if (allow_detached &&
               installed == __atomic_load_n(&g_kernel_root_pa, __ATOMIC_ACQUIRE) &&
               !is_user) {
        match_root_pa = (uint64_t)(uintptr_t)mm->pgdir;
    } else {
        return false;
    }

    return aarch64_user_frame_matches(regs, aarch64_user_sync_frame(),
                                       (uint64_t)(uintptr_t)mm->pgdir,
                                       aarch64_user_image_root_pa(owner->image),
                                       match_root_pa);
}

__attribute__((no_stack_protector))
bool aarch64_user_frame_is_valid(const struct pt_regs *regs)
{
    return user_frame_is_valid_impl(regs, false);
}

__attribute__((no_stack_protector))
bool aarch64_user_frame_is_valid_allow_detached(const struct pt_regs *regs)
{
    return user_frame_is_valid_impl(regs, true);
}

__attribute__((no_stack_protector))
uint64_t aarch64_user_sync_frame(void)
{
    task_t *t = arch_current_task();
    if (!aarch64_user_task_is_user(t))
        return 0;
    /* The lower-EL entry pushes exactly one pt_regs frame below
     * SP_EL1, and SP_EL1 is stack_top while the task runs in EL0 (the
     * restore path raises it again before ERET).  The exception frame
     * therefore sits exactly at aarch64_user_task_frame(). */
    return aarch64_user_task_frame(t);
}

/* Early-chain helper of the EL1 copy fixup: no stack canary (the guard
 * reload is not available before main.c reseeds it). */
__attribute__((no_stack_protector))
struct mm_struct *aarch64_user_current_mm(void)
{
    task_t *t = arch_current_task();
    if (!aarch64_user_task_is_user(t))
        return NULL;
    return t->mm;
}

void aarch64_user_runtime_init_cpu(void)
{
    uint64_t empty_pa = __atomic_load_n(&g_kernel_root_pa, __ATOMIC_ACQUIRE);
    if (!empty_pa) {
        log_err("[user-task] FATAL: shared empty TTBR0 root not published\n");
        for (;;)
            arch_cpu_halt();
    }

    uint32_t cpu = aarch64_user_vm_cpu_id();
    if (cpu >= num_cpus) {
        log_err("[user-task] FATAL: invalid cpu id in runtime init\n");
        for (;;)
            arch_cpu_halt();
    }

    percpu_t *pcpu = &percpu_data[cpu];
    __atomic_store_n(&pcpu->user_live_root_is_user, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pcpu->user_live_root_pa, empty_pa, __ATOMIC_RELEASE);
    __atomic_store_n(&pcpu->user_live_ttbr0, empty_pa, __ATOMIC_RELEASE);
    __atomic_store_n(&pcpu->user_live_asid, 0, __ATOMIC_RELEASE);

    /* Install the shared immutable empty ASID-0 TTBR0 root with a local
     * full TLB invalidation on first install; all subsequent kernel and
     * device accesses must route via TTBR1. */
    __asm__ volatile(
        "dsb ishst\n\t"
        "msr ttbr0_el1, %0\n\t"
        "isb\n\t"
        "tlbi vmalle1\n\t"
        "dsb ish\n\t"
        "isb"
        :: "r"(empty_pa) : "memory");

    /* Enable FP/SIMD for EL0 and EL1 (CPACR_EL1.FPEN = 0b11).  The
     * kernel is compiled with -mgeneral-regs-only so it never touches
     * FP/SIMD registers; user task context switches save/restore them
     * explicitly via task->fpu_save. */
    uint64_t cpacr;
    __asm__ volatile("mrs %0, cpacr_el1" : "=r"(cpacr));
    cpacr |= (UINT64_C(3) << 20);
    __asm__ volatile("msr cpacr_el1, %0\n\tisb" :: "r"(cpacr) : "memory");
}

void aarch64_user_runtime_init(void)
{
    uint64_t empty_pa = alloc_4k_page();
    if (!empty_pa) {
        log_err("[user-task] FATAL: failed to allocate empty TTBR0 root\n");
        for (;;)
            arch_cpu_halt();
    }
    __builtin_memset((void *)Phy_To_Virt(empty_pa), 0, PAGE_4K_SIZE);

    __atomic_store_n(&g_kernel_root_pa, empty_pa, __ATOMIC_RELEASE);
    aarch64_user_runtime_init_cpu();
}

/* ── M4 user-VM hardware boundary ───────────────────────────────
 * The transaction layer in memory/user_vm.c calls these; the host
 * state-machine suite replaces them with tracked stubs. */

uint64_t aarch64_user_vm_read_ttbr0(void)
{
    uint64_t ttbr0;
    __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(ttbr0));
    return ttbr0 & AARCH64_TTBR_BASE_MASK;
}

bool aarch64_user_vm_root_published(uint64_t root_pa)
{
    if (!root_pa)
        return false;
    return aarch64_pt_root_is_published(&root_pa);
}

void aarch64_user_vm_save_tls(uint64_t *tpidr_el0, uint64_t *tpidrro_el0)
{
    if (!tpidr_el0 || !tpidrro_el0)
        return;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(*tpidr_el0));
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(*tpidrro_el0));
}

void aarch64_user_vm_restore_tls(uint64_t tpidr_el0, uint64_t tpidrro_el0)
{
    __asm__ volatile("msr tpidr_el0, %0" :: "r"(tpidr_el0) : "memory");
    __asm__ volatile("msr tpidrro_el0, %0\n\tisb"
                     :: "r"(tpidrro_el0) : "memory");
}

void aarch64_user_install_mm(const struct mm_struct *mm)
{
    if (!mm || !mm->pgdir)
        return;

    uint32_t cpu = aarch64_user_vm_cpu_id();
    if (cpu >= num_cpus)
        vmm_gate_violation("aarch64_user_install_mm: invalid cpu");

    uint64_t target_ttbr0 = aarch64_user_ttbr0_value(mm);
    if (!target_ttbr0)
        vmm_gate_violation("aarch64_user_install_mm: unregistered mm");

    uint64_t target_pa = target_ttbr0 & AARCH64_TTBR_BASE_MASK;
    uint8_t target_asid = (uint8_t)(target_ttbr0 >> 48);

    arch_irq_state_t irq_state = arch_local_irq_save();
    percpu_t *pcpu = &percpu_data[cpu];
    if (__atomic_load_n(&pcpu->user_live_root_is_user, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&pcpu->user_live_ttbr0, __ATOMIC_ACQUIRE) == target_ttbr0) {
        arch_local_irq_restore(irq_state);
        return;
    }

    /* Acquire BEFORE the install: a root that is not published may not
     * be installed. */
    if (!aarch64_pt_root_acquire(target_pa)) {
        arch_local_irq_restore(irq_state);
        vmm_gate_violation("aarch64_user_install_mm: root acquire failed");
        return;
    }

    uint32_t old_was_user = pcpu->user_live_root_is_user;
    uint64_t old_pa = pcpu->user_live_root_pa;
    uint64_t old_ttbr0 = pcpu->user_live_ttbr0;
    uint32_t old_asid = pcpu->user_live_asid;
    (void)old_ttbr0;

    bool need_full_flush =
        (target_asid == 0) || (old_was_user && old_asid == 0);

    if (need_full_flush) {
        __asm__ volatile("dsb ishst\n\tmsr ttbr0_el1, %0\n\tisb\n\t"
                         "tlbi vmalle1\n\tdsb ish\n\tisb"
                         :: "r"(target_ttbr0) : "memory");
    } else {
        __asm__ volatile("dsb ishst\n\tmsr ttbr0_el1, %0\n\tisb"
                         :: "r"(target_ttbr0) : "memory");
    }

#ifdef AARCH64_USER_RUNTIME_TEST
    extern void aarch64_user_runtime_test_note_ttbr_switch(
        uint64_t old_ttbr0, uint64_t new_ttbr0, bool full_flush);
    aarch64_user_runtime_test_note_ttbr_switch(old_ttbr0,
                                               target_ttbr0, need_full_flush);
#endif

    /* Release the previous user root immediately after the hardware switch,
     * BEFORE publishing the new root in percpu_data.  A concurrent quiesce
     * scanner must either observe the old root (so this CPU's SGI 5 ACK
     * orders the release) or observe that the release already completed;
     * releasing after the stores would let the scanner skip this CPU while
     * the old root is still published, racing the final published-root
     * verification. */
    if (old_was_user)
        aarch64_pt_root_release(old_pa);

    __atomic_store_n(&pcpu->user_live_root_pa, target_pa, __ATOMIC_RELEASE);
    __atomic_store_n(&pcpu->user_live_ttbr0, target_ttbr0, __ATOMIC_RELEASE);
    __atomic_store_n(&pcpu->user_live_asid, target_asid, __ATOMIC_RELEASE);
    __atomic_store_n(&pcpu->user_live_root_is_user, 1, __ATOMIC_RELEASE);

    arch_local_irq_restore(irq_state);
}

void aarch64_user_restore_kernel_root(void)
{
    uint32_t cpu = aarch64_user_vm_cpu_id();
    if (cpu >= num_cpus)
        return;

    arch_irq_state_t irq_state = arch_local_irq_save();
    percpu_t *pcpu = &percpu_data[cpu];
    uint64_t kroot = __atomic_load_n(&g_kernel_root_pa, __ATOMIC_ACQUIRE);
    if (!__atomic_load_n(&pcpu->user_live_root_is_user, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&pcpu->user_live_ttbr0, __ATOMIC_ACQUIRE) == kroot) {
        arch_local_irq_restore(irq_state);
        return;
    }

    uint32_t old_was_user = pcpu->user_live_root_is_user;
    uint64_t old_pa = pcpu->user_live_root_pa;
    uint64_t old_ttbr0 = pcpu->user_live_ttbr0;
    uint8_t old_asid = (uint8_t)pcpu->user_live_asid;
    (void)old_ttbr0;
    bool need_full_flush = (old_was_user && old_asid == 0);

    if (need_full_flush) {
        __asm__ volatile("dsb ishst\n\tmsr ttbr0_el1, %0\n\tisb\n\t"
                         "tlbi vmalle1\n\tdsb ish\n\tisb"
                         :: "r"(kroot) : "memory");
    } else {
        __asm__ volatile("dsb ishst\n\tmsr ttbr0_el1, %0\n\tisb"
                         :: "r"(kroot) : "memory");
    }

#ifdef AARCH64_USER_RUNTIME_TEST
    extern void aarch64_user_runtime_test_note_ttbr_switch(
        uint64_t old_ttbr0, uint64_t new_ttbr0, bool full_flush);
    aarch64_user_runtime_test_note_ttbr_switch(old_ttbr0,
                                               kroot, need_full_flush);
#endif

    if (old_was_user) {
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
        aarch64_user_mig_note_hw_detach(arch_current_task(), old_pa, old_asid);
#endif
        aarch64_pt_root_release(old_pa);
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
        aarch64_user_mig_note_root_unpublish(arch_current_task(), old_pa, old_asid);
#endif
    }

    /* Clear user_live_root_is_user BEFORE overwriting root_pa/ttbr0/asid. */
    __atomic_store_n(&pcpu->user_live_root_is_user, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&pcpu->user_live_root_pa, kroot, __ATOMIC_RELEASE);
    __atomic_store_n(&pcpu->user_live_ttbr0, kroot, __ATOMIC_RELEASE);
    __atomic_store_n(&pcpu->user_live_asid, 0, __ATOMIC_RELEASE);
    arch_local_irq_restore(irq_state);
}

bool aarch64_user_install_mm_if_allowed(struct mm_struct *mm)
{
    if (!mm || !mm->pgdir)
        return false;

    uint64_t flags = spin_lock_irqsave(&mm->lock);
    if (mm->maps_edit_active) {
        spin_unlock_irqrestore(&mm->lock, flags);
        aarch64_user_restore_kernel_root();
        return false;
    }
    aarch64_user_install_mm(mm);
    spin_unlock_irqrestore(&mm->lock, flags);
    return true;
}

void aarch64_user_el0_return_sync(void)
{
    arch_local_irq_disable();
    task_t *t = arch_current_task();
    if (!aarch64_user_task_is_user(t) || !t->mm || aarch64_vm_task_editing(t))
        return; /* leaves IRQs disabled for ARCH_CONTEXT_RESTORE_FRAME */

    mm_t *mm = t->mm;
    for (;;) {
        uint64_t expected = aarch64_user_ttbr0_value(mm);
        percpu_t *pcpu = this_cpu();
        if (pcpu && expected != 0 &&
            __atomic_load_n(&pcpu->user_live_root_is_user, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&pcpu->user_live_ttbr0, __ATOMIC_ACQUIRE) == expected &&
            !__atomic_load_n(&mm->maps_edit_active, __ATOMIC_ACQUIRE)) {
            return; /* fast path: TTBR0 installed, IRQs masked -> ERET */
        }
        if (aarch64_user_install_mm_if_allowed(mm))
            return; /* installed atomically under mm->lock, IRQs masked -> ERET */
        /* mm->maps_edit_active is true: unmask IRQs and yield until edit ends. */
        arch_local_irq_enable();
        schedule();
        arch_cpu_pause();
        arch_local_irq_disable();
    }
}

void aarch64_user_ensure_mm_installed(struct mm_struct *mm)
{
    if (!mm || !mm->pgdir)
        return;
    if (aarch64_vm_task_editing(arch_current_task()))
        return;

    arch_irq_state_t irq = arch_local_irq_save();
    for (;;) {
        uint64_t expected = aarch64_user_ttbr0_value(mm);
        percpu_t *pcpu = this_cpu();
        if (pcpu && expected != 0 &&
            __atomic_load_n(&pcpu->user_live_root_is_user, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&pcpu->user_live_ttbr0, __ATOMIC_ACQUIRE) == expected &&
            !__atomic_load_n(&mm->maps_edit_active, __ATOMIC_ACQUIRE)) {
            arch_local_irq_restore(irq);
            return;
        }
        if (aarch64_user_install_mm_if_allowed(mm)) {
            arch_local_irq_restore(irq);
            return;
        }
        arch_local_irq_enable();
        schedule();
        arch_cpu_pause();
        arch_local_irq_disable();
    }
}

void aarch64_user_switch_mm(struct task_struct *prev,
                            const struct task_struct *next)
{
#ifdef AARCH64_USER_RUNTIME_TEST
    extern void aarch64_user_runtime_test_note_switch(
        const struct task_struct *prev, const struct task_struct *next);
    aarch64_user_runtime_test_note_switch(prev, next);
#endif
    uint32_t cpu = aarch64_user_vm_cpu_id();

    /* 1. Save prev's EL0 TLS unless prev is in a paused edit (whose
     *    entry TLS is already preserved in its edit snapshot). */
    if (aarch64_user_task_is_user(prev) && !aarch64_vm_task_editing(prev)) {
        struct aarch64_user_task *prev_owner = prev->thread->user_task;
        aarch64_user_vm_save_tls(&prev_owner->tpidr_el0,
                                 &prev_owner->tpidrro_el0);
    }

    /* 2. Switch TTBR0 root.  Paused-edit tasks and tasks whose mm is
     *    currently being edited by a sibling run on the kernel root until
     *    uaccess / EL0 return reinstalls their user root. */
    uint64_t next_ttbr0 = __atomic_load_n(&g_kernel_root_pa, __ATOMIC_ACQUIRE);
    bool next_user_active = aarch64_user_task_is_user(next) &&
                            !aarch64_vm_task_editing(next);
    if (next_user_active)
        next_ttbr0 = aarch64_user_ttbr0_value(next->mm);

    if (cpu < num_cpus &&
        next_ttbr0 != __atomic_load_n(&percpu_data[cpu].user_live_ttbr0,
                                      __ATOMIC_ACQUIRE)) {
        if (next_user_active) {
            if (aarch64_user_install_mm_if_allowed(next->mm)) {
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
                aarch64_user_mig_note_hw_install(next,
                                                 percpu_data[cpu].user_live_root_pa,
                                                 percpu_data[cpu].user_live_asid);
#endif
            }
        } else {
            aarch64_user_restore_kernel_root();
        }
    }

    /* 3. Restore next's EL0 TLS (or zero for kernel / paused-edit
     *    tasks while the original edit TLS remains in the snapshot). */
    if (next_user_active) {
        const struct aarch64_user_task *owner = next->thread->user_task;
        aarch64_user_vm_restore_tls(owner->tpidr_el0, owner->tpidrro_el0);
    } else {
        aarch64_user_clear_tls();
    }
}
