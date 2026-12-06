#include <sched/task.h>
#include <sched/internal.h>
#include <sched/resource.h>
#include <sched/boot.h>
#include <arch/exec.h>
#include <selftest/process_exit.h>
#include <memory/mm.h>
#include <percpu/percpu.h>
#include <arch/cpu.h>
#include <arch/spinlock.h>
#include <arch/irq.h>
#include <arch/x86_64/segment.h>
#include <arch/mmu.h>
#include <arch/auxv.h>
#include <arch/random.h>
#include <random/random.h>
#include <core/debug.h>
#include <core/panic.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/vma.h>
#include <memory/vmm.h>
#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <memory/user_stack_build.h>
#include <fs/file.h>
#include <fs/vfs.h>
#include <fs/elf.h>
#include <sys/auxv.h>
#include <core/assert.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <kernel.h>
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/vma.h>
#include <arch/x86_64/user_stack.h>
#include <selftest/exec.h>

#include <arch/x86_64/user_layout.h>  // X86_USER_MIN_ADDR / stack window
#include <arch/x86_64/aslr.h>
#include <arch/x86_64/elf_image.h>
// Matches kernel/arch/x86_64/intr/trap.c — the user VA envelope is

// ── FPU helper ──────────────────────────────────────────────
// Alloc a 512+15 byte buffer for FXSAVE/FXRSTOR.  The returned
// pointer is the raw malloc block (for kfree).  Users must align
// it to 16 bytes before passing to fxsave64/fxrstor64.
// Sets FCW=0x037F (default x87 control word) and MXCSR=0x1F80
// (default SSE control/status).
void *fpu_area_alloc(void)
{
    char *raw = (char *)malloc(512 + 16);
    if (!raw) return NULL;
    char *aligned = (char *)(((uint64_t)raw + 15) & ~15ULL);
    memset(aligned, 0, 512);
    *(uint16_t *)(aligned + 0)  = 0x037F;
    *(uint16_t *)(aligned + 24) = 0x1F80;
    return raw;  // raw ptr — caller aligns before FXSAVE/RSTOR
}

/* ── Initial-stack frame: x86_64 binding of the shared builder ──────────
 * Layout, caps and the capacity verdict live in memory/user_stack_build.c.
 * This file only supplies what is x86-specific: the stack window, the
 * auxv pairs of the loaded image and the STRONG-only AT_RANDOM payload. */

#define X86_EXEC_MAX_AUXV_PAIRS 6U   /* PHDR PHENT PHNUM ENTRY BASE PAGESZ */

static void x86_stack_spec(struct user_stack_spec *spec,
                           struct user_stack_auxv pairs[X86_EXEC_MAX_AUXV_PAIRS],
                           uint64_t stack_base, char *const argv[],
                           char *const envp[], const x86_elf_image_t *image,
                           const uint8_t *random)
{
    /* No image = capacity check: size for the largest (PIE) auxv. */
    const bool full = !image || image->is_pie;
    unsigned n = 0;
    if (full) {
        pairs[n++] = (struct user_stack_auxv){ AT_PHDR, image ? image->phdr : 0 };
        pairs[n++] = (struct user_stack_auxv){ AT_PHENT, sizeof(elf64_phdr_t) };
        pairs[n++] = (struct user_stack_auxv){ AT_PHNUM, image ? image->phnum : 0 };
        pairs[n++] = (struct user_stack_auxv){ AT_ENTRY, image ? image->entry : 0 };
        /* Interpreter load bias (0 for a static PIE). */
        pairs[n++] = (struct user_stack_auxv){ AT_BASE,
                                               image ? image->interp_base : 0 };
        pairs[n++] = (struct user_stack_auxv){ AT_PAGESZ, 4096ULL };
    }
    *spec = (struct user_stack_spec){
        .top = stack_base + X86_USER_STACK_SIZE - 16,
        .floor = stack_base,
        .argv = (const char *const *)argv,
        .envp = (const char *const *)envp,
        /* AT_PLATFORM payload from the arch-neutral auxv facade. */
        .platform = arch_auxv_platform(),
        .platform_size = arch_auxv_payload_size(),
        .random = random,
        .auxv = pairs,
        .auxv_count = n,
    };
}

/* Pre-publication check: element/byte caps plus the stack-fit verdict.
 * Run it BEFORE any resource allocation so failure needs no unwinding. */
static __attribute__((noinline)) int x86_stack_check(char *const argv[],
                                                    char *const envp[])
{
    struct user_stack_auxv pairs[X86_EXEC_MAX_AUXV_PAIRS];
    struct user_stack_spec spec;
    struct user_stack_frame frame;

    x86_stack_spec(&spec, pairs, 0, argv, envp, NULL, NULL);
    return user_stack_build(&spec, NULL, NULL, &frame);
}

/* Builds the frame through the caller's bounded writer.  Returns 0,
 * -EAGAIN when AT_RANDOM STRONG-only entropy is unavailable (rejects
 * WEAK/NONE per spec §6, AAGU-5 §交付物 3), -E2BIG/-EFAULT from the
 * builder.  Outputs are published only after every write landed. */
static __attribute__((noinline)) int setup_user_stack(user_stack_write_fn write,
                                                     void *ctx,
                            uint64_t stack_base,
                            char *const argv[], char *const envp[],
                            const x86_elf_image_t *image,
                            uint64_t *out_argv_ptr, uint64_t *out_envp_ptr,
                            uint64_t *out_rsp)
{
    struct user_stack_auxv pairs[X86_EXEC_MAX_AUXV_PAIRS];
    struct user_stack_spec spec;
    struct user_stack_frame frame;
    uint8_t at_random_buf[32];

    /* 32 B per the facade contract (spec §3.1); the first 16 B are used.
     * kernel_random_get_strong(): STRONG-seeded pool first, then the pure
     * hardware probe (RDSEED) — fail closed otherwise. */
    if (!kernel_random_get_strong(at_random_buf)) {
        memset(at_random_buf, 0, sizeof(at_random_buf));
        return -EAGAIN;
    }
    x86_stack_spec(&spec, pairs, stack_base, argv, envp, image, at_random_buf);
    int rc = user_stack_build(&spec, write, ctx, &frame);
    memset(at_random_buf, 0, sizeof(at_random_buf));  /* never leave entropy */
    if (rc != 0)
        return rc;
    *out_argv_ptr = frame.argv_ptr;
    *out_envp_ptr = frame.envp_ptr;
    *out_rsp = frame.sp;
    return 0;
}

// ── destroy_unpublished_user_mm ─────────────────────────────
// Releases every resource owned by an UNPUBLISHED mm (a freshly
// allocated mm that has not been attached to a running task).
// Used by spawn_user_task / sys_exec on the staged-failure path:
// at the failure point the new mm is private to this CPU and no
// other CPU can have a pointer to it, so vma_free_all + free the
// user page tables is sufficient.
//
// Order matters: vma_free_all walks the VMA list and releases the
// VMA nodes.  The product stack's 512 resident 4 KiB leaves are
// released by vmm_free_user_map, which walks the entire user page
// table and takes/finishes every leaf it finds — so no caller ever
// frees a stack page separately.  Releasing it twice would
// double-free the page and trip the PMM bitmap integrity check.
//
// The caller owns the heap VMA, the stack page, and the mm itself;
// destroy_unpublished_user_mm handles VMAs + page tables.  Caller
// is responsible for kfree(mm) afterward.
//
// Does NOT take task_list_lock / rq_lock / mm->lock — caller is
// the sole owner of the mm and the resources.
static void destroy_unpublished_user_mm(mm_t *mm)
{
    if (!mm) return;
    vma_free_all(mm);
    if (mm->pgdir)
        x86_mm_free_user_map(mm);
}

// ── spawn_user_task(path) ──────────────────────────────────
// Loads an ELF from the filesystem, creates a new user task,
// and adds it to the scheduler. Returns the new task's PID or -1 on error.
//
// Task 3 lifecycle (docs/.../2026-10-01-user-heap-elf-isolation-
// design.md §5.1): every fallible preparation runs PRIVATELY before
// the new task becomes visible.  The single publication point —
// task_list insert + enqueue + IPI — happens AFTER setup_user_stack
// succeeds, so a partial task never enters the scheduler /
// waitpid-watched task list.  Each staged failure runs
// destroy_unpublished_user_mm + the appropriate release-one-of-each
// cleanup, matching the existing setup_user_stack_check_capacity +
// fpu + files + thread + task-stack cleanup pattern.
//
// Cleanup ownership (each release is a SINGLE owner):
//   - files:        tsk->files owns one ref; release via files_unpin
//                   (must NOT be called under task_list_lock / rq_lock —
//                   see kernel/include/fs/file.h:140-142)
//   - fpu_save:     tsk->fpu_save owns one malloc; release via kfree
//   - user stack:   512 resident 4 KiB leaves installed by
//                   x86_user_stack_install; released by
//                   vmm_free_user_map walking the user page table.
//                   destroy_unpublished_user_mm owns this path.
//   - mm:           caller (this function) kfree's the struct mm
//   - thread:       kfree(thd)
//   - task stack:   kfree(raw_alloc)
static bool spawn_boot_target_allowed(unsigned cpu)
{
    if (num_cpus == 0 || cpu >= num_cpus)
        return false;
    if (!__atomic_load_n(&percpu_data[cpu].online, __ATOMIC_ACQUIRE))
        return false;
    if (__atomic_load_n(&percpu_data[cpu].scheduler_ok, __ATOMIC_ACQUIRE))
        return true;
    if (cpu_id() == 0 && cpu == 0 && sched_boot_creation_open())
        return true;
    return false;
}

static bool spawn_ready_cpu_allowed(unsigned cpu)
{
    if (num_cpus == 0 || cpu >= num_cpus)
        return false;
    if (!__atomic_load_n(&percpu_data[cpu].online, __ATOMIC_ACQUIRE))
        return false;
    if (!__atomic_load_n(&percpu_data[cpu].ipi_ready, __ATOMIC_ACQUIRE))
        return false;
    return __atomic_load_n(&percpu_data[cpu].scheduler_ok, __ATOMIC_ACQUIRE) != 0;
}

static inline __attribute__((always_inline)) int64_t
x86_spawn_user_task_common(const char *path, const char *const *argv,
                           uint64_t extra_flags, int directed_cpu)
{
    if (directed_cpu < -1)
        return -EINVAL;
    if (vfs_bootstrap_active() || num_cpus == 0)
        return -EAGAIN;

    unsigned target;
    if (directed_cpu >= 0) {
        if (!spawn_ready_cpu_allowed((unsigned)directed_cpu))
            return -EINVAL;
        target = (unsigned)directed_cpu;
    } else {
        cpumask_t mask = {0};
        if (cpumask_alloc(&mask) != 0)
            return -ENOMEM;
        cpumask_set_all(&mask);
        target = sched_pick_cpu_mask(&mask);
        cpumask_free(&mask);
        if (target >= num_cpus) {
            if (spawn_boot_target_allowed(0))
                target = 0;
            else
                return -EAGAIN;
        }
        if (!spawn_boot_target_allowed(target))
            return -EAGAIN;
    }

    int s_argc = 0, s_envc = 0;
    if (user_stack_args_count((const char *const *)argv, NULL,
                              &s_argc, &s_envc) != 0)
        return -E2BIG;
    /* argv is already a kernel-side array (callers in kernel/sched pass
     * string literals from KERN init), but enforce the explicit builder
     * contract anyway — keeps the spawn / exec / selftest paths uniform. */
    if (x86_stack_check((char *const *)argv, NULL) != 0)
        return -E2BIG;

    // 1. Open the ELF file via VFS
    vfs_node_t *node = vfs_lookup(path);
    if (!node) {
        debug_task("spawn: cannot open '%s'\n", path);
        return -1;
    }
    if (node->type != VFS_FILE) {
        debug_task("spawn: '%s' is not a file\n", path);
        vfs_node_put(node);
        return -1;
    }

    // 2. Quick ELF validation
    if (elf_validate(node) != 0) {
        debug_task("spawn: '%s' is not a valid ELF\n", path);
        vfs_node_put(node);
        return -1;
    }

    // 3. Allocate task structures (pattern mirrors old user_task_create)
    void *raw_alloc = malloc(sizeof(union task_union) + STACK_SIZE);
    task_t *tsk = (task_t *)(((uint64_t)raw_alloc + STACK_SIZE - 1) & ~(STACK_SIZE - 1));
    thread_t *thd = (thread_t *)calloc(1, sizeof(thread_t));
    mm_t *mm = mm_alloc();
    if (!raw_alloc || !thd || !mm) {
        if (raw_alloc) kfree(raw_alloc);
        if (thd) kfree(thd);
        if (mm) kfree(mm);
        vfs_node_put(node);
        return -1;
    }

    memset(tsk, 0, sizeof(task_t));
    task_nofile_init(tsk);

    // Monitor plan Task 2/4 (spec §2.1/§5.1): every creation path
    // assigns birth_id + start_ns and starts with zero real runtime,
    // BEFORE the task is published.  comm = basename of the executable.
    task_identity_init(tsk, task_basename(path));
    itimer_task_init(tsk);

    tsk->stack_alloc_base = raw_alloc;

    tsk->state = TASK_UNINTERRUPTIBLE;
    tsk->flags = PF_PROCESS | extra_flags;
    tsk->addr_limit = X86_USER_ADDR_LIMIT;
    tsk->pid = alloc_pid();
    tsk->blocked = 0;                        // child starts with empty blocked mask
    tsk->counter = 1;
    tsk->signal = 0;
    tsk->blocked = 0;                        // user tasks start with empty blocked mask
    tsk->priority = 5;                     // 50 ms quantum at 100 Hz
    tsk->cpu = target;                     // determined by placement policy
    /* allowed_cpus is allocated right before publish so early failure paths need no mask cleanup. */

    // Standalone spawn parents directly to permanent BSP idle while
    // inheriting session/pgrp/fd context from the creator.
    tsk->parent = percpu_data[0].idle;

    // v2: inherit caller's pgrp/session (init task sets pgrp=1 in task_init)
    tsk->pgrp = current->pgrp;
    tsk->session = current->session;

    list_init(&tsk->wait_list);
    list_init(&tsk->io_wait_node);
    list_init(&tsk->list);
    tsk->exit_code = 0;
    if (current->files) {
        tsk->files = files_dup(current->files);
        if (!tsk->files) {
            kfree(raw_alloc);
            kfree(thd);
            kfree(mm);
            vfs_node_put(node);
            return -ENOMEM;
        }
    }
    tsk->thread = thd;

    // FPU save area — user tasks may use float/SSE
    tsk->fpu_save = fpu_area_alloc();

    // 4. Create per-process page table
    uint64_t *user_pgd = (uint64_t *)vmm_alloc_map();  // 4KB zeroed PGD
    if (!user_pgd) {
        if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
        if (tsk->fpu_save) kfree(tsk->fpu_save);
        kfree(raw_alloc);
        kfree(thd);
        kfree(mm);
        vfs_node_put(node);
        return -1;
    }
    uint64_t *kernel_pgd = (uint64_t *)Phy_To_Virt((uint64_t)init_mm.pgdir);
    memcpy(&user_pgd[256], &kernel_pgd[256], 256 * sizeof(uint64_t));

    mm->pgdir = (uint64_t *)Virt_To_Phy((uint64_t)user_pgd);
    tsk->mm = mm;
    thd->cr3 = (uint64_t)mm->pgdir;

    int stack_aslr_rc = x86_aslr_init_stack_base(mm);
    if (stack_aslr_rc != 0) {
        debug_task("spawn: ASLR stack_base init failed (%d) for '%s'\n", stack_aslr_rc, path);
        if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
        if (tsk->fpu_save) kfree(tsk->fpu_save);
        destroy_unpublished_user_mm(mm);
        kfree(mm);
        kfree(thd);
        kfree(raw_alloc);
        vfs_node_put(node);
        return stack_aslr_rc;
    }

    // 5. Load ELF segments into the new address space
    x86_elf_image_t elf_img = {0};
    int load_rc = elf_load(node, mm, &elf_img);
    if (load_rc != 0) {
        debug_task("spawn: ELF load failed (%d) for '%s'\n", load_rc, path);
        if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
        if (tsk->fpu_save) kfree(tsk->fpu_save);
        destroy_unpublished_user_mm(mm);
        kfree(mm);
        kfree(thd);
        kfree(raw_alloc);
        vfs_node_put(node);
        return load_rc;
    }
    /* PT_INTERP contract: the interpreter owns the first user RIP;
     * AT_ENTRY/AT_PHDR on the initial stack still describe the main
     * image so ld.so can find its way back. */
    uint64_t entry_point = elf_img.has_interp ? elf_img.interp_entry
                                              : elf_img.entry;
    uint32_t abi_flag = elf_detect_abi(node);
    /* T2 ABI gate: interpreted mains are native-only — a Linux-ABI
     * main would route the interpreter's syscalls into the compat
     * table (see x86_exec_interp_abi_ok in elf_image.h). */
    if (!x86_exec_interp_abi_ok(elf_img.has_interp, abi_flag)) {
        if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
        if (tsk->fpu_save) kfree(tsk->fpu_save);
        destroy_unpublished_user_mm(mm);
        kfree(mm);
        kfree(thd);
        kfree(raw_alloc);
        vfs_node_put(node);
        return -ENOEXEC;
    }
    tsk->flags = (tsk->flags & ~PF_LINUX_ABI) | abi_flag;
    vfs_node_put(node);

    // Set up heap.  mm_init_user_heap installs the unique zero-length
    // VMA_HEAP VMA and sets start_brk = end_brk = ALIGN_UP(end_code,
    // 4096).  A -ENOMEM return means the VMA allocation failed; mm is
    // unchanged in that case, so destroy_unpublished_user_mm walks an
    // empty VMA list and frees the ELF pages via vmm_free_user_map.
    if (mm_init_user_heap(mm, mm->end_code) != 0) {
        debug_task("spawn: heap VMA alloc failed for '%s'\n", path);
        if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
        if (tsk->fpu_save) kfree(tsk->fpu_save);
        destroy_unpublished_user_mm(mm);
        kfree(mm);
        kfree(thd);
        kfree(raw_alloc);
        return -1;
    }

    int aslr_rc = x86_aslr_init_mmap_base(mm);
    if (aslr_rc != 0) {
        debug_task("spawn: ASLR mmap_base init failed (%d) for '%s'\n", aslr_rc, path);
        if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
        if (tsk->fpu_save) kfree(tsk->fpu_save);
        destroy_unpublished_user_mm(mm);
        kfree(mm);
        kfree(thd);
        kfree(raw_alloc);
        return aslr_rc;
    }

    // 6. Install the product user stack: 512 resident 4 KiB leaves under
    //    one VMA_STACK node, guard page directly below left unmapped.
    int install_rc = x86_user_stack_install(mm);
    if (install_rc != 0) {
        debug_task("spawn: user stack install failed (%d) for '%s'\n",
                   install_rc, path);
        if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
        if (tsk->fpu_save) kfree(tsk->fpu_save);
        destroy_unpublished_user_mm(mm);
        kfree(mm);
        kfree(thd);
        kfree(raw_alloc);
        return install_rc;
    }

    // ── 6.5 Construct the SysV initial stack (argc/argv/envp/auxv) ──
    uint64_t user_rsp = 0, user_arg_ptr = 0, user_env_ptr = 0;
    int stack_rc = setup_user_stack(x86_user_stack_write, mm, mm->start_stack,
                                    (char *const *)argv, NULL,
                                    &elf_img, &user_arg_ptr, &user_env_ptr,
                                    &user_rsp);
    if (stack_rc != 0) {
        /* -EAGAIN: builder scratch / AT_RANDOM STRONG-only entropy。
         * -EFAULT: writer 拒绝了某个栈叶子。
         * 顺序与现有 elf_load 失败路径一致，**外加** task_list_lock
         * 已不再持锁（我们采用 staged 生命周期，task_list_insert
         * 推迟到这里之后），所以 files_unpin/files_put_file 直接
         * 调用即可——见 `kernel/include/fs/file.h:140-142`。 */
        if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
        if (tsk->fpu_save) kfree(tsk->fpu_save);
        /* destroy_unpublished_user_mm releases every installed stack
         * page through the root destructor — no separate page free. */
        destroy_unpublished_user_mm(mm);
        kfree(mm);
        kfree(thd);
        kfree(raw_alloc);
        return stack_rc;
    }

    // 7. Set up pt_regs for iretq to ring 3
    pt_regs_t *regs = (pt_regs_t *)((uint64_t)tsk + STACK_SIZE - sizeof(pt_regs_t));
    memset(regs, 0, sizeof(pt_regs_t));
    regs->cs      = USER_CS;
    regs->ss      = USER_DS;
    regs->ds      = USER_DS;
    regs->es      = USER_DS;
    regs->rsp     = user_rsp;              // SysV initial stack (argc at lowest slot)
    regs->rip     = entry_point;
    regs->rflags  = (1 << 9);              // IF=1
    regs->rdi     = (uint64_t)s_argc;
    regs->rsi     = user_arg_ptr;
    regs->rdx     = user_env_ptr;          // envp (NULL for argv==NULL spawn)

    // 8. Thread context for switch_to / __switch_to.  The first switch
    // loads the user FS selector (null: the base lives in the MSR) and
    // the image's static-TLS thread pointer.  The creator's MSR is
    // untouched until this task is actually switched in.
    thd->rsp0    = (uint64_t)tsk + STACK_SIZE;
    thd->fs      = 0;
    thd->fs_base = elf_img.fs_base;
    thd->gs      = KERNEL_DS;
    arch_task_prepare_user_entry(tsk, regs);

    if (cpumask_alloc(&tsk->allowed_cpus) != 0) {
        if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
        if (tsk->fpu_save) kfree(tsk->fpu_save);
        destroy_unpublished_user_mm(mm);
        kfree(mm);
        kfree(thd);
        kfree(raw_alloc);
        return -ENOMEM;
    }
    if (directed_cpu >= 0) {
        cpumask_zero(&tsk->allowed_cpus);
        cpumask_set(target, &tsk->allowed_cpus);
    } else {
        cpumask_set_all(&tsk->allowed_cpus);
    }

    // ── PUBLISH (single release point, spec §5.1) ────────────
    // Every fallible preparation has succeeded; only now do we
    // make tsk visible to other CPUs.  Once listed, the task is
    // discoverable by schedule() / waitpid() / signal_pgrp() and
    // cannot be unpublished — only do_exit / reap can retire it.
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    uint64_t rq_flags = spin_lock_irqsave(&percpu_data[target].rq_lock);

    bool target_ok = (directed_cpu >= 0)
        ? spawn_ready_cpu_allowed(target)
        : spawn_boot_target_allowed(target);
    if (vfs_bootstrap_active() || !target_ok) {
        spin_unlock_irqrestore(&percpu_data[target].rq_lock, rq_flags);
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
        cpumask_free(&tsk->allowed_cpus);
        if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
        if (tsk->fpu_save) kfree(tsk->fpu_save);
        destroy_unpublished_user_mm(mm);
        kfree(mm);
        kfree(thd);
        kfree(raw_alloc);
        return -EAGAIN;
    }

    mm->release = x86_user_mm_release;
    mm->release_ctx = NULL;

    tsk->cpu = target;
    tsk->state = TASK_RUNNING;
    list_add_to_before(&init_task_union.task.list, &tsk->list);
    enqueue_task(tsk, &percpu_data[target]);

    spin_unlock_irqrestore(&percpu_data[target].rq_lock, rq_flags);
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    sched_notify_remote(tsk);

    debug_task("spawn: pid=%d '%s' entry=%p rsp=%p cr3=%p\n",
                  tsk->pid, path, entry_point, regs->rsp, thd->cr3);

    return tsk->pid;
}

int64_t spawn_user_task(const char *path, const char *const *argv)
{
    return x86_spawn_user_task_common(path, argv, 0, -1);
}

#if defined(OS01_SELFTEST) || defined(OS01_HOST_TEST)
int64_t x86_spawn_waitable_selftest(const char *path, const char *const *argv,
                                    int cpu)
{
    if (!percpu_data[0].idle || current != percpu_data[0].idle || cpu < -1)
        return -EINVAL;
    return x86_spawn_user_task_common(path, argv, PF_KERNEL_WAIT, cpu);
}
#endif

// ── x86_64 exec backend (lifecycle-2 spec §2.1, §3.1) ───────
//
// Replaces the current process image with a new ELF loaded from
// the filesystem via the common sched_exec() transaction:
//   - arch_exec_validate: checks user task/frame and non-NULL path;
//   - arch_exec_prepare:  performs all fallible preparation on a
//     private new_mm (lookup, ELF load, ABI/interp gate, heap, ASLR,
//     checked 2 MiB stack PMD, SysV initial stack), preserving the
//     old mm/CR3/FS/frame on any error;
//   - arch_exec_commit:   runs under task_list_lock + IRQs off;
//     publishes new_mm, switches CR3, installs FS, resets sighand,
//     overwrites pt_regs, and returns old_mm for deferred mm_put;
//   - arch_exec_finish:   frees the transient arch_exec_image shell.

struct arch_exec_image {
    mm_t *new_mm;
    x86_elf_image_t elf_img;
    uint64_t entry_point;
    uint64_t user_rsp;
    uint64_t user_arg_ptr;
    uint64_t user_env_ptr;
    int s_argc;
    uint64_t abi_flag;
};

int arch_exec_validate(task_t *tsk, void *arch_frame, const char *path)
{
    const pt_regs_t *regs = (const pt_regs_t *)arch_frame;
    if (!regs || (regs->cs & 3) != 3)
        return -EFAULT;
    if (!tsk || (tsk->flags & PF_KTHREAD) || !path)
        return -EINVAL;
    return 0;
}

int arch_exec_prepare(task_t *tsk, const char *path,
                      const char *const *argv, const char *const *envp,
                      struct arch_exec_image **out)
{
    if (!tsk || !path || !out)
        return -EINVAL;
    *out = NULL;

    debug_task("sys_exec: pid=%d path=%s argv=%p\n",
               tsk->pid, path, (void *)argv);
    int s_argc = 0, s_envc = 0;
    if (user_stack_args_count((const char *const *)argv,
                              (const char *const *)envp,
                              &s_argc, &s_envc) != 0)
        return -E2BIG;
    /* Enforce byte budget + stack-fit preconditions on the kernel-side
     * argv/envp that arch_exec_prepare will hand to setup_user_stack().
     * deep_copy_argv() in the syscall path already bounded each string
     * and the total, but the explicit check makes the builder's contract
     * self-contained (no transitive trust in callers). */
    if (x86_stack_check((char *const *)argv, (char *const *)envp) != 0)
        return -E2BIG;

    // 1. Look up the ELF file (support relative paths)
    vfs_node_t *node = NULL;
    int lookup_rc = vfs_lookup_at(AT_FDCWD, path, LOOKUP_FOLLOW, &node);
    if (lookup_rc < 0)
        return lookup_rc;
    if (node->type != VFS_FILE) {
        vfs_node_put(node);
        return -EACCES;
    }

    // 2. Quick ELF validation (elf_load does full validation)
    if (elf_validate(node) != 0) {
        vfs_node_put(node);
        return -ENOEXEC;
    }

    struct arch_exec_image *img =
        (struct arch_exec_image *)calloc(1, sizeof(*img));
    if (!img) {
        vfs_node_put(node);
        return -ENOMEM;
    }

    // 3. Create a fresh page table for the new process image
    uint64_t *new_pgd = (uint64_t *)vmm_alloc_map();
    if (!new_pgd) {
        kfree(img);
        vfs_node_put(node);
        return -ENOMEM;
    }
    uint64_t *kernel_pgd = (uint64_t *)Phy_To_Virt((uint64_t)init_mm.pgdir);
    memcpy(&new_pgd[256], &kernel_pgd[256], 256 * sizeof(uint64_t));

    // 4. Create new mm_struct and bind the shared x86 user release callback
    mm_t *new_mm = mm_alloc();
    if (!new_mm) {
        vmm_free_user_map(new_pgd);
        kfree(img);
        vfs_node_put(node);
        return -ENOMEM;
    }
    new_mm->pgdir = (uint64_t *)Virt_To_Phy((uint64_t)new_pgd);
    new_mm->release = x86_user_mm_release;
    new_mm->release_ctx = NULL;

    int stack_aslr_rc = x86_aslr_init_stack_base(new_mm);
    if (stack_aslr_rc != 0) {
        destroy_unpublished_user_mm(new_mm);
        kfree(new_mm);
        kfree(img);
        vfs_node_put(node);
        return stack_aslr_rc;
    }

    // 5. Load ELF segments into the new address space
    int load_rc = elf_load(node, new_mm, &img->elf_img);
    if (load_rc != 0) {
        destroy_unpublished_user_mm(new_mm);
        kfree(new_mm);
        kfree(img);
        vfs_node_put(node);
        return load_rc;
    }
    uint64_t entry_point = img->elf_img.has_interp ? img->elf_img.interp_entry
                                                   : img->elf_img.entry;
    uint32_t abi_flag = elf_detect_abi(node);
    /* T2 ABI gate: interpreted mains are native-only (see
     * x86_exec_interp_abi_ok in elf_image.h). */
    if (!x86_exec_interp_abi_ok(img->elf_img.has_interp, abi_flag)) {
        destroy_unpublished_user_mm(new_mm);
        kfree(new_mm);
        kfree(img);
        vfs_node_put(node);
        return -ENOEXEC;
    }
    vfs_node_put(node);

    // Set up the heap.
    if (mm_init_user_heap(new_mm, new_mm->end_code) != 0) {
        destroy_unpublished_user_mm(new_mm);
        kfree(new_mm);
        kfree(img);
        return -ENOMEM;
    }

    int aslr_rc = x86_aslr_init_mmap_base(new_mm);
    if (aslr_rc != 0) {
        destroy_unpublished_user_mm(new_mm);
        kfree(new_mm);
        kfree(img);
        return aslr_rc;
    }

    // 6. Install the product user stack on the unpublished root
    int install_rc = x86_user_stack_install(new_mm);
    if (install_rc != 0) {
        destroy_unpublished_user_mm(new_mm);
        kfree(new_mm);
        kfree(img);
        return install_rc;
    }

    // 6.5 Construct the SysV initial stack (argc/argv/envp/auxv)
    uint64_t user_rsp = 0, user_arg_ptr = 0, user_env_ptr = 0;
    int stack_rc = setup_user_stack(x86_user_stack_write, new_mm,
                                    new_mm->start_stack,
                                    (char *const *)argv, (char *const *)envp,
                                    &img->elf_img,
                                    &user_arg_ptr, &user_env_ptr, &user_rsp);
    if (stack_rc != 0) {
        /* Every installed stack page is released by
         * destroy_unpublished_user_mm through the root destructor. */
        destroy_unpublished_user_mm(new_mm);
        kfree(new_mm);
        kfree(img);
        return stack_rc;
    }

    img->new_mm = new_mm;
    img->entry_point = entry_point;
    img->user_rsp = user_rsp;
    img->user_arg_ptr = user_arg_ptr;
    img->user_env_ptr = user_env_ptr;
    img->s_argc = s_argc;
    img->abi_flag = abi_flag;
    *out = img;
    return 0;
}

mm_t *arch_exec_commit(task_t *tsk, void *arch_frame,
                       struct arch_exec_image *image, uint64_t *out_abi_flag)
{
    pt_regs_t *regs = (pt_regs_t *)arch_frame;
    mm_t *old_mm = tsk->mm;

    tsk->mm = image->new_mm;
    tsk->thread->cr3 = (uint64_t)image->new_mm->pgdir;
    arch_switch_mm(image->new_mm->pgdir);
    x86_install_current_user_fs(tsk->thread, image->elf_img.fs_base);
#ifdef OS01_SELFTEST
    {
        uint64_t hw_cr3 = 0;
        __asm__ __volatile__("mov %%cr3, %0" : "=r"(hw_cr3));
        exec_retire_test_record(tsk, EXEC_SWITCH,
                                (uintptr_t)(old_mm ? old_mm->pgdir : NULL),
                                (uintptr_t)hw_cr3);
    }
#endif

    for (int sig = 1; sig < NSIG; sig++)
        tsk->sighand[sig].sa_handler = SIG_DFL;

    if (out_abi_flag)
        *out_abi_flag = image->abi_flag;

    regs->cs     = USER_CS;
    regs->ss     = USER_DS;
    regs->ds     = USER_DS;
    regs->es     = USER_DS;
    regs->rsp    = image->user_rsp;
    regs->rip    = image->entry_point;
    regs->rax    = 0;
    regs->rflags = (1 << 9);
    regs->rdi    = (uint64_t)image->s_argc;
    regs->rsi    = image->user_arg_ptr;
    regs->rdx    = image->user_env_ptr;

    debug_task("exec: pid=%d entry=%p rsp=%p argc=%d cr3=%p\n",
               tsk->pid, image->entry_point, regs->rsp,
               image->s_argc, tsk->thread->cr3);

    return old_mm;
}

void arch_exec_finish(struct arch_exec_image *image)
{
    if (image)
        kfree(image);
}

#ifdef OS01_SELFTEST
/* ── selftest 专用 auxv 探针（spec 2026-09-17 §7 Layer 2）──────────
 * 走同一个 builder，但目的地换成线性测试 sink：回调按 (dst - base) 落到
 * 静态缓冲，探针因此不再依赖"整幅栈映像"的前提，builder 的写入契约由
 * 真实回调边界验证。仅 selftest 变体存在。 */
static uint8_t task_selftest_stack_img[X86_USER_STACK_SIZE] __attribute__((aligned(16)));

static int task_selftest_stack_sink(void *ctx, uint64_t dst,
                                    const void *src, size_t len)
{
    const uint64_t base = *(const uint64_t *)ctx;
    if (dst < base || dst - base > sizeof(task_selftest_stack_img) ||
        len > sizeof(task_selftest_stack_img) - (dst - base))
        return -EFAULT;
    memcpy(task_selftest_stack_img + (dst - base), src, len);
    return 0;
}

int task_selftest_auxv_probe(char *const argv[], char *const envp[],
                             uint64_t *out_rsp, uint64_t *out_auxv_kptr,
                             uint64_t *out_at_random_kptr,
                             uint64_t *out_at_platform_kptr)
{
    int argc = 0, envc = 0;
    if (user_stack_args_count((const char *const *)argv,
                              (const char *const *)envp, &argc, &envc) != 0)
        return -1;
    if (x86_stack_check(argv, envp) != 0)
        return -1;

    uint64_t argp, envpp, rsp;
    x86_elf_image_t exec_img = {0};
    uint64_t base = X86_USER_STACK_BASE;
    memset(task_selftest_stack_img, 0, sizeof(task_selftest_stack_img));
    if (setup_user_stack(task_selftest_stack_sink, &base, base,
                         argv, envp,
                         &exec_img, &argp, &envpp, &rsp) != 0) {
        return -1;   /* selftest 中 AT_RANDOM 失败 → probe 失败 */
    }

    /* auxv 紧跟 envp[] 终结 NULL 之后（csu.c walk 契约） */
    const uint64_t *auxv_k = (const uint64_t *)(task_selftest_stack_img
        + (envpp + (uint64_t)(envc + 1) * 8 - X86_USER_STACK_BASE));

    uint64_t rnd_k = 0, plat_k = 0;
    for (int i = 0; i < 64; i++) {
        if (auxv_k[2 * i] == AT_NULL) break;
        if (auxv_k[2 * i] == AT_RANDOM && !rnd_k)
            rnd_k = (uint64_t)(task_selftest_stack_img
                + (auxv_k[2 * i + 1] - X86_USER_STACK_BASE));
        if (auxv_k[2 * i] == AT_PLATFORM && !plat_k)
            plat_k = (uint64_t)(task_selftest_stack_img
                + (auxv_k[2 * i + 1] - X86_USER_STACK_BASE));
    }
    if (out_rsp)                *out_rsp = rsp;
    if (out_auxv_kptr)          *out_auxv_kptr = (uint64_t)auxv_k;
    if (out_at_random_kptr)     *out_at_random_kptr = rnd_k;
    if (out_at_platform_kptr)   *out_at_platform_kptr = plat_k;
    return 0;
}
#endif /* OS01_SELFTEST */
