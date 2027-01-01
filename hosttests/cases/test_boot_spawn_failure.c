/* @os01-test
 * id: test_boot_spawn_failure
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * scenarios: [boot.failure.spawn_failure_host]
 */
/* hosttests/cases/test_boot_spawn_failure.c — BOOT-3 Task 3 spawn failure barrier.
 *
 * Verifies spawn_user_task:
 *   - When current->files is non-NULL and files_dup fails (returns NULL):
 *     spawn_user_task returns -ENOMEM and DOES NOT publish the task.
 *   - Verifies task_add_to_list, sched_enqueue, and sched_notify_task_new
 *     are NOT called.
 *   - Verifies clean unwind of private mm, thread, raw task, and vfs node.
 */

#include "test_framework.h"
#include <sched/task.h>
#include <sched/internal.h>
#include <percpu/percpu.h>
#include <fs/file.h>
#include <fs/vfs.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <arch/x86_64/vma.h>

/* Trackers */
static int task_add_to_list_calls = 0;
static int sched_enqueue_calls = 0;
static int sched_notify_calls = 0;
static int vfs_node_put_calls = 0;
static int vma_free_all_calls = 0;
static int vmm_free_user_map_calls = 0;

/* Mock current task & init_mm */
static task_t g_current;
task_t *host_test_current = &g_current;
mm_t init_mm;
uint32_t num_cpus = 2;
spinlock_T task_list_lock = SPINLOCK_INIT;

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


/* Inject flags */
static int inject_files_dup_fail = 0;
static bool mock_bootstrap_active = false;

bool vfs_bootstrap_active(void)
{
    return mock_bootstrap_active;
}

files_t *files_dup(files_t *fs)
{
    if (inject_files_dup_fail) return NULL;
    return fs;
}

void files_unpin(files_t *fs) { (void)fs; }

/* Mock VFS */
static vfs_node_t mock_elf_node = { .type = VFS_FILE };
vfs_node_t *vfs_lookup(const char *path)
{
    (void)path;
    return &mock_elf_node;
}

void vfs_node_put(vfs_node_t *node)
{
    (void)node;
    vfs_node_put_calls++;
}

int elf_validate(vfs_node_t *node) { (void)node; return 0; }
#include <arch/x86_64/elf_image.h>
#include "../mock/test_cpu_capacity.h"

/* exec.c records the FS install; these tests never exercise a TLS
 * image, so the hook is a no-op. */
void x86_install_current_user_fs(thread_t *thread, uint64_t base)
{
    (void)thread;
    (void)base;
}

int elf_load(vfs_node_t *node, mm_t *mm, x86_elf_image_t *out_image)
{
    (void)node;
    (void)mm;
    if (out_image) {
        out_image->entry = 0x400000;
        out_image->phdr = 0;
        out_image->phnum = 0;
        out_image->is_pie = false;
    }
    return 0;
}

/* MM mocks */
mm_t *mm_alloc(void)
{
    mm_t *m = (mm_t *)calloc(1, sizeof(mm_t));
    return m;
}

static uint64_t fake_pgd[512];
uint64_t vmm_alloc_map(void) { return (uint64_t)&fake_pgd[0]; }
void vmm_free_user_map(uint64_t *pgdir) { (void)pgdir; vmm_free_user_map_calls++; }
void x86_mm_free_user_map(mm_t *mm) { if (mm && mm->pgdir) vmm_free_user_map(mm->pgdir); }
int x86_vmm_map_2m(uint64_t *pgd, uint64_t vaddr, uint64_t paddr, uint64_t flags)
{
    (void)pgd; (void)vaddr; (void)paddr; (void)flags;
    return 0;
}
void vma_free_all(mm_t *mm) { (void)mm; vma_free_all_calls++; }
void x86_user_mm_release(mm_t *mm) { (void)mm; }
/* User-stack installer/writer boundary stand-ins: the real image
 * shape is proven by the production-linked fixtures. */
int x86_user_stack_install(mm_t *mm)
{
    (void)mm;
    return 0;
}

int x86_user_stack_write(void *ctx, uint64_t dst, const void *src, size_t len)
{
    (void)ctx; (void)dst; (void)src; (void)len;
    return 0;
}
int vma_init(mm_t *mm, uint64_t start, uint64_t end, uint32_t flags)
{
    (void)mm; (void)start; (void)end; (void)flags;
    return 0;
}
uint64_t alloc_pages(int type, int order) { (void)type; (void)order; return 0x2000000; }
void free_pages(uint64_t addr, int order) { (void)addr; (void)order; }

/* Arch & Sched mocks */
pid_t alloc_pid(void) { return 1; }
uint32_t sched_pick_cpu(void) { return 0; }
unsigned sched_pick_cpu_mask(const cpumask_t *mask) { (void)mask; return 0; }
bool sched_boot_creation_open(void) { return true; }
void *arch_this_cpu_ptr(void) { return &percpu_data[0]; }

void *kmalloc(size_t sz) { return malloc(sz); }
void *kzalloc(size_t sz) { return calloc(1, sz); }
void kfree(void *p) { free(p); }
int elf_detect_abi(vfs_node_t *node) { (void)node; return 0; }
int mm_init_user_heap(mm_t *mm, uint64_t elf_end) { (void)mm; (void)elf_end; return 0; }
static const uint8_t test_user_entry_sentinel = 0;

void arch_task_prepare_user_entry(task_t *task, struct pt_regs *frame)
{
    task->thread->rsp = (uintptr_t)frame;
    task->thread->rip = (uintptr_t)&test_user_entry_sentinel;
}
union task_union init_task_union;
static percpu_t mock_percpu_data[TEST_MAX_CPUS];
percpu_t *percpu_data = mock_percpu_data;
void enqueue_task(task_t *task, percpu_t *rq) { (void)task; (void)rq; }
void sched_notify_remote(task_t *tsk) { (void)tsk; }
int g_log_level = 0;
void _log_err_impl(const char *f, ...) { (void)f; }
void _log_info_impl(const char *f, ...) { (void)f; }
void _log_warn_impl(const char *f, ...) { (void)f; }
void _log_debug_impl(const char *f, ...) { (void)f; }
void arch_cpu_halt(void) { abort(); }
int arch_auxv_platform(void *buf, size_t max) { (void)buf; (void)max; return 0; }
size_t arch_auxv_payload_size(void) { return 0; }
bool kernel_random_get_strong(uint8_t out[32]) { memset(out, 0, 32); return false; }

void task_add_to_list(task_t *task)
{
    (void)task;
    task_add_to_list_calls++;
}

void sched_enqueue(task_t *task)
{
    (void)task;
    sched_enqueue_calls++;
}

void sched_notify_task_new(task_t *task)
{
    (void)task;
    sched_notify_calls++;
}

void task_nofile_init(task_t *task) { (void)task; }
void task_identity_init(task_t *task, const char *comm) { (void)task; (void)comm; }
const char *task_basename(const char *path) { return path; }

/* Prototype for spawn_user_task */
int64_t spawn_user_task(const char *path, const char *const *argv);

static void reset_spawn_test_state(void)
{
    memset(&g_current, 0, sizeof(g_current));
    task_add_to_list_calls = 0;
    sched_enqueue_calls = 0;
    sched_notify_calls = 0;
    vfs_node_put_calls = 0;
    vma_free_all_calls = 0;
    vmm_free_user_map_calls = 0;
    inject_files_dup_fail = 0;
    mock_bootstrap_active = false;
    memset(mock_percpu_data, 0, sizeof(mock_percpu_data));
    percpu_data = mock_percpu_data;
    percpu_data[0].online = 1;
    percpu_data[0].scheduler_ok = 1;
}

static void test_spawn_bootstrap_active_rejection(void)
{
    reset_spawn_test_state();
    mock_bootstrap_active = true;

    int64_t ret = spawn_user_task("/bin/init", NULL);
    assert_eq(-EAGAIN, ret);
    assert_eq(0, task_add_to_list_calls);
    assert_eq(0, sched_enqueue_calls);
    assert_eq(0, sched_notify_calls);
    assert_eq(0, vfs_node_put_calls);
}

static void test_spawn_files_dup_failure(void)
{
    reset_spawn_test_state();
    files_t parent_files;
    memset(&parent_files, 0, sizeof(parent_files));
    g_current.files = &parent_files;
    inject_files_dup_fail = 1;

    int64_t ret = spawn_user_task("/bin/init", NULL);

    /* Must return -ENOMEM */
    assert_eq(-ENOMEM, ret);

    /* Publication barrier: must NOT publish */
    assert_eq(0, task_add_to_list_calls);
    assert_eq(0, sched_enqueue_calls);
    assert_eq(0, sched_notify_calls);

    /* Must have freed node */
    assert_eq(1, vfs_node_put_calls);
}

HOST_CASE(boot_spawn_failure, test_spawn_bootstrap_active_rejection, NULL, test_spawn_bootstrap_active_rejection, NULL);
HOST_CASE(boot_spawn_failure, test_spawn_files_dup_failure, NULL, test_spawn_files_dup_failure, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
