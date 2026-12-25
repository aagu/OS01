/* @os01-test
 * id: test_x86_backing_residency
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: x86-backing-residency
 * scenarios: [memory.shared_backing.x86_residency]
 */
#include "test_framework.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <fs/vfs.h>
#include <memory/vma.h>
#include <memory/vm_area.h>
#include <memory/vmm.h>
#include <memory/shared_backing.h>
#include <memory/user_resident.h>
#include <memory/uaccess.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/vma.h>

int prepare_user_write_range(mm_t *mm, uint64_t addr, size_t len);

typedef unsigned long host_pthread_t;
extern int pthread_create(host_pthread_t *thread, const void *attr,
                          void *(*start_routine)(void *), void *arg);
extern int pthread_join(host_pthread_t thread, void **retval);
extern int posix_memalign(void **memptr, size_t alignment, size_t size);

/* ── Event log & pool ────────────────────────────────────────────── */
static char g_ev[64];
static int  g_ev_n;
static void rec_ev(char c)
{
    if (g_ev_n < (int)sizeof(g_ev) - 1)
        g_ev[g_ev_n++] = c;
}

#define POOL_SIZE 32
static uint64_t g_pool[POOL_SIZE];
static bool     g_pool_live[POOL_SIZE];
static int      g_pool_inited;
static int      g_pool_next;
static int      g_free_calls;
static int      g_shootdowns;

static void pool_init(void)
{
    if (g_pool_inited) return;
    g_pool_inited = 1;
    for (int i = 0; i < POOL_SIZE; i++) {
        void *p = NULL;
        if (posix_memalign(&p, 4096, 4096) != 0 || !p) abort();
        memset(p, 0, 4096);
        g_pool[i] = (uint64_t)(uintptr_t)p;
        g_pool_live[i] = false;
    }
}

uint64_t alloc_4k_page(void)
{
    pool_init();
    for (int step = 0; step < POOL_SIZE; step++) {
        int i = (g_pool_next + step) % POOL_SIZE;
        if (!g_pool_live[i]) {
            g_pool_next = (i + 1) % POOL_SIZE;
            g_pool_live[i] = true;
            memset((void *)(uintptr_t)g_pool[i], 0, 4096);
            return g_pool[i];
        }
    }
    return 0;
}

void free_4k_page(uint64_t phys)
{
    g_free_calls++;
    rec_ev('f');
    for (int i = 0; i < POOL_SIZE; i++) {
        if (g_pool[i] == phys) {
            g_pool_live[i] = false;
            return;
        }
    }
}

static bool page_is_live(uint64_t phys)
{
    for (int i = 0; i < POOL_SIZE; i++)
        if (g_pool[i] == phys)
            return g_pool_live[i];
    return false;
}

void page_cow_get(uint64_t phys) { (void)phys; }
bool page_cow_put(uint64_t phys) { (void)phys; return true; }
uint16_t page_cow_refs(uint64_t phys) { (void)phys; return 0; }

void *kmalloc(size_t size) { return calloc(1, size ? size : 1); }
size_t kfree(void *ptr) { free(ptr); return 1; }

/* ── Task list & fake PTEs ───────────────────────────────────────── */
mm_t init_mm;
union task_union init_task_union;
spinlock_T task_list_lock = { .lock = 1UL };
static task_t g_cur_task;
task_t *x86_backing_current_task(void) { return &g_cur_task; }

void mm_get(mm_t *mm)
{
    if (mm)
        __atomic_add_fetch(&mm->refcount, 1, __ATOMIC_RELAXED);
}

void mm_put(mm_t *mm)
{
    if (mm)
        __atomic_sub_fetch(&mm->refcount, 1, __ATOMIC_ACQ_REL);
}

#define TEST_VA_BASE 0x40000000UL
#define TEST_NPAGES  16
static uint64_t g_ptes[TEST_NPAGES];

uint64_t *vmm_pt_walk(uint64_t *pgdir, uint64_t virt, uint64_t flags, int allocate)
{
    (void)pgdir; (void)flags; (void)allocate;
    if (virt < TEST_VA_BASE || virt >= TEST_VA_BASE + TEST_NPAGES * PAGE_4K_SIZE)
        return NULL;
    return &g_ptes[(virt - TEST_VA_BASE) >> PAGE_4K_SHIFT];
}

/* Pause hooks for deterministic concurrency windows */
static volatile int g_pause_after_page = 0;
static volatile int g_fault_paused_after_page = 0;
static volatile int g_release_after_page = 0;

static volatile int g_pause_after_confirm = 0;
static volatile int g_fault_paused_in_map = 0;
static volatile int g_release_map_pause   = 0;

static volatile int g_signal_before_inval_lock = 0;
static volatile int g_inval_before_lock = 0;
static volatile int g_inval_saw_task_list_locked = 0;

static volatile int g_fail_vfs_read_from_off = -1;

void x86_backing_fault_after_page_hook(void)
{
    if (__atomic_load_n(&g_pause_after_page, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&g_fault_paused_after_page, 1, __ATOMIC_RELEASE);
        while (!__atomic_load_n(&g_release_after_page, __ATOMIC_ACQUIRE))
            ;
    }
}

void x86_backing_inval_before_lock_hook(mm_t *mm)
{
    (void)mm;
    if (__atomic_load_n(&task_list_lock.lock, __ATOMIC_RELAXED) != 1UL)
        __atomic_store_n(&g_inval_saw_task_list_locked, 1, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_signal_before_inval_lock, __ATOMIC_ACQUIRE))
        __atomic_store_n(&g_inval_before_lock, 1, __ATOMIC_RELEASE);
}

int x86_vmm_map_4k(uint64_t *pgdir, uint64_t phys, uint64_t virt, uint64_t flags)
{
    if (g_pause_after_confirm) {
        __atomic_store_n(&g_fault_paused_in_map, 1, __ATOMIC_RELEASE);
        while (!__atomic_load_n(&g_release_map_pause, __ATOMIC_ACQUIRE))
            ;
    }
    uint64_t *p = vmm_pt_walk(pgdir, virt, 0, 0);
    if (!p) return -ENOMEM;
    *p = x86_pte_4k_make(phys, flags);
    return 0;
}

bool x86_backing_range_accessible(void *pgtbl, uint64_t addr, uint64_t len, bool writable)
{
    (void)pgtbl; (void)writable;
    for (uint64_t va = addr & PAGE_4K_MASK; va < addr + len; va += PAGE_4K_SIZE) {
        uint64_t *p = vmm_pt_walk(NULL, va, 0, 0);
        if (!p || !(*p & PAGE_VALID))
            return false;
    }
    return true;
}

uint64_t x86_vmm_take_4k(uint64_t *root, uint64_t va)
{
    uint64_t *p = vmm_pt_walk(root, va, 0, 0);
    if (!p) return 0;
    uint64_t old = *p;
    *p = 0;
    return (old & (PAGE_VALID | PAGE_PROTNONE)) ? old : 0;
}
bool x86_vmm_has_2m(uint64_t *root, uint64_t va) { (void)root; (void)va; return false; }
uint64_t x86_vmm_take_2m(uint64_t *root, uint64_t va) { (void)root; (void)va; return 0; }
static bool mock_peek_2m(uint64_t *root, uint64_t va, uint64_t *entry_out) { (void)root; (void)va; (void)entry_out; return false; }
static void mock_free_2m(uint64_t pa) { (void)pa; }
#include "x86_user_resident_mock.h"

void x86_backing_flush_tlb_hook(void) { rec_ev('F'); }
void tlb_shootdown(void) { g_shootdowns++; rec_ev('S'); }

/* ── VFS stubs for shared_backing ────────────────────────────────── */
static vfs_mount_t g_mount;
static vfs_fs_type_t g_fstype = { .name = "ext2" };
static vfs_node_t g_file_node;
static unsigned char g_file_data[2 * PAGE_4K_SIZE];

static volatile int g_pause_in_vfs_read = 0;
static volatile int g_vfs_read_paused   = 0;
static volatile int g_release_vfs_read  = 0;

vfs_node_t *vfs_node_get(vfs_node_t *n) { return n; }
void vfs_node_put(vfs_node_t *n) { (void)n; }
int vfs_read(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer)
{
    if (g_fail_vfs_read_from_off >= 0 && (int)offset >= g_fail_vfs_read_from_off)
        return -EIO;
    if (g_pause_in_vfs_read) {
        __atomic_store_n(&g_vfs_read_paused, 1, __ATOMIC_RELEASE);
        while (!__atomic_load_n(&g_release_vfs_read, __ATOMIC_ACQUIRE))
            ;
    }
    if (offset >= node->size) return 0;
    uint64_t avail = node->size - offset;
    uint64_t n = size < avail ? size : avail;
    memcpy(buffer, g_file_data + offset, n);
    return (int)n;
}
int vfs_write(vfs_node_t *node, uint64_t offset, uint64_t size, void *buffer)
{
    (void)node; (void)offset; (void)size; (void)buffer;
    return (int)size;
}
void exec_retire_test_record(void *a, int b, uintptr_t c, uint64_t d) { (void)a;(void)b;(void)c;(void)d; }
void vmm_free_user_map(uint64_t *pgdir) { (void)pgdir; }
struct file *files_get_file(files_t *fs, int fd) { (void)fs;(void)fd; return NULL; }
void files_put_file(struct file *f) { (void)f; }

static mm_t g_mm;
static struct shared_backing *g_backing;

static void setup_fixture(uint64_t size, uint64_t vma_flags)
{
    pool_init();
    for (int i = 0; i < POOL_SIZE; i++) g_pool_live[i] = false;
    memset(g_ptes, 0, sizeof(g_ptes));
    g_ev_n = 0;
    memset(g_ev, 0, sizeof(g_ev));
    g_free_calls = 0;
    g_shootdowns = 0;
    g_pause_in_vfs_read = 0;
    g_vfs_read_paused = 0;
    g_release_vfs_read = 0;
    g_pause_after_page = 0;
    g_fault_paused_after_page = 0;
    g_release_after_page = 0;
    g_pause_after_confirm = 0;
    g_fault_paused_in_map = 0;
    g_release_map_pause = 0;
    g_signal_before_inval_lock = 0;
    g_inval_before_lock = 0;
    g_inval_saw_task_list_locked = 0;
    g_fail_vfs_read_from_off = -1;

    g_mount.fs_type = &g_fstype;
    memset(&g_file_node, 0, sizeof(g_file_node));
    g_file_node.type = VFS_FILE;
    g_file_node.mount = &g_mount;
    g_file_node.ino = 42;
    g_file_node.size = size;
    memset(g_file_data, 0xAB, sizeof(g_file_data));

    g_backing = NULL;
    assert_eq(0, shared_backing_open_file(&g_file_node, &g_backing));
    assert_not_null(g_backing);

    memset(&g_mm, 0, sizeof(g_mm));
    spin_init(&g_mm.lock);
    list_init(&g_mm.vma_list);
    g_mm.pgdir = (uint64_t *)0x100000ULL;

    vma_t *v = (vma_t *)kmalloc(sizeof(vma_t));
    assert_not_null(v);
    v->vm_start = TEST_VA_BASE;
    v->vm_end   = TEST_VA_BASE + 2 * PAGE_4K_SIZE;
    v->vm_flags = vma_flags;
    v->vm_shared_backing = g_backing;
    list_init(&v->list);
    vm_area_insert_sorted(&g_mm, v);

    memset(&init_task_union, 0, sizeof(init_task_union));
    memset(&g_cur_task, 0, sizeof(g_cur_task));
    g_cur_task.mm = &g_mm;
    g_cur_task.addr_limit = 0xffff800000000000UL;
    list_init(&init_task_union.task.list);
    list_init(&g_cur_task.list);
    list_add_to_before(&init_task_union.task.list, &g_cur_task.list);
    spin_init(&task_list_lock);
}

void x86_mm_free_user_map(mm_t *mm)
{
    if (mm && mm->pgdir)
        vmm_free_user_map((uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir));
}

static void teardown_fixture(void)
{
    vma_free_all(&g_mm);
    g_backing = NULL;
}

static void *trunc_thread_fn(void *arg)
{
    uint64_t new_size = *(uint64_t *)arg;
    shared_backing_truncate(&g_file_node, new_size);
    return NULL;
}

static void *fault_thread_fn(void *arg)
{
    uint64_t va = *(uint64_t *)arg;
    int rc = x86_map_shared_fault(&g_mm, va);
    return (void *)(intptr_t)rc;
}

/* 1. Fault fetches old PA, pauses before confirm/install; truncate runs;
 *    fault resumes and returns -EAGAIN without installing old PA. */
TEST_FUNC(test_fault_stale_candidate_retry)
{
    setup_fixture(PAGE_4K_SIZE, VMA_SHARED | VMA_PROT_READ | VMA_PROT_WRITE);

    uint64_t old_pa = 0;
    assert_eq(0, shared_backing_page(g_backing, 0, &old_pa));
    assert_true(page_is_live(old_pa));

    g_pause_after_page = 1;
    host_pthread_t th;
    uint64_t va = TEST_VA_BASE;
    assert_eq(0, pthread_create(&th, NULL, fault_thread_fn, &va));

    while (!__atomic_load_n(&g_fault_paused_after_page, __ATOMIC_ACQUIRE))
        ;

    /* Truncate removes old_pa; new page at index 0 gets new_pa != old_pa. */
    g_file_node.size = 0;
    shared_backing_truncate(&g_file_node, 0);
    assert_false(page_is_live(old_pa));

    g_file_node.size = PAGE_4K_SIZE;
    uint64_t new_pa = 0;
    assert_eq(0, shared_backing_page(g_backing, 0, &new_pa));
    assert_true(new_pa != 0);

    __atomic_store_n(&g_release_after_page, 1, __ATOMIC_RELEASE);

    void *frc = NULL;
    assert_eq(0, pthread_join(th, &frc));
    assert_eq(-EAGAIN, (int)(intptr_t)frc);
    assert_eq(0UL, g_ptes[0]);

    /* Retry after -EAGAIN maps new_pa cleanly. */
    g_pause_after_page = 0;
    assert_eq(0, x86_map_shared_fault(&g_mm, TEST_VA_BASE));
    assert_eq(new_pa, x86_pte_4k_pa(g_ptes[0]));

    teardown_fixture();
}

TEST_FUNC(test_invalidate_waits_for_fault_install_concurrent)
{
    setup_fixture(PAGE_4K_SIZE, VMA_SHARED | VMA_PROT_READ | VMA_PROT_WRITE);

    uint64_t pa = 0;
    assert_eq(0, shared_backing_page(g_backing, 0, &pa));

    g_pause_after_confirm = 1;
    host_pthread_t th;
    uint64_t va = TEST_VA_BASE;
    assert_eq(0, pthread_create(&th, NULL, fault_thread_fn, &va));

    while (!__atomic_load_n(&g_fault_paused_in_map, __ATOMIC_ACQUIRE))
        ;

    /* Launch truncate while fault holds mm->lock: wait until truncate actually
     * reaches x86_invalidate_mm_backing's pre-lock hook, then verify pa is
     * still live while truncate blocks on mm->lock before releasing fault. */
    g_signal_before_inval_lock = 1;
    host_pthread_t tth;
    uint64_t trunc_sz = 0;
    assert_eq(0, pthread_create(&tth, NULL, trunc_thread_fn, &trunc_sz));

    while (!__atomic_load_n(&g_inval_before_lock, __ATOMIC_ACQUIRE))
        ;
    for (volatile int i = 0; i < 10000; i++)
        ;
    assert_true(page_is_live(pa));
    __atomic_store_n(&g_release_map_pause, 1, __ATOMIC_RELEASE);

    void *frc = NULL;
    assert_eq(0, pthread_join(th, &frc));
    assert_eq(0, (int)(intptr_t)frc);
    assert_eq(0, pthread_join(tth, NULL));

    /* Truncate saw and cleared the installed PTE, shot down TLB, and freed PA. */
    assert_eq(0UL, g_ptes[0]);
    assert_eq(1, g_shootdowns);
    assert_false(page_is_live(pa));

    teardown_fixture();
}

/* 3. Empty scan (PTE already cleared by another invalidator) still calls
 *    tlb_shootdown BEFORE freeing the dead PA. */
TEST_FUNC(test_empty_scan_still_shoots_down)
{
    setup_fixture(PAGE_4K_SIZE, VMA_SHARED | VMA_PROT_READ | VMA_PROT_WRITE);

    uint64_t pa = 0;
    assert_eq(0, shared_backing_page(g_backing, 0, &pa));
    /* Do NOT map g_ptes[0] (simulates another invalidator having cleared it). */
    assert_eq(0UL, g_ptes[0]);

    g_ev_n = 0;
    memset(g_ev, 0, sizeof(g_ev));
    g_file_node.size = 0;
    shared_backing_truncate(&g_file_node, 0);

    assert_eq(1, g_shootdowns);
    assert_eq(1, g_free_calls);
    assert_false(page_is_live(pa));
    /* 'S' (shootdown) strictly precedes 'f' (free). */
    assert_true(g_ev[0] == 'S' && g_ev[1] == 'f');

    teardown_fixture();
}

/* 4. Shared uaccess: 2-page range, page 1 succeeds, page 2 fails;
 *    page 1 remains mapped to object's current PA with zero PMM frees. */
TEST_FUNC(test_shared_uaccess_keeps_committed_prefix)
{
    setup_fixture(2 * PAGE_4K_SIZE, VMA_SHARED | VMA_PROT_READ | VMA_PROT_WRITE);

    /* Fail page 2 (offset >= PAGE_4K_SIZE). */
    g_fail_vfs_read_from_off = (int)PAGE_4K_SIZE;

    int rc = prepare_user_write_range(&g_mm, TEST_VA_BASE, 2 * PAGE_4K_SIZE);
    assert_true(rc < 0);

    uint64_t pa0 = 0;
    assert_eq(0, shared_backing_page(g_backing, 0, &pa0));
    assert_true(page_is_live(pa0));
    assert_eq(pa0, x86_pte_4k_pa(g_ptes[0]));
    assert_eq(0UL, g_ptes[1]);
    /* Only the un-published page-2 candidate was freed on -EIO; page 1 stayed live. */
    assert_eq(1, g_free_calls);

    teardown_fixture();
}

/* 5. arch_shared_backing_invalidate skips &init_mm, drops task_list_lock
 *    before taking mm->lock, and handles >32 distinct mms with balanced refs. */
TEST_FUNC(test_invalidate_skips_init_mm_and_unlocks_task_list)
{
    setup_fixture(PAGE_4K_SIZE, VMA_SHARED | VMA_PROT_READ | VMA_PROT_WRITE);

    memset(&init_mm, 0, sizeof(init_mm));
    init_mm.pgdir = (uint64_t *)0x100000ULL;
    list_init(&init_mm.vma_list);
    /* Hold init_mm.lock: if arch_shared_backing_invalidate touches init_mm it will deadlock. */
    init_mm.lock.lock = 0UL;

    task_t kthread;
    memset(&kthread, 0, sizeof(kthread));
    kthread.mm = &init_mm;
    list_init(&kthread.list);
    list_add_to_before(&init_task_union.task.list, &kthread.list);

    enum { EXTRA_MMS = 40 };
    mm_t extra_mms[EXTRA_MMS];
    task_t extra_tasks[EXTRA_MMS];
    for (int i = 0; i < EXTRA_MMS; i++) {
        memset(&extra_mms[i], 0, sizeof(extra_mms[i]));
        spin_init(&extra_mms[i].lock);
        list_init(&extra_mms[i].vma_list);
        extra_mms[i].pgdir = (uint64_t *)0x100000ULL;
        extra_mms[i].refcount = 1;

        memset(&extra_tasks[i], 0, sizeof(extra_tasks[i]));
        extra_tasks[i].mm = &extra_mms[i];
        list_init(&extra_tasks[i].list);
        list_add_to_before(&init_task_union.task.list, &extra_tasks[i].list);
    }
    g_mm.refcount = 1;

    assert_true(arch_shared_backing_invalidate(g_backing, 0));
    assert_eq(0, (int)g_inval_saw_task_list_locked);
    assert_eq(1, g_mm.refcount);
    for (int i = 0; i < EXTRA_MMS; i++)
        assert_eq(1, extra_mms[i].refcount);

    teardown_fixture();
}

HOST_CASE(x86_backing_residency, test_fault_stale_candidate_retry, NULL, test_fault_stale_candidate_retry, NULL);
HOST_CASE(x86_backing_residency, test_invalidate_waits_for_fault_install_concurrent, NULL, test_invalidate_waits_for_fault_install_concurrent, NULL);
HOST_CASE(x86_backing_residency, test_empty_scan_still_shoots_down, NULL, test_empty_scan_still_shoots_down, NULL);
HOST_CASE(x86_backing_residency, test_shared_uaccess_keeps_committed_prefix, NULL, test_shared_uaccess_keeps_committed_prefix, NULL);
HOST_CASE(x86_backing_residency, test_invalidate_skips_init_mm_and_unlocks_task_list, NULL, test_invalidate_skips_init_mm_and_unlocks_task_list, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)

__attribute__((weak)) int tmpfs_memfd_get_seals(vfs_node_t *node, uint32_t *out_seals)
{
    (void)node; (void)out_seals;
    return -EINVAL;
}
