#ifndef OS01_AARCH64_USER_TASK_H
#define OS01_AARCH64_USER_TASK_H

/* AArch64 M4 real user tasks.
 *
 * A user task is a PF_PROCESS scheduler task with its own private mm
 * (the image's user root), its own kernel stack and its own exception
 * frame.  It enters EL0 through the shared restore path and comes back
 * through the same path, so the kernel and the user share one stack
 * discipline: the live EL0 frame lives at the top of the task's kernel
 * stack and every kernel-side frame lives below it.
 *
 * Scope of this increment: single-core BSP, ASID 0, static in-memory
 * ELF images, cooperative scheduling, no TLS, no FP/SIMD.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include <arch/regs.h>
#include <arch/aarch64/sync_fault.h>

struct task_struct;
struct mm_struct;
struct aarch64_user_image;
struct intr_event;

/* Per-task VM authorization and detached-edit snapshot. */
struct aarch64_vm_tx_state {
    bool                      native_auth;
    bool                      fault_auth;
    const struct task_struct *auth_task;
    const pt_regs_t          *auth_frame;
    struct mm_struct         *auth_mm;

    bool                      edit_active;
    uint64_t                  edit_irq;
    uint64_t                  edit_tpidr_el0;
    uint64_t                  edit_tpidrro_el0;
    uint64_t                  edit_root_pa;
};

/* One entry of the kernel-provided, immutable image catalog.  The bytes
 * and the length stay valid for the whole life of the task; the
 * catalog is referenced, never copied. */
struct aarch64_user_elf_source {
    const void *bytes;
    size_t size;
    const char *path;
};

/* The per-task owner record.  It holds the image, the catalog
 * reference and the private state of one real EL0 user task; the task's
 * thread context keeps a pointer to it. */
struct aarch64_user_task {
    struct aarch64_user_image *image;
    const struct aarch64_user_elf_source *catalog;
    size_t catalog_count;
    size_t catalog_index;
    uint64_t tpidr_el0;
    uint64_t tpidrro_el0;
    struct aarch64_vm_tx_state vm;
};

/* Creation context shared by the publish callbacks (sched_alloc_and_
 * publish_task): the VFS spawn path (arch/aarch64/sched/exec.c) and
 * the fork path (cpu/user_task.c) both fill one.  `files` carries a
 * pre-duplicated fd table whose ownership is tracked through
 * `files_state` — the creator owns the int, the callbacks write it:
 * 0 = caller owns, 1 = the prepared task adopted it, 2 =
 * user_task_discard released it — so a failed publication releases
 * exactly the references nobody took over. */
struct files_struct;
struct user_task_prepare_ctx {
    struct aarch64_user_task *owner;
    struct task_struct *parent;      /* NULL: resident BSP idle (spawn) */
    const pt_regs_t *frame;         /* NULL: fresh image frame (spawn) */
    struct files_struct *files;      /* pre-duplicated fd table or NULL */
    int *files_state;
};

/* Spawn a real EL0 user task from the in-memory catalog.
 *
 * `index` selects the catalog entry; the whole range is checked before
 * anything is constructed.  Returns the new PID, or a negative errno
 * (-EINVAL for a bad argument, -ENOEXEC for a rejected image,
 * -ENOMEM for a resource shortage, or the runtime-gate errno). */
int aarch64_user_task_spawn(const struct aarch64_user_elf_source *catalog,
                            size_t count, size_t index, const char *name);

/* Spawn a real EL0 user task on an explicit CPU (without advancing the
 * round-robin placement cursor). */
int aarch64_user_task_spawn_on_cpu(const struct aarch64_user_elf_source *catalog,
                                   size_t count, size_t index, const char *name,
                                   uint32_t cpu);

/* Runtime initialisation: BSP allocates and publishes the shared empty
 * TTBR0 root, then calls aarch64_user_runtime_init_cpu() for CPU 0.
 * APs call aarch64_user_runtime_init_cpu() before publishing scheduler_ok. */
void aarch64_user_runtime_init(void);
void aarch64_user_runtime_init_cpu(void);

/* Save prev's EL0 TLS, install next's address space (or kernel root
 * for kernel/idle/paused-edit tasks), and restore next's EL0 TLS.
 * Called from the switch path with local interrupts masked, before the
 * next task's switch tail. */
void aarch64_user_switch_mm(struct task_struct *prev,
                            const struct task_struct *next);

/* True iff `tsk` is a real EL0 user task owned by this runtime. */
bool aarch64_user_task_is_user(const struct task_struct *tsk);

/* Admission check for a lower-EL IRQ frame that claims to come from a
 * real user task: the CPU must be the BSP, the scheduler must be ready,
 * the saved mode must be EL0t, the current task must be a real user
 * task, and the root actually installed in TTBR0_EL1 must be that
 * task's root. */
bool aarch64_user_frame_is_valid(const pt_regs_t *regs);

/* Post-entry variant of aarch64_user_frame_is_valid(): accepts TTBR0_EL1
 * holding either the task's live mm root or g_kernel_root_pa (when detached
 * by a sibling's SGI 5 mm-quiesce IPI or a deferred switch_mm). */
bool aarch64_user_frame_is_valid_allow_detached(const pt_regs_t *regs);

/* The PURE admission rule of a formal EL0 frame.
 *
 * The function reads no runtime state: the caller supplies the facts,
 * so a host case can drive it with crafted values — and can replace it —
 * without linking the scheduler.  A frame is admitted only when
 *
 *   - the saved mode is EL0t,
 *   - the frame is EXACTLY the one the running user task owns, and
 *   - the mm root, the image root and the root installed in TTBR0_EL1
 *     are the same non-zero PA.
 */
static inline bool aarch64_user_frame_matches(const pt_regs_t *regs,
                                               uint64_t expected_frame,
                                               uint64_t mm_root_pa,
                                               uint64_t image_root_pa,
                                               uint64_t installed_root_pa)
{
    if (!regs || !expected_frame)
        return false;
    /* The saved mode must be EL0t. */
    if ((regs->spsr_el1 & AARCH64_SPSR_MODE_MASK) != AARCH64_SPSR_MODE_EL0T)
        return false;
    /* The frame must be exactly the one the task owns. */
    if ((uint64_t)(uintptr_t)regs != expected_frame)
        return false;
    /* All three roots must be the same non-zero PA. */
    if (!mm_root_pa || !image_root_pa || !installed_root_pa)
        return false;
    return mm_root_pa == image_root_pa && image_root_pa == installed_root_pa;
}

/* The address the running formal user task's lower-EL exception frame
 * must have: the lower-EL entry pushes exactly one pt_regs frame below
 * SP_EL1, and SP_EL1 is stack_top while the task runs in EL0.  0 when
 * there is no such task. */
uint64_t aarch64_user_sync_frame(void);

/* The mm of the running formal user task, or NULL when the current task
 * is not one. */
struct mm_struct *aarch64_user_current_mm(void);

/* The address of the live EL0 exception frame of a user task: the top
 * of its kernel stack minus one pt_regs frame. */
uint64_t aarch64_user_task_frame(const struct task_struct *tsk);

/* Clear the two EL0 thread-pointer registers.  The first increment has
 * no TLS, so every user entry starts from a clean slate. */
void aarch64_user_clear_tls(void);

/* The M4 internal SVC selector.  The immediate travels in
 * ESR_EL1.ISS[15:0] for an SVC taken from AArch64 EL0. */
#define AARCH64_USER_SVC_YIELD 0x4d40
#define AARCH64_USER_SVC_EXEC  0x4d41
#define AARCH64_USER_SVC_EXIT  0x4d42
/* AARCH64_EL0_TEST only: query the fork/COW acceptance stage.  The
 * handler answers only registered fixture PIDs; every other task keeps
 * the ordinary "unknown immediate" answer. */
#define AARCH64_USER_SVC_STAGE 0x4d43

/* ESR_EL1.EC of an SVC taken from AArch64 EL0. */
#define A64_EC_SVC_LOWER 0x15

/* ── Low-EL synchronous routing ─────────────────────────────────
 * The lower-EL sync vector routes every frame through
 * aarch64_el0_sync_route().
 *
 *   true  — the frame may be restored: the caller resumes EL0 with
 *           the saved frame.
 *   false — the legacy M4 probe ended its run: the caller unwinds the
 *           probe's stack frame instead of resuming EL0.
 *
 * A frame that matches neither the probe nor a real user task is an
 * unrecognised entry and stops the kernel — it must never borrow the
 * probe's continuation. */
bool aarch64_el0_sync_route(pt_regs_t *regs, uint64_t esr, uint64_t far);

/* The user-task SVC/fault handler.  `event` is the normalized event of
 * the fault; its lifetime is the dispatch call, so the handler must not
 * keep the pointer.  A normal return hands the frame back to the shared
 * restore path; the exit branch never returns. */
void aarch64_user_task_sync(pt_regs_t *regs, const struct intr_event *event);

/* Publish-callback pair shared by the VFS spawn (sched/exec.c) and
 * the fork path.  Defined in cpu/user_task.c; kernel-internal, not
 * part of the task-facing contract. */
struct user_task_prepare_ctx;
int user_task_prepare(struct task_struct *tsk, void *arg);
void user_task_discard(struct task_struct *tsk, void *arg);

/* Publish, install and track a user mm (PA + ASID).  The previous user
 * root is released only after the new one is installed. */
void aarch64_user_install_mm(const struct mm_struct *mm);

/* Atomically check !mm->maps_edit_active under mm->lock and install mm.
 * If an edit is active, ensures the local CPU is on g_kernel_root_pa and
 * returns false. */
bool aarch64_user_install_mm_if_allowed(struct mm_struct *mm);

/* Install the kernel root again and release the live user root. */
void aarch64_user_restore_kernel_root(void);

/* EL0 return barrier: ensures the current user task's mm is installed in
 * TTBR0_EL1 with DAIF.I masked before ERET. */
void aarch64_user_el0_return_sync(void);

/* Ensure `mm` is installed in TTBR0_EL1 before EL1 uaccess, waiting if a
 * sibling currently holds mm->maps_edit_active.  Restores caller IRQ state. */
void aarch64_user_ensure_mm_installed(struct mm_struct *mm);

/* Physical address of the shared empty kernel TTBR0 root. */
uint64_t aarch64_user_kernel_root_pa(void);


/* Arch-internal lifecycle hooks split into arch/aarch64/sched/{exec,exit}.c. */
void aarch64_user_task_exec(pt_regs_t *regs);
__attribute__((noreturn)) void aarch64_user_task_exit(uint64_t status);

#if AARCH64_EL0_TEST
void aarch64_user_task_test_note_exec(int rc, size_t index);
void aarch64_user_task_test_note_exit(int pid, uint64_t status);
#endif

#endif /* OS01_AARCH64_USER_TASK_H */
