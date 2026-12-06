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
#include <kernel.h>
#include <sched/task.h>
#include <sched/internal.h>
#include <sched/resource.h>
#include <arch/cpu.h>
#include <arch/context.h>
#include <arch/x86_64/segment.h>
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
#include "arch_fork_validate_mock.h"
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct afv_mock_state g_afv;

void afv_mock_reset(void)
{
    memset(&g_afv, 0, sizeof(g_afv));
    g_afv.fail_test_point = -1;
}

static struct afv_cow_slot *find_or_alloc_cow_slot(uint64_t pa, bool create)
{
    for (int i = 0; i < AFV_MAX_TRACKED_PAGES; i++) {
        if (g_afv.cow[i].pa == pa && pa != 0)
            return &g_afv.cow[i];
    }
    if (!create)
        return NULL;
    for (int i = 0; i < AFV_MAX_TRACKED_PAGES; i++) {
        if (g_afv.cow[i].pa == 0) {
            g_afv.cow[i].pa = pa;
            return &g_afv.cow[i];
        }
    }
    return NULL;
}

void afv_cow_seed(uint64_t pa, int refs)
{
    struct afv_cow_slot *s = find_or_alloc_cow_slot(pa, true);
    if (s)
        s->refs = refs;
}

int afv_cow_refs(uint64_t pa)
{
    struct afv_cow_slot *s = find_or_alloc_cow_slot(pa, false);
    return s ? s->refs : 0;
}

int afv_cow_acquires(uint64_t pa)
{
    struct afv_cow_slot *s = find_or_alloc_cow_slot(pa, false);
    return s ? s->acquire_calls : 0;
}

/* ── Globals the production TU expects ─────────────────────── */

/* The kernel-wide init address space.  Nothing in the validated
 * path reads it; it only has to exist for the link. */
mm_t init_mm;

/* One CPU is enough: the fork validation path never schedules. */
uint32_t num_cpus = 1;

/* ── Page allocator ────────────────────────────────────────── */

uint64_t alloc_4k_page(void)
{
    g_afv.alloc_4k_calls++;
    if (g_afv.fail_alloc_4k > 0 && --g_afv.fail_alloc_4k == 0)
        return 0;
    void *p = aligned_alloc(PAGE_4K_SIZE, PAGE_4K_SIZE);
    if (p)
        memset(p, 0, PAGE_4K_SIZE);
    return (uint64_t)(uintptr_t)p;
}

struct Page *alloc_pages(int32_t zone_select, uint64_t number,
                          uint64_t page_flags)
{
    (void)zone_select;
    (void)page_flags;
    g_afv.alloc_2m_calls++;
    if (g_afv.fail_alloc_2m > 0 && --g_afv.fail_alloc_2m == 0)
        return NULL;
    size_t sz = (size_t)number * PAGE_2M_SIZE;
    void *buf = aligned_alloc(PAGE_2M_SIZE, sz);
    if (!buf)
        return NULL;
    memset(buf, 0, sz);
    struct Page *pg = (struct Page *)calloc(1, sizeof(*pg));
    if (!pg) {
        free(buf);
        return NULL;
    }
    pg->phy_address = (uint64_t)(uintptr_t)buf;
    return pg;
}

void free_4k_page(uint64_t phys)
{
    g_afv.free_4k_calls++;
    free((void *)(uintptr_t)phys);
}

/* ── COW accounting ────────────────────────────────────────── */

int pmm_cow_acquire(uint64_t phys, bool first_share)
{
    g_afv.cow_acquire_calls++;
    if (g_afv.fail_cow_acquire > 0 && --g_afv.fail_cow_acquire == 0)
        return -ENOMEM;
    struct afv_cow_slot *s = find_or_alloc_cow_slot(phys, true);
    if (!s)
        return -ENOMEM;
    s->acquire_calls++;
    if (first_share && s->refs == 0)
        s->refs = 2;
    else
        s->refs++;
    return 0;
}

int pmm_cow_release(uint64_t phys, bool *last)
{
    g_afv.cow_release_calls++;
    struct afv_cow_slot *s = find_or_alloc_cow_slot(phys, false);
    if (!s || s->refs <= 0) {
        if (last)
            *last = true;
        return 0;
    }
    s->release_calls++;
    s->refs--;
    if (last)
        *last = (s->refs == 0);
    return 0;
}

void *__real_calloc(size_t nmemb, size_t size);
void *__wrap_calloc(size_t nmemb, size_t size)
{
    if (nmemb == 1 && size == PAGE_4K_SIZE) {
        void *p = aligned_alloc(PAGE_4K_SIZE, PAGE_4K_SIZE);
        if (p)
            memset(p, 0, PAGE_4K_SIZE);
        return p;
    }
    return __real_calloc(nmemb, size);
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
    mm_t *mm = (mm_t *)calloc(1, sizeof(*mm));
    if (mm) {
        list_init(&mm->vma_list);
        list_init(&mm->resident_list);
        spin_init(&mm->lock);
    }
    return mm;
}

ptbl_t vmm_alloc_map(void)
{
    void *pgd = aligned_alloc(PAGE_4K_SIZE, PAGE_4K_SIZE);
    if (pgd)
        memset(pgd, 0, PAGE_4K_SIZE);
    return (ptbl_t)pgd;
}

void vmm_free_user_map(ptbl_t pgdir)
{
    g_afv.vmm_free_user_map_calls++;
    g_afv.vmm_free_user_map_seq = ++g_afv.seq;
    free(pgdir);
}

void x86_mm_free_user_map(struct mm_struct *mm)
{
    if (mm && mm->pgdir)
        vmm_free_user_map((ptbl_t)Phy_To_Virt((uint64_t)mm->pgdir));
}

void x86_user_resident_finish(struct user_resident_leaf *leaf)
{
    if (!leaf)
        return;
    if (leaf->owner == USER_RESIDENT_COW && leaf->pa != 0)
        pmm_cow_release(leaf->pa, NULL);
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
    g_afv.fork_vma_copy_calls++;
    if (g_afv.fail_fork_vma_copy)
        return -ENOMEM;
    for (list_t *p = parent_mm->vma_list.next; p != &parent_mm->vma_list;
         p = p->next) {
        vma_t *pv = container_of(p, vma_t, list);
        vma_t *cv = (vma_t *)calloc(1, sizeof(*cv));
        if (!cv)
            return -ENOMEM;
        *cv = *pv;
        list_init(&cv->list);
        list_add_to_before(&child_mm->vma_list, &cv->list);
    }
    return 0;
}

vma_t *vm_area_lookup(mm_t *mm, uint64_t va)
{
    if (!mm)
        return NULL;
    for (list_t *p = mm->vma_list.next; p != &mm->vma_list; p = p->next) {
        vma_t *v = container_of(p, vma_t, list);
        if (va >= v->vm_start && va < v->vm_end)
            return v;
    }
    return NULL;
}

void vma_free_all(mm_t *mm)
{
    g_afv.vma_free_all_calls++;
    g_afv.vma_free_all_seq = ++g_afv.seq;
    if (!mm)
        return;
    while (!list_is_empty(&mm->vma_list)) {
        list_t *n = list_next(&mm->vma_list);
        list_del(n);
        vma_t *v = container_of(n, vma_t, list);
        free(v);
    }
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
    return calloc(1, 512);
}

/* ── Selftest observation hooks ────────────────────────────── */

bool sched_fork_test_hit(pid_t parent_pid, enum sched_fork_test_point point)
{
    (void)parent_pid;
    return g_afv.fail_test_point == (int)point;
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

void x86_fork_test_snapshot_child_stack(struct mm_struct *child_mm,
                                         pid_t parent_pid)
{
    (void)child_mm;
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

int blocker_wait(blocker_check_t check, int type, bool signal_can_wake)
{
    (void)check;
    (void)type;
    (void)signal_can_wake;
    abort();
}
