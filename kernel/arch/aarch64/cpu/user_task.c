/* kernel/arch/aarch64/cpu/user_task.c
 *
 * AArch64 M4 real user tasks: creation, first entry and the address
 * space switch.
 *
 * A user task is an ordinary PF_PROCESS scheduler task with three
 * things a kernel thread does not have:
 *
 *   - a private mm (the image's user root) that is installed into
 *     TTBR0_EL1 while the task runs,
 *   - a live EL0 exception frame at the top of its kernel stack,
 *   - an owner record that ties the image and the catalog reference to
 *     the task.
 *
 * The kernel half of the address space never moves: TTBR1_EL1 keeps
 * the M1 root and the direct map, so installing a user root in TTBR0
 * does not disturb the kernel code that runs on the same stack.
 */

#include <arch/context.h>          /* STACK_SIZE + the aarch64 thread_t */
#include <arch/process.h>
#include <sched/internal.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/mmu.h>
#include <arch/aarch64/regs.h>
#include <arch/aarch64/sync_fault.h>
#include <arch/aarch64/intr_dispatch.h>
#include <arch/aarch64/intr_decode.h>
#include <arch/aarch64/el0.h>
#include <arch/aarch64/syscall.h>
#include <arch/aarch64/task_arch.h>
#include <arch/aarch64/fp.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/exec.h>
#include <arch/aarch64/user_vm.h>
#include <selftest/exec.h>
#include <time/itimer.h>
#include <arch/aarch64/vmm_gate.h>
#include <arch/cpu.h>
#include <arch/syscall.h>
#include <arch/irq.h>
#include <arch/spinlock.h>
#include <sched/process.h>
#include <memory/mm.h>
#include <errno.h>
#include <fs/file.h>               /* files_dup / files_unpin (fd inheritance) */
#include <fs/vfs.h>                /* vfs_lookup / vfs_node_put (product exec) */
#include <intr/dispatch.h>
#include <kernel.h>               /* container_of */
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <percpu/percpu.h>
#include <sched/internal.h>
#include <sched/task.h>
#include <sched/signal.h>
#include <string.h>
#include <uapi/syscall.h>
#include <arch/aarch64/user_vm_policy.h>
#ifdef AARCH64_USER_RUNTIME_TEST
#include <selftest/aarch64_user_runtime.h>
#endif

#if AARCH64_EL0_TEST
#include <arch/aarch64/reg.h>
#include <arch/aarch64/timer.h>
#include <selftest/aarch64_user_task.h>
#include <selftest/aarch64_user_vm.h>
#include <selftest/aarch64_user_fork_cow.h>

/* ── Test observation state ─────────────────────────────────────
 * The counters below are written by the production paths and read by
 * the acceptance case.  They live here so every producer and the
 * consumer agree on one definition. */
static struct aarch64_user_task_stats g_stats;
static bool g_arm_tick;

void aarch64_user_task_test_set_arm_tick(bool on) { g_arm_tick = on; }

void aarch64_user_task_test_stats(struct aarch64_user_task_stats *out)
{
    if (!out)
        return;
    *out = g_stats;
    out->el0_ticks = aarch64_el0_timer_ticks();
}

void aarch64_user_task_test_reset_stats(void)
{
    g_stats = (struct aarch64_user_task_stats){0};
}

void aarch64_user_task_test_note_switch(int prev_pid, int next_pid,
                                         uint64_t root, bool to_user)
{
    g_stats.switches++;
    if (to_user)
        g_stats.switches_to_user++;
    g_stats.last_switch_pid = next_pid;
    g_stats.last_switch_from = prev_pid;
    g_stats.last_switch_root = root;
}

uint64_t aarch64_user_task_test_switch_count(void)
{
    return g_stats.switches;
}

uint64_t aarch64_user_task_test_mark(void)
{
    return g_stats.switches;
}

int aarch64_user_task_test_pid(void)
{
    task_t *t = arch_current_task();
    return t ? (int)t->pid : -1;
}

void aarch64_user_task_test_note_el0_irq(bool pid_stable, bool switches_stable)
{
    g_stats.el0_irqs++;
    if (!pid_stable)
        g_stats.el0_irq_pid_violations++;
    if (!switches_stable)
        g_stats.el0_irq_switch_violations++;
}

void aarch64_user_task_test_note_image(bool ok)
{
    g_stats.image_loads++;
    if (!ok)
        g_stats.image_failures++;
}

void aarch64_user_task_test_note_exec(int rc, size_t index)
{
    g_stats.execs++;
    g_stats.last_exec_index = index;
    g_stats.last_exec_rc = rc;
}

void aarch64_user_task_test_note_exit(int pid, uint64_t status)
{
    g_stats.exits++;
    g_stats.last_exit_pid = pid;
    g_stats.last_exit_status = status;
    if (g_stats.exits_recorded < 4) {
        g_stats.exit_pid[g_stats.exits_recorded] = pid;
        g_stats.exit_status[g_stats.exits_recorded] = status;
        g_stats.exits_recorded++;
    }
}
#endif /* AARCH64_EL0_TEST */

bool aarch64_user_task_is_user(const struct task_struct *tsk)
{
    return tsk && tsk->thread && tsk->thread->user_task != NULL;
}

const struct task_struct *aarch64_user_current_task(void)
{
    return arch_current_task();
}

struct aarch64_user_task *aarch64_user_task_owner(const struct task_struct *tsk)
{
    if (!aarch64_user_task_is_user(tsk))
        return NULL;
    return tsk->thread->user_task;
}

uint64_t aarch64_user_task_frame(const struct task_struct *tsk){
    if (!tsk || !tsk->thread)
        return 0;
    /* The exception path pushes exactly one pt_regs frame below
     * SP_EL1, and SP_EL1 is stack_top whenever the task runs in EL0:
     * the live frame therefore always sits at stack_top - PT_REGS_SIZE. */
    return tsk->thread->stack_top - PT_REGS_SIZE;
}

/* ── First entry ────────────────────────────────────────────────
 * A user task starts in EL1 like every other task; the first entry
 * marks the running state and then hands the prepared frame to the
 * shared restore path, which ERETs into EL0. */
__attribute__((noreturn))
extern void aarch64_el0_restore(struct pt_regs *frame);

__attribute__((noreturn))
static void aarch64_user_first_entry(void)
{
    arch_aarch64_entry_prepare();

    task_t *t = arch_current_task();
    struct pt_regs *frame =
        (struct pt_regs *)(uintptr_t)aarch64_user_task_frame(t);

    context_run_return_work(frame, CONTEXT_RETURN_SIGNAL_ONLY);
    aarch64_user_el0_return_sync();
#ifdef AARCH64_USER_RUNTIME_TEST
    aarch64_user_runtime_test_explicit_pin_el0(t);
#endif
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
    aarch64_user_mig_note_exec_el0(t);
#endif
    aarch64_el0_restore(frame);
}

void arch_task_prepare_user_entry(task_t *task, struct pt_regs *frame)
{
    task->thread->sp = (uintptr_t)frame;
    task->thread->x30 = (uintptr_t)aarch64_user_first_entry;
}

bool arch_context_reschedule_return(struct pt_regs *frame)
{
    if (!aarch64_user_frame_is_valid_allow_detached(frame))
        return false;

    task_t *cur = arch_current_task();
    if (aarch64_vm_task_editing(cur))
        return false;

    percpu_t *cpu = this_cpu();
    if (!cpu || !__atomic_load_n(&cpu->scheduler_ok, __ATOMIC_ACQUIRE))
        return false;

    if (__atomic_load_n(&cpu->need_resched, __ATOMIC_ACQUIRE)) {
#ifdef AARCH64_USER_RUNTIME_TEST
        uint64_t switches_before = 0;
        uint64_t elr_before = 0;
        aarch64_user_runtime_test_irq_sched_before(
            cur, frame, &switches_before, &elr_before);
#endif
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
        aarch64_user_mig_note_irq_save(cur, frame);
#endif
        cur->irq_return_migratable = true;
        schedule();
        cur->irq_return_migratable = false;
#ifdef AARCH64_USER_RUNTIME_TEST
        aarch64_user_runtime_test_irq_sched_after(
            cur, frame, switches_before, elr_before);
#endif
    }

    if (arch_current_task() != cur)
        return false;
    if (!aarch64_user_frame_is_valid_allow_detached(frame))
        return false;
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
    aarch64_user_mig_note_irq_resume(cur, frame);
#endif

    return true;
}

/* ── Low-EL synchronous routing ─────────────────────────────────
 *
 * Every lower-EL synchronous exception arrives here.  Two producers
 * exist for such a frame:
 *
 *   - the legacy M4 probe, which runs a private root on a kernel
 *     thread's stack and owns the frame while it is active;
 *   - a real EL0 user task, whose frame belongs to the scheduler.
 *
 * The formal branch builds the normalized event and hands it to the
 * COMMON dispatcher: the backend re-decodes it, checks the abort EC
 * against the saved mode and validates the formal frame before the
 * formal handler runs.  A frame that matches neither producer is an
 * unrecognised entry and stops the kernel.  It must never borrow the
 * probe's continuation: that continuation unwinds the probe's stack
 * frame and returns to a kernel caller that does not exist in a real
 * user task.
 */

bool aarch64_el0_sync_route(pt_regs_t *regs, uint64_t esr, uint64_t far)
{
#if AARCH64_EL0_TEST
    /* The legacy probe owns the frame while it is active.  ONLY this
     * branch may use the probe's continuation. */
    if (aarch64_el0_probe_active())
        return aarch64_el0_probe_sync(regs, esr, far);
#endif
    /* The formal branch goes through the common dispatcher. */
    struct intr_event ev;

    aarch64_intr_decode_sync(&ev, regs, esr, far);
    /* Report the real entry: the lower-EL sync slot. */
    ev.native_vector = AARCH64_EL0_SYNC_SLOT;
    arch_intr_dispatch(&ev, regs);
    aarch64_user_el0_return_sync();
    return true;
}

/* ── The user-task SVC and fault handler ──────────────────────── */

/* The shared native exit handler hands the already-encoded status
 * (user code in the high byte) to the architecture.  The AArch64
 * implementation is the formal task teardown below. */
void aarch64_user_task_sync(pt_regs_t *regs, const struct intr_event *event)
{
    uint64_t esr = event->native_status;
    uint64_t ec = (esr & AARCH64_ESR_EC_MASK) >> AARCH64_ESR_EC_SHIFT;
    uint64_t imm = esr & 0xffff;

#if AARCH64_EL0_TEST
    g_stats.svcs++;
    g_stats.last_svc_imm = imm;
#endif

    if (ec != A64_EC_SVC_LOWER) {
        /* FP access at EL0 with CPACR_EL1.FPEN=0b11 is a kernel
         * invariant violation (FPEN is set once per CPU at init and
         * never cleared).  Stop loudly instead of killing FP-using
         * tasks one by one. */
        if (ec == AARCH64_EC_FP_ACCESS) {
            log_err("[user-task] FATAL: FP access trap at EL0 with "
                    "FPEN=0b11 esr=%lx elr=%lx\n",
                    (unsigned long)esr, (unsigned long)regs->elr_el1);
            for (;;)
                arch_cpu_halt();
        }
        /* Not an SVC: an eligible EL0 demand fault is filled and the
         * same PC is retried; every other fault keeps the old
         * termination path.  Policy exhaustion reports -ENOMEM. */
        int frc = aarch64_user_vm_fault(regs, event);
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
        aarch64_user_mig_note_sync_fault(
            arch_current_task(), regs, esr,
            event->fault_addr_valid ? event->fault_addr : 0, frc);
#endif
#if AARCH64_EL0_TEST
        aarch64_user_vm_test_fault(
            esr, event->fault_addr_valid ? event->fault_addr : 0,
            regs->elr_el1, frc);
        aarch64_user_fork_cow_test_fault(
            regs, esr, event->fault_addr_valid ? event->fault_addr : 0,
            frc);
#endif
        if (frc == 0)
            return;

        uint64_t status = ((uint64_t)frc == (uint64_t)-ENOMEM)
                              ? (uint64_t)-ENOMEM
                              : (uint64_t)-EFAULT;
        /* The aarch64 logger prints %lx with its own 0x prefix. */
        if (event->fault_addr_valid)
            log_err("[user-task] sync fault esr=%lx far=%lx\n",
                    (unsigned long)esr, (unsigned long)event->fault_addr);
        else
            log_err("[user-task] sync fault esr=%lx far=invalid\n",
                    (unsigned long)esr);
        aarch64_user_task_exit(status);
        return;
    }

    switch (imm) {
    case 0:
        /* Native syscall: `svc #0` with the number in the full x8.
         * The shared table owns the ABI; this entry only marshals the
         * frame and never moves the saved return PC. */
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
        if (regs->x8 == SYS_getpid || regs->x8 == SYS_exit)
            aarch64_user_mig_note_el0_svc(arch_current_task(), regs);
#endif
        aarch64_user_syscall(regs);
        return;
    case AARCH64_USER_SVC_YIELD:
        /* Cooperative yield: give the CPU up first, then report
         * success in x0.  Every other register keeps its value. */
        schedule();
        regs->x0 = 0;
        context_run_return_work(regs, CONTEXT_RETURN_SIGNAL_ONLY);
#if AARCH64_EL0_TEST
        if (g_arm_tick) {
            /* Re-arm the real CNTP for one tick in the IRQ-masked
             * state, right before EL0 is restored: the tick then
             * counts into the vruntime while the task runs in EL0. */
            cntp_tval_el0_write(1);
            cntp_isb();
        }
#endif
        return;
    case AARCH64_USER_SVC_EXEC:
        aarch64_user_task_exec(regs);
        return;
    case AARCH64_USER_SVC_EXIT:
        aarch64_user_task_exit(regs->x0);
        return;
#if AARCH64_EL0_TEST
    case AARCH64_USER_SVC_STAGE: {
        /* The fork/COW acceptance fixture's monotonic stage query.
         * Only a registered fixture PID gets an answer; every other
         * task keeps the ordinary unknown-immediate result. */
        int64_t stage = aarch64_user_fork_cow_test_stage_query();
        regs->x0 = (stage >= 0) ? (uint64_t)stage : (uint64_t)-ENOSYS;
        return;
    }
#endif
    default:
        regs->x0 = (uint64_t)-ENOSYS;
        return;
    }
}

/* ── Creation ─────────────────────────────────────────────────── */

int user_task_prepare(task_t *tsk, void *arg)
{
    struct user_task_prepare_ctx *ctx = arg;
    struct aarch64_user_task *owner = ctx->owner;

    void *fpu = fpu_area_alloc();
    if (!fpu)
        return -ENOMEM;
    if (ctx->frame)
        aarch64_fp_save(fpu);

    /* The task owns a private mm: the image's user root.  The kernel
     * half of the address space stays in TTBR1. */
    tsk->mm = aarch64_user_image_mm(owner->image);
    tsk->addr_limit = AARCH64_USER_LIMIT;
    tsk->files = ctx->files;
    if (ctx->files && ctx->files_state)
        *ctx->files_state = 1;
    tsk->fpu_save = fpu;

    /* Spawn is parented to the resident BSP idle task (the creator may
     * exit on its own); fork is parented to the real parent so
     * getppid() and exit re-parenting observe the true tree.  pgrp and
     * session inherit from the effective parent so PID 1 keeps the
     * boot-5 pgrp=1/session=1 contract (kernel/init/userspace.c). */
    tsk->parent = ctx->parent ? ctx->parent : percpu_data[0].idle;
    tsk->pgrp = tsk->parent->pgrp;
    tsk->session = tsk->parent->session;
    tsk->signal = 0;
    spin_init(&tsk->sigq_lock);
    tsk->sigq_seq = 0;
    memset(tsk->sigq, 0, sizeof(tsk->sigq));
    tsk->syscall_restart_pending = false;
    tsk->syscall_restart_nr = 0;
    tsk->syscall_restart_arg0 = 0;
    if (ctx->parent) {
        tsk->blocked = ctx->parent->blocked;
        memcpy(tsk->sighand, ctx->parent->sighand, sizeof(tsk->sighand));
    } else {
        tsk->blocked = 0;
        memset(tsk->sighand, 0, sizeof(tsk->sighand));
    }

    /* Kernel-stack geometry, mirroring arch_kthread_prepare(). */
    uintptr_t base = (uintptr_t)tsk;
    uintptr_t top = base + STACK_SIZE;
    uintptr_t low = (base + sizeof(*tsk) + 256 + 15) & ~(uintptr_t)15;

    thread_t *ctx_thread = tsk->thread;
    ctx_thread->stack_base = base;
    ctx_thread->stack_top = top;
    ctx_thread->usable_low = low;
    ctx_thread->sched_flags = 0;
    ctx_thread->x19 = 0;
    ctx_thread->x20 = 0;
    ctx_thread->x21 = (uint64_t)(uintptr_t)ctx_thread;

    /* The first EL0 frame lives at the top of the kernel stack.  A
     * fork copies the parent's SVC frame so both resume at the same
     * instruction, with the child's x0 set to 0. */
    pt_regs_t *frame = (pt_regs_t *)(top - PT_REGS_SIZE);
    if (ctx->frame) {
        *frame = *ctx->frame;
        frame->x0 = 0;
    } else {
        aarch64_user_image_init_regs(owner->image, frame);
    }
    arch_task_prepare_user_entry(tsk, frame);

    memset(&owner->vm, 0, sizeof(owner->vm));
    if (ctx->parent && aarch64_user_task_is_user(ctx->parent)) {
        const struct aarch64_user_task *parent_owner =
            ctx->parent->thread->user_task;
        if (aarch64_vm_task_editing(ctx->parent)) {
            owner->tpidr_el0 = parent_owner->vm.edit_tpidr_el0;
            owner->tpidrro_el0 = parent_owner->vm.edit_tpidrro_el0;
        } else if (ctx->parent == arch_current_task()) {
            aarch64_user_vm_save_tls(&owner->tpidr_el0, &owner->tpidrro_el0);
        } else {
            owner->tpidr_el0 = parent_owner->tpidr_el0;
            owner->tpidrro_el0 = parent_owner->tpidrro_el0;
        }
    } else {
        owner->tpidr_el0 = 0;
        owner->tpidrro_el0 = 0;
    }

    ctx_thread->user_task = owner;
    return 0;
}

void user_task_discard(task_t *tsk, void *arg)
{
    (void)arg;
    /* The image and the owner record belong to the creator, which
     * releases them once the publication failed.  Only the task-side
     * linkage is undone here.  The pre-duplicated fd table is a
     * single-owner reference the publication never adopted: release
     * it here (files_unpin contract: never under task_list/rq locks —
     * the discard path runs before publication, so that holds). */
    if (tsk->files) {
        files_unpin(tsk->files);
        tsk->files = NULL;
        if (arg) {
            struct user_task_prepare_ctx *ctx = arg;
            if (ctx->files_state)
                *ctx->files_state = 2;
        }
    }
    if (tsk->fpu_save) {
        kfree(tsk->fpu_save);
        tsk->fpu_save = NULL;
    }
    tsk->mm = NULL;
    if (tsk->thread)
        tsk->thread->user_task = NULL;
}

int aarch64_user_task_spawn_on_cpu(const struct aarch64_user_elf_source *catalog,
                                   size_t count, size_t index, const char *name,
                                   uint32_t cpu)
{
    /* The whole index range is checked before anything is built. */
    if (!catalog || !count || index >= count || cpu >= num_cpus)
        return -EINVAL;
    if (!catalog[index].bytes || !catalog[index].size)
        return -EINVAL;

    /* Runtime gate: SMP started, all DTB IPIs ready, current CPU ready. */
    int rc = aarch64_user_mm_runtime_check();
    if (rc)
        return rc;

    /* Target CPU must be online and schedulable. */
    if (!__atomic_load_n(&percpu_data[cpu].online, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&percpu_data[cpu].ipi_ready, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&percpu_data[cpu].scheduler_ok, __ATOMIC_ACQUIRE))
        return -EINVAL;

    struct aarch64_user_image *image = NULL;
    rc = aarch64_user_image_load(catalog[index].bytes, catalog[index].size,
                                  AARCH64_USER_STACK_PAGES_SELFTEST, &image);
    if (rc)
        return rc;

    struct aarch64_user_task *owner = kmalloc(sizeof(*owner));
    if (!owner) {
        aarch64_user_image_destroy(image);
        return -ENOMEM;
    }
    memset(owner, 0, sizeof(*owner));
    owner->image = image;
    owner->catalog = catalog;
    owner->catalog_count = count;
    owner->catalog_index = index;

    struct user_task_prepare_ctx pctx = {
        .owner  = owner,
        .parent = NULL,
        .frame  = NULL,
    };

    cpumask_t allowed = {0};
    if (cpumask_alloc(&allowed) != 0) {
        kfree(owner);
        aarch64_user_image_destroy(image);
        return -ENOMEM;
    }
    cpumask_set(cpu, &allowed);

    task_t *tsk = NULL;
    int pid = 0;
    rc = sched_alloc_and_publish_task(cpu, &allowed,
                                      PF_PROCESS, name,
                                      user_task_prepare, NULL, user_task_discard,
                                      &pctx, &tsk, &pid);
    cpumask_free(&allowed);
    if (rc) {
        /* The creator still owns the image and the owner record. */
        kfree(owner);
        aarch64_user_image_destroy(image);
        return rc;
    }
    return pid;
}

int aarch64_user_task_spawn(const struct aarch64_user_elf_source *catalog,
                            size_t count, size_t index, const char *name)
{
    return aarch64_user_task_spawn_on_cpu(catalog, count, index, name, 0);
}
