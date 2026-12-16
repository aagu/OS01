/* kernel/arch/aarch64/sched/exec.c — VFS-backed user program launch.
 *
 * The aarch64 counterpart of kernel/arch/x86_64/sched/exec.c
 * (spawn_user_task) and the product-side arch_syscall_exec path.
 *
 * The image machinery (kernel/arch/aarch64/memory/user_image.c) builds
 * the private address space out of a memory-resident ET_EXEC buffer;
 * this file owns the VFS half: resolve the path, read the ELF bytes,
 * and hand them to the staged-failure construction that ends in a
 * single publication point (sched_alloc_and_publish_task).  The ELF
 * buffer is transient — aarch64_user_image_load copies every segment
 * page into mm-owned pages, so the buffer is released as soon as the
 * load returns.
 *
 * The staged-failure shape mirrors the x86 implementation: every
 * fallible preparation runs PRIVATELY before the task becomes visible,
 * and each stage releases exactly the resources it acquired.
 */

#include <arch/aarch64/exec.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/vmm_gate.h>
#include <arch/aarch64/user_vm.h>
#include <arch/cpu.h>
#include <core/debug.h>
#include <errno.h>
#include <fs/file.h>
#include <fs/vfs.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <sched/boot.h>
#include <sched/internal.h>
#include <sched/task.h>
#include <string.h>
#include <arch/process.h>
#include <arch/aarch64/fp.h>
#include <arch/aarch64/user_vm_policy.h>
#include <sched/process.h>
#include <selftest/exec.h>
#ifdef AARCH64_USER_RUNTIME_TEST
#include <selftest/aarch64_user_runtime.h>
#endif
#if AARCH64_EL0_TEST
#include <selftest/aarch64_user_vm.h>
#endif

/* Read the whole file behind `node` into a kmalloc'd buffer.  Returns
 * 0 with *out/*out_size on success (caller owns the buffer), a
 * negative errno otherwise.  The node reference stays with the
 * caller.  Shared by spawn_user_task and the product arch_syscall_exec
 * path (cpu/user_task.c). */
#define AARCH64_EXEC_KMALLOC_MAX_BYTES UINT64_C(0x100000)

struct aarch64_exec_page_hdr {
    struct Page *page;
    int32_t pages;
    uint32_t _pad;
};

void aarch64_exec_free_elf(void *buf, size_t size)
{
    if (!buf)
        return;
    if (size <= AARCH64_EXEC_KMALLOC_MAX_BYTES) {
        kfree(buf);
        return;
    }
    struct aarch64_exec_page_hdr *hdr =
        (struct aarch64_exec_page_hdr *)((char *)buf - sizeof(*hdr));
    free_pages(hdr->page, hdr->pages);
}

int aarch64_exec_read_elf(vfs_node_t *node, void **out, size_t *out_size)
{
    if (!node || node->type != VFS_FILE)
        return -ENOEXEC;
    if (node->size == 0 || node->size > AARCH64_SPAWN_ELF_MAX_BYTES)
        return -ENOEXEC;

    size_t size = (size_t)node->size;
    void *buf = NULL;
    if (size <= AARCH64_EXEC_KMALLOC_MAX_BYTES) {
        buf = kmalloc(size);
    } else {
        size_t total = size + sizeof(struct aarch64_exec_page_hdr);
        int32_t pages = (int32_t)((total + PAGE_2M_SIZE - 1) / PAGE_2M_SIZE);
        struct Page *p = alloc_pages(ZONE_NORMAL, (uint64_t)pages, 0);
        if (p) {
            struct aarch64_exec_page_hdr *hdr =
                (struct aarch64_exec_page_hdr *)Phy_To_Virt(p->phy_address);
            hdr->page = p;
            hdr->pages = pages;
            hdr->_pad = 0;
            buf = (void *)(hdr + 1);
        }
    }
    if (!buf)
        return -ENOMEM;

    uint64_t off = 0;
    while (off < size) {
        int n = vfs_read(node, off, size - off, (char *)buf + off);
        if (n <= 0) {
            aarch64_exec_free_elf(buf, size);
            return (n < 0) ? (int)n : -EIO;
        }
        off += (uint64_t)n;
    }
    *out = buf;
    *out_size = size;
    return 0;
}

int64_t spawn_user_task(const char *path, const char *const *argv)
{
    if (!path || path[0] == '\0')
        return -ENOENT;

    /* Runtime gate & CPU placement: SMP started, all DTB IPIs ready,
     * current CPU ready; returns 0 during BSP boot-5 creation window,
     * or round-robins across ready CPUs at runtime. */
    int rc = aarch64_user_mm_runtime_check();
    if (rc)
        return rc;

    cpumask_t picked_mask = {0};
    int target_cpu = aarch64_user_pick_cpu(&picked_mask);
    if (target_cpu < 0)
        return target_cpu;

    /* 1. Resolve the ELF through VFS.  The node reference is released
     * before the image construction — the bytes buffer carries all the
     * data the loader needs. */
    vfs_node_t *node = vfs_lookup(path);
    if (!node) {
        debug_task("spawn: cannot open '%s'\n", path);
        cpumask_free(&picked_mask);
        return -ENOENT;
    }

    void *bytes = NULL;
    size_t size = 0;
    rc = aarch64_exec_read_elf(node, &bytes, &size);
    vfs_node_put(node);
    node = NULL;
    if (rc) {
        debug_task("spawn: ELF read failed for '%s' rc=%d\n", path, rc);
        cpumask_free(&picked_mask);
        return rc;
    }

    /* 2. Build the image (ELF validation + mm-owned pages + stack). */
    struct aarch64_user_image *image = NULL;
    rc = aarch64_user_image_load(bytes, size,
                                 AARCH64_PRODUCT_STACK_PAGES, &image);
    aarch64_exec_free_elf(bytes, size);
    bytes = NULL;
    if (rc) {
        cpumask_free(&picked_mask);
        return rc;
    }

    /* 3. Initial stack: argv (argv[0] = program path), envp NULL,
     * auxv.  The fd table the task inherits is a duplicate of the
     * creator's (the boot idle task's /dev/tty stdio triple). */
    rc = aarch64_user_image_setup_stack(image, argv, NULL,
                                        AARCH64_PRODUCT_STACK_PAGES);
    if (rc)
        goto fail_image;

    /* The creator runs on the boot stack, where `current` is not a
     * task (the aarch64 handoff explicitly avoids deriving current
     * there); the boot-5 stdio transaction installs the fds on
     * &init_task_union.task — the same task arch_sched_boot_prepare
     * publishes as CPU0 idle. */
    task_t *creator = percpu_data[0].idle;
    files_t *files = creator && creator->files ? files_dup(creator->files)
                                               : NULL;
    if (creator && creator->files && !files) {
        rc = -ENOMEM;
        goto fail_image;
    }

    /* 4. The owner record; on failure the image rollback below owns
     * everything. */
    struct aarch64_user_task *owner = kmalloc(sizeof(*owner));
    if (!owner) {
        if (files)
            files_unpin(files);
        rc = -ENOMEM;
        goto fail_image;
    }
    memset(owner, 0, sizeof(*owner));
    owner->image = image;
    owner->catalog = NULL;      /* VFS-spawned: exec re-reads from VFS */
    owner->catalog_count = 0;
    owner->catalog_index = 0;

    int files_state = 0;
    struct user_task_prepare_ctx pctx = {
        .owner  = owner,
        .parent = NULL,         /* resident BSP idle parents the spawn */
        .frame  = NULL,         /* fresh image frame */
        .files  = files,
        .files_state = &files_state,
    };

    task_t *tsk = NULL;
    int pid = 0;
    rc = sched_alloc_and_publish_task((uint32_t)target_cpu,
                                      &picked_mask,
                                      PF_PROCESS, task_basename(path),
                                      user_task_prepare, NULL, user_task_discard,
                                      &pctx, &tsk, &pid);
    cpumask_free(&picked_mask);
    if (rc) {
        /* user_task_discard released the fd table iff prepare ran
         * (files_state); the image and the owner record are still
         * ours. */
        if (files && files_state == 0)
            files_unpin(files);
        kfree(owner);
        goto fail_image;
    }
    return pid;

fail_image:
    cpumask_free(&picked_mask);
    aarch64_user_image_destroy(image);
    return rc;
}

/* ── Replace the image of the running task ────────────────────── */

struct arch_exec_image {
    struct aarch64_user_image *image;
    size_t catalog_index;
    uint64_t old_root_pa;
};

static inline void aarch64_el0_record_exec_fail(int rc, size_t index,
                                                struct aarch64_user_task *owner)
{
#if AARCH64_EL0_TEST
    aarch64_user_vm_test_exec(rc, aarch64_user_image_root_pa(owner->image));
    aarch64_user_task_test_note_exec(rc, index);
#else
    (void)rc;
    (void)index;
    (void)owner;
#endif
}

void aarch64_user_task_exec(pt_regs_t *regs)
{
    task_t *t = arch_current_task();
    struct aarch64_user_task *owner = t->thread->user_task;
    uint64_t index = regs->x0;

    /* The whole index range is checked before anything is built. */
    if (!owner || index >= owner->catalog_count) {
        regs->x0 = (uint64_t)-EINVAL;
        return;
    }

    /* The image is constructed with interrupts enabled: the M3 write
     * entries require that.  The window contains no scheduling point,
     * so the task keeps running while the new image is built. */
    arch_irq_state_t irq_state = arch_local_irq_save();
    arch_local_irq_enable();
    struct aarch64_user_image *image = NULL;
    int rc = aarch64_user_image_load(owner->catalog[index].bytes,
                                      owner->catalog[index].size,
                                      AARCH64_USER_STACK_PAGES_SELFTEST,
                                      &image);
    arch_local_irq_restore(irq_state);

    if (rc) {
        /* Only the old frame's x0 changes: the old image stays
         * installed and the task continues where it was. */
        regs->x0 = (uint64_t)rc;
        aarch64_el0_record_exec_fail(rc, index, owner);
        return;
    }

    struct arch_exec_image *pkg = kmalloc(sizeof(*pkg));
    if (!pkg) {
        arch_irq_state_t d_irq = arch_local_irq_save();
        arch_local_irq_enable();
        aarch64_user_image_destroy(image);
        arch_local_irq_restore(d_irq);
        regs->x0 = (uint64_t)-ENOMEM;
        aarch64_el0_record_exec_fail(-ENOMEM, index, owner);
        return;
    }
    pkg->image = image;
    pkg->catalog_index = index;
    pkg->old_root_pa = 0;

    sched_exec_commit_prepared(t, regs, pkg, NULL);
}

int arch_exec_validate(task_t *tsk, void *arch_frame, const char *path)
{
    pt_regs_t *regs = (pt_regs_t *)arch_frame;
    if (!aarch64_user_frame_is_valid(regs))
        return -EFAULT;
    if (!aarch64_user_task_is_user(tsk))
        return -EINVAL;
    if (!tsk->thread || !tsk->thread->user_task)
        return -EINVAL;
    if (!path)
        return -EINVAL;
    if (path[0] == '\0')
        return -ENOENT;
    return 0;
}

int arch_exec_prepare(task_t *tsk, const char *path,
                      const char *const *argv, const char *const *envp,
                      struct arch_exec_image **out)
{
    if (!tsk || !tsk->thread || !tsk->thread->user_task || !path || !out)
        return -EINVAL;
    *out = NULL;

    struct aarch64_user_task *owner = tsk->thread->user_task;

    /* The image bytes source differs per build: the selftest variants
     * exec against the kernel-provided in-memory catalog; the product
     * build reads the ELF through the VFS.  Both feed the same staged
     * construction below. */
    const void *bytes = NULL;
    size_t size = 0;
    void *owned_bytes = NULL;
    unsigned stack_pages = AARCH64_USER_STACK_PAGES_SELFTEST;
    size_t index = 0;
    int rc;

#if AARCH64_EL0_TEST
    if (!owner->catalog)
        return -EINVAL;
    index = owner->catalog_count;
    for (size_t i = 0; i < owner->catalog_count; i++) {
        if (owner->catalog[i].path && strcmp(owner->catalog[i].path, path) == 0) {
            index = i;
            break;
        }
    }
    if (index >= owner->catalog_count)
        return -ENOENT;
    exec_retire_a64_on_prepare(tsk, path);
    bytes = owner->catalog[index].bytes;
    size = owner->catalog[index].size;
#else
    stack_pages = AARCH64_PRODUCT_STACK_PAGES;
    vfs_node_t *node = vfs_lookup(path);
    if (!node)
        return -ENOENT;
    if (node->type != VFS_FILE) {
        vfs_node_put(node);
        return -ENOEXEC;
    }
    rc = aarch64_exec_read_elf(node, &owned_bytes, &size);
    vfs_node_put(node);
    if (rc)
        return rc;
    bytes = owned_bytes;
#endif

    rc = aarch64_user_image_check_stack_args(argv, envp, stack_pages);
    if (rc < 0) {
        if (owned_bytes)
            aarch64_exec_free_elf(owned_bytes, size);
        return rc;
    }

    struct arch_exec_image *pkg = kmalloc(sizeof(*pkg));
    if (!pkg) {
        if (owned_bytes)
            aarch64_exec_free_elf(owned_bytes, size);
        return -ENOMEM;
    }
    pkg->image = NULL;
    pkg->catalog_index = index;
    pkg->old_root_pa = 0;

    /* The image is constructed with interrupts enabled: the M3 write
     * entries require that.  The window preserves the caller's entry
     * IRQ state on exit. */
    arch_irq_state_t irq_state = arch_local_irq_save();
    arch_local_irq_enable();
    struct aarch64_user_image *image = NULL;
    rc = aarch64_user_image_load(bytes, size, stack_pages, &image);
    if (rc == 0) {
        rc = aarch64_user_image_setup_stack(image, argv, envp, stack_pages);
        if (rc < 0) {
            aarch64_user_image_destroy(image);
            image = NULL;
        }
    }
    arch_local_irq_restore(irq_state);

    if (owned_bytes)
        aarch64_exec_free_elf(owned_bytes, size);
    owned_bytes = NULL;

    if (rc < 0) {
        kfree(pkg);
        aarch64_el0_record_exec_fail(rc, index, owner);
        return rc;
    }

    pkg->image = image;
    *out = pkg;
    return 0;
}

mm_t *arch_exec_commit(task_t *tsk, void *arch_frame,
                       struct arch_exec_image *pkg, uint64_t *out_abi_flag)
{
    pt_regs_t *regs = (pt_regs_t *)arch_frame;
    struct aarch64_user_task *owner = tsk->thread->user_task;
    struct aarch64_user_image *old_image = owner->image;
    mm_t *old_mm = tsk->mm;
    uint64_t old_root_pa = aarch64_user_image_root_pa(old_image);

    pkg->old_root_pa = old_root_pa;

    aarch64_user_install_mm(aarch64_user_image_mm(pkg->image));
#ifdef OS01_SELFTEST
    exec_retire_test_record(tsk, EXEC_SWITCH, (uintptr_t)old_root_pa,
                            (uintptr_t)aarch64_user_vm_read_ttbr0());
#endif
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
    {
        uint64_t mask = tsk->allowed_cpus.bits ? tsk->allowed_cpus.bits[0] : 0;
        aarch64_user_mig_note_exec_commit(
            tsk, old_root_pa, aarch64_user_image_root_pa(pkg->image),
            mask, mask);
    }
#endif

    owner->image = pkg->image;
    owner->catalog_index = pkg->catalog_index;
    owner->tpidr_el0 = 0;
    owner->tpidrro_el0 = 0;
    memset(&owner->vm, 0, sizeof(owner->vm));
    tsk->mm = aarch64_user_image_mm(pkg->image);
    if (out_abi_flag)
        *out_abi_flag = 0;

    aarch64_user_image_init_regs(pkg->image, regs);
    aarch64_user_clear_tls();
    if (tsk->fpu_save) {
        uintptr_t aligned = ((uintptr_t)tsk->fpu_save + 15) & ~(uintptr_t)15;
        memset((void *)aligned, 0, AARCH64_FP_STATE_SIZE);
    }
    aarch64_fp_zero();

#if AARCH64_EL0_TEST
    aarch64_user_task_test_note_exec(0, pkg->catalog_index);
#endif
    return old_mm;
}

void arch_exec_finish(struct arch_exec_image *pkg)
{
    if (!pkg)
        return;
#if AARCH64_EL0_TEST
    aarch64_user_vm_test_exec(0, pkg->old_root_pa);
#endif
    kfree(pkg);
}
