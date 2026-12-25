/* @os01-test
 * id: test_x86_aslr_exec
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: x86-aslr-exec
 * framework: none
 * isolation: none
 * scenarios: [memory.aslr.x86_exec]
 */
/*
 * Host tests for x86_64 spawn_user_task / sys_exec ASLR integration:
 * independent STRONG-only entropy calls for mmap_base and AT_RANDOM,
 * fail-closed -EAGAIN rollback on either RNG call, and old_mm preservation
 * without arch_switch_mm on sys_exec failure.
 */
#include "test_framework.h"

#include <errno.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <arch/irq.h>
#include <arch/x86_64/segment.h>
#include <arch/x86_64/aslr.h>
#include <arch/x86_64/elf_image.h>
#include <arch/x86_64/vma.h>
#include <arch/x86_64/vmm.h>
#include <sys/auxv.h>
#include <arch/x86_64/mmu.h>
#include <arch/x86_64/user_layout.h>
#include <fs/file.h>
#include <fs/vfs.h>
#include <memory/mm.h>
#include <memory/pmm.h>
#include <memory/user_resident.h>
#include <memory/user_stack.h>
#include <memory/vm_area.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/user_stack.h>
#include <sched/task.h>
#include <sched/process.h>
#include <sched/internal.h>
#include <sched/boot.h>
#include "../mock/test_cpu_capacity.h"

/* ── Production entry points under test ── */
int64_t spawn_user_task(const char *path, const char *const *argv);
mm_t *arch_exit_detach_mm(task_t *tsk, void **arch_retired);
void arch_exit_finish(task_t *tsk, void *arch_retired, uint64_t status);
_Noreturn void sched_process_exit(uint64_t status);

static task_t *find_published_task_by_pid(int64_t pid)
{
    list_t *pos = init_task_union.task.list.next;
    while (pos && pos != &init_task_union.task.list) {
        task_t *t = (task_t *)((char *)pos - __builtin_offsetof(task_t, list));
        if (t->pid == pid)
            return t;
        pos = pos->next;
    }
    return NULL;
}

/* ── Allocation & rollback ledger ── */
extern void *__real_malloc(size_t sz);
extern void *__real_calloc(size_t n, size_t sz);

static void *g_last_mm = NULL;
static void *g_old_mm = NULL;
static void *g_last_thd = NULL;
static void *g_last_raw = NULL;
static void *g_last_fpu = NULL;

static int kfree_mm_calls = 0;
static int kfree_old_mm_calls = 0;
static int kfree_thd_calls = 0;
static int kfree_raw_calls = 0;
static int fpu_free_calls = 0;

static int files_unpin_calls = 0;
static int vma_free_all_calls = 0;
static int vmm_free_user_map_calls = 0;
static int alloc_pages_calls = 0;
static int free_pages_calls = 0;
static int enqueue_calls = 0;

/* Frame captured by the arch_task_prepare_user_entry double. */
static uint64_t g_prepared_rsp = 0;
static uint64_t g_prepared_rip = 0;

/* Expected AT_BASE value for verify_stack_auxv (interp load bias). */
static uint64_t g_exp_at_base = 0;
static int switch_mm_calls = 0;
static uint64_t *switch_mm_last_pgdir = NULL;

/* FS install recorder (exec commit window). */
static int fs_install_calls = 0;
static uint64_t fs_install_base = 0;
static thread_t *fs_install_thread = NULL;
static int fs_install_at_switch = -1;

/* Exec commit-window event order (plan: IRQ save -> CR3 switch ->
 * FS install -> IRQ restore, all inside one IRQ-disabled window). */
enum exec_event {
    EV_IRQ_SAVE = 1,
    EV_SWITCH_MM,
    EV_FS_INSTALL,
    EV_IRQ_RESTORE,
};
#define EXEC_EVENT_MAX 16
static int g_events[EXEC_EVENT_MAX];
static int g_event_count = 0;

static void record_event(int ev)
{
    if (g_event_count < EXEC_EVENT_MAX)
        g_events[g_event_count++] = ev;
}

/* Strong definitions consumed by the OS01_HOST_TEST weak hooks in
 * <arch/irq.h>; they make the commit window's masking observable. */
arch_irq_state_t arch_host_test_irq_save(void)
{
    record_event(EV_IRQ_SAVE);
    return 1;
}

void arch_host_test_irq_restore(arch_irq_state_t flags)
{
    (void)flags;
    record_event(EV_IRQ_RESTORE);
}

void arch_local_irq_enable(void) {}
void arch_local_irq_disable(void) {}

void *__wrap_malloc(size_t sz)
{
    void *p = __real_malloc(sz);
    if (sz >= sizeof(union task_union))
        g_last_raw = p;
    else if (sz == 512 + 16 || sz == 512 + 15)
        g_last_fpu = p;
    return p;
}

void *__wrap_calloc(size_t n, size_t sz)
{
    void *p = __real_calloc(n, sz);
    if (n * sz == sizeof(mm_t))
        g_last_mm = p;
    else if (n * sz == sizeof(thread_t))
        g_last_thd = p;
    return p;
}

void *kzalloc(size_t sz) { return calloc(1, sz); }
void *kmalloc(size_t sz)
{
    return __real_malloc(sz ? sz : 1);
}

size_t kfree(void *p)
{
    if (!p)
        return 0;
    if (p == g_old_mm) {
        kfree_old_mm_calls++;
        g_old_mm = NULL;
    } else if (p == g_last_mm) {
        kfree_mm_calls++;
        g_last_mm = NULL;
    } else if (p == g_last_thd) {
        kfree_thd_calls++;
        g_last_thd = NULL;
    } else if (p == g_last_raw) {
        kfree_raw_calls++;
        g_last_raw = NULL;
    } else if (p == g_last_fpu ||
               (uintptr_t)p == (((uintptr_t)g_last_fpu + 15UL) & ~15UL)) {
        fpu_free_calls++;
        g_last_fpu = NULL;
    }
    free(p);
    return 0;
}

/* ── Controllable STRONG RNG sequence stub ── */
#define RNG_MAX_SEQ 4
static int g_rng_calls = 0;
static bool g_rng_seq_ok[RNG_MAX_SEQ];
static uint64_t g_rng_seq_u64[RNG_MAX_SEQ];

static void reset_rng_seq(bool ok0, uint64_t val0, bool ok1, uint64_t val1)
{
    g_rng_calls = 0;
    g_rng_seq_ok[0] = ok0;
    g_rng_seq_u64[0] = val0;
    g_rng_seq_ok[1] = ok1;
    g_rng_seq_u64[1] = val1;
    for (int i = 2; i < RNG_MAX_SEQ; i++) {
        g_rng_seq_ok[i] = true;
        g_rng_seq_u64[i] = val1 + (uint64_t)i;
    }
}

static void reset_rng_seq3(bool ok0, uint64_t val0,
                           bool ok1, uint64_t val1,
                           bool ok2, uint64_t val2)
{
    g_rng_calls = 0;
    g_rng_seq_ok[0] = ok0; g_rng_seq_u64[0] = val0;
    g_rng_seq_ok[1] = ok1; g_rng_seq_u64[1] = val1;
    g_rng_seq_ok[2] = ok2; g_rng_seq_u64[2] = val2;
    g_rng_seq_ok[3] = true; g_rng_seq_u64[3] = val2 + 1;
}

static void reset_rng_seq4(bool ok0, uint64_t val0,
                           bool ok1, uint64_t val1,
                           bool ok2, uint64_t val2,
                           bool ok3, uint64_t val3)
{
    g_rng_calls = 0;
    g_rng_seq_ok[0] = ok0; g_rng_seq_u64[0] = val0;
    g_rng_seq_ok[1] = ok1; g_rng_seq_u64[1] = val1;
    g_rng_seq_ok[2] = ok2; g_rng_seq_u64[2] = val2;
    g_rng_seq_ok[3] = ok3; g_rng_seq_u64[3] = val3;
}

bool kernel_random_get_strong(uint8_t out[32])
{
    int idx = g_rng_calls++;
    if (idx >= RNG_MAX_SEQ)
        idx = RNG_MAX_SEQ - 1;
    uint64_t v = g_rng_seq_u64[idx];
    if (out) {
        memset(out, 0xA5, 32);
        for (int i = 0; i < 8; i++)
            out[i] = (uint8_t)((v >> (i * 8)) & 0xFFU);
    }
    return g_rng_seq_ok[idx];
}

/* ── Kernel globals & stubs for exec.c ── */
static uint8_t g_init_pgd[4096] __attribute__((aligned(4096)));
mm_t init_mm = { .pgdir = (uint64_t *)g_init_pgd };

union task_union init_task_union;
static task_t g_current;
static thread_t g_current_thread;
task_t *host_test_current = &g_current;

uint32_t num_cpus = 1;
static percpu_t mock_percpu_data[TEST_MAX_CPUS];
percpu_t *percpu_data = mock_percpu_data;
task_t *user_init_task = NULL;
int64_t user_init_pid = 0;
spinlock_T task_list_lock = { 1 };

void *fpu_area_alloc(void)
{
    char *raw = (char *)malloc(ARCH_FPU_STATE_SIZE + 16);
    if (!raw)
        return NULL;
    char *aligned = (char *)(((uintptr_t)raw + 15) & ~(uintptr_t)15);
    memset(aligned, 0, ARCH_FPU_STATE_SIZE);
    arch_fpu_init_state(aligned);
    return raw;
}


static files_t g_fake_files;
static vfs_node_t g_fake_node;
static struct Page g_fake_stack_page;
static void *g_stack_backing = NULL;
static void *g_user_pgd_backing = NULL;
static uint64_t g_last_stack_base = 0;

/* ── Per-page stack slots ────────────────────────────────────
 * The REAL x86 installer and writer are linked in; only the 4 KiB
 * page allocator and the leaf backend are doubles.  A "physical"
 * address is the host address of one 4 KiB page image, and the leaf
 * table records which VA each image is installed at.  There is no
 * 2 MiB background buffer anywhere: every stack page owns a slot.
 */
#define SLOT_CAP 600
static uint8_t *g_slot_mem[SLOT_CAP];
static bool     g_slot_taken[SLOT_CAP];
static uint64_t g_slot_va[SLOT_CAP];
static uint64_t g_slot_word[SLOT_CAP];
static uint64_t *g_slot_root[SLOT_CAP];   /* owning root, NULL while free */

static int      g_alloc4k_calls;
static int      g_alloc4k_fail_at;   /* 1-based; 0 = never */
static int      g_free4k_calls;
static int      g_double_free4k;
static int      g_map4k_calls;
static int      g_map4k_fail_at;     /* 1-based; 0 = never */
static int      g_slot_lookups;
static int      g_installed_leaves;
static uint64_t g_bad_leaf_va;       /* page VA whose leaf is refused once installed */

static int slot_index_of_pa(uint64_t pa)
{
    for (int i = 0; i < SLOT_CAP; i++)
        if (g_slot_mem[i] && (uint64_t)(uintptr_t)g_slot_mem[i] == pa)
            return i;
    return -1;
}

static int slot_index_of_va(uint64_t va)
{
    for (int i = 0; i < SLOT_CAP; i++)
        if (g_slot_va[i] != 0 && g_slot_va[i] == va)
            return i;
    return -1;
}

static int slot_taken_count(void)
{
    int n = 0;
    for (int i = 0; i < SLOT_CAP; i++)
        if (g_slot_taken[i])
            n++;
    return n;
}

static int slot_installed_count(void)
{
    int n = 0;
    for (int i = 0; i < SLOT_CAP; i++)
        if (g_slot_va[i] != 0)
            n++;
    return n;
}

static uint64_t slot_page_pa(uint64_t va)
{
    int i = slot_index_of_va(va & ~0xFFFULL);
    return (i < 0) ? 0 : (uint64_t)(uintptr_t)g_slot_mem[i];
}

static void reset_slots(void)
{
    for (int i = 0; i < SLOT_CAP; i++) {
        g_slot_taken[i] = false;
        g_slot_va[i] = 0;
        g_slot_word[i] = 0;
        g_slot_root[i] = NULL;
    }
    g_alloc4k_calls = 0;
    g_alloc4k_fail_at = 0;
    g_free4k_calls = 0;
    g_double_free4k = 0;
    g_map4k_calls = 0;
    g_map4k_fail_at = 0;
    g_slot_lookups = 0;
    g_installed_leaves = 0;
    g_bad_leaf_va = 0;
}

static jmp_buf g_exit_jmp;
static bool g_exit_jmp_armed = false;
static bool switch_mm_task_lock_held = false;
static bool switch_mm_tsk_mm_was_null = false;
static bool vma_free_task_lock_held = false;
static int publish_exit_calls = 0;

void aslr_exec_record_switch_mm(uint64_t *pgdir)
{
    switch_mm_calls++;
    switch_mm_last_pgdir = pgdir;
    switch_mm_task_lock_held = (task_list_lock.lock == 0L);
    switch_mm_tsk_mm_was_null = (g_current.mm == NULL);
    record_event(EV_SWITCH_MM);
}

void x86_install_current_user_fs(thread_t *thread, uint64_t base)
{
    fs_install_calls++;
    fs_install_base = base;
    fs_install_thread = thread;
    fs_install_at_switch = switch_mm_calls;
    record_event(EV_FS_INSTALL);
    thread->fs = 0;
    thread->fs_base = base;
}

void *arch_this_cpu_ptr(void) { return &percpu_data[0]; }
pid_t alloc_pid(void) { return 42; }
bool vfs_bootstrap_active(void) { return false; }
unsigned sched_pick_cpu_mask(const cpumask_t *mask) { (void)mask; return 0; }
bool sched_boot_creation_open(void) { return true; }
void sched_notify_remote(task_t *tsk) { (void)tsk; }
void arch_cpu_halt(void) { abort(); }

void enqueue_task(task_t *task, percpu_t *rq)
{
    (void)task;
    (void)rq;
    enqueue_calls++;
}

vfs_node_t *vfs_lookup(const char *path)
{
    (void)path;
    return &g_fake_node;
}

int vfs_lookup_at(int dirfd, const char *path, lookup_flags_t flags,
                  vfs_node_t **out_node)
{
    (void)dirfd;
    (void)path;
    (void)flags;
    if (out_node)
        *out_node = &g_fake_node;
    return 0;
}

void vfs_node_put(vfs_node_t *node) { (void)node; }

static int g_mock_elf_rc = 0;
static bool g_mock_elf_is_pie = false;
static uint64_t g_mock_elf_entry = 0x401000UL;
static uint64_t g_mock_elf_phdr = 0;
static uint64_t g_mock_elf_phnum = 0;
static uint64_t g_mock_elf_fs_base = 0;
static bool g_mock_elf_has_interp = false;
static uint64_t g_mock_elf_interp_entry = 0;
static uint64_t g_mock_elf_interp_base = 0;

int elf_validate(vfs_node_t *node) { (void)node; return 0; }
uint32_t elf_detect_abi(vfs_node_t *node) { (void)node; return 0; }

int elf_load(vfs_node_t *node, mm_t *mm, x86_elf_image_t *out_image)
{
    (void)node;
    if (g_mock_elf_rc != 0)
        return g_mock_elf_rc;

    uint64_t bias = 0;
    if (g_mock_elf_is_pie) {
        int brc = x86_aslr_get_pie_bias(&bias);
        if (brc != 0)
            return brc;
    }

    mm->start_code = g_mock_elf_is_pie ? bias : X86_USER_MIN_ADDR;
    mm->end_code = g_mock_elf_is_pie ? (bias + 0x10000UL) : 0x500000UL;
    if (out_image) {
        out_image->entry = g_mock_elf_is_pie ? (bias + g_mock_elf_entry) : g_mock_elf_entry;
        out_image->phdr = g_mock_elf_is_pie ? (bias + g_mock_elf_phdr) : 0;
        out_image->phnum = g_mock_elf_phnum;
        out_image->is_pie = g_mock_elf_is_pie;
        out_image->fs_base = g_mock_elf_fs_base;
        out_image->has_interp = g_mock_elf_has_interp;
        out_image->interp_entry = g_mock_elf_interp_entry;
        out_image->interp_base = g_mock_elf_interp_base;
    }
    return 0;
}

uint64_t *vmm_alloc_map(void)
{
    void *p = __real_calloc(1, 4096);
    g_user_pgd_backing = p;
    return (uint64_t *)p;
}

void vmm_free_user_map(uint64_t *pgd)
{
    vmm_free_user_map_calls++;
    /* The root destructor releases every leaf it still finds in THIS
     * root — the stack's resident 4 KiB pages included.  Leaves owned
     * by another root are untouched. */
    for (int i = 0; i < SLOT_CAP; i++) {
        if (g_slot_va[i] == 0 || g_slot_root[i] != pgd)
            continue;
        uint64_t pa = (uint64_t)(uintptr_t)g_slot_mem[i];
        g_slot_va[i] = 0;
        g_slot_word[i] = 0;
        g_slot_root[i] = NULL;
        g_installed_leaves--;
        free_4k_page(pa);
    }
    if (pgd && pgd == g_user_pgd_backing)
        g_user_pgd_backing = NULL;
    free(pgd);
}

void x86_mm_free_user_map(mm_t *mm)
{
    if (mm && mm->pgdir)
        vmm_free_user_map((uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir));
}

_Noreturn void x86_user_resident_invariant(const char *reason)
{
    fprintf(stderr, "x86_user_resident_invariant: %s\n", reason ? reason : "unknown");
    abort();
}

void vma_free_all(mm_t *mm)
{
    vma_free_task_lock_held = (task_list_lock.lock == 0L);
    vma_free_all_calls++;
    if (!mm)
        return;
    /* Leaves belong to the root destructor above, so this double only
     * releases the VMA nodes themselves. */
    while (mm->vma_list.next != &mm->vma_list) {
        vma_t *v = (vma_t *)((char *)mm->vma_list.next -
                             __builtin_offsetof(vma_t, list));
        vm_area_unlink(v);
        kfree(v);
    }
    list_init(&mm->vma_list);
}

struct Page *alloc_pages(int32_t zone_select, uint64_t number, uint64_t page_flags)
{
    (void)zone_select;
    (void)number;
    (void)page_flags;
    alloc_pages_calls++;
    if (!g_stack_backing)
        g_stack_backing = __real_calloc(1, 0x210000);
    else
        memset(g_stack_backing, 0, 0x210000);
    g_fake_stack_page.phy_address = (uint64_t)(uintptr_t)g_stack_backing;
    return &g_fake_stack_page;
}

void free_pages(struct Page *page, int32_t number)
{
    (void)page;
    (void)number;
    free_pages_calls++;
}

void x86_vmm_map_2m(uint64_t *pgdir, uintptr_t phy_addr, uintptr_t virt_addr, uint64_t flags)
{
    (void)pgdir;
    (void)phy_addr;
    (void)flags;
    g_last_stack_base = virt_addr;
}

uint64_t alloc_4k_page(void)
{
    g_alloc4k_calls++;
    if (g_alloc4k_fail_at > 0 && g_alloc4k_calls == g_alloc4k_fail_at)
        return 0;
    for (int i = 0; i < SLOT_CAP; i++) {
        if (g_slot_taken[i])
            continue;
        g_slot_taken[i] = true;
        g_slot_va[i] = 0;
        g_slot_word[i] = 0;
        g_slot_root[i] = NULL;
        /* Poisoned on handout: the installer must zero every page. */
        memset(g_slot_mem[i], 0xA5, 4096);
        return (uint64_t)(uintptr_t)g_slot_mem[i];
    }
    return 0;
}

void free_4k_page(uint64_t phys)
{
    g_free4k_calls++;
    int i = slot_index_of_pa(phys);
    if (i < 0 || !g_slot_taken[i]) {
        g_double_free4k++;
        return;
    }
    g_slot_taken[i] = false;
    g_slot_va[i] = 0;
    g_slot_word[i] = 0;
    g_slot_root[i] = NULL;
}

int x86_vmm_map_4k(uint64_t *pgdir, uint64_t phys, uint64_t virt, uint64_t flags)
{
    (void)pgdir;
    g_map4k_calls++;
    if (g_map4k_fail_at > 0 && g_map4k_calls == g_map4k_fail_at)
        return -ENOMEM;
    int i = slot_index_of_pa(phys);
    if (i < 0 || !g_slot_taken[i])
        return -EINVAL;
    if (slot_index_of_va(virt) >= 0)
        return -EEXIST;
    g_slot_va[i] = virt;
    g_slot_word[i] = (phys & ~0xFFFULL) | flags;
    g_slot_root[i] = pgdir;
    g_installed_leaves++;
    if (g_last_stack_base == 0 || virt < g_last_stack_base)
        g_last_stack_base = virt;
    return 0;
}

int x86_vmm_user_stack_slot(uint64_t *root, uint64_t va, uint64_t *leaf_word)
{
    (void)root;
    g_slot_lookups++;
    if (!leaf_word)
        return -EINVAL;
    if ((va & 0xFFFULL) != 0 || va >= 0x800000000000ULL)
        return -EINVAL;
    int i = slot_index_of_va(va);
    /* A leaf belongs to exactly one root: another root sees an empty
     * slot, exactly like the real walker. */
    if (i < 0 || g_slot_root[i] != root) {
        *leaf_word = 0;
        return 0;
    }
    uint64_t word = g_slot_word[i];
    /* Armed only after the whole stack is resident, so the installer's
     * own precheck still sees a legal empty/clean range. */
    if (g_bad_leaf_va != 0 &&
        g_installed_leaves == (int)USER_PRODUCT_STACK_PAGES &&
        (va & ~0xFFFULL) == g_bad_leaf_va)
        word &= ~PAGE_NO_EXEC;
    *leaf_word = word;
    return 0;
}

int x86_user_resident_take(uint64_t *root, uint64_t va,
                           const struct vm_area_struct *vma,
                           struct user_resident_leaf *out, uint64_t *old_word)
{
    (void)root;
    (void)vma;
    if (!out)
        return -EINVAL;
    memset(out, 0, sizeof(*out));
    out->va = va;
    out->span = USER_RESIDENT_SPAN_4K;
    out->state = USER_RESIDENT_ABSENT;

    int i = slot_index_of_va(va);
    if (i < 0 || g_slot_root[i] != root)
        return 0;
    if (old_word)
        *old_word = g_slot_word[i];
    out->pa = (uint64_t)(uintptr_t)g_slot_mem[i];
    out->state = USER_RESIDENT_PRESENT;
    out->owner = USER_RESIDENT_EXCLUSIVE;
    /* Descriptor cleared; the page itself is still the caller's. */
    g_slot_va[i] = 0;
    g_slot_word[i] = 0;
    g_slot_root[i] = NULL;
    g_installed_leaves--;
    return 0;
}

void x86_user_resident_finish(struct user_resident_leaf *leaf)
{
    if (!leaf || leaf->state == USER_RESIDENT_ABSENT)
        return;
    free_4k_page(leaf->pa);
    leaf->state = USER_RESIDENT_ABSENT;
}

void x86_user_mm_release(mm_t *mm)
{
    if (!mm)
        return;
    vma_free_all(mm);
    if (mm->pgdir)
        vmm_free_user_map(mm->pgdir);
    kfree(mm);
}

files_t *files_dup(files_t *src) { return src; }
void files_unpin(files_t *f) { (void)f; files_unpin_calls++; }
void task_nofile_init(task_t *task) { (void)task; }
uint64_t arch_clocksource_read_ns(void) { return 1000ULL; }

void arch_task_prepare_user_entry(task_t *task, struct pt_regs *frame)
{
    (void)task;
    if (frame) {
        g_prepared_rsp = frame->rsp;
        g_prepared_rip = frame->rip;
    }
}

const char *arch_auxv_platform(void)
{
    return "x86_64";
}

size_t arch_auxv_payload_size(void) { return 7; }

int g_log_level = 0;
void _log_err_impl(const char *f, ...) { (void)f; }
void _log_info_impl(const char *f, ...) { (void)f; }
void _log_warn_impl(const char *f, ...) { (void)f; }
void _log_debug_impl(const char *f, ...) { (void)f; }

void kpanic(const char *fmt, ...) { (void)fmt; abort(); }
void exec_retire_test_after_detach(task_t *tsk) { (void)tsk; }
void itimer_task_exit(task_t *tsk) { (void)tsk; }
void task_publish_process_exit(task_t *self, uint64_t status, list_t *reap_head)
{
    (void)self;
    (void)status;
    (void)reap_head;
    publish_exit_calls++;
}
void sched_free_reaped_task(task_t *tsk) { (void)tsk; }
void schedule(void)
{
    if (g_exit_jmp_armed) {
        g_exit_jmp_armed = false;
        longjmp(g_exit_jmp, 1);
    }
}

static void reset_exec_fixture(void)
{
    memset(&init_task_union, 0, sizeof(init_task_union));
    list_init(&init_task_union.task.list);
    init_task_union.task.flags = PF_KTHREAD;
    spin_init(&task_list_lock);
    memset(mock_percpu_data, 0, sizeof(mock_percpu_data));
    percpu_data = mock_percpu_data;
    percpu_data[0].idle = &init_task_union.task;
    num_cpus = 1;
    percpu_data[0].online = 1;
    percpu_data[0].scheduler_ok = 1;
    spin_init(&percpu_data[0].rq_lock);

    memset(&g_current, 0, sizeof(g_current));
    memset(&g_current_thread, 0, sizeof(g_current_thread));
    memset(&g_fake_files, 0, sizeof(g_fake_files));
    memset(&g_fake_node, 0, sizeof(g_fake_node));
    g_fake_node.type = VFS_FILE;
    g_current.files = &g_fake_files;
    g_current.thread = &g_current_thread;
    snprintf(g_current.comm, sizeof(g_current.comm), "oldcomm");

    user_init_task = NULL;
    user_init_pid = 0;

    g_last_mm = NULL;
    g_old_mm = NULL;
    g_last_thd = NULL;
    g_last_raw = NULL;
    g_last_fpu = NULL;
    g_last_stack_base = 0;
    g_prepared_rsp = 0;
    g_prepared_rip = 0;
    g_exp_at_base = 0;
    reset_slots();

    kfree_mm_calls = 0;
    kfree_old_mm_calls = 0;
    kfree_thd_calls = 0;
    kfree_raw_calls = 0;
    fpu_free_calls = 0;
    files_unpin_calls = 0;
    vma_free_all_calls = 0;
    vmm_free_user_map_calls = 0;
    alloc_pages_calls = 0;
    free_pages_calls = 0;
    enqueue_calls = 0;
    switch_mm_calls = 0;
    switch_mm_last_pgdir = NULL;
    g_exit_jmp_armed = false;
    switch_mm_task_lock_held = false;
    switch_mm_tsk_mm_was_null = false;
    vma_free_task_lock_held = false;
    publish_exit_calls = 0;
    fs_install_calls = 0;
    fs_install_base = 0;
    fs_install_thread = NULL;
    fs_install_at_switch = -1;
    g_event_count = 0;
    g_mock_elf_rc = 0;
    g_mock_elf_is_pie = false;
    g_mock_elf_entry = 0x401000UL;
    g_mock_elf_phdr = 0;
    g_mock_elf_phnum = 0;
    g_mock_elf_fs_base = 0;
    g_mock_elf_has_interp = false;
    g_mock_elf_interp_entry = 0;
    g_mock_elf_interp_base = 0;
}

/* ── Tests ── */

TEST_FUNC(test_spawn_aslr_strong_success)
{
    reset_exec_fixture();
    uint64_t r0 = 0x0000000000001234ULL;
    uint64_t r1 = 0x0000000012345678ULL;
    uint64_t r2 = 0x0000000087654321ULL;
    reset_rng_seq3(true, r0, true, r1, true, r2);

    const char *argv[] = { "/bin/init", NULL };
    int64_t pid = spawn_user_task("/bin/init", argv);
    assert_true(pid > 0);
    assert_eq(3, g_rng_calls);
    assert_null(user_init_task);
    assert_eq(0, (int)user_init_pid);
    task_t *pub = find_published_task_by_pid(pid);
    assert_not_null(pub);
    assert_true((pub->flags & PF_PROCESS) != 0);
    assert_eq(x86_aslr_derive_stack_base(r0), pub->mm->start_stack);
    assert_eq(x86_aslr_derive_mmap_base(r1), pub->mm->mmap_base);
    assert_eq(X86_USER_ADDR_LIMIT, pub->addr_limit);

    /* The product stack is 512 resident 4 KiB leaves under exactly one
     * VMA_STACK node; the guard page below it stays unmapped. */
    assert_eq((int)USER_PRODUCT_STACK_PAGES, slot_installed_count());
    assert_eq((int)USER_PRODUCT_STACK_PAGES, slot_taken_count());
    assert_eq(0, g_double_free4k);
    assert_eq(pub->mm->start_stack, g_last_stack_base);
    /* The installer's precheck probes the guard plus every stack page. */
    assert_true(g_slot_lookups >= (int)USER_PRODUCT_STACK_PAGES + 1);
    /* No 2 MiB page is allocated for the stack any more. */
    assert_eq(0, alloc_pages_calls);
    assert_eq(0, free_pages_calls);

    int stack_vmas = 0;
    vma_t *stack_vma = NULL;
    for (list_t *p = pub->mm->vma_list.next; p != &pub->mm->vma_list; p = p->next) {
        vma_t *v = (vma_t *)((char *)p - __builtin_offsetof(vma_t, list));
        if (v->vm_flags & VMA_STACK) {
            stack_vmas++;
            stack_vma = v;
        }
    }
    assert_eq(1, stack_vmas);
    assert_eq(pub->mm->start_stack, stack_vma->vm_start);
    assert_eq(pub->mm->start_stack + USER_PRODUCT_STACK_BYTES, stack_vma->vm_end);
    assert_eq((uint64_t)(VMA_STACK | VMA_ANON | VMA_PROT_READ | VMA_PROT_WRITE),
              stack_vma->vm_flags);
    assert_true(slot_index_of_va(pub->mm->start_stack - 4096) < 0);
}

TEST_FUNC(test_spawn_aslr_entropy_fail_closed)
{
    reset_exec_fixture();
    reset_rng_seq(false, 0x11111111ULL, true, 0x22222222ULL);

    const char *argv[] = { "/bin/init", NULL };
    int64_t pid = spawn_user_task("/bin/init", argv);
    assert_eq(-EAGAIN, pid);
    assert_eq(0, g_alloc4k_calls);
    assert_eq(0, slot_taken_count());
    assert_eq(0, enqueue_calls);
    assert_null(user_init_task);

    assert_eq(1, files_unpin_calls);
    assert_eq(1, fpu_free_calls);
    assert_eq(1, vma_free_all_calls);
    assert_eq(1, vmm_free_user_map_calls);
    assert_eq(1, kfree_mm_calls);
    assert_eq(1, kfree_thd_calls);
    assert_eq(1, kfree_raw_calls);
}

TEST_FUNC(test_spawn_at_random_fail_after_aslr)
{
    reset_exec_fixture();
    reset_rng_seq3(true, 0x1234ULL, true, 0x0000000012345678ULL, false, 0x0ULL);

    const char *argv[] = { "/bin/init", NULL };
    int64_t pid = spawn_user_task("/bin/init", argv);
    assert_eq(-EAGAIN, pid);
    assert_eq(0, enqueue_calls);
    assert_null(user_init_task);

    assert_eq(1, files_unpin_calls);
    assert_eq(1, fpu_free_calls);
    /* The stack was fully installed before AT_RANDOM failed, so the
     * staged teardown must hand every page back exactly once. */
    assert_eq((int)USER_PRODUCT_STACK_PAGES, g_alloc4k_calls);
    assert_eq((int)USER_PRODUCT_STACK_PAGES, g_free4k_calls);
    assert_eq(0, g_double_free4k);
    assert_eq(0, slot_taken_count());
    assert_eq(0, slot_installed_count());
    assert_eq(1, vma_free_all_calls);
    assert_eq(1, vmm_free_user_map_calls);
    assert_eq(1, kfree_mm_calls);
    assert_eq(1, kfree_thd_calls);
    assert_eq(1, kfree_raw_calls);
}

TEST_FUNC(test_spawn_stack_install_failure_stages)
{
    const char *argv[] = { "/bin/init", NULL };

    /* early: the very first data page cannot be allocated */
    reset_exec_fixture();
    reset_rng_seq3(true, 0x1234ULL, true, 0x0000000012345678ULL, true, 0x9999ULL);
    g_alloc4k_fail_at = 1;
    int64_t pid = spawn_user_task("/bin/init", argv);
    assert_eq(-ENOMEM, pid);
    assert_eq(0, enqueue_calls);
    assert_null(user_init_task);
    assert_eq(1, g_alloc4k_calls);
    assert_eq(0, slot_taken_count());
    assert_eq(0, slot_installed_count());
    assert_eq(1, vma_free_all_calls);
    assert_eq(1, vmm_free_user_map_calls);

    /* mid: leaf 257 cannot be installed — the prefix comes back once */
    reset_exec_fixture();
    reset_rng_seq3(true, 0x1234ULL, true, 0x0000000012345678ULL, true, 0x9999ULL);
    g_map4k_fail_at = 257;
    pid = spawn_user_task("/bin/init", argv);
    assert_eq(-ENOMEM, pid);
    assert_eq(0, enqueue_calls);
    assert_null(user_init_task);
    assert_eq(257, g_alloc4k_calls);
    assert_eq(257, g_free4k_calls);
    assert_eq(0, g_double_free4k);
    assert_eq(0, slot_taken_count());
    assert_eq(0, slot_installed_count());
    assert_eq(1, vma_free_all_calls);
    assert_eq(1, vmm_free_user_map_calls);

    /* late frame: learn the argc slot from a good spawn, then refuse
     * that leaf so the last builder write fails */
    reset_exec_fixture();
    reset_rng_seq3(true, 0x1234ULL, true, 0x0000000012345678ULL, true, 0x9999ULL);
    pid = spawn_user_task("/bin/init", argv);
    assert_true(pid > 0);
    uint64_t argc_page = g_prepared_rsp & ~0xFFFULL;
    assert_true(argc_page >= g_last_stack_base);

    reset_exec_fixture();
    reset_rng_seq3(true, 0x1234ULL, true, 0x0000000012345678ULL, true, 0x9999ULL);
    g_bad_leaf_va = argc_page;
    pid = spawn_user_task("/bin/init", argv);
    assert_eq(-EFAULT, pid);
    assert_eq(0, enqueue_calls);
    assert_null(user_init_task);
    assert_eq((int)USER_PRODUCT_STACK_PAGES, g_alloc4k_calls);
    assert_eq((int)USER_PRODUCT_STACK_PAGES, g_free4k_calls);
    assert_eq(0, g_double_free4k);
    assert_eq(0, slot_taken_count());
    assert_eq(0, slot_installed_count());
}

static mm_t *make_old_user_mm(uint64_t mmap_base)
{
    mm_t *mm = (mm_t *)__real_calloc(1, sizeof(mm_t));
    mm->mmap_base = mmap_base;
    mm->pgdir = (uint64_t *)__real_calloc(1, 4096);
    /* Mirror mm_alloc(): an mm always owns an initialized VMA list and
     * an unlocked spinlock — vma_free_all walks that list. */
    list_init(&mm->vma_list);
    spin_init(&mm->lock);
    mm->refcount = 1;
    mm->release = x86_user_mm_release;
    mm->release_ctx = NULL;
    return mm;
}

TEST_FUNC(test_exec_aslr_strong_success)
{
    reset_exec_fixture();
    mm_t *old_mm = make_old_user_mm(0x40000000ULL);
    g_old_mm = old_mm;
    g_current.mm = old_mm;

    uint64_t r0 = 0x0000000000005678ULL;
    uint64_t r1 = 0x000000000abcdef1ULL;
    uint64_t r2 = 0x000000000fedcba2ULL;
    reset_rng_seq3(true, r0, true, r1, true, r2);
    g_mock_elf_fs_base = 0x20600040ULL;   /* static TLS thread pointer */

    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    regs.cs = USER_CS;
    const char *argv[] = { "/bin/sh", NULL };
    const char *envp[] = { NULL };

    int64_t rc = sched_exec(&regs, "/bin/sh", argv, envp);
    assert_eq(0, rc);
    assert_eq(3, g_rng_calls);
    assert_true(g_current.mm != old_mm);
    assert_eq(x86_aslr_derive_stack_base(r0), g_current.mm->start_stack);
    assert_eq(x86_aslr_derive_mmap_base(r1), g_current.mm->mmap_base);
    assert_str_eq("sh", g_current.comm);
    assert_eq(1, switch_mm_calls);
    assert_true(switch_mm_last_pgdir == g_current.mm->pgdir);
    assert_eq(1, vma_free_all_calls);
    assert_eq(1, vmm_free_user_map_calls);
    assert_eq(1, kfree_old_mm_calls);
    /* FS install ran exactly once, after the CR3 switch, with the new
     * image's TP, and the saved selector is the null user selector. */
    assert_eq(1, fs_install_calls);
    assert_eq(0x20600040ULL, fs_install_base);
    assert_eq(1, fs_install_at_switch);
    assert_true(fs_install_thread == &g_current_thread);
    assert_eq(0, (int)g_current_thread.fs);
    assert_eq(0x20600040ULL, g_current_thread.fs_base);
    /* The FS install must be inside the IRQ-disabled commit window:
     * irq_save -> CR3 switch -> FS install -> irq_restore, followed by
     * mm_put(old_mm)'s IRQ-enabled release window. */
    assert_eq(6, g_event_count);
    assert_eq(EV_IRQ_SAVE, g_events[0]);
    assert_eq(EV_SWITCH_MM, g_events[1]);
    assert_eq(EV_FS_INSTALL, g_events[2]);
    assert_eq(EV_IRQ_RESTORE, g_events[3]);
    assert_eq(EV_IRQ_SAVE, g_events[4]);
    assert_eq(EV_IRQ_RESTORE, g_events[5]);
}

TEST_FUNC(test_exec_aslr_entropy_fail_preserves_old_mm)
{
    reset_exec_fixture();
    mm_t *old_mm = make_old_user_mm(0x0000401234500000ULL);
    g_old_mm = old_mm;
    g_current.mm = old_mm;

    reset_rng_seq(false, 0ULL, true, 0x22222222ULL);

    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    regs.cs = USER_CS;
    const char *argv[] = { "/bin/sh", NULL };
    const char *envp[] = { NULL };

    int64_t rc = sched_exec(&regs, "/bin/sh", argv, envp);
    assert_eq(-EAGAIN, rc);
    assert_eq(0, switch_mm_calls);
    assert_eq(0, fs_install_calls);
    assert_true(g_current.mm == old_mm);
    assert_eq(0x0000401234500000ULL, old_mm->mmap_base);
    assert_str_eq("oldcomm", g_current.comm);
    assert_eq(1, kfree_mm_calls);
    assert_eq(0, kfree_old_mm_calls);
    assert_eq(0, slot_taken_count());
    assert_eq(0, slot_installed_count());
    assert_eq(0, g_double_free4k);

    free(old_mm->pgdir);
    free(old_mm);
}

TEST_FUNC(test_exec_at_random_fail_preserves_old_mm)
{
    reset_exec_fixture();
    mm_t *old_mm = make_old_user_mm(0x000040abcdef0000ULL);
    g_old_mm = old_mm;
    g_current.mm = old_mm;

    reset_rng_seq3(true, 0x1234ULL, true, 0x0000000011223344ULL, false, 0ULL);

    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    regs.cs = USER_CS;
    const char *argv[] = { "/bin/sh", NULL };
    const char *envp[] = { NULL };

    int64_t rc = sched_exec(&regs, "/bin/sh", argv, envp);
    assert_eq(-EAGAIN, rc);
    assert_eq(0, switch_mm_calls);
    assert_true(g_current.mm == old_mm);
    assert_eq(0x000040abcdef0000ULL, old_mm->mmap_base);
    assert_str_eq("oldcomm", g_current.comm);
    assert_eq(1, kfree_mm_calls);
    assert_eq(0, kfree_old_mm_calls);

    free(old_mm->pgdir);
    free(old_mm);
}

/* Decode a stack VA through the leaf table: the byte lives in the
 * page image that is actually installed at that VA. */
static const uint8_t *stack_va_ptr(uint64_t va)
{
    int i = slot_index_of_va(va & ~0xFFFULL);
    if (i < 0)
        return NULL;
    return (const uint8_t *)g_slot_mem[i] + (va & 0xFFFULL);
}

static uint64_t stack_read_u64(uint64_t va)
{
    const uint8_t *p = stack_va_ptr(va);
    if (!p) {
        assert_true(p != NULL);
        return 0;
    }
    uint64_t v = 0;
    memcpy(&v, p, sizeof(v));
    return v;
}

/* Reads across page boundaries, one resident page at a time. */
static void stack_read_bytes(uint64_t va, uint8_t *out, size_t len)
{
    for (size_t done = 0; done < len; ) {
        const uint8_t *p = stack_va_ptr(va + done);
        if (!p) {
            assert_true(p != NULL);
            return;
        }
        size_t chunk = 4096 - (size_t)((va + done) & 0xFFFULL);
        if (chunk > len - done)
            chunk = len - done;
        memcpy(out + done, p, chunk);
        done += chunk;
    }
}

static void verify_stack_auxv(uint64_t rsp, int exp_argc, bool is_pie,
                              uint64_t exp_entry, uint64_t exp_phdr,
                              uint64_t exp_phnum, uint64_t exp_rng_u64)
{
    assert_eq(0ULL, rsp & 0xFULL);
    uint64_t argc = stack_read_u64(rsp);
    assert_eq((uint64_t)exp_argc, argc);

    uint64_t p = rsp + 8;
    for (int i = 0; i < exp_argc; i++) {
        assert_true(stack_read_u64(p) != 0);
        p += 8;
    }
    assert_eq(0ULL, stack_read_u64(p)); /* argv NULL */
    p += 8;
    while (stack_read_u64(p) != 0)
        p += 8;
    p += 8; /* envp NULL */

    bool seen_phdr = false, seen_phent = false, seen_phnum = false;
    bool seen_entry = false, seen_base = false, seen_pagesz = false;
    bool seen_plat = false, seen_rand = false, seen_null = false;
    int pairs = 0;

    for (int i = 0; i < 16; i++) {
        uint64_t tag = stack_read_u64(p);
        uint64_t val = stack_read_u64(p + 8);
        p += 16;
        pairs++;
        if (tag == AT_NULL) {
            seen_null = true;
            assert_eq(0ULL, val);
            break;
        }
        if (tag == AT_PHDR) { seen_phdr = true; assert_eq(exp_phdr, val); }
        else if (tag == AT_PHENT) { seen_phent = true; assert_eq(56ULL, val); }
        else if (tag == AT_PHNUM) { seen_phnum = true; assert_eq(exp_phnum, val); }
        else if (tag == AT_ENTRY) { seen_entry = true; assert_eq(exp_entry, val); }
        else if (tag == AT_BASE) { seen_base = true; assert_eq(g_exp_at_base, val); }
        else if (tag == AT_PAGESZ) { seen_pagesz = true; assert_eq(4096ULL, val); }
        else if (tag == AT_PLATFORM) { seen_plat = true; assert_true(val >= g_last_stack_base && val < g_last_stack_base + X86_USER_STACK_SIZE); }
        else if (tag == AT_RANDOM) {
            seen_rand = true;
            uint64_t rand_first_u64 = stack_read_u64(val);
            assert_eq(exp_rng_u64, rand_first_u64);
        }
    }

    assert_true(seen_null && seen_plat && seen_rand);
    if (is_pie) {
        assert_eq(9, pairs);
        assert_true(seen_phdr && seen_phent && seen_phnum &&
                    seen_entry && seen_base && seen_pagesz);
    } else {
        assert_eq(3, pairs);
        assert_false(seen_phdr || seen_phent || seen_phnum ||
                     seen_entry || seen_base || seen_pagesz);
    }
}

static void assert_single_zero_heap_vma(mm_t *mm)
{
    assert_not_null(mm);
    uint64_t expected = (mm->end_code + 4095ULL) & ~4095ULL;
    assert_eq(expected, mm->start_brk);
    assert_eq(expected, mm->end_brk);

    int heap_vmas = 0;
    for (list_t *p = mm->vma_list.next; p != &mm->vma_list; p = p->next) {
        vma_t *v = (vma_t *)((char *)p - __builtin_offsetof(vma_t, list));
        if (v->vm_flags & VMA_HEAP) {
            heap_vmas++;
            assert_eq(expected, v->vm_start);
            assert_eq(expected, v->vm_end);
            assert_eq((uint64_t)(VMA_PROT_READ | VMA_PROT_WRITE | VMA_ANON | VMA_HEAP),
                      v->vm_flags);
        }
    }
    assert_eq(1, heap_vmas);
}

TEST_FUNC(test_pie_spawn_and_exec_auxv_3rng_success)
{
    /* Intercept arch_task_prepare_user_entry via g_prepared_*? Let's check exec.c
     * sets regs->rsp/rip for sys_exec directly, so test sys_exec for full ABI. */
    reset_exec_fixture();
    g_mock_elf_is_pie = true;
    g_mock_elf_entry = 0x1234ULL;
    g_mock_elf_phdr = 0x40ULL;
    g_mock_elf_phnum = 4ULL;

    mm_t *old_mm = make_old_user_mm(0x40000000ULL);
    g_old_mm = old_mm;
    g_current.mm = old_mm;

    uint64_t r0 = 0x0005ULL; /* stack_base */
    uint64_t r1 = 0x0002ULL; /* PIE bias = 0x402000 */
    uint64_t r2 = 0x0000000012345678ULL; /* mmap_base */
    uint64_t r3 = 0xCAFEBABEDEADBEEFULL; /* AT_RANDOM */
    reset_rng_seq4(true, r0, true, r1, true, r2, true, r3);

    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    regs.cs = USER_CS;
    const char *argv[] = { "/bin/pie", "arg1", NULL };
    const char *envp[] = { "A=1", NULL };

    int64_t rc = sched_exec(&regs, "/bin/pie", argv, envp);
    assert_eq(0, rc);
    assert_eq(4, g_rng_calls);
    assert_eq(x86_aslr_derive_stack_base(r0), g_last_stack_base);
    uint64_t B = X86_USER_PIE_BIAS_BASE + ((r1 & 0xFFFFULL) << 12);
    assert_eq(B + 0x1234ULL, regs.rip);
    verify_stack_auxv(regs.rsp, 2, true, B + 0x1234ULL, B + 0x40ULL, 4ULL, r3);
    assert_single_zero_heap_vma(g_current.mm);

    /* Now spawn_user_task with PIE */
    reset_exec_fixture();
    g_mock_elf_is_pie = true;
    g_mock_elf_entry = 0x2000ULL;
    g_mock_elf_phdr = 0x40ULL;
    g_mock_elf_phnum = 3ULL;
    reset_rng_seq4(true, r0, true, r1, true, r2, true, r3);
    int64_t pid = spawn_user_task("/bin/pie", argv);
    assert_true(pid > 0);
    assert_eq(4, g_rng_calls);
    task_t *child = find_published_task_by_pid(pid);
    assert_not_null(child);
    assert_single_zero_heap_vma(child->mm);
    (void)g_prepared_rsp;
    (void)g_prepared_rip;

    /* ET_EXEC sched_exec: 3 RNG calls and 3 auxv pairs */
    reset_exec_fixture();
    old_mm = make_old_user_mm(0x40000000ULL);
    g_old_mm = old_mm;
    g_current.mm = old_mm;
    reset_rng_seq3(true, r0, true, r2, true, r3);
    memset(&regs, 0, sizeof(regs));
    regs.cs = USER_CS;
    rc = sched_exec(&regs, "/bin/exec", argv, envp);
    assert_eq(0, rc);
    assert_eq(3, g_rng_calls);
    assert_eq(0x401000ULL, regs.rip);
    verify_stack_auxv(regs.rsp, 2, false, 0, 0, 0, r3);
    assert_single_zero_heap_vma(g_current.mm);
}

TEST_FUNC(test_pie_three_stage_eagain_and_error_propagation)
{
    const char *argv[] = { "/bin/pie", NULL };
    const char *envp[] = { NULL };

    /* 4 stages of -EAGAIN on spawn_user_task */
    for (int stage = 0; stage < 4; stage++) {
        reset_exec_fixture();
        g_mock_elf_is_pie = true;
        reset_rng_seq4(stage != 0, 1, stage != 1, 2, stage != 2, 3, stage != 3, 4);
        int64_t pid = spawn_user_task("/bin/pie", argv);
        assert_eq(-EAGAIN, pid);
        assert_eq(stage + 1, g_rng_calls);
        assert_eq(0, enqueue_calls);
        assert_null(user_init_task);
        assert_eq(1, files_unpin_calls);
        assert_eq(1, fpu_free_calls);
        assert_eq(1, vmm_free_user_map_calls);
        assert_eq(1, kfree_mm_calls);
        assert_eq(1, kfree_thd_calls);
        assert_eq(1, kfree_raw_calls);
        assert_eq(0, slot_taken_count());
        assert_eq(0, slot_installed_count());
        assert_eq(0, g_double_free4k);
    }

    /* 4 stages of -EAGAIN on sched_exec */
    for (int stage = 0; stage < 4; stage++) {
        reset_exec_fixture();
        g_mock_elf_is_pie = true;
        mm_t *old_mm = make_old_user_mm(0x0000401234000000ULL);
        g_old_mm = old_mm;
        g_current.mm = old_mm;
        reset_rng_seq4(stage != 0, 1, stage != 1, 2, stage != 2, 3, stage != 3, 4);

        pt_regs_t regs;
        memset(&regs, 0, sizeof(regs));
        regs.cs = USER_CS;
        int64_t rc = sched_exec(&regs, "/bin/pie", argv, envp);
        assert_eq(-EAGAIN, rc);
        assert_eq(stage + 1, g_rng_calls);
        assert_eq(0, switch_mm_calls);
        assert_true(g_current.mm == old_mm);
        assert_eq(0x0000401234000000ULL, old_mm->mmap_base);
        assert_eq(1, kfree_mm_calls);
        assert_eq(0, kfree_old_mm_calls);
        assert_eq(0, slot_taken_count());
        assert_eq(0, slot_installed_count());
        assert_eq(0, g_double_free4k);
        free(old_mm->pgdir);
        free(old_mm);
    }

    /* Propagate -ENOEXEC and -ENOMEM from elf_load */
    int errs[2] = { -ENOEXEC, -ENOMEM };
    for (int i = 0; i < 2; i++) {
        reset_exec_fixture();
        reset_rng_seq(true, 1, true, 2);
        g_mock_elf_rc = errs[i];
        assert_eq(errs[i], spawn_user_task("/bin/bad", argv));

        reset_exec_fixture();
        reset_rng_seq(true, 1, true, 2);
        g_mock_elf_rc = errs[i];
        mm_t *old_mm = make_old_user_mm(0x40000000ULL);
        g_old_mm = old_mm;
        g_current.mm = old_mm;
        pt_regs_t regs;
        memset(&regs, 0, sizeof(regs));
        regs.cs = USER_CS;
        assert_eq(errs[i], sched_exec(&regs, "/bin/bad", argv, envp));
        assert_eq(0, switch_mm_calls);
        free(old_mm->pgdir);
        free(old_mm);
    }
}

TEST_FUNC(test_exec_stack_install_and_frame_failure_preserves_state)
{
    const char *argv[] = { "/bin/next", NULL };
    const char *envp[] = { NULL };
    pt_regs_t regs;
    pt_regs_t orig_regs;

    /* mid install failure */
    reset_exec_fixture();
    mm_t *old_mm = make_old_user_mm(0x0000405555000000ULL);
    g_old_mm = old_mm;
    g_current.mm = old_mm;
    g_current_thread.cr3 = (uint64_t)(uintptr_t)old_mm->pgdir;
    g_current_thread.fs = 0;
    g_current_thread.fs_base = 0x12345678ULL;
    reset_rng_seq3(true, 0x1111ULL, true, 0x2222ULL, true, 0x3333ULL);
    g_map4k_fail_at = 257;

    memset(&regs, 0, sizeof(regs));
    regs.cs = USER_CS;
    regs.rip = 0x401234ULL;
    regs.rsp = 0x9FFFE0ULL;
    regs.rax = 0x77ULL;
    orig_regs = regs;

    int64_t rc = sched_exec(&regs, "/bin/next", argv, envp);
    assert_eq(-ENOMEM, rc);
    assert_true(g_current.mm == old_mm);
    assert_eq(0, memcmp(&orig_regs, &regs, sizeof(regs)));
    assert_eq((uint64_t)(uintptr_t)old_mm->pgdir, g_current_thread.cr3);
    assert_eq(0x12345678ULL, g_current_thread.fs_base);
    assert_eq(0, (int)g_current_thread.fs);
    assert_eq(0, switch_mm_calls);
    assert_eq(0, fs_install_calls);
    assert_eq(257, g_alloc4k_calls);
    assert_eq(257, g_free4k_calls);
    assert_eq(0, g_double_free4k);
    assert_eq(0, slot_taken_count());
    assert_eq(0, slot_installed_count());
    assert_eq(1, vmm_free_user_map_calls);
    assert_null(g_user_pgd_backing);
    assert_eq(1, kfree_mm_calls);
    assert_eq(0, kfree_old_mm_calls);
    assert_str_eq("oldcomm", g_current.comm);

    free(old_mm->pgdir);
    free(old_mm);

    /* learn the argc slot from a good exec */
    reset_exec_fixture();
    old_mm = make_old_user_mm(0x0000405555000000ULL);
    g_old_mm = old_mm;
    g_current.mm = old_mm;
    g_current_thread.cr3 = (uint64_t)(uintptr_t)old_mm->pgdir;
    reset_rng_seq3(true, 0x1111ULL, true, 0x2222ULL, true, 0x3333ULL);
    memset(&regs, 0, sizeof(regs));
    regs.cs = USER_CS;
    rc = sched_exec(&regs, "/bin/next", argv, envp);
    assert_eq(0, rc);
    uint64_t argc_page = regs.rsp & ~0xFFFULL;

    /* late frame failure: the writer refuses that leaf */
    reset_exec_fixture();
    old_mm = make_old_user_mm(0x0000405555000000ULL);
    g_old_mm = old_mm;
    g_current.mm = old_mm;
    g_current_thread.cr3 = (uint64_t)(uintptr_t)old_mm->pgdir;
    g_current_thread.fs = 0;
    g_current_thread.fs_base = 0x12345678ULL;
    reset_rng_seq3(true, 0x1111ULL, true, 0x2222ULL, true, 0x3333ULL);
    g_bad_leaf_va = argc_page;

    memset(&regs, 0, sizeof(regs));
    regs.cs = USER_CS;
    regs.rip = 0x401234ULL;
    regs.rsp = 0x9FFFE0ULL;
    regs.rax = 0x77ULL;
    orig_regs = regs;

    rc = sched_exec(&regs, "/bin/next", argv, envp);
    assert_eq(-EFAULT, rc);
    assert_true(g_current.mm == old_mm);
    assert_eq(0, memcmp(&orig_regs, &regs, sizeof(regs)));
    assert_eq((uint64_t)(uintptr_t)old_mm->pgdir, g_current_thread.cr3);
    assert_eq(0x12345678ULL, g_current_thread.fs_base);
    assert_eq(0, switch_mm_calls);
    assert_eq(0, fs_install_calls);
    assert_eq((int)USER_PRODUCT_STACK_PAGES, g_alloc4k_calls);
    assert_eq((int)USER_PRODUCT_STACK_PAGES, g_free4k_calls);
    assert_eq(0, g_double_free4k);
    assert_eq(0, slot_taken_count());
    assert_eq(0, slot_installed_count());
    assert_eq(1, vmm_free_user_map_calls);
    assert_eq(1, kfree_mm_calls);
    assert_eq(0, kfree_old_mm_calls);
    assert_str_eq("oldcomm", g_current.comm);

    free(old_mm->pgdir);
    free(old_mm);
}

TEST_FUNC(test_stack_cross_page_strings_and_interp_auxv)
{
    /* 4095 chars + NUL == MAX_ARG_STRLEN.  The top anchor sits 16 B
     * below a page boundary, so this string straddles two resident
     * pages and the writer must reach both of them. */
    static char big[4096];
    static char small[120];
    static uint8_t buf[4096];

    memset(big, 'A', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    memset(small, 'B', sizeof(small) - 1);
    small[sizeof(small) - 1] = '\0';

    const char *argv[] = { big, small, NULL };
    const char *envp[] = { small, big, NULL };

    uint64_t r0 = 0x0005ULL;
    uint64_t r1 = 0x0002ULL;
    uint64_t r2 = 0x0000000012345678ULL;
    uint64_t r3 = 0xCAFEBABEDEADBEEFULL;

    reset_exec_fixture();
    mm_t *old_mm = make_old_user_mm(0x40000000ULL);
    g_old_mm = old_mm;
    g_current.mm = old_mm;
    reset_rng_seq3(true, r0, true, r2, true, r3);

    pt_regs_t regs;
    memset(&regs, 0, sizeof(regs));
    regs.cs = USER_CS;
    int64_t rc = sched_exec(&regs, "/bin/big", argv, envp);
    assert_eq(0, rc);

    assert_eq(2ULL, stack_read_u64(regs.rsp));
    uint64_t arg0 = stack_read_u64(regs.rsp + 8);
    uint64_t arg1 = stack_read_u64(regs.rsp + 16);
    assert_eq(0ULL, stack_read_u64(regs.rsp + 24));
    uint64_t env0 = stack_read_u64(regs.rsp + 32);
    uint64_t env1 = stack_read_u64(regs.rsp + 40);
    assert_eq(0ULL, stack_read_u64(regs.rsp + 48));

    /* Both 4 KiB strings really span two distinct resident pages. */
    assert_true(slot_page_pa(arg0) != 0);
    assert_true(slot_page_pa(arg0) != slot_page_pa(arg0 + 4095));
    assert_true(slot_page_pa(env1) != slot_page_pa(env1 + 4095));
    /* Descending layout: argv[0] is the highest string. */
    assert_true(arg0 > arg1);
    assert_true(env0 > env1);

    stack_read_bytes(arg0, buf, sizeof(big));
    assert_mem_eq(big, buf, sizeof(big));
    stack_read_bytes(arg1, buf, sizeof(small));
    assert_mem_eq(small, buf, sizeof(small));
    stack_read_bytes(env0, buf, sizeof(small));
    assert_mem_eq(small, buf, sizeof(small));
    stack_read_bytes(env1, buf, sizeof(big));
    assert_mem_eq(big, buf, sizeof(big));

    verify_stack_auxv(regs.rsp, 2, false, 0, 0, 0, r3);

    /* PT_INTERP on a PIE main: the interpreter owns RIP, while
     * AT_ENTRY/AT_PHDR still describe the main image and AT_BASE is
     * the interpreter load bias. */
    reset_exec_fixture();
    g_mock_elf_is_pie = true;
    g_mock_elf_has_interp = true;
    g_mock_elf_entry = 0x1234ULL;
    g_mock_elf_phdr = 0x40ULL;
    g_mock_elf_phnum = 4ULL;
    g_mock_elf_interp_entry = 0x7F1234560000ULL;
    g_mock_elf_interp_base = 0x7F1234000000ULL;
    old_mm = make_old_user_mm(0x40000000ULL);
    g_old_mm = old_mm;
    g_current.mm = old_mm;
    g_exp_at_base = g_mock_elf_interp_base;
    reset_rng_seq4(true, r0, true, r1, true, r2, true, r3);

    memset(&regs, 0, sizeof(regs));
    regs.cs = USER_CS;
    rc = sched_exec(&regs, "/bin/interp", argv, envp);
    assert_eq(0, rc);
    uint64_t B = X86_USER_PIE_BIAS_BASE + ((r1 & 0xFFFFULL) << 12);
    assert_eq(g_mock_elf_interp_entry, regs.rip);
    verify_stack_auxv(regs.rsp, 2, true, B + 0x1234ULL, B + 0x40ULL, 4ULL, r3);
}

TEST_FUNC(test_arch_exit_detach_mm_pin_and_finish)
{
    reset_exec_fixture();
    mm_t *user_mm = make_old_user_mm(0x40000000ULL);
    g_old_mm = user_mm;
    g_current.pid = 77;
    g_current.flags = PF_PROCESS;
    g_current.mm = user_mm;
    g_current_thread.cr3 = (uint64_t)(uintptr_t)user_mm->pgdir;
    list_init(&g_current.list);
    list_add_to_before(&init_task_union.task.list, &g_current.list);

    mm_t *reader = task_mm_get_by_pid(77);
    assert_true(reader == user_mm);
    assert_eq(2U, user_mm->refcount);

    void *arch_retired = (void *)0xdeadbeefULL;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    mm_t *detached = arch_exit_detach_mm(&g_current, &arch_retired);
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    assert_true(detached == user_mm);
    assert_null(task_mm_get_by_pid(77));
    assert_null(g_current.mm);
    assert_eq((uint64_t)(uintptr_t)init_mm.pgdir, g_current_thread.cr3);
    assert_eq(1, switch_mm_calls);
    assert_true(switch_mm_last_pgdir == init_mm.pgdir);
    assert_eq(0, vma_free_all_calls);
    assert_eq(0, vmm_free_user_map_calls);
    assert_eq(0, kfree_old_mm_calls);

    mm_put(detached);
    assert_eq(0, vma_free_all_calls);
    assert_eq(0, vmm_free_user_map_calls);
    assert_eq(0, kfree_old_mm_calls);

    arch_exit_finish(&g_current, arch_retired, 0);
    assert_eq(0, vma_free_all_calls);
    assert_eq(0, vmm_free_user_map_calls);
    assert_eq(0, kfree_old_mm_calls);

    mm_put(reader);
    assert_eq(1, vma_free_all_calls);
    assert_eq(1, vmm_free_user_map_calls);
    assert_eq(1, kfree_old_mm_calls);
}

TEST_FUNC(test_sched_process_exit_retirement_order)
{
    reset_exec_fixture();
    mm_t *user_mm = make_old_user_mm(0x40000000ULL);
    g_old_mm = user_mm;
    g_current.pid = 88;
    g_current.flags = PF_PROCESS;
    g_current.mm = user_mm;
    g_current_thread.cr3 = (uint64_t)(uintptr_t)user_mm->pgdir;
    list_init(&g_current.list);
    list_add_to_before(&init_task_union.task.list, &g_current.list);

    g_exit_jmp_armed = true;
    if (setjmp(g_exit_jmp) == 0)
        sched_process_exit(42);

    /* 1. arch_exit_detach_mm cleared tsk->mm BEFORE arch_switch_mm(init_mm.pgdir),
     *    both while task_list_lock was held. */
    assert_true(switch_mm_task_lock_held);
    assert_true(switch_mm_tsk_mm_was_null);
    assert_eq(1, switch_mm_calls);
    assert_true(switch_mm_last_pgdir == init_mm.pgdir);
    assert_null(g_current.mm);
    assert_null(g_current.files);
    assert_eq(1, files_unpin_calls);

    /* 2. mm_put(old_mm) released VMAs/pgdir/mm AFTER task_list_lock was unlocked. */
    assert_false(vma_free_task_lock_held);
    assert_eq(1L, task_list_lock.lock);
    assert_eq(1, vma_free_all_calls);
    assert_eq(1, vmm_free_user_map_calls);
    assert_eq(1, kfree_old_mm_calls);
    assert_eq(1, publish_exit_calls);
}

void sched_exec_drain_siblings(task_t *leader) { (void)leader; }
_Noreturn void sched_group_exit(uint64_t status) { (void)status; for (;;) {} }

HOST_CASE(x86_aslr_exec, test_spawn_aslr_strong_success, NULL, test_spawn_aslr_strong_success, NULL);
HOST_CASE(x86_aslr_exec, test_spawn_aslr_entropy_fail_closed, NULL, test_spawn_aslr_entropy_fail_closed, NULL);
HOST_CASE(x86_aslr_exec, test_spawn_at_random_fail_after_aslr, NULL, test_spawn_at_random_fail_after_aslr, NULL);
HOST_CASE(x86_aslr_exec, test_spawn_stack_install_failure_stages, NULL, test_spawn_stack_install_failure_stages, NULL);
HOST_CASE(x86_aslr_exec, test_exec_aslr_strong_success, NULL, test_exec_aslr_strong_success, NULL);
HOST_CASE(x86_aslr_exec, test_exec_aslr_entropy_fail_preserves_old_mm, NULL, test_exec_aslr_entropy_fail_preserves_old_mm, NULL);
HOST_CASE(x86_aslr_exec, test_exec_at_random_fail_preserves_old_mm, NULL, test_exec_at_random_fail_preserves_old_mm, NULL);
HOST_CASE(x86_aslr_exec, test_pie_spawn_and_exec_auxv_3rng_success, NULL, test_pie_spawn_and_exec_auxv_3rng_success, NULL);
HOST_CASE(x86_aslr_exec, test_pie_three_stage_eagain_and_error_propagation, NULL, test_pie_three_stage_eagain_and_error_propagation, NULL);
HOST_CASE(x86_aslr_exec, test_exec_stack_install_and_frame_failure_preserves_state, NULL, test_exec_stack_install_and_frame_failure_preserves_state, NULL);
HOST_CASE(x86_aslr_exec, test_stack_cross_page_strings_and_interp_auxv, NULL, test_stack_cross_page_strings_and_interp_auxv, NULL);
HOST_CASE(x86_aslr_exec, test_arch_exit_detach_mm_pin_and_finish, NULL, test_arch_exit_detach_mm_pin_and_finish, NULL);
HOST_CASE(x86_aslr_exec, test_sched_process_exit_retirement_order, NULL, test_sched_process_exit_retirement_order, NULL);

__attribute__((constructor))
static void x86_aslr_exec_host_init(void)
{
    for (int i = 0; i < SLOT_CAP; i++) {
        void *p = NULL;
        if (posix_memalign(&p, 4096, 4096) != 0 || !p) {
            printf("  [FAIL] slot allocation %d\n", i);
            abort();
        }
        g_slot_mem[i] = (uint8_t *)p;
    }
}

__attribute__((destructor))
static void x86_aslr_exec_host_fini(void)
{
    for (int i = 0; i < SLOT_CAP; i++)
        free(g_slot_mem[i]);
}

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
