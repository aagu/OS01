/*
 * test/mock/brk/brk_stubs.c — Stub implementations for the brk-
 * page ownership test (hosttests/cases/test_brk_suite.c).
 *
 * Strategy C (Hybrid): the test compiles the REAL
 * kernel/memory/vma.c so mm_set_brk is exercised against observable
 * state.  We provide:
 *   - 4 KiB-aligned host-heap page pool (page_pool_records +
 *     total_allocs + total_frees counters).
 *   - A flat indexed PTE table that records (pte, phys, flags)
 *     per user 4 KiB page (no PAGE_HUGE — brk never creates huge
 *     leaves).  vmm_pt_walk / x86_vmm_map_4k / vmm_unmap_4k_page
 *     operate on this table.
 *   - Per-phys COW refcounting (page_cow_get / page_cow_put /
 *     page_cow_refs) so the COW shrink / COW fault paths produce
 *     observable state changes.
 *   - arch_flush_tlb_all counter so the test verifies mm_set_brk
 *     flushes SMP TLBs on grow, shrink and rollback paths.
 *
 * Failure injection: brk_state.inject_alloc_fail_at /
 * inject_map_fail_at cause the corresponding stub to start
 * returning failure at the Nth successful call.
 */
#include "brk_stubs.h"
#include "brk_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <assert.h>

#include <memory/vmm.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/pte_bits.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)   /* PAGE_VALID, PAGE_USER, PAGE_WRITE, PAGE_COW, PAGE_PROTNONE */

/* posix_memalign (POSIX 1003.1-2001) — elf_load_stubs.c has the
 * same rationale for declaring it explicitly. */
extern int posix_memalign(void **memptr, size_t alignment, size_t size);

/* ── Global state ─────────────────────────────────────────── */
brk_state_t brk_state;
brk_page_record_t brk_page_pool[BRK_PAGE_POOL_SIZE];

static int pool_initialised = 0;

/* ── Page-pool init + helpers ────────────────────────────── */
void brk_page_pool_init(void)
{
    if (pool_initialised) return;
    pool_initialised = 1;
    for (int i = 0; i < BRK_PAGE_POOL_SIZE; i++) {
        void *p = NULL;
        if (posix_memalign(&p, 4096, 4096) != 0 || !p) {
            abort();
        }
        memset(p, 0, 4096);
        brk_page_pool[i].phys     = (uint64_t)(uintptr_t)p;
        brk_page_pool[i].backing  = p;
        brk_page_pool[i].in_use   = 0;
        brk_page_pool[i].cow_refs = 0;
    }
}

/* ── Stub `current` ───────────────────────────────────────── */
static task_t brk_stub_task = {0};

void brk_stubs_reset(void)
{
    brk_page_pool_init();
    memset(&brk_state, 0, sizeof(brk_state));
    brk_arch_flushes = 0;
    brk_events_reset();
    brk_stub_task.mm = NULL;
    brk_sync_check_phys = 0;
    brk_refs_at_sync = -1;
    for (int i = 0; i < BRK_PAGE_POOL_SIZE; i++) {
        brk_page_pool[i].in_use   = 0;
        brk_page_pool[i].cow_refs = 0;
    }
}

brk_page_record_t *brk_find_page(uint64_t phys)
{
    if (!pool_initialised) return NULL;
    for (int i = 0; i < BRK_PAGE_POOL_SIZE; i++) {
        if (brk_page_pool[i].phys == phys) return &brk_page_pool[i];
    }
    return NULL;
}

task_t *brk_stub_current(void) { return &brk_stub_task; }

void brk_stub_set_mm(mm_t *mm) { brk_stub_task.mm = mm; }

/* kmalloc / kfree are provided by libmock-core.a (mock_alloc.c). */

/* ── VFS stub (do_mmap/do_munmap never reach here, but vma.c
 * transitively references the symbols) ─────────────────────── */
vfs_node_t *vfs_node_get(vfs_node_t *node) { return node; }
void        vfs_node_put(vfs_node_t *node) { (void)node; }

/* ── mm_set_brk stub (RED fallback) ───────────────────────
 * Provided as a weak symbol so the production vma.c's strong
 * definition overrides it once mm_set_brk is implemented.  Until
 * then, every test case that calls mm_set_brk gets -ENOSYS and
 * fails — that's the RED state we want before the implementation
 * lands in kernel/memory/vma.c. */
__attribute__((weak)) int mm_set_brk(mm_t *mm, uint64_t requested,
                                     uint64_t *result)
{
    (void)mm; (void)requested; (void)result;
    return -ENOSYS;
}


/* ── tlb_shootdown — SMP TLB flush counter ────────────────
 * Production tlb_shootdown() lives in kernel/memory/tlb.c (not
 * compiled for the host).  mm_set_brk calls this after leaf-map
 * and leaf-unmap operations to honour the "synchronize SMP TLBs"
 * contract — see the brief.  The counter increments every call
 * so the test verifies mm_set_brk does the synchronization. */
void tlb_shootdown(void) { brk_state.total_tlb_shootdowns++; brk_record_event('S'); }

unsigned long brk_arch_flushes = 0;

/* Sync-time COW refcount snapshot (review fix 2): when a test marks
 * a phys, the flush hook records the page's COW refcount AT SYNC
 * TIME — proving the ref was retained until the sync ran. */
uint64_t brk_sync_check_phys = 0;
int      brk_refs_at_sync    = -1;
void brk_mark_sync_check(uint64_t phys)
{
    brk_sync_check_phys = phys;
    brk_refs_at_sync = -1;
}
void brk_record_sync_snapshot(void)
{
    if (!brk_sync_check_phys) return;
    brk_page_record_t *rec = brk_find_page(brk_sync_check_phys);
    brk_refs_at_sync = rec ? rec->cow_refs : -1;
}

/* ── clear/flush/put/free event log ──────────────────────────── */
static char brk_event_buf[256];
static int  brk_event_n;
void brk_record_event(char c)
{
    if (brk_event_n < (int)sizeof(brk_event_buf))
        brk_event_buf[brk_event_n++] = c;
}
const char *brk_event_log(void) { return brk_event_buf; }
int  brk_event_count(void)      { return brk_event_n; }
void brk_events_reset(void)     { brk_event_n = 0; memset(brk_event_buf, 0, sizeof(brk_event_buf)); }

/* ── alloc_4k_page / free_4k_page ────────────────────────── */
uint64_t alloc_4k_page(void)
{
    brk_page_pool_init();
    /* Honour failure injection: AFTER N successful allocs, the
     * NEXT call returns 0 (OOM).  Tests use this to verify
     * mm_set_brk's OOM rollback frees staged leaves. */
    if (brk_state.inject_alloc_fail_at > 0 &&
        brk_state.total_allocs + 1 == brk_state.inject_alloc_fail_at) {
        return 0;
    }
    for (int i = 0; i < BRK_PAGE_POOL_SIZE; i++) {
        if (!brk_page_pool[i].in_use) {
            brk_page_pool[i].in_use = 1;
            /* Zero the backing so every freshly-committed heap
             * leaf starts at zero. */
            memset(brk_page_pool[i].backing, 0, 4096);
            brk_state.total_allocs++;
            return brk_page_pool[i].phys;
        }
    }
    /* Pool exhausted — production returns 0 (OOM). */
    return 0;
}

void free_4k_page(uint64_t phys)
{
    brk_record_event('f');
    brk_page_pool_init();
    brk_page_record_t *rec = brk_find_page(phys);
    if (!rec) return;
    if (!rec->in_use) return;  /* silent on double-free */
    rec->in_use = 0;
    brk_state.total_frees++;
}

/* ── PTE table helpers ───────────────────────────────────── */
int brk_pte_index_for(uint64_t va)
{
    if (va < BRK_PTE_USER_OFFSET) return -1;
    uint64_t off = va - BRK_PTE_USER_OFFSET;
    if (off >= (uint64_t)BRK_PTE_TABLE_SIZE * 0x1000UL) return -1;
    return (int)(off >> 12);
}

brk_pte_record_t *brk_find_mapping(uint64_t va)
{
    int idx = brk_pte_index_for(va);
    if (idx < 0) return NULL;
    if (!(brk_state.ptes[idx].pte & PAGE_VALID)) return NULL;
    return &brk_state.ptes[idx];
}

/* ── COW refcount helpers ──────────────────────────────────
 * page_cow_refs reads the per-phys counter; get/put put in/decrement.
 * Production semantics: page_cow_put returns true when the count
 * reaches zero (caller typically frees the phys in that case).
 *
 * Our vmm_unmap_4k_page uses page_cow_put like production:
 *   if (page_cow_put(phys)) free_4k_page(phys);
 * so the count must transition through 0 → true for the phys to
 * be released. */
void page_cow_get(uint64_t phys)
{
    brk_page_pool_init();
    brk_page_record_t *rec = brk_find_page(phys);
    if (!rec) return;
    rec->cow_refs++;
    brk_state.total_cow_gets++;
}

bool page_cow_put(uint64_t phys)
{
    brk_record_event('P');
    brk_page_pool_init();
    brk_page_record_t *rec = brk_find_page(phys);
    if (!rec) return true;
    if (rec->cow_refs > 0) rec->cow_refs--;
    if (rec->cow_refs == 0) {
        brk_state.total_cow_puts++;
        return true;     /* production returns true on zero */
    }
    return false;
}

uint16_t page_cow_refs(uint64_t phys)
{
    brk_page_pool_init();
    brk_page_record_t *rec = brk_find_page(phys);
    if (!rec) return 0;
    return rec->cow_refs;
}

/* ── vmm_pt_walk / x86_vmm_map_4k / vmm_unmap_4k_page ────
 * Flat indexed PTE table — no intermediate page-table levels,
 * no PAGE_HUGE leaves.  Brk must never touch a 2 MiB leaf.
 *
 * alloc_4k_page must be called before map so the phys is recorded.
 * The test verifies this contract (no "map-without-alloc"). */
uint64_t *vmm_pt_walk(uint64_t *pgdir, uint64_t virt,
                      uint64_t flags, int allocate)
{
    (void)pgdir; (void)flags;
    int idx = brk_pte_index_for(virt);
    if (idx < 0) return NULL;
    return &brk_state.ptes[idx].pte;
}

int x86_vmm_map_4k(uint64_t *pgdir, uint64_t phys,
                    uint64_t virt, uint64_t flags)
{
    (void)pgdir;

    /* Honour failure injection: AFTER N successful maps, the next
     * call returns -1. */
    if (brk_state.inject_map_fail_at > 0 &&
        brk_state.total_maps + 1 == brk_state.inject_map_fail_at) {
        return -1;
    }

    int idx = brk_pte_index_for(virt);
    if (idx < 0) return -1;
    if (phys & ~PAGE_4K_MASK) return -1;   /* mis-aligned */
    brk_pte_record_t *rec = &brk_state.ptes[idx];
    rec->pte   = x86_pte_4k_make(phys, flags);
    rec->phys  = phys;
    rec->flags = flags;
    brk_state.total_maps++;
    return 0;
}

void vmm_unmap_4k_page(uint64_t *pgdir, uint64_t virt)
{
    (void)pgdir;
    int idx = brk_pte_index_for(virt);
    if (idx < 0) return;
    brk_pte_record_t *rec = &brk_state.ptes[idx];

    /* Must check both Valid and PROTNONE -- PROTNONE pages have
     * Valid=0 but valid phys that must be freed. */
    if (!(rec->pte & (PAGE_VALID | PAGE_PROTNONE)))
        return;

    uint64_t phys = x86_pte_4k_pa(rec->pte);

    if (rec->pte & PAGE_COW) {
        /* COW-shared page: decrement refcount, free only when count hits 0 */
        if (page_cow_put(phys))
            free_4k_page(phys);
    } else {
        free_4k_page(phys);
    }
    rec->pte   = 0;
    rec->phys  = 0;
    rec->flags = 0;
    brk_state.total_unmaps++;
}

/* ── files_get_file / files_put_file — fd pin (link parity) ──
 * do_mmap resolves file-backed mappings through the fd table; these
 * harnesses never drive a file mmap, so the pin is a no-op. */
struct file *files_get_file(files_t *fs, int fd)
{
    (void)fs; (void)fd;
    return 0;
}
void files_put_file(struct file *f) { (void)f; }

/* ── Allocation-free leaf withdraw / release (munmap transaction) ── */
uint64_t x86_vmm_take_4k(uint64_t *root, uint64_t va)
{
    uint64_t *pte = vmm_pt_walk(root, va, 0, 0);
    if (!pte) return 0;
    uint64_t old = *pte;
    *pte = 0;
    if (!(old & (PAGE_VALID | PAGE_PROTNONE))) return 0;
    brk_state.total_unmaps++;
    brk_record_event('c');
    return old;
}
bool x86_vmm_has_2m(uint64_t *root, uint64_t va) { (void)root; (void)va; return false; }
uint64_t x86_vmm_take_2m(uint64_t *root, uint64_t va) { (void)root; (void)va; return 0; }
static bool mock_peek_2m(uint64_t *root, uint64_t va, uint64_t *entry_out) { (void)root; (void)va; (void)entry_out; return false; }
static void mock_free_2m(uint64_t pa) { (void)pa; }
#include "x86_user_resident_mock.h"

/* The device transaction is not exercised by this harness. */
int x86_vmm_prepare_4k_range(uint64_t *root, uint64_t start, uint64_t end)
{
    (void)root; (void)start; (void)end;
    return 0;
}

struct shared_backing;
struct vfs_node;
__attribute__((weak)) int shared_backing_page(struct shared_backing *b, uint64_t idx, uint64_t *pa) { (void)b; (void)idx; (void)pa; return -EFAULT; }
__attribute__((weak)) int shared_backing_create_anon(struct shared_backing **o) { (void)o; return -ENOMEM; }
__attribute__((weak)) int shared_backing_open_file(struct vfs_node *n, struct shared_backing **o) { (void)n; (void)o; return -EOPNOTSUPP; }
__attribute__((weak)) int vfs_read(struct vfs_node *n, uint64_t o, uint64_t s, void *b) { (void)n; (void)o; (void)s; (void)b; return -EIO; }

struct shared_backing;
struct vfs_node;
__attribute__((weak)) void shared_backing_get(struct shared_backing *backing)
{
    (void)backing;
}
__attribute__((weak)) void shared_backing_put(struct shared_backing *backing)
{
    (void)backing;
}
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
