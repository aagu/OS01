/*
 * test/mock/arch_fork_validate/arch_fork_validate_stubs.c
 *
 * The external symbols kernel/arch/x86_64/sched/fork.c needs so the
 * PRODUCTION translation unit can be linked into the host binary
 * test_arch_fork_validate.
 *
 * These stubs exist ONLY to satisfy the linker: arch_fork_validate()
 * -- the function under test -- touches none of them.  Every stub is
 * written against the production declaration (the real kernel headers
 * are included below), so a signature drift is a compile error here
 * rather than a silent mismatch at run time.
 */
#include <sched/task.h>
#include <sched/internal.h>
#include <sched/resource.h>
#include <arch/cpu.h>
#include <arch/context.h>
#include <arch/segment.h>
#include <arch/spinlock.h>
#include <arch/irq.h>
#include <memory/memory.h>
#include <memory/mm.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <memory/vma.h>
#include <memory/vm_area.h>
#include <memory/vmm.h>
#include <arch/x86_64/context.h>
#include <arch/x86_64/vma.h>
#include <arch/x86_64/vmm.h>
#include <lib/cpumask.h>
#include <selftest/fork.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/* ── Globals the production TU expects ─────────────────────── */

/* The kernel-wide init address space.  Nothing in the validated
 * path reads it; it only has to exist for the link. */
mm_t init_mm;

/* One CPU is enough: the fork validation path never schedules. */
uint32_t num_cpus = 1;

/* ── Page allocator ────────────────────────────────────────── */

uint64_t alloc_4k_page(void)
{
    return 0;
}

struct Page *alloc_pages(int32_t zone_select, uint64_t number,
                          uint64_t page_flags)
{
    (void)zone_select;
    (void)number;
    (void)page_flags;
    return NULL;
}

void free_4k_page(uint64_t phys)
{
    (void)phys;
}

/* ── COW accounting ────────────────────────────────────────── */

int pmm_cow_acquire(uint64_t phys, bool first_share)
{
    (void)phys;
    (void)first_share;
    return 0;
}

int pmm_cow_release(uint64_t phys, bool *last)
{
    (void)phys;
    if (last)
        *last = true;
    return 0;
}

/* ── Slab allocator ────────────────────────────────────────── */

void *kmalloc(size_t size)
{
    return malloc(size);
}

size_t kfree(void *address)
{
    free(address);
    return 0;
}

/* ── Address space ─────────────────────────────────────────── */

mm_t *mm_alloc(void)
{
    return NULL;
}

ptbl_t vmm_alloc_map(void)
{
    return 0;
}

void vmm_free_user_map(ptbl_t pgdir)
{
    (void)pgdir;
}

void x86_user_resident_finish(struct user_resident_leaf *leaf)
{
    (void)leaf;
}

void x86_user_resident_invariant(const char *msg)
{
    (void)msg;
    abort();
}

uint64_t *vmm_pt_walk(uint64_t *pgdir, uint64_t virt, uint64_t flags,
                       int allocate)
{
    (void)pgdir;
    (void)virt;
    (void)flags;
    (void)allocate;
    return NULL;
}

/* ── VMA ───────────────────────────────────────────────────── */

int fork_vma_copy(mm_t *child_mm, mm_t *parent_mm)
{
    (void)child_mm;
    (void)parent_mm;
    return -ENOMEM;
}

vma_t *vm_area_lookup(mm_t *mm, uint64_t va)
{
    (void)mm;
    (void)va;
    return NULL;
}

void vma_free_all(mm_t *mm)
{
    (void)mm;
}

void x86_user_mm_release(mm_t *mm)
{
    (void)mm;
}

/* ── CPU mask / scheduling ─────────────────────────────────── */

int cpumask_alloc(cpumask_t *m)
{
    m->bits = (uint64_t *)calloc(1, sizeof(uint64_t));
    return m->bits ? 0 : -ENOMEM;
}

void cpumask_free(cpumask_t *m)
{
    free(m->bits);
    m->bits = NULL;
}

void cpumask_set_all(cpumask_t *m)
{
    if (m->bits)
        m->bits[0] = 1;
}

unsigned sched_pick_cpu_mask(const cpumask_t *allowed)
{
    (void)allowed;
    return 0;
}

/* ── Thread / FPU ──────────────────────────────────────────── */

void arch_task_prepare_user_entry(task_t *task, struct pt_regs *frame)
{
    (void)task;
    (void)frame;
}

void x86_snapshot_user_fs(thread_t *child_thread)
{
    (void)child_thread;
}

void *fpu_area_alloc(void)
{
    return NULL;
}

/* ── Selftest observation hooks ────────────────────────────── */

bool sched_fork_test_hit(pid_t parent_pid, enum sched_fork_test_point point)
{
    (void)parent_pid;
    (void)point;
    return false;
}

void sched_fork_test_resource_delta(pid_t parent_pid,
                                     enum sched_fork_test_resource kind,
                                     int delta)
{
    (void)parent_pid;
    (void)kind;
    (void)delta;
}

void x86_fork_test_watch_free_root(uint64_t *pgdir, pid_t parent_pid)
{
    (void)pgdir;
    (void)parent_pid;
}

struct shared_backing;
bool shared_backing_confirm_page(struct shared_backing *backing,
                                 uint64_t index, uint64_t pa, bool mark_dirty)
{
    (void)backing;
    (void)index;
    (void)pa;
    (void)mark_dirty;
    return false;
}

uint64_t volatile jiffies = 0;
