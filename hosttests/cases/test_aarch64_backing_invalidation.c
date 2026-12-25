/* @os01-test
 * id: test_aarch64_backing_invalidation
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: aarch64-backing-invalidation
 * scenarios: [memory.shared_backing.aarch64_invalidation]
 */
#include "test_framework.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <arch/aarch64/user_vm_policy.h>
#include <arch/aarch64/user_vm_internal.h>
#include <memory/vma.h>
#include <memory/vm_area.h>
#include <memory/shared_backing.h>
#include "../mock/test_cpu_capacity.h"

union task_union init_task_union;
spinlock_T task_list_lock;
mm_t init_mm;

void vmm_gate_violation(const char *reason)
{
    (void)reason;
    abort();
}

static void init_task_fixture(void)
{
    memset(&init_task_union, 0, sizeof(init_task_union));
    memset(&init_mm, 0, sizeof(init_mm));
    spin_init(&task_list_lock);
    spin_init(&init_mm.lock);
    list_init(&init_task_union.task.list);
    list_init(&init_mm.vma_list);
}

static mm_t *make_mm(void)
{
    mm_t *mm = (mm_t *)kmalloc(sizeof(mm_t));
    assert_not_null(mm);
    memset(mm, 0, sizeof(*mm));
    spin_init(&mm->lock);
    list_init(&mm->vma_list);
    mm->pgdir = (uint64_t *)(uintptr_t)alloc_4k_page();
    assert_true(mm->pgdir != NULL);
    assert_eq(0, user_vm_init_heap(mm, 0x400000ULL));
    return mm;
}

static void attach_shared_vma(mm_t *mm, uint64_t start, struct shared_backing *b)
{
    vma_t *v = (vma_t *)kmalloc(sizeof(vma_t));
    assert_not_null(v);
    memset(v, 0, sizeof(*v));
    v->vm_start = start;
    v->vm_end   = start + PAGE_4K_SIZE;
    v->vm_flags = VMA_SHARED | VMA_MAYSHARE | VMA_PROT_READ | VMA_PROT_WRITE;
    v->vm_shared_backing = b;
    shared_backing_get(b);
    list_init(&v->list);
    vm_area_insert_sorted(mm, v);
}

/* 1. Remote t->mm holds a VMA referencing backing while auth_mm == NULL:
 *    arch_shared_backing_invalidate must detect t->mm and return false,
 *    retaining the retired page until the backing object is destroyed. */
TEST_FUNC(test_remote_task_mm_without_auth_retains_retired_page)
{
    user_vm_test_reset();
    init_task_fixture();

    struct task_struct *t_cur = user_vm_test_task(0);
    struct task_struct *t_rem = user_vm_test_task(1);
    memset(t_cur, 0, sizeof(*t_cur));
    memset(t_rem, 0, sizeof(*t_rem));
    user_vm_test_set_current_task(t_cur);

    mm_t *cur_mm = make_mm();
    mm_t *rem_mm = make_mm();
    t_cur->mm = cur_mm;
    t_cur->owner.vm.auth_mm = cur_mm;
    t_rem->mm = rem_mm;
    t_rem->owner.vm.auth_mm = NULL; /* NOT in temporary syscall auth window */

    list_init(&t_cur->list);
    list_init(&t_rem->list);
    list_add_to_before(&init_task_union.task.list, &t_cur->list);
    list_add_to_before(&init_task_union.task.list, &t_rem->list);

    unsigned char data[PAGE_4K_SIZE];
    memset(data, 0x55, sizeof(data));
    struct vfs_mount *mnt = user_vm_test_make_mount("ext2");
    struct vfs_node *node = user_vm_test_make_mount_node(mnt, 7, data, sizeof(data));
    struct shared_backing *b = NULL;
    assert_eq(0, shared_backing_open_file(node, &b));
    assert_not_null(b);

    attach_shared_vma(rem_mm, 0x40000000ULL, b);

    uint64_t pa = 0;
    assert_eq(0, shared_backing_page(b, 0, &pa));
    assert_true(pa != 0);

    int frees_before = user_vm_test_free_count();
    node->size = 0;
    shared_backing_truncate(node, 0);
    /* Must NOT have freed pa yet because rem_mm still holds a VMA! */
    assert_eq(frees_before, user_vm_test_free_count());

    /* Dropping rem_mm VMA & final backing ref frees the retired page at destroy. */
    user_vm_destroy(rem_mm);
    free_4k_page((uint64_t)(uintptr_t)rem_mm->pgdir);
    kfree(rem_mm);
    user_vm_destroy(cur_mm);
    free_4k_page((uint64_t)(uintptr_t)cur_mm->pgdir);
    kfree(cur_mm);
    shared_backing_put(b);
    assert_true(user_vm_test_free_count() > frees_before);
}

/* 2. Remote t->mm with maps_edit_active == true forbids VMA traversal
 *    and conservatively returns false, retaining retired pages until destroy. */
TEST_FUNC(test_remote_maps_edit_active_retains_retired_page)
{
    user_vm_test_reset();
    init_task_fixture();

    struct task_struct *t_cur = user_vm_test_task(0);
    struct task_struct *t_rem = user_vm_test_task(1);
    memset(t_cur, 0, sizeof(*t_cur));
    memset(t_rem, 0, sizeof(*t_rem));
    user_vm_test_set_current_task(t_cur);

    mm_t *cur_mm = make_mm();
    mm_t *rem_mm = make_mm();
    rem_mm->maps_edit_active = true; /* active edit in progress */
    t_cur->mm = cur_mm;
    t_cur->owner.vm.auth_mm = cur_mm;
    t_rem->mm = rem_mm;
    t_rem->owner.vm.auth_mm = NULL;

    list_init(&t_cur->list);
    list_init(&t_rem->list);
    list_add_to_before(&init_task_union.task.list, &t_cur->list);
    list_add_to_before(&init_task_union.task.list, &t_rem->list);

    unsigned char data[PAGE_4K_SIZE];
    memset(data, 0x66, sizeof(data));
    struct vfs_mount *mnt = user_vm_test_make_mount("ext2");
    struct vfs_node *node = user_vm_test_make_mount_node(mnt, 8, data, sizeof(data));
    struct shared_backing *b = NULL;
    assert_eq(0, shared_backing_open_file(node, &b));

    uint64_t pa = 0;
    assert_eq(0, shared_backing_page(b, 0, &pa));

    int frees_before = user_vm_test_free_count();
    node->size = 0;
    shared_backing_truncate(node, 0);
    /* Must NOT free while rem_mm is actively editing! */
    assert_eq(frees_before, user_vm_test_free_count());

    user_vm_destroy(rem_mm);
    free_4k_page((uint64_t)(uintptr_t)rem_mm->pgdir);
    kfree(rem_mm);
    user_vm_destroy(cur_mm);
    free_4k_page((uint64_t)(uintptr_t)cur_mm->pgdir);
    kfree(cur_mm);
    shared_backing_put(b);
    assert_true(user_vm_test_free_count() > frees_before);
}

HOST_CASE(aarch64_backing_invalidation, test_remote_task_mm_without_auth_retains_retired_page, NULL, test_remote_task_mm_without_auth_retains_retired_page, NULL);
HOST_CASE(aarch64_backing_invalidation, test_remote_maps_edit_active_retains_retired_page, NULL, test_remote_maps_edit_active_retains_retired_page, NULL);

__attribute__((constructor))
static void aarch64_backing_invalidation_host_init(void)
{
    if (aarch64_user_vm_percpu_init(TEST_MAX_CPUS) != 0)
        abort();
}

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
