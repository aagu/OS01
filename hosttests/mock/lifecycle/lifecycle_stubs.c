/*
 * test/mock/lifecycle/lifecycle_stubs.c — Stub implementations
 * for compiling and running the production kernel/memory/vma.c
 * against the host harness (test_process_image_lifecycle).
 *
 * Uses -Wl,--wrap=kmalloc so the test TU can inject kmalloc
 * failures via __wrap_kmalloc while the production vma.c still
 * sees a normal kmalloc symbol.
 */
#include "lifecycle_stubs.h"
#include "lifecycle_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <assert.h>

#include <memory/pmm.h>
#include <memory/vmm.h>
#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)   /* PAGE_VALID, PAGE_HUGE, PAGE_NO_EXEC, PAGE_USER_PMD */

/* posix_memalign (POSIX 1003.1-2001) — see elf_load_stubs.c for
 * the rationale on declaring it explicitly. */
extern int posix_memalign(void **memptr, size_t alignment, size_t size);

/* ── Fake user page table for the stack-page single-free test ──
 * See lifecycle_stubs.h for the structure layout.  These arrays are
 * the only state the stub vmm_free_user_map understands; passing
 * any other pointer is a no-op.  test_user_pgd[0] is the only
 * non-zero PGD entry; test_user_pud_page[0] is the only non-zero
 * PUD entry; test_user_pmd_lo covers VA [0, 2 MiB) and
 * test_user_pmd_stack covers VA [2 MiB, 4 MiB) (USER_STACK_BASE
 * lives at 2 MiB-aligned 0x1400000, so PMD index 1 is where the
 * stack mapping sits).
 *
 * Allocated 4 KiB-aligned via posix_memalign so PAGE_4K_MASK in
 * the walker preserves the pointer value. */
uint64_t *test_user_pgd;
uint64_t *test_user_pud_page;
uint64_t *test_user_pmd_lo;
uint64_t *test_user_pmd_stack;

static int pgdir_allocated = 0;

static void allocate_test_pgdir(void)
{
    if (pgdir_allocated) return;
    pgdir_allocated = 1;
    posix_memalign((void **)&test_user_pgd,       4096, LIFECYCLE_PGD_SIZE * sizeof(uint64_t));
    posix_memalign((void **)&test_user_pud_page,  4096, LIFECYCLE_PUD_SIZE * sizeof(uint64_t));
    posix_memalign((void **)&test_user_pmd_lo,    4096, LIFECYCLE_PMD_SIZE * sizeof(uint64_t));
    posix_memalign((void **)&test_user_pmd_stack, 4096, LIFECYCLE_PMD_SIZE * sizeof(uint64_t));
}

/* ── Stub `current` (lifecycle_runtime.h redefines the macro) ──
 * The test never invokes do_mmap / do_munmap / do_mprotect, so the
 * .mm / .files / .addr_limit fields are never read.  Use a static
 * zero-initialised task_t — accessing any field returns NULL/0. */
static task_t stub_current_task = { 0 };
task_t *current_task_for_host_test(void) { return &stub_current_task; }

/* ── kmalloc / kfree ────────────────────────────────────────
 * These symbols provide the "real" kmalloc / kfree that the test's
 * __wrap_kmalloc / __wrap_kfree wrap (linker flag:
 *   -Wl,--wrap=kmalloc,--wrap=kfree).
 *
 * Production <memory/slab.h> declares them; we skip the header to
 * avoid its full impl surface.  Implementation: thin wrappers over
 * libc malloc / free, satisfying the production vma.c call sites.
 *
 * NOTE: do NOT link mock_kernel.o into this binary — its own
 * kmalloc / kfree symbols would clash with these. */
void *kmalloc(size_t size)        { return malloc(size); }
size_t kfree(void *ptr)           { free(ptr); return 1; }

/* ── vmm_unmap_4k_page / vmm_pt_walk / x86_vmm_map_4k ─────
 * Stubs so vma.c's link succeeds.  The lifecycle suite drives the
 * real do_mprotect, so vmm_pt_walk points at a small registry of
 * fake PTE slots (see the PTE registry below); unregistered VAs are
 * empty slots and return NULL.  x86_vmm_map_4k and tlb_shootdown
 * are referenced by mm_set_brk (Task 4), which the lifecycle test
 * never calls, but the production vma.c still needs the symbols at
 * link time. */
void     vmm_unmap_4k_page(uint64_t *pgdir, uint64_t virt)
{
    (void)pgdir; (void)virt;
}
int      x86_vmm_map_4k(uint64_t *pgdir, uint64_t phys,
                         uint64_t virt, uint64_t flags)
{
    (void)pgdir; (void)phys; (void)virt; (void)flags;
    return 0;
}

/* ── Fake 4 KiB PTE registry ────────────────────────────────
 * The mprotect tests only need "a leaf exists at this VA with this
 * value" and "an absent leaf stays absent", so a flat registry
 * replaces the four-level walk. */
typedef struct {
    uint64_t va;
    uint64_t value;
    int      in_use;
} lifecycle_pte_slot_t;

static lifecycle_pte_slot_t pte_slots[LIFECYCLE_PTE_SLOTS];
static uint64_t flush_snapshot[LIFECYCLE_PTE_SLOTS];
static int      flush_snapshot_valid[LIFECYCLE_PTE_SLOTS];

/* Event-log size, reset by lifecycle_stubs_reset(). */
static int event_count;

/* Forced -ENOMEM/-EINVAL from the table preparer (0 = succeed). */
static int prepare_fail_rc;

/* Modeled 2 MiB user block (0 = none). */
static uint64_t has_2m_block;

void lifecycle_pte_reset(void)
{
    memset(pte_slots, 0, sizeof(pte_slots));
    memset(flush_snapshot, 0, sizeof(flush_snapshot));
    memset(flush_snapshot_valid, 0, sizeof(flush_snapshot_valid));
}

void lifecycle_pte_set(uint64_t va, uint64_t value)
{
    for (int i = 0; i < LIFECYCLE_PTE_SLOTS; i++) {
        if (pte_slots[i].in_use && pte_slots[i].va == va) {
            pte_slots[i].value = value;
            return;
        }
    }
    for (int i = 0; i < LIFECYCLE_PTE_SLOTS; i++) {
        if (!pte_slots[i].in_use) {
            pte_slots[i].in_use = 1;
            pte_slots[i].va = va;
            pte_slots[i].value = value;
            return;
        }
    }
    abort();    /* test bug: registry exhausted */
}

uint64_t *lifecycle_pte_get(uint64_t va)
{
    for (int i = 0; i < LIFECYCLE_PTE_SLOTS; i++) {
        if (pte_slots[i].in_use && pte_slots[i].va == va)
            return &pte_slots[i].value;
    }
    return NULL;
}

uint64_t *vmm_pt_walk(uint64_t *pgdir, uint64_t virt,
                      uint64_t flags, int allocate)
{
    (void)pgdir; (void)flags; (void)allocate;
    return lifecycle_pte_get(virt);
}

/* ── Allocation-free leaf withdraw / release ──────────────────
 * The production implementations live in kernel/memory/vmm.c; the
 * lifecycle harness models the same semantics over its PTE registry
 * and page pool so the munmap transaction is observable. */
uint64_t x86_vmm_take_4k(uint64_t *root, uint64_t va)
{
    (void)root;
    uint64_t *pte = lifecycle_pte_get(va);
    if (!pte) return 0;
    uint64_t old = *pte;
    *pte = 0;
    if (!(old & (PAGE_VALID | PAGE_PROTNONE))) return 0;
    return old;
}

bool x86_vmm_has_2m(uint64_t *root, uint64_t va)
{
    (void)root;
    return has_2m_block != 0 && (va & PAGE_2M_MASK) == has_2m_block;
}

void lifecycle_set_has_2m(uint64_t block)
{
    has_2m_block = block & PAGE_2M_MASK;
}

uint64_t x86_vmm_take_2m(uint64_t *root, uint64_t va)
{
    (void)root;
    if (has_2m_block != 0 && (va & PAGE_2M_MASK) == has_2m_block) {
        /* Emulate the production take on the mocked [2 MiB, 4 MiB)
         * window: clear the leaf at its block base and hand back
         * the old descriptor. */
        if (test_user_pmd_stack && (va & PAGE_2M_MASK) == 0x200000UL) {
            uint64_t old = test_user_pmd_stack[0];
            test_user_pmd_stack[0] = 0;
            return old;
        }
    }
    return 0;
}

static bool mock_peek_2m(uint64_t *root, uint64_t va, uint64_t *entry_out)
{
    (void)root;
    if (has_2m_block != 0 && (va & PAGE_2M_MASK) == has_2m_block) {
        if (test_user_pmd_stack && (va & PAGE_2M_MASK) == 0x200000UL) {
            *entry_out = test_user_pmd_stack[0];
            return *entry_out != 0;
        }
        *entry_out = 0x800000UL | PAGE_VALID | PAGE_HUGE | PAGE_USER;
        return true;
    }
    return false;
}
static void mock_free_2m(uint64_t pa) { (void)pa; }
#include "x86_user_resident_mock.h"

/* Model intermediate-table preparation by registering an empty slot
 * for every VA in the range; the transaction's later direct PTE write
 * then finds one. */
void lifecycle_set_prepare_fail(int rc)
{
    prepare_fail_rc = rc;
}

int x86_vmm_prepare_4k_range(uint64_t *root, uint64_t start, uint64_t end)
{
    (void)root;
    if (prepare_fail_rc)
        return prepare_fail_rc;
    for (uint64_t va = start; va < end; va += PAGE_4K_SIZE)
        if (!lifecycle_pte_get(va))
            lifecycle_pte_set(va, 0);
    return 0;
}

/* Not reached: the stub above never rolls back. */
void x86_vmm_local_sync(void) { }

/* mm_set_brk (Task 4) references tlb_shootdown; the lifecycle test
 * never calls mm_set_brk, but the link needs the symbol. */
void tlb_shootdown(void) { (void)0; }

/* ── vmm_free_user_map — minimal page-table walker ──────────
 * The destroy_unpublished_user_mm helper calls vmm_free_user_map
 * to release the user page tables.  For the lifecycle test we
 * model the production walker (kernel/memory/vmm.c:130-176) at
 * minimum fidelity: handle the PAGE_HUGE branch the user stack
 * lives in (the spawn flow maps the stack as PAGE_USER_PMD =
 * 2 MiB huge page at USER_STACK_BASE = 0x1400000).
 *
 * The walker only knows about test_user_pgd / test_user_pud_page /
 * test_user_pmd_lo / test_user_pmd_stack — passing any other pgdir
 * pointer is a no-op.  This is sufficient for the lifecycle test:
 * a single PMD huge leaf is enough to exercise the single-free
 * invariant. */
void vmm_free_user_map(uint64_t *pgdir)
{
    allocate_test_pgdir();
    if (pgdir != test_user_pgd) return;

    /* The walker only walks level 0 of the PGD — production
     * code uses 512-way at each level, but our fake pgdir has
     * exactly one entry (index 0) pointing at test_user_pud_page. */
    if (!(test_user_pgd[0] & PAGE_VALID)) return;
    uint64_t *pud = (uint64_t *)(uintptr_t)(test_user_pgd[0] & PAGE_4K_MASK);
    if (pud != test_user_pud_page) return;

    /* PUD entry 0 → test_user_pmd_lo covers VA [0, 2 MiB).
     * PUD entry 1 → test_user_pmd_stack covers VA [2 MiB, 4 MiB)
     * (USER_STACK_BASE = 0x1400000 ∈ [2 MiB, 4 MiB) →
     *  PMD index 0 in test_user_pmd_stack). */
    for (int l1 = 0; l1 < 2; l1++) {
        uint64_t *pmd;
        if (l1 == 0) {
            if (!(test_user_pud_page[0] & PAGE_VALID)) continue;
            uint64_t *p = (uint64_t *)(uintptr_t)(test_user_pud_page[0] & PAGE_4K_MASK);
            if (p != test_user_pmd_lo) continue;
            pmd = test_user_pmd_lo;
        } else {
            if (!(test_user_pud_page[1] & PAGE_VALID)) continue;
            uint64_t *p = (uint64_t *)(uintptr_t)(test_user_pud_page[1] & PAGE_4K_MASK);
            if (p != test_user_pmd_stack) continue;
            pmd = test_user_pmd_stack;
        }
        for (int l2 = 0; l2 < LIFECYCLE_PMD_SIZE; l2++) {
            uint64_t pmde = pmd[l2];
            if (!(pmde & PAGE_VALID)) continue;
            if (!(pmde & PAGE_HUGE)) continue;
            /* Production extracts the 2 MiB leaf PA via x86_pte_2m_pa
             * (bits 51:21).  The host harness records a host-heap
             * pointer that is NOT 2 MiB-aligned, so the codec's PA
             * field would truncate it; the mock instead masks off only
             * the NX bit (bit 63) and the flag bits (low 8) — the test
             * puts `stack_phys | PAGE_USER_PMD` into the PMD entry, so
             * that recovers the recorded phys exactly. */
            uint64_t phys = pmde & ~((uint64_t)PAGE_NO_EXEC | 0xFFULL);
            free_4k_page(phys);
            /* Clear the entry so a second walk (e.g. an idempotent
             * re-destroy) does not double-free.  Production
             * vmm_free_user_map does the same at vmm.c:160-164. */
            pmd[l2] = 0;
        }
    }
}

void x86_mm_free_user_map(mm_t *mm)
{
    if (mm && mm->pgdir)
        vmm_free_user_map((uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir));
}

/* ── Global state ─────────────────────────────────────────── */
lifecycle_state_t lifecycle_state;
lifecycle_page_record_t lifecycle_page_pool[LIFECYCLE_PAGE_POOL_SIZE];

static int pool_initialised = 0;

static void pool_init_once(void)
{
    if (pool_initialised) return;
    pool_initialised = 1;
    for (int i = 0; i < LIFECYCLE_PAGE_POOL_SIZE; i++) {
        void *p = NULL;
        if (posix_memalign(&p, 4096, 4096) != 0 || !p) {
            abort();
        }
        memset(p, 0, 4096);
        lifecycle_page_pool[i].backing = p;
        lifecycle_page_pool[i].phys = (uint64_t)(uintptr_t)p;
        lifecycle_page_pool[i].in_use = 0;
    }
}

void lifecycle_stubs_reset(void)
{
    pool_init_once();
    memset(&lifecycle_state, 0, sizeof(lifecycle_state));
    /* Mark every page free (in_use=0); do NOT zero backing — the
     * test may have left non-zero data there. */
    for (int i = 0; i < LIFECYCLE_PAGE_POOL_SIZE; i++) {
        lifecycle_page_pool[i].in_use = 0;
    }
    lifecycle_pte_reset();
    lifecycle_cow_reset();
    lifecycle_files_reset();
    event_count = 0;
    prepare_fail_rc = 0;
    has_2m_block = 0;
}

lifecycle_page_record_t *lifecycle_find_page(uint64_t phys)
{
    pool_init_once();
    for (int i = 0; i < LIFECYCLE_PAGE_POOL_SIZE; i++) {
        if (lifecycle_page_pool[i].phys == phys)
            return &lifecycle_page_pool[i];
    }
    return NULL;
}

/* ── alloc_4k_page / free_4k_page ─────────────────────────── */
uint64_t alloc_4k_page(void)
{
    pool_init_once();
    for (int i = 0; i < LIFECYCLE_PAGE_POOL_SIZE; i++) {
        if (!lifecycle_page_pool[i].in_use) {
            lifecycle_page_pool[i].in_use = 1;
            memset(lifecycle_page_pool[i].backing, 0, 4096);
            lifecycle_state.total_allocs++;
            return lifecycle_page_pool[i].phys;
        }
    }
    /* Pool exhausted — production returns 0 (OOM).  The test never
     * allocates more than ~16 pages, so this is purely defensive. */
    return 0;
}

void free_4k_page(uint64_t phys)
{
    pool_init_once();
    lifecycle_page_record_t *rec = lifecycle_find_page(phys);
    if (!rec) {
        /* Freeing unknown phys — production would kpanic; host just
         * drops it.  Should not happen in this test. */
        return;
    }
    if (!rec->in_use) {
        /* Double-free: drop silently. */
        return;
    }
    rec->in_use = 0;
    lifecycle_state.total_frees++;
}

/* ── vfs_node_get / vfs_node_put — counted no-op references ──
 * VMAs created by the mprotect split tests carry a fake file node,
 * so each split's vfs_node_get (and each x86_vma_destroy_node's
 * vfs_node_put) must be observable.  The node itself is opaque. */
vfs_node_t *vfs_node_get(vfs_node_t *node)
{
    lifecycle_state.vfs_get_calls++;
    return node;
}
void        vfs_node_put(vfs_node_t *node)
{
    (void)node;
    lifecycle_state.vfs_put_calls++;
}

/* ── Fake files_t / fd path (MAP_FIXED) ─────────────────────
 * Production do_mmap pins a file descriptor with files_get_file()
 * before taking the node reference.  The harness models one static
 * descriptor table; file_t objects are owned by the test. */
static files_t lifecycle_fake_files;

void lifecycle_files_reset(void)
{
    memset(&lifecycle_fake_files, 0, sizeof(lifecycle_fake_files));
    spin_init(&lifecycle_fake_files.lock);
}

files_t *lifecycle_files_table(void)
{
    return &lifecycle_fake_files;
}

int lifecycle_files_install(int fd, file_t *f)
{
    if (fd < 0 || fd >= NOFILE) return -EINVAL;
    lifecycle_fake_files.fd[fd] = f;
    return 0;
}

file_t *files_get_file(files_t *fs, int fd)
{
    lifecycle_state.files_get_calls++;
    if (!fs || fd < 0 || fd >= NOFILE) return NULL;
    file_t *f = fs->fd[fd];
    if (f) f->refcount++;
    return f;
}

void files_put_file(file_t *f)
{
    lifecycle_state.files_put_calls++;
    if (f && f->refcount > 0) f->refcount--;
}

/* ── page_cow_refs / page_cow_put — counted COW table ───────
 * mprotect must NOT allocate or drop COW references any more, so
 * the tests assert cow_put_calls stays zero while refs are read
 * (or preserved) across PROT_NONE / PROT_READ / PROT_READ|WRITE
 * transitions.  Unknown phys keeps the historical "1 reference"
 * answer so unrelated lifecycle tests are unaffected. */
typedef struct {
    uint64_t phys;
    uint16_t refs;
    int      in_use;
} lifecycle_cow_slot_t;

static lifecycle_cow_slot_t cow_slots[LIFECYCLE_COW_SLOTS];

void lifecycle_cow_reset(void)
{
    memset(cow_slots, 0, sizeof(cow_slots));
}

void lifecycle_cow_set(uint64_t phys, uint16_t refs)
{
    for (int i = 0; i < LIFECYCLE_COW_SLOTS; i++) {
        if (cow_slots[i].in_use && cow_slots[i].phys == phys) {
            cow_slots[i].refs = refs;
            return;
        }
    }
    for (int i = 0; i < LIFECYCLE_COW_SLOTS; i++) {
        if (!cow_slots[i].in_use) {
            cow_slots[i].in_use = 1;
            cow_slots[i].phys = phys;
            cow_slots[i].refs = refs;
            return;
        }
    }
    abort();    /* test bug: COW table exhausted */
}

bool page_cow_put(uint64_t phys)
{
    lifecycle_state.cow_put_calls++;
    for (int i = 0; i < LIFECYCLE_COW_SLOTS; i++) {
        if (cow_slots[i].in_use && cow_slots[i].phys == phys) {
            if (cow_slots[i].refs > 0)
                cow_slots[i].refs--;
            return cow_slots[i].refs == 0;
        }
    }
    return true;    /* historical stub answer for an unregistered page */
}

uint16_t page_cow_refs(uint64_t phys)
{
    for (int i = 0; i < LIFECYCLE_COW_SLOTS; i++)
        if (cow_slots[i].in_use && cow_slots[i].phys == phys)
            return cow_slots[i].refs;
    return 1;
}

/* ── Sync event log (mprotect commit ordering) ──────────────
 * spin_lock/spin_unlock/arch_flush_tlb_all are redirected here by
 * lifecycle_runtime.h.  The flush hook also snapshots every
 * registered PTE, so a test can prove the PTE writes preceded the
 * TLB sync and that the sync preceded the unlock. */
static int event_log[LIFECYCLE_EVENT_SLOTS];

static void record_event(int kind)
{
    if (event_count < LIFECYCLE_EVENT_SLOTS)
        event_log[event_count++] = kind;
}

void lifecycle_sync_lock(void)   { lifecycle_state.lock_count++;   record_event(LIFECYCLE_EV_LOCK); }
void lifecycle_sync_unlock(void) { lifecycle_state.unlock_count++; record_event(LIFECYCLE_EV_UNLOCK); }

static int flush_free_snapshot;

void lifecycle_sync_flush(void)
{
    lifecycle_state.flush_count++;
    flush_free_snapshot = lifecycle_state.total_frees;
    for (int i = 0; i < LIFECYCLE_PTE_SLOTS; i++) {
        flush_snapshot_valid[i] = pte_slots[i].in_use;
        flush_snapshot[i] = pte_slots[i].in_use ? pte_slots[i].value : 0;
    }
    record_event(LIFECYCLE_EV_FLUSH);
}

int lifecycle_flush_free_count(void)
{
    return flush_free_snapshot;
}

int lifecycle_event_count(void) { return event_count; }
int lifecycle_event_at(int index)
{
    if (index < 0 || index >= event_count) return 0;
    return event_log[index];
}

uint64_t lifecycle_flush_snapshot(uint64_t va, int *valid)
{
    for (int i = 0; i < LIFECYCLE_PTE_SLOTS; i++) {
        if (pte_slots[i].in_use && pte_slots[i].va == va) {
            if (valid) *valid = flush_snapshot_valid[i];
            return flush_snapshot[i];
        }
    }
    if (valid) *valid = 0;
    return 0;
}

struct shared_backing;
struct vfs_node;
__attribute__((weak)) int shared_backing_open_file(struct vfs_node *n, struct shared_backing **o) { (void)n; (void)o; return -EOPNOTSUPP; }
__attribute__((weak)) int shared_backing_create_anon(struct shared_backing **o) { (void)o; return -ENOMEM; }
__attribute__((weak)) void shared_backing_get(struct shared_backing *b) { (void)b; }
__attribute__((weak)) void shared_backing_put(struct shared_backing *b) { (void)b; }
__attribute__((weak)) void shared_backing_mark_dirty(struct shared_backing *b, uint64_t idx) { (void)b; (void)idx; }
__attribute__((weak)) int shared_backing_page(struct shared_backing *b, uint64_t idx, uint64_t *pa) { (void)b; (void)idx; (void)pa; return -EFAULT; }
__attribute__((weak)) bool shared_backing_confirm_page(struct shared_backing *b, uint64_t idx, uint64_t pa, bool d) { (void)b; (void)idx; (void)pa; (void)d; return false; }
__attribute__((weak)) int shared_backing_writeback_range(struct shared_backing *b, uint64_t s, uint64_t e) { (void)b; (void)s; (void)e; return 0; }
__attribute__((weak)) int vfs_read(struct vfs_node *n, uint64_t o, uint64_t s, void *b) { (void)n; (void)o; (void)s; (void)b; return -EIO; }


struct shared_backing;
struct vfs_node;
__attribute__((weak)) void shared_backing_write_get(struct shared_backing *backing)
{
    (void)backing;
}
__attribute__((weak)) void shared_backing_write_put(struct shared_backing *backing)
{
    (void)backing;
}
__attribute__((weak)) int tmpfs_memfd_get_seals(struct vfs_node *node, uint32_t *out_seals)
{
    (void)node; (void)out_seals;
    return -EINVAL;
}
