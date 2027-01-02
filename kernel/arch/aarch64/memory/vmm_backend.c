/* kernel/arch/aarch64/memory/vmm_backend.c
 *
 * aarch64 arch_vmm_* backend (M3.3 Task 16) — implements the
 * arch-neutral semantic API declared in <memory/vmm.h> on top of the
 * aarch64_pt_* primitives in page_table.c.  See design §4.3 / §4.4
 * for the full contract.
 *
 * Two distinct responsibilities live here:
 *   1. arch_vmm_init: locate the installed M1 root via TTBR1, publish
 *      it in the vmm_gate registry, and pin it as kernel_map.  The
 *      M1 boot path already published the root (boot_direct_map.c),
 *      so this is the idempotent idempotent re-publish.
 *   2. arch_vmm_{map,update,unmap,query}_{4k,2m} + split: thin VM_*
 *      → aarch64_pt_* translation with VM_NOCACHE-requires-VM_NO_EXEC
 *      rejection (4 rejected combos per spec §4.2 / §4.4.4) and
 *      VM_PROTNONE / VM_COW → AARCH64_PT_SOFTWARE_* stash.
 *
 * All entry points call vmm_gate_check() first (covered by the
 * underlying aarch64_pt_* primitives, which also gate-check on their
 * own — the duplicate is cheap and documents the contract).  The M4
 * exception is the four 4 KiB entries: they route through the shared
 * prepare_4k_root() preflight, which keeps the literal gate first for
 * kernel_map and moves it after the user-mm ownership/runtime/busy
 * checks for registered user roots (audited by
 * test_smp_starting_gate.c's prepare_4k_root rules).
 *
 * kernel_map is the single address-space root for aarch64 (M1 root).
 * The x86 backend owns its own kernel_map in kernel/arch/x86_64/memory/vmm.c; the
 * aarch64 build never compiles that file (kernel/Makefile whitelist),
 * so no symbol clash.
 *
 * Block ops (map_2m / unmap_2m / split_2m_to_4k) are stubs in this
 * commit (M3.3 keep-step; full block + split live in Task 18 with the
 * published-root registry).  They validate input and return -EPERM /
 * -EINVAL as appropriate so callers get an honest failure mode rather
 * than a silent miscompile.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* No <arch/irq.h> — the DEBUG invariant below reads DAIF directly
 * via a local `mrs` asm; arch_local_irq_save/restore are not used. */
#include <arch/mmu.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/vmm_backend.h>
#include <arch/aarch64/vmm_gate.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/boot_direct_map.h>
#include <memory/pmm.h>
#include <memory/vmm.h>
#include <arch/aarch64/mmu.h>   /* AARCH64_USER_MIN/LIMIT */

/* kernel_map — sole definer for the aarch64 build.  The x86 backend
 * owns its own definition in kernel/arch/x86_64/memory/vmm.c.  arch_vmm_init()
 * pins it on first call; before that it is NULL and any
 * arch_vmm_* entry returns -EINVAL (a check_kernel_map helper). */
ptbl_t kernel_map = NULL;

/* ── Small helpers ──────────────────────────────────────────────── */

/* VM_* → AARCH64_PT_KERNEL/USER_* + EXEC translation.  Returns the
 * public perm word suitable for aarch64_pt_* primitives, or 0 when
 * the input is illegal (caller turns that into -EINVAL).
 *
 * The brief's 12-legal-combinations map cleanly:
 *   VM_KERNEL_RO    → AARCH64_PT_KERNEL_RO
 *   VM_KERNEL_RW    → AARCH64_PT_KERNEL_RW
 *   VM_USER_RO      → AARCH64_PT_USER_RO
 *   VM_USER_RW      → AARCH64_PT_USER_RW
 *   VM_DEVICE       → AARCH64_PT_DEVICE (= KERNEL_RW + DEVICE flag)
 *
 * VM_NO_EXEC is implicit in DEVICE; for the 4 non-DEVICE combos the
 * EXEC flag is set (i.e. neither XN bit asserted) when VM_NO_EXEC is
 * absent.  VM_NOCACHE forces PXN | UXN on aarch64 — the encode_perm
 * path for AARCH64_PT_DEVICE already does this.  VM_HUGE signals a
 * block path; the 4 KiB backend returns 0 here and the caller routes
 * to arch_vmm_map_2m. */
static uint32_t vm_to_perm(uint32_t vm)
{
    /* Reject VM_NOCACHE without VM_NO_EXEC — 4 illegal combos
     * (RO/RW × USER/KERNEL), spec §4.2.  aarch64 forces PXN|UXN on
     * NOCACHE mappings so VM_NO_EXEC is implicit; rejecting the
     * mixed-flag case keeps the contract symmetric with the rest of
     * the backend family. */
    if ((vm & VM_NOCACHE) && !(vm & VM_NO_EXEC)) return 0;

    bool user   = (vm & VM_USER) != 0;
    bool write  = (vm & VM_WRITE) != 0;
    bool device = (vm & VM_NOCACHE) != 0;

    /* VM_PRESENT must be set for a valid mapping.  An absent
     * PROTNONE stash carries VM_PRESENT=0; the 4 KiB backend passes
     * software_bits to encode PROT_NONE.  We return the perm here
     * for the descriptor bits — the present bit is encoded in the
     * software_bits path, not the perm word. */
    if (!(vm & VM_PRESENT) && !(vm & VM_PROTNONE)) return 0;

    uint32_t perm;
    if (device) {
        perm = AARCH64_PT_DEVICE;  /* forces PXN | UXN in encode_perm */
        if (write) perm |= user ? AARCH64_PT_USER_RW : AARCH64_PT_KERNEL_RW;
        else       perm |= user ? AARCH64_PT_USER_RO : AARCH64_PT_KERNEL_RO;
    } else {
        perm = user
            ? (write ? AARCH64_PT_USER_RW : AARCH64_PT_USER_RO)
            : (write ? AARCH64_PT_KERNEL_RW : AARCH64_PT_KERNEL_RO);
        if (!(vm & VM_NO_EXEC)) perm |= AARCH64_PT_EXEC;
    }
    return perm;
}

static uint64_t vm_to_sw(uint32_t vm)
{
    if ((vm & VM_PROTNONE) && (vm & VM_PRESENT)) return 0;
    uint64_t sw = 0;
    if (vm & VM_PROTNONE)   sw |= AARCH64_PT_SOFTWARE_PROTNONE;
    if (vm & VM_COW)        sw |= AARCH64_PT_SOFTWARE_COW;
    if (vm & VM_SHARED_REF) sw |= AARCH64_PT_SOFTWARE_SHARED;
    if (vm & VM_BACKING)    sw |= AARCH64_PT_SOFTWARE_BACKING;
    return sw;
}

static int check_vm_flags(uint32_t vm)
{
    const uint32_t known =
        VM_PRESENT | VM_WRITE | VM_USER | VM_NO_EXEC |
        VM_HUGE    | VM_NOCACHE | VM_PROTNONE | VM_COW |
        VM_SHARED_REF | VM_BACKING;
    if ((vm & ~known) != 0) return -EINVAL;

    if ((vm & VM_PROTNONE) != 0) {
        if (vm == VM_PROTNONE ||
            vm == (VM_PROTNONE | VM_SHARED_REF) ||
            vm == (VM_PROTNONE | VM_BACKING))
            return 0;
        return -EINVAL;
    }

    if ((vm & VM_NOCACHE) && !(vm & VM_NO_EXEC))  return -EINVAL;
    if ((vm & VM_NOCACHE) && (vm & (VM_COW | VM_SHARED_REF | VM_BACKING)))
        return -EINVAL;

    if ((vm & VM_COW) != 0) {
        if ((vm & VM_BACKING) != 0) return -EINVAL;
        if ((vm & VM_SHARED_REF) == 0) return -EINVAL;
        if ((vm & VM_PRESENT) == 0 || (vm & VM_USER) == 0 ||
            (vm & VM_NO_EXEC) == 0 || (vm & VM_WRITE) != 0)
            return -EINVAL;
    }

    if ((vm & VM_SHARED_REF) != 0) {
        if ((vm & VM_BACKING) != 0) return -EINVAL;
        if ((vm & VM_PRESENT) == 0 || (vm & VM_USER) == 0 ||
            (vm & VM_WRITE) != 0)
            return -EINVAL;
    }

    if ((vm & VM_BACKING) != 0) {
        if ((vm & VM_PRESENT) == 0 || (vm & VM_USER) == 0)
            return -EINVAL;
        if ((vm & VM_WRITE) != 0 && (vm & VM_NO_EXEC) == 0)
            return -EINVAL;
    }

    return 0;
}

static uint32_t perm_to_vm(uint32_t perm, uint64_t sw)
{
    /* PROTNONE stash has VALID=0 and no hardware permission bits; return
     * early so we never synthesize VM_NO_EXEC from perm == 0. */
    if ((sw & AARCH64_PT_SOFTWARE_PROTNONE) != 0) {
        uint32_t vm = VM_PROTNONE;
        if (sw & AARCH64_PT_SOFTWARE_SHARED)  vm |= VM_SHARED_REF;
        if (sw & AARCH64_PT_SOFTWARE_BACKING) vm |= VM_BACKING;
        return vm;
    }

    uint32_t vm = VM_PRESENT;
    if (perm & AARCH64_PT_USER_RO)   vm |= VM_USER;
    if (perm & AARCH64_PT_USER_RW)   vm |= VM_USER;
    if ((perm & AARCH64_PT_KERNEL_RW) || (perm & AARCH64_PT_USER_RW))
        vm |= VM_WRITE;
    if ((perm & AARCH64_PT_EXEC) == 0) vm |= VM_NO_EXEC;
    if (perm & AARCH64_PT_DEVICE) {
        vm |= VM_NOCACHE;
        vm |= VM_NO_EXEC;   /* DEVICE forces NX */
    }
    if (sw & AARCH64_PT_SOFTWARE_COW)     vm |= VM_COW;
    if (sw & AARCH64_PT_SOFTWARE_SHARED)  vm |= VM_SHARED_REF;
    if (sw & AARCH64_PT_SOFTWARE_BACKING) vm |= VM_BACKING;
    return vm;
}

/* Refuse any backend call before arch_vmm_init has pinned kernel_map.
 * Returns 0 when ready, -EINVAL otherwise. */
static int check_kernel_map(void)
{
    if (kernel_map == NULL) return -EINVAL;
    return 0;
}

/* ── DEBUG-build invariants (spec §5.4 I1 / I2) ──────────────────────
 *
 * I1: the three page-table / shootdown locks (pt_locks, pt_upper_lock,
 *     tlb_sd_lock) are never taken from interrupt context — only the
 *     BSP/AP vmm-change API entries acquire them, and the TLB IPI
 *     handler takes none.  Enforced by never calling them from
 *     trap.c.
 *
 * I2: every vmm-change API entry runs with local IRQs ENABLED, so
 *     a waiter spinning on the (plain) spin_lock can still answer
 *     a TLB IPI.  We assert this in DEBUG builds via
 *     `DEBUG_ASSERT(irqs_enabled())` at each map/unmap/update/split
 *     entry point.  M1 selftest smoke paths are intentionally exempt
 *     (they run before SMP bring-up and don't need the assertion). */

#ifdef __aarch64__
#include <arch/irq.h>
/* `irqs_disabled` is the converse of the entry-time invariant.  Reads
 * DAIF and returns true when DAIF.I (bit 7 in `mrs daif`) is set.
 * Wrapped in __aarch64__ because the host-test harness (x86 clang)
 * doesn't have DAIF. */
#ifndef NDEBUG
static inline int vmm_irqs_disabled(void)
{
    return arch_irqs_disabled() ? 1 : 0;
}
#endif

static inline void vmm_debug_assert_irqs_enabled(const char *where)
{
#ifndef NDEBUG
    if (ipi_ready_count_get() > 0 && vmm_irqs_disabled()) {
        /* DEBUG build: spin forever with a kputs note.  Production
         * release builds (NDEBUG) skip this entirely. */
        __asm__ __volatile__("" ::: "memory");
        for (;;) { __asm__ __volatile__("wfi"); }
    }
#endif
    (void)where;
}
#else
/* Host build: no DAIF — assertion is a no-op. */
static inline void vmm_debug_assert_irqs_enabled(const char *where)
{
    (void)where;
}
#endif

/* ── Backend errno contract ──────────────────────────────────────── */

/* Normalize the page-table layer's internal AARCH64_PT_* sentinels to
 * Linux errno (spec §4.2/§4.3).  The AARCH64_PT_ enum uses sequential
 * negative numbers that collide with DIFFERENT Linux errno values
 * (AARCH64_PT_EINVAL=-1 is Linux -EPERM; AARCH64_PT_ENOMEM=-4 is
 * -EINTR) — without this, a caller comparing arch_vmm_* results
 * against -EINVAL/-EPERM/-ENOMEM misclassifies every failure.
 *
 * Every arch_vmm_* error exit MUST go through this helper so the
 * backend boundary only ever emits Linux errno (hosttests pin this in
 * test_aarch64_backend_4k.c's errno-contract block).
 *
 * AARCH64_PT_EPROT_NONE (-1111) is NOT an errno: it is the query/
 * unmap tri-state sentinel ("PROTNONE-stashed, phys_out valid") and
 * is part of the documented API — passed through untouched.  Unknown
 * codes also pass through unchanged so a future enum addition fails
 * loud (as itself) rather than masquerading as a valid errno. */
static int pt_err_to_linux(int rc)
{
    switch (rc) {
    case AARCH64_PT_OK:         return 0;
    case AARCH64_PT_EPROT_NONE: return AARCH64_PT_EPROT_NONE;
    case AARCH64_PT_EINVAL:     return -EINVAL;
    case AARCH64_PT_EEXIST:     return -EEXIST;
    case AARCH64_PT_ENOENT:     return -ENOENT;
    case AARCH64_PT_ENOMEM:     return -ENOMEM;
    /* Block-vs-table conflict on the walk path: the requested range
     * is already mapped at an incompatible granularity — -EEXIST. */
    case AARCH64_PT_ECONFLICT:  return -EEXIST;
    case AARCH64_PT_EPERM:      return -EPERM;
    case AARCH64_PT_EAGAIN:     return -EAGAIN;
    default:                    return rc;
    }
}

/* ── arch_vmm_init ───────────────────────────────────────────────── */

/* aarch64 backend init: locate the M1-installed TTBR1 root, validate
 * it, pin kernel_map, re-publish the root (idempotent — boot_direct_map.c
 * already published at install time).  Also re-initialises the page-
 * table spinlocks (Task 17 §5.4 double insurance in case some future
 * change accidentally drops the static initializers).  Returns 0 on
 * success, -EINVAL on a malformed TTBR1 read. */
int arch_vmm_init(void)
{
    vmm_gate_check();
    uint64_t raw = aarch64_read_ttbr1();
    uint64_t pa  = raw & AARCH64_TTBR_BASE_MASK;
    if (pa == 0)                       return -EINVAL;
    if ((pa & (PAGE_4K_SIZE - 1)) != 0) return -EINVAL;
    if (pa >= (UINT64_C(1) << 40))     return -EINVAL;
    /* Task 17 §5.4: double insurance on the static-initialised
     * pt_locks / pt_upper_lock.  spin_init() writes 1UL to lock->lock,
     * which is idempotent. */
    (void)aarch64_pt_init_locks();
    /* Re-publish idempotently: boot_direct_map.c publishes the same PA
     * at TTBR1 install time.  The second call hits the "already in
     * registry" fast path and returns true.  If the registry is full
     * aarch64_pt_root_publish calls vmm_gate_violation (default spin)
     * — we don't need to gate against that here. */
    (void)aarch64_pt_root_publish(pa);
    kernel_map = (ptbl_t)(uintptr_t)(pa + ARCH_PAGE_OFFSET);
    return 0;
}

/* ── 4 KiB map / query / unmap / update ───────────────────────────── */

/* ── M4 user-root branch (registered mm-owned roots) ─────────────── */

/* The three legal EL0 permission masks (M4 spec 页表操作契约).  Bare
 * VM_USER_RW would request RWX and is rejected by the exact-mask
 * match; encode_perm keeps PXN set on every user leaf, so EL1 can
 * never execute a user mapping. */
static bool user_perm_legal(uint32_t vm)
{
    if ((vm & VM_PROTNONE) != 0)
        return false;
    uint32_t base = vm & ~(uint32_t)(VM_SHARED_REF | VM_COW | VM_BACKING);
    if (base != (VM_USER_RW | VM_NO_EXEC) &&
        base != (VM_USER_RO | VM_NO_EXEC) &&
        base != VM_USER_RO)
        return false;
    return check_vm_flags(vm) == 0;
}

static bool user_update_perm_legal(uint32_t vm)
{
    if ((vm & VM_PROTNONE) != 0)
        return vm == VM_PROTNONE ||
               vm == (VM_PROTNONE | VM_SHARED_REF) ||
               vm == (VM_PROTNONE | VM_BACKING);
    return user_perm_legal(vm);
}

/* All four entries validate the user VA window and 4 KiB alignment. */
static int user_check_va(uint64_t virt)
{
    if (virt < AARCH64_USER_MIN || virt >= AARCH64_USER_LIMIT ||
        (virt & (PAGE_4K_SIZE - 1)) != 0)
        return -EINVAL;
    return 0;
}

/* PA alignment + physical range (allocated-page check is per-entry). */
static int user_check_pa(uint64_t phys)
{
    if ((phys & (PAGE_4K_SIZE - 1)) != 0 || phys >= (UINT64_C(1) << 40))
        return -EINVAL;
    return 0;
}

static int user_map_4k(uint64_t *pgdir, uint64_t phys, uint64_t virt,
                       uint32_t vm_flags)
{
    int rc = user_check_va(virt);
    if (!rc) rc = user_check_pa(phys);
    if (!rc && !user_perm_legal(vm_flags)) rc = -EINVAL;
    /* map checks the PA belongs to an allocated 4 KiB normal page
     * BEFORE building tables. */
    if (!rc && !pmm_4k_page_allocated(phys)) rc = -EINVAL;
    if (rc) return rc;
    uint32_t perm = vm_to_perm(vm_flags);
    uint64_t sw   = vm_to_sw(vm_flags);
    return pt_err_to_linux(aarch64_pt_map_4k_ext(pgdir, virt, phys, perm, sw));
}

/* Shared output encoding for one query/unmap backend result.  The
 * caller runs the root admission + (for a user root) the VA check,
 * invokes its actual primitive with zero-initialised locals, and
 * hands the raw outcome here by value:
 *   AARCH64_PT_OK        → PA + perm_to_vm;
 *   AARCH64_PT_EPROT_NONE → PA + the exact VM_PROTNONE stash word;
 *   anything else        → pt_err_to_linux, outputs untouched. */
static int export_4k_result(int rc, uint64_t pa, uint32_t perm, uint64_t sw,
                            uint64_t *phys_out, uint32_t *vm_out)
{
    if (rc == AARCH64_PT_OK) {
        if (phys_out) *phys_out = pa;
        if (vm_out)   *vm_out   = perm_to_vm(perm, sw);
        return AARCH64_PT_OK;
    }
    if (rc == AARCH64_PT_EPROT_NONE) {
        if (phys_out) *phys_out = pa;
        if (vm_out)   *vm_out   = perm_to_vm(0, sw);
        return AARCH64_PT_EPROT_NONE;
    }
    return pt_err_to_linux(rc);
}

static int user_update_4k(uint64_t *pgdir, uint64_t phys, uint64_t virt,
                          uint32_t vm_flags, uint64_t *old_phys_out,
                          uint32_t *old_vm_out)
{
    int rc = user_check_va(virt);
    if (!rc) rc = user_check_pa(phys);
    if (!rc && !user_update_perm_legal(vm_flags)) rc = -EINVAL;
    if (rc) return rc;

    /* Query the leaf first: an empty slot is -ENOENT; an existing
     * leaf whose PA differs from the request is -EINVAL with the
     * original leaf preserved.  (Serialized by the mm holder, so the
     * query→replace pair cannot interleave.) */
    uint64_t old_pa = 0;
    uint32_t old_perm = 0;
    uint64_t old_sw = 0;
    rc = aarch64_pt_query_4k_ext(pgdir, virt, &old_pa, &old_perm, &old_sw);
    bool was_stashed = (rc == AARCH64_PT_EPROT_NONE);
    if (was_stashed) {
        rc = AARCH64_PT_OK;          /* stash: counts as a mapped leaf */
    } else if (rc != AARCH64_PT_OK) {
        return pt_err_to_linux(rc);
    }
    if (phys != old_pa)
        return -EINVAL;
    /* PA matches: same allocated-page check as map. */
    if (!pmm_4k_page_allocated(phys))
        return -EINVAL;

    uint32_t perm = (vm_flags & VM_PROTNONE)
                        ? AARCH64_PT_USER_RO
                        : vm_to_perm(vm_flags);
    uint64_t prev_pa = 0;
    uint32_t prev_perm = 0;
    uint64_t prev_sw = 0;
    rc = aarch64_pt_replace_4k(pgdir, virt, phys, perm, vm_to_sw(vm_flags),
                               &prev_pa, &prev_perm, &prev_sw);
    if (rc != AARCH64_PT_OK) return pt_err_to_linux(rc);
    if (old_phys_out) *old_phys_out = prev_pa;
    if (old_vm_out) {
        *old_vm_out = was_stashed ? perm_to_vm(0, prev_sw)
                                  : perm_to_vm(prev_perm, prev_sw);
    }
    return AARCH64_PT_OK;
}

/* Shared 4 KiB preflight (M4 plan Task 2).  kernel_map keeps the
 * original M3 gate order — vmm_gate_check first, then the DEBUG IRQ
 * assertion, then the pinned-root check.  A registered mm-owned user
 * root confirms ownership, runs the user-mm runtime gate, refuses
 * writes while the root is installed or published (-EBUSY — that
 * reject path is legal with DAIF.I masked in an SVC callback and does
 * NOT trigger the IRQ assertion), and only then passes the M3 gate.
 * Unknown roots are -EINVAL.  *user tells the entry which contract
 * applies. */
static int prepare_4k_root(uint64_t *pgdir, bool write, bool *user)
{
    if ((ptbl_t)pgdir == kernel_map) {
        vmm_gate_check();
        if (write)
            vmm_debug_assert_irqs_enabled("prepare_4k_root");
        return check_kernel_map();
    }

    if (!aarch64_user_mm_owns_root((const uint64_t *)pgdir))
        return -EINVAL;
    *user = true;

    int rc = aarch64_user_mm_runtime_check();
    if (rc) return rc;
    if (write && aarch64_user_mm_root_busy((const uint64_t *)pgdir))
        return -EBUSY;
    vmm_gate_check();
    /* Detached user roots never issue kernel TLB shootdown IPIs, so
     * SVC paths (fork/exec) may legitimately edit an unpublished user
     * root while DAIF.I is masked. */
    (void)write;
    return 0;
}

int arch_vmm_map_4k_new(uint64_t *pgdir, uint64_t phys, uint64_t virt,
                        uint32_t vm_flags)
{
    bool user = false;
    int rc = prepare_4k_root(pgdir, true, &user);
    if (rc) return rc;
    if (user) return user_map_4k(pgdir, phys, virt, vm_flags);

    if ((vm_flags & VM_HUGE) != 0) return -EINVAL;   /* use map_2m */
    rc = check_vm_flags(vm_flags);
    if (rc) return rc;
    if ((phys & (PAGE_4K_SIZE - 1)) != 0) return -EINVAL;
    if ((virt & (PAGE_4K_SIZE - 1)) != 0) return -EINVAL;
    if (phys >= (UINT64_C(1) << 40)) return -EINVAL;
    uint32_t perm = vm_to_perm(vm_flags);
    uint64_t sw   = vm_to_sw(vm_flags);
    if (perm == 0 && sw == 0) return -EINVAL;
    rc = aarch64_pt_map_4k_ext(pgdir, virt, phys, perm, sw);
    return pt_err_to_linux(rc);
}

/* Device-memory leaf for the user VM (M4-remaining device mmap):
 * same root admission as the 4K user path, but the PA comes from a
 * device window (never the 4 KiB allocator) and the leaf carries the
 * VM_DEVICE attribute — RW, uncacheable, execute-never.  No COW, no
 * stash: the caller owns the PA lifetime. */
int arch_vmm_map_user_io_4k(uint64_t *pgdir, uint64_t phys, uint64_t virt,
                            uint32_t vm_flags)
{
    bool user = false;
    int rc = prepare_4k_root(pgdir, true, &user);
    if (rc) return rc;

    /* Exactly the two logical user words the policy may ask for; the
     * uncacheable device attribute is implied (aarch64 forces PXN|UXN
     * on NOCACHE, so NO_EXEC is part of both words). */
    if (vm_flags != (VM_USER_RW | VM_NO_EXEC) &&
        vm_flags != (VM_USER_RO | VM_NO_EXEC))
        return -EINVAL;
    if ((phys & (PAGE_4K_SIZE - 1)) != 0) return -EINVAL;
    if ((virt & (PAGE_4K_SIZE - 1)) != 0) return -EINVAL;
    if (phys >= (UINT64_C(1) << 40)) return -EINVAL;
    if (phys < 0x08000000ULL || phys >= 0x0a200000ULL)
        return -EINVAL;   /* device window D + virtio MMIO only */

    return pt_err_to_linux(aarch64_pt_map_4k_ext(
        pgdir, virt, phys,
        vm_to_perm(vm_flags | VM_NOCACHE), 0));
}

int arch_vmm_query_4k(uint64_t *pgdir, uint64_t virt, uint64_t *phys_out,
                      uint32_t *vm_out)
{
    bool user = false;
    int rc = prepare_4k_root(pgdir, false, &user);
    if (rc) return rc;
    if (user) {
        rc = user_check_va(virt);
        if (rc) return rc;
    }

    uint64_t pa = 0;
    uint32_t perm = 0;
    uint64_t sw = 0;
    rc = aarch64_pt_query_4k_ext(pgdir, virt, &pa, &perm, &sw);
    /* Normalize per spec §4.3 (pt_err_to_linux keeps the EPROT_NONE
     * sentinel untouched — handled by the exporter). */
    return export_4k_result(rc, pa, perm, sw, phys_out, vm_out);
}

int arch_vmm_unmap_4k(uint64_t *pgdir, uint64_t virt, uint64_t *phys_out,
                      uint32_t *old_vm_out)
{
    bool user = false;
    int rc = prepare_4k_root(pgdir, true, &user);
    if (rc) return rc;
    if (user) {
        rc = user_check_va(virt);
        if (rc) return rc;
    }

    uint64_t pa = 0;
    uint32_t perm = 0;
    uint64_t sw = 0;
    rc = aarch64_pt_unmap_4k_ext(pgdir, virt, &pa, &perm, &sw);
    /* Normalize per spec §4.3 (EPROT_NONE handled by the exporter). */
    return export_4k_result(rc, pa, perm, sw, phys_out, old_vm_out);
}

int arch_vmm_update_4k(uint64_t *pgdir, uint64_t phys, uint64_t virt,
                       uint32_t vm_flags, uint64_t *old_phys_out,
                       uint32_t *old_vm_out)
{
    bool user = false;
    int rc = prepare_4k_root(pgdir, true, &user);
    if (rc) return rc;
    if (user)
        return user_update_4k(pgdir, phys, virt, vm_flags,
                              old_phys_out, old_vm_out);

    if ((vm_flags & VM_HUGE) != 0) return -EINVAL;
    rc = check_vm_flags(vm_flags);
    if (rc) return rc;
    if ((virt & (PAGE_4K_SIZE - 1)) != 0) return -EINVAL;
    if (phys >= (UINT64_C(1) << 40)) return -EINVAL;
    uint32_t perm = vm_to_perm(vm_flags);
    uint64_t sw   = vm_to_sw(vm_flags);
    if (perm == 0 && sw == 0) return -EINVAL;

    /* aarch64_pt_replace_4k hands back the prior decoded perm + sw
     * (taken BEFORE the descriptor is rewritten), so the caller can
     * reconstruct the prior VM_* state precisely. */
    uint64_t old_pa = 0;
    uint32_t old_perm = 0;
    uint64_t old_sw = 0;
    rc = aarch64_pt_replace_4k(pgdir, virt, phys, perm, sw,
                               &old_pa, &old_perm, &old_sw);
    /* Normalize: aarch64_pt_replace_4k can return -ENOENT (no leaf,
     * valid OR PROTNONE-stashed, exists at VA) or -EAGAIN (lock-internal
     * re-read retry). */
    if (rc != AARCH64_PT_OK) return pt_err_to_linux(rc);
    if (old_phys_out) *old_phys_out = old_pa;
    if (old_vm_out)   *old_vm_out   = perm_to_vm(old_perm, old_sw);
    return AARCH64_PT_OK;
}

/* ── M4 checked COW replacement ──────────────────────────────────── */

/* Replace a shared RO/NX leaf with a private RW/NX leaf at a NEW PA.
 * This is the only backend entry that may change a user leaf's PA:
 * arch_vmm_update_4k keeps its same-PA contract.  The call keeps every
 * guarantee of the user-root write gate (ownership, runtime check,
 * busy rejection, IRQ-enabled M3 access) and additionally requires:
 *
 *   - a 4 KiB-aligned user VA and two distinct aligned PAs;
 *   - both the old and the new PA allocated in the 4 KiB pool;
 *   - the old leaf PRESENT (not a stash), PA == old_pa, and exactly
 *     RO/NX (no write, no exec, no software COW bit).
 *
 * The replacement goes through aarch64_pt_replace_4k, which classifies
 * the PA change as a break-before-make.  The old PA's ownership does
 * NOT move: the caller frees it (or not) according to its own COW
 * reference accounting. */
int aarch64_user_vm_replace_cow(uint64_t *pgdir, uint64_t virt,
                                uint64_t old_pa, uint64_t new_pa)
{
    bool user = false;
    int rc = prepare_4k_root(pgdir, true, &user);
    if (rc) return rc;
    if (!user)
        return -EINVAL;          /* kernel_map is not a COW-replaceable root */

    rc = user_check_va(virt);
    if (!rc) rc = user_check_pa(old_pa);
    if (!rc) rc = user_check_pa(new_pa);
    if (rc) return rc;

    if (old_pa == new_pa) return -EINVAL;
    if (!pmm_4k_page_allocated(old_pa)) return -EINVAL;
    if (!pmm_4k_page_allocated(new_pa)) return -EINVAL;

    uint64_t pa = 0;
    uint32_t perm = 0;
    uint64_t sw = 0;
    rc = aarch64_pt_query_4k_ext(pgdir, virt, &pa, &perm, &sw);
    if (rc == AARCH64_PT_EPROT_NONE)
        return -EINVAL;          /* a PROT_NONE stash is not a COW source */
    if (rc != AARCH64_PT_OK)
        return pt_err_to_linux(rc);

    if (pa != old_pa)
        return -EINVAL;
    /* Exactly RO/NX with SHARED | COW software bits. */
    const uint64_t cow_sw = AARCH64_PT_SOFTWARE_SHARED | AARCH64_PT_SOFTWARE_COW;
    if (perm != AARCH64_PT_USER_RO || sw != cow_sw)
        return -EINVAL;

    uint64_t prev_pa = 0;
    uint32_t prev_perm = 0;
    uint64_t prev_sw = 0;
    rc = aarch64_pt_replace_4k(pgdir, virt, new_pa, AARCH64_PT_USER_RW, 0,
                               &prev_pa, &prev_perm, &prev_sw);
    if (rc != AARCH64_PT_OK)
        return pt_err_to_linux(rc);
    /* Serialized by the detached-root holder: the pre-queried leaf must
     * match what the replacement consumed; any post-write mismatch is
     * an unrecoverable invariant violation. */
    if (prev_pa != old_pa || prev_perm != AARCH64_PT_USER_RO || prev_sw != cow_sw) {
        vmm_gate_violation("aarch64_user_vm_replace_cow: post-write mismatch");
        for (;;) {
#ifdef OS01_HOST_TEST
            __builtin_trap();
#else
            __asm__ __volatile__("msr daifset, #0xf; wfi");
#endif
        }
    }
    return 0;
}


struct vmm_walk_ctx {
    arch_vmm_leaf_cb_t cb;
    void              *ctx;
    int                cb_rc;
    bool               cb_stopped;
};

static int vmm_walk_trampoline(uint64_t va, uint64_t pa, uint32_t perm,
                               uint64_t sw, bool stashed, void *raw_ctx)
{
    struct vmm_walk_ctx *w = (struct vmm_walk_ctx *)raw_ctx;
    uint32_t vm = stashed ? perm_to_vm(0, sw) : perm_to_vm(perm, sw);
    int rc = w->cb(va, pa, vm, stashed, w->ctx);
    if (rc != 0) {
        w->cb_rc = rc;
        w->cb_stopped = true;
    }
    return rc;
}

int arch_vmm_user_batch_begin(uint64_t *pgdir, bool write,
                              struct aarch64_vmm_user_batch *out)
{
    if (!out)
        return -EINVAL;
    out->pgdir = NULL;
    out->write = false;
    out->valid = false;

    bool user = false;
    int rc = prepare_4k_root(pgdir, write, &user);
    if (rc) return rc;
    if (!user)
        return -EINVAL;

    out->pgdir = pgdir;
    out->write = write;
    out->valid = true;
    return 0;
}

int arch_vmm_user_batch_map_4k(const struct aarch64_vmm_user_batch *b,
                               uint64_t phys, uint64_t virt,
                               uint32_t vm_flags)
{
    if (!b || !b->valid || !b->pgdir || !b->write)
        return -EINVAL;
    return user_map_4k(b->pgdir, phys, virt, vm_flags);
}

int arch_vmm_user_batch_update_4k(const struct aarch64_vmm_user_batch *b,
                                  uint64_t phys, uint64_t virt,
                                  uint32_t vm_flags,
                                  uint64_t *old_phys_out,
                                  uint32_t *old_vm_out)
{
    if (!b || !b->valid || !b->pgdir || !b->write)
        return -EINVAL;
    return user_update_4k(b->pgdir, phys, virt, vm_flags,
                          old_phys_out, old_vm_out);
}

int arch_vmm_user_batch_unmap_4k(const struct aarch64_vmm_user_batch *b,
                                 uint64_t virt, uint64_t *phys_out,
                                 uint32_t *old_vm_out)
{
    if (!b || !b->valid || !b->pgdir || !b->write)
        return -EINVAL;
    int rc = user_check_va(virt);
    if (rc) return rc;

    uint64_t pa = 0;
    uint32_t perm = 0;
    uint64_t sw = 0;
    rc = aarch64_pt_unmap_4k_ext(b->pgdir, virt, &pa, &perm, &sw);
    return export_4k_result(rc, pa, perm, sw, phys_out, old_vm_out);
}

int arch_vmm_walk_4k(uint64_t *pgdir, uint64_t start_va, uint64_t end_va,
                     arch_vmm_leaf_cb_t cb, void *ctx)
{
    bool user = false;
    int rc = prepare_4k_root(pgdir, true, &user);
    if (rc) return rc;
    if (!user)
        return -EINVAL;
    if (cb == NULL)
        return -EINVAL;
    if ((start_va & (PAGE_4K_SIZE - 1)) != 0 ||
        (end_va   & (PAGE_4K_SIZE - 1)) != 0)
        return -EINVAL;
    if (start_va > end_va ||
        start_va < AARCH64_USER_MIN ||
        end_va   > AARCH64_USER_LIMIT)
        return -EINVAL;
    if (start_va == end_va)
        return 0;

    struct vmm_walk_ctx w = {
        .cb = cb,
        .ctx = ctx,
        .cb_rc = 0,
        .cb_stopped = false,
    };
    rc = aarch64_pt_walk_4k(pgdir, start_va, end_va, vmm_walk_trampoline, &w);
    if (w.cb_stopped)
        return w.cb_rc;
    return pt_err_to_linux(rc);
}

int arch_vmm_user_teardown_4k(uint64_t *pgdir,
                              arch_vmm_leaf_cb_t cb, void *ctx)
{
    bool user = false;
    int rc = prepare_4k_root(pgdir, true, &user);
    if (rc) return rc;
    if (!user)
        return -EINVAL;
    if (cb == NULL)
        return -EINVAL;

    struct vmm_walk_ctx w = {
        .cb = cb,
        .ctx = ctx,
        .cb_rc = 0,
        .cb_stopped = false,
    };
    rc = aarch64_pt_teardown_user_4k(pgdir, vmm_walk_trampoline, &w);
    if (w.cb_stopped)
        return w.cb_rc;
    return pt_err_to_linux(rc);
}

struct vmm_lockstep_ctx {
    arch_vmm_lockstep_cb_t cb;
    void                  *ctx;
    int                    cb_rc;
    bool                   cb_stopped;
};

static int vmm_encode_user_leaf(uint64_t pa, uint32_t vm_flags, uint64_t *desc_out)
{
    if ((vm_flags & VM_HUGE) != 0)
        return -EINVAL;
    int rc = check_vm_flags(vm_flags);
    if (rc)
        return rc;
    uint32_t perm = (vm_flags & VM_PROTNONE) ? 0 : vm_to_perm(vm_flags);
    uint64_t sw   = vm_to_sw(vm_flags);
    if (perm == 0 && sw == 0)
        return -EINVAL;
    return pt_err_to_linux(aarch64_pt_encode_4k_leaf(pa, perm, sw, desc_out));
}

static int vmm_lockstep_trampoline(uint64_t va, uint64_t pa, uint32_t perm,
                                   uint64_t sw, bool stashed,
                                   uint64_t *parent_slot, uint64_t *child_slot,
                                   void *raw_ctx)
{
    struct vmm_lockstep_ctx *l = (struct vmm_lockstep_ctx *)raw_ctx;
    uint32_t vm = stashed ? perm_to_vm(0, sw) : perm_to_vm(perm, sw);
    struct arch_vmm_fork_slot slot = {
        .parent_slot     = parent_slot,
        .child_slot      = child_slot,
        .old_parent_desc = *parent_slot,
        .new_parent_desc = *parent_slot,
    };
    int rc = l->cb(va, pa, vm, stashed, &slot, l->ctx);
    if (rc != 0) {
        l->cb_rc = rc;
        l->cb_stopped = true;
    }
    return rc;
}

int arch_vmm_user_lockstep_4k(const struct aarch64_vmm_user_batch *parent_b,
                              const struct aarch64_vmm_user_batch *child_b,
                              arch_vmm_lockstep_cb_t cb, void *ctx)
{
    if (!parent_b || !parent_b->valid || !parent_b->pgdir || !parent_b->write)
        return -EINVAL;
    if (!child_b || !child_b->valid || !child_b->pgdir || !child_b->write)
        return -EINVAL;
    if (!cb)
        return -EINVAL;

    struct vmm_lockstep_ctx l = {
        .cb         = cb,
        .ctx        = ctx,
        .cb_rc      = 0,
        .cb_stopped = false,
    };
    int rc = aarch64_pt_walk_lockstep_4k(parent_b->pgdir, child_b->pgdir,
                                         vmm_lockstep_trampoline, &l);
    if (l.cb_stopped)
        return l.cb_rc;
    return pt_err_to_linux(rc);
}

int arch_vmm_fork_slot_write_child(struct arch_vmm_fork_slot *slot,
                                   const struct aarch64_vmm_user_batch *child_b,
                                   uint64_t va, uint64_t pa, uint32_t child_vm)
{
    (void)child_b;
    (void)va;
    if (!slot || !slot->child_slot)
        return -EINVAL;
    uint64_t desc = 0;
    int rc = vmm_encode_user_leaf(pa, child_vm, &desc);
    if (rc)
        return rc;
    *slot->child_slot = desc;
    return 0;
}

int arch_vmm_fork_slot_prepare_parent(struct arch_vmm_fork_slot *slot,
                                      uint64_t pa, uint32_t parent_new_vm)
{
    if (!slot || !slot->parent_slot)
        return -EINVAL;
    uint64_t desc = 0;
    int rc = vmm_encode_user_leaf(pa, parent_new_vm, &desc);
    if (rc)
        return rc;
    slot->new_parent_desc = desc;
    return 0;
}

int arch_vmm_fork_slot_commit_parent(const struct arch_vmm_fork_slot *slot,
                                     const struct aarch64_vmm_user_batch *parent_b,
                                     uint64_t va, uint64_t pa,
                                     uint32_t old_vm, uint32_t new_vm)
{
    (void)parent_b;
    (void)va;
    (void)pa;
    (void)old_vm;
    (void)new_vm;
    if (!slot || !slot->parent_slot)
        return -EINVAL;
    if (*slot->parent_slot != slot->old_parent_desc)
        return -EINVAL;
    *slot->parent_slot = slot->new_parent_desc;
    return 0;
}

int arch_vmm_fork_slot_unmap_child(const struct arch_vmm_fork_slot *slot,
                                   const struct aarch64_vmm_user_batch *child_b,
                                   uint64_t va, uint64_t pa)
{
    (void)child_b;
    (void)va;
    if (!slot || !slot->child_slot)
        return -EINVAL;
    uint64_t desc = *slot->child_slot;
    if (desc == 0 || (desc & AARCH64_TTBR_BASE_MASK) != pa)
        return -EINVAL;
    *slot->child_slot = 0;
    return 0;
}

int arch_vmm_fork_slot_restore_parent(const struct arch_vmm_fork_slot *slot,
                                      const struct aarch64_vmm_user_batch *parent_b,
                                      uint64_t va, uint64_t pa,
                                      uint32_t old_vm, uint32_t new_vm)
{
    (void)parent_b;
    (void)va;
    (void)pa;
    (void)old_vm;
    (void)new_vm;
    if (!slot || !slot->parent_slot)
        return -EINVAL;
    if (*slot->parent_slot != slot->new_parent_desc)
        return -EINVAL;
    *slot->parent_slot = slot->old_parent_desc;
    return 0;
}

void arch_vmm_user_batch_sync(const struct aarch64_vmm_user_batch *b)
{
    (void)b;
    aarch64_pt_sync_stores();
}

/* ── 2 MiB block map / unmap / split ─────────────────────────────── */

/* Full block + split land in Task 18 (aarch64 M3.3 split follow-up)
 * with the published-root registry + pt_lock_for.  map_2m / unmap_2m
 * now route through the new aarch64_pt_* block primitives; split
 * remains -EPERM (Task 21 implements the un-published-root split
 * with the published-root registry). */
int arch_vmm_map_2m(uint64_t *pgdir, uint64_t phys, uint64_t virt,
                    uint32_t vm_flags)
{
    vmm_gate_check();
    vmm_debug_assert_irqs_enabled("arch_vmm_map_2m");
    int rc = check_kernel_map();
    if (rc) return rc;
    if (pgdir != kernel_map) return -EINVAL;
    rc = check_vm_flags(vm_flags);
    if (rc) return rc;
    /* Block API requires VM_HUGE; leaf calls (no HUGE) belong in
     * arch_vmm_map_4k_new. */
    if (!(vm_flags & VM_HUGE)) return -EINVAL;
    if ((phys & (PAGE_2M_SIZE - 1)) != 0) return -EINVAL;
    if ((virt & (PAGE_2M_SIZE - 1)) != 0) return -EINVAL;
    if (phys >= (UINT64_C(1) << 40))      return -EINVAL;
    uint32_t perm = vm_to_perm(vm_flags);
    if (perm == 0) return -EINVAL;
    rc = aarch64_pt_map_2m_block(pgdir, virt, phys, perm);
    return pt_err_to_linux(rc);
}

int arch_vmm_unmap_2m(uint64_t *pgdir, uint64_t virt, uint64_t *phys_out)
{
    vmm_gate_check();
    vmm_debug_assert_irqs_enabled("arch_vmm_unmap_2m");
    int rc = check_kernel_map();
    if (rc) return rc;
    if (pgdir != kernel_map) return -EINVAL;
    if ((virt & (PAGE_2M_SIZE - 1)) != 0) return -EINVAL;
    uint64_t pa = 0;
    rc = aarch64_pt_unmap_2m_block(pgdir, virt, &pa);
    if (phys_out) *phys_out = pa;
    return pt_err_to_linux(rc);
}

int arch_vmm_split_2m_to_4k(uint64_t *pgdir, uint64_t virt)
{
    vmm_gate_check();
    vmm_debug_assert_irqs_enabled("arch_vmm_split_2m_to_4k");
    int rc = check_kernel_map();
    if (rc) return rc;
    if (pgdir != kernel_map) return -EINVAL;
    if ((virt & (PAGE_2M_SIZE - 1)) != 0) return -EINVAL;
    /* The M1 root IS published (boot_direct_map.c publishes it at
     * install time).  Spec §5.3: split on a published root → -EPERM
     * until F10 designs the BBM-level + cross-core invalidation.
     * Route through the primitive so the stub stays consistent with
     * the page-table layer.  pt_err_to_linux maps the raw
     * AARCH64_PT_EPERM (-6) to Linux -EPERM (-1). */
    return pt_err_to_linux(aarch64_pt_split_block_2m(pgdir, virt));
}
