/* kernel/arch/x86_64/cpu/task_arch.c — x86_64 task/thread context.
 *
 * Besides the TSS/GS setup, this file implements the x86 half of the
 * kernel-thread constructor hooks declared in <arch/context.h>:
 *
 *   arch_kthread_prepare()   the resources an x86 kernel thread needs:
 *                             the inherited mm + CR3, the copied file
 *                             table, the FPU save area and the
 *                             pt_regs first-entry frame that
 *                             arch_kernel_thread_entry pops.
 *   arch_kthread_drop_files() detach + unpin the copied file table.
 *
 * aarch64 implements its own pair in
 * kernel/arch/aarch64/cpu/task_arch.c (Phase 3): shared init_mm, no file
 * table, no FPU save area, EL1 first-entry context.
 */

#include <sched/task.h>
#include <arch/x86_64/segment.h>
#include <sched/internal.h>
#include <fs/file.h>
#include <arch/x86_64/regs.h>
#include <arch/x86_64/gate.h>
#include <arch/x86_64/task_arch.h>
#include <arch/x86_64/tss.h>
#include <percpu/percpu.h>
#include <arch/mmu.h>
#include <memory/slab.h>
#include <errno.h>
#include <string.h>
#include <arch/x86_64/mmu.h>

/* The x86 first-entry trampoline (kernel/arch/x86_64/cpu/thread_entry.S):
 * pops the pt_regs frame, calls fn(arg), then do_exit(). */
extern void arch_kernel_thread_entry(void);
extern void ret_from_intr(void);

/* BSP TSS shadow/template.  APs allocate their own independent
 * GDT+TSS+IST state (remove-nr-cpus P4 Task 9); there is no static
 * per-CPU TSS array any more. */
struct tss_struct init_tss = INIT_TSS;

/* The idle task's saved context — architecture-shaped initialiser
 * (names rsp/rip/fs), moved out of kernel/sched/core.c in Phase 2 so
 * the common scheduler TUs never name thread fields directly.
 * idle_resume is the x86 entry.S assembly continuation. */
thread_t init_thread = {
    .rsp0 = (uint64_t)(init_task_union.stack + STACK_SIZE),  // idle task kernel stack
    .rip = (uint64_t)idle_resume,
    .rsp = (uint64_t)(init_task_union.stack + STACK_SIZE),
    .fs = KERNEL_DS,
    .gs = KERNEL_DS,
    .cr2 = 0,
    .trap_nr = 0,
    .error_code = 0,
};

void x86_task_init_early(void)
{
    // AP idle tasks and boot-time kthreads inherit this before task_init().
    // A zero saved CR3 makes switch_to leave a user's page table active
    // on an idle CPU even after that process migrates away and exits.
    init_mm.pgdir = arch_get_page_table();
    init_thread.cr3 = (uint64_t)init_mm.pgdir;

    load_TR(8);
#if defined(OS01_KASAN)
    // KASan's inline checks compute shadow = (addr >> 3) + 0xdffffc0000000000.
    // These boot stacks are identity-mapped low linear addresses here, and
    // that shadow is non-canonical, so the first instrumented access to the
    // exception frame in the #GP entry path re-faults before the diagnostic
    // can print anything.  Point the same physical
    // stack pages at through the kernel direct map instead; the normal
    // build keeps the identity addresses.
    set_tss64(TSS64_Table,
              0xffff800000007c00UL, 0xffff800000007c00UL,
              0xffff800000007c00UL, 0xffff800000007c00UL,
              0xffff800000007800UL, 0xffff800000007400UL,
              0, 0, 0, 0);
#else
    set_tss64(TSS64_Table,
              0x7c00, 0x7c00, 0x7c00, 0x7c00, 0x7800, 0x7400,
              0, 0, 0, 0);
#endif
}

void *x86_task_boot_state(void)
{
    return TSS64_Table;
}

void x86_task_init_platform(void)
{
    // Program BSP TSS with kernel stack pointers and IST entries.
    // BSP uses the legacy global TSS64_Table as its hardware TSS.
    set_tss64(TSS64_Table,
              init_thread.rsp0, init_tss.rsp1, init_tss.rsp2,
              init_tss.ist1, init_tss.ist2, init_tss.ist3,
              init_tss.ist4, init_tss.ist5, init_tss.ist6,
              init_tss.ist7);

    init_tss.rsp0 = init_thread.rsp0;
    this_cpu()->syscall_rsp0 = init_thread.rsp0;
}

void arch_task_prepare_user_entry(task_t *task, struct pt_regs *frame)
{
    task->thread->rsp = (uintptr_t)frame;
    task->thread->rip = (uintptr_t)ret_from_intr;
}

/* ── Kernel-thread constructor hook (x86) ─────────────────────
 * Acquires the resources an x86 kernel thread needs.  On failure every
 * resource acquired here is released and NULLed, so the common
 * rollback only has to free the thread struct and the raw stack. */
int arch_kthread_prepare(task_t *t, uint64_t (*fn)(uint64_t), uint64_t arg)
{
    /* Address space and CR3: a kernel thread runs ONLY in the shared
     * kernel address space (init_mm).  Inheriting the creator's user
     * root would keep a retired user root alive after exit/exec
     * destroyed it (unmap/TLB ownership plan Task 1 — the CR3
     * ownership audit). */
    t->mm = &init_mm;
    t->thread->cr3 = (uint64_t)init_mm.pgdir;

    /* Copied file table.  The copy is what keeps the creator's open
     * files alive independently of the creator. */
    if (current->files) {
        t->files = files_dup(current->files);
        if (!t->files) {
            t->files = NULL;
            return -ENOMEM;
        }
    }

    /* FPU save area: the kernel thread inherits the FPU state slot the
     * switch tail restores on every switch away from it. */
    t->fpu_save = fpu_area_alloc();
    if (!t->fpu_save) {
        t->fpu_save = NULL;
        arch_kthread_drop_files(t);
        return -ENOMEM;
    }

    /* First-entry frame: the trampoline pops this pt_regs block off
     * the top of the task's stack, takes fn from rbx and arg from rdx,
     * then calls do_exit() when fn returns. */
    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    regs.rbx    = (uint64_t)fn;
    regs.rdx    = arg;
    regs.ds     = KERNEL_DS;
    regs.es     = KERNEL_DS;
    regs.cs     = KERNEL_CS;
    regs.ss     = KERNEL_DS;
    regs.rflags = (1 << 9);              /* interrupt enable */
    regs.rip    = (uint64_t)arch_kernel_thread_entry;

    uintptr_t task_end = (uintptr_t)t + sizeof(*t);
    uintptr_t frame_addr = (uintptr_t)t + STACK_SIZE - sizeof(pt_regs_t);
    if (task_end > frame_addr || frame_addr - task_end < 256) {
        kfree(t->fpu_save);
        t->fpu_save = NULL;
        arch_kthread_drop_files(t);
        return -EINVAL;
    }
    void *frame = (void *)frame_addr;
    memcpy(frame, &regs, sizeof(regs));

    t->thread->rsp0 = (uint64_t)t + STACK_SIZE;
    t->thread->rsp  = (uint64_t)t + STACK_SIZE - sizeof(pt_regs_t);
    t->thread->fs   = KERNEL_DS;
    t->thread->gs   = KERNEL_DS;
    t->thread->rip  = (uint64_t)arch_kernel_thread_entry;

    return 0;
}

/* ── Kernel-thread file-table teardown (x86) ───────────────────
 * The detach happens under task_list_lock (the file table is
 * published under that lock); the unpin happens outside it, because
 * files_unpin() drops the last reference and may free the table —
 * which must not happen under task_list_lock (see <fs/file.h>). */
void arch_kthread_drop_files(task_t *t)
{
    files_t *fs = NULL;

    uint64_t fl = spin_lock_irqsave(&task_list_lock);
    fs = t->files;
    t->files = NULL;
    spin_unlock_irqrestore(&task_list_lock, fl);

    if (fs)
        files_unpin(fs);
}
