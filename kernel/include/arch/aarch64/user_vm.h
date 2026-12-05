#ifndef OS01_AARCH64_USER_VM_H
#define OS01_AARCH64_USER_VM_H

/* AArch64 M4 user-VM transaction layer.
 *
 * The anonymous-VM policy lives in
 * kernel/arch/aarch64/memory/user_vm_policy.c and assumes an mm whose
 * root is already detached.  This layer owns
 * the three things that make that true:
 *
 *   1. authorization — a native SVC that will RETURN, or one short
 *      EL0 demand-fault, may enter an edit transaction;
 *   2. detachment — save IRQ + both EL0 TLS registers, mask IRQ,
 *      switch to the kernel root (revoking the user root), mark the
 *      transaction non-nestable, then run the policy with IRQs on;
 *   3. restoration — mask IRQ, install the original user root,
 *      restore TLS, clear the detached state and restore the entry
 *      IRQ state on every return path.
 *
 * Hardware reads/writes live in cpu/user_task.c (frame admission,
 * TTBR0, published-root, root switch and TLS).  The state machine and
 * the wrapper itself are production code; the host suite replaces
 * only those boundary functions.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <arch/regs.h>
#include <arch/aarch64/sync_fault.h>

struct mm_struct;
typedef struct mm_struct mm_t;
struct intr_event;
struct task_struct;

/* Translation fault, level 0..3 (FSC 0x04..0x07).  The generic
 * AARCH64_FSC_ACCESS_* window also spans access-flag and permission
 * faults, which are NOT demand-fillable. */
#define AARCH64_FSC_TRANSLATION_FIRST 0x04ULL
#define AARCH64_FSC_TRANSLATION_LAST  0x07ULL

/* ── Pure EL0 fault classification ──────────────────────────────
 *
 * Two eligible shapes, both an EL0 Data Abort with a valid FAR and
 * neither S1PTW nor CM set:
 *
 *   - translation fault (FSC 0x04..0x07): a demand-fillable page;
 *     WnR selects write over read;  *cow_out = false.
 *   - write permission fault (FSC exactly 0x0f — level 3): a COW
 *     candidate; WnR MUST be set;  *cow_out = true.
 *
 * Everything else keeps the original termination path: access-flag
 * faults (0x08..0x0b), higher-level permission faults (0x0c..0x0e)
 * and read permission faults are never demand-filled and never COW.
 *
 * Inputs only: no runtime state, no system register. */
static inline bool aarch64_user_vm_fault_classify_ex(uint64_t esr,
                                                     bool far_valid,
                                                     bool *write_out,
                                                     bool *cow_out,
                                                     bool *exec_out)
{
    if (write_out)
        *write_out = false;
    if (cow_out)
        *cow_out = false;
    if (exec_out)
        *exec_out = false;
    if (!far_valid)
        return false;
    if (esr & (AARCH64_ESR_ISS_S1PTW | AARCH64_ESR_FNV_BIT))
        return false;

    uint64_t ec = (esr & AARCH64_ESR_EC_MASK) >> AARCH64_ESR_EC_SHIFT;
    uint64_t fsc = esr & AARCH64_ESR_ISS_FSC_MASK;

    if (ec == AARCH64_EC_INSN_ABORT_LOWER) {
        if (fsc >= AARCH64_FSC_TRANSLATION_FIRST &&
            fsc <= AARCH64_FSC_TRANSLATION_LAST) {
            if (exec_out)
                *exec_out = true;
            return true;
        }
        return false;
    }

    if (esr & AARCH64_ESR_ISS_CM)
        return false;
    if (ec != AARCH64_EC_DATA_ABORT_LOWER)
        return false;

    bool write = (esr & AARCH64_ESR_ISS_WNR) != 0;

    if (fsc >= AARCH64_FSC_TRANSLATION_FIRST &&
        fsc <= AARCH64_FSC_TRANSLATION_LAST) {
        if (write_out)
            *write_out = write;
        return true;
    }

    /* Level-3 permission fault on a write: the only COW shape. */
    if (fsc == 0x0fULL && write) {
        if (write_out)
            *write_out = true;
        if (cow_out)
            *cow_out = true;
        return true;
    }

    return false;
}

static inline bool aarch64_user_vm_fault_classify(uint64_t esr,
                                                  bool far_valid,
                                                  bool *write_out,
                                                  bool *cow_out)
{
    return aarch64_user_vm_fault_classify_ex(esr, far_valid,
                                             write_out, cow_out, NULL);
}

/* ── Native SVC authorization ───────────────────────────────────
 *
 * enter() registers a transaction authorization only when the frame
 * is the running formal user frame, the current mm is the task's mm
 * and the hardware TTBR0 holds that mm's root (published).  It
 * deliberately skips SYS_exit (non-returning) and any number without
 * a handler.  leave() clears the authorization after the dispatch. */
void aarch64_vm_native_enter(pt_regs_t *regs, uint64_t nr);
void aarch64_vm_native_leave(void);

/* ── BSP IRQ depth ──────────────────────────────────────────────
 * The EL1 IRQ adapter brackets its GIC path with these.  A transaction
 * requires depth zero, so an IRQ handler can never borrow the SVC
 * authorization even on the same task stack. */
void aarch64_vm_irq_enter(void);
void aarch64_vm_irq_leave(void);

/* P3 (remove-nr-cpus §3.3.1): allocate the per-CPU IRQ-depth table for
 * the approved CPU count.  Called once from the aarch64 boot per-CPU
 * phase before any AP starts; before it runs (and for out-of-range
 * IDs) the depth is treated as zero.  Idempotent for the same count;
 * returns 0, -EINVAL or -ENOMEM. */
int  aarch64_user_vm_percpu_init(uint32_t ncpus);

/* ── Edit transaction ───────────────────────────────────────────
 * begin() verifies authorization, the current task's mm, the actual
 * TTBR0, the published root, depth zero and the non-nested state; it
 * then detaches the root and enables IRQs.  end() restores
 * everything.  Exposed (rather than static) so the host suite can
 * drive the state machine directly. */
int  aarch64_vm_edit_begin(mm_t *mm);
void aarch64_vm_edit_end(void);
bool aarch64_vm_task_editing(const struct task_struct *task);

/* ── Policy entry points under the transaction ─────────────────── */

/* SVC adapter used only by the AArch64 subset sys_mm.c branch. */
int64_t arch_syscall_user_vm(uint64_t nr, const uint64_t args[6]);

/* Demand-fill one classified fault.  Returns 0 when the caller must
 * retry the same PC, -EFAULT when the fault is not eligible, and
 * -ENOMEM on policy exhaustion. */
int aarch64_user_vm_fault(pt_regs_t *regs, const struct intr_event *event);

/* Pre-instantiate an authorized copy range, then reinstall the root. */
int aarch64_user_vm_prepare_copy(mm_t *mm, uint64_t addr, size_t len,
                                 bool write);

/* ── Hardware boundary (cpu/user_task.c; host runtime in tests) ── */
const struct task_struct *aarch64_user_current_task(void);
struct aarch64_user_task *aarch64_user_task_owner(const struct task_struct *tsk);
uint32_t aarch64_user_vm_cpu_id(void);
uint64_t aarch64_user_vm_read_ttbr0(void);
bool     aarch64_user_vm_root_published(uint64_t root_pa);
void     aarch64_user_vm_save_tls(uint64_t *tpidr_el0,
                                  uint64_t *tpidrro_el0);
void     aarch64_user_vm_restore_tls(uint64_t tpidr_el0,
                                     uint64_t tpidrro_el0);

#endif /* OS01_AARCH64_USER_VM_H */
