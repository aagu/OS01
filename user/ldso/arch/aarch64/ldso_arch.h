/*
 * arch/aarch64/ldso_arch.h — AArch64 ABI implementation for the OS01
 * dynamic linker (ABS-S18).  Included into ldso.c's single TU by
 * arch/ldso_arch.h; every definition is static so the host unit test
 * keeps reachability.
 *
 * Bodies moved verbatim from ldso.c's former __aarch64__ branches.
 * The TLSDESC trampolines live in arch/aarch64/tlsdesc.S (linked only
 * into ldso.elf on this arch; ldso.o itself is compiled with
 * -mgeneral-regs-only).
 */

#ifndef OS01_LDSO_ARCH_AARCH64_H
#define OS01_LDSO_ARCH_AARCH64_H

/* ── ABI mapping: relocation numbers and machine type ──────────── */

#define LDSO_EM_MACHINE EM_AARCH64

#define LDSO_R_NONE      R_AARCH64_NONE
#define LDSO_R_ABS64     R_AARCH64_ABS64
#define LDSO_R_COPY      R_AARCH64_COPY
#define LDSO_R_GLOB_DAT  R_AARCH64_GLOB_DAT
#define LDSO_R_JUMP_SLOT R_AARCH64_JUMP_SLOT
#define LDSO_R_RELATIVE  R_AARCH64_RELATIVE
#define LDSO_R_TLS_DTPMOD64 R_AARCH64_TLS_DTPMOD64
#define LDSO_R_TLS_DTPOFF64 R_AARCH64_TLS_DTPREL64
#define LDSO_R_TLS_TPOFF64  R_AARCH64_TLS_TPREL64
#define LDSO_R_TLS_DESC     R_AARCH64_TLSDESC
#define LDSO_R_IRELATIVE    R_AARCH64_IRELATIVE

/* ── raw system calls (OS01 native ABI, svc #0) ────────────────── */

static long ldso_arch_sysc3(long n, long a, long b, long c)
{
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    __asm__ __volatile__("svc #0"
                         : "=r"(x0)
                         : "0"(x0), "r"(x1), "r"(x2), "r"(x8)
                         : "memory", "cc");
    return x0;
}

static long ldso_arch_sysc6(long n, long a, long b, long c, long d, long e, long f)
{
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    __asm__ __volatile__("svc #0"
                         : "=r"(x0)
                         : "0"(x0), "r"(x1), "r"(x2), "r"(x3),
                           "r"(x4), "r"(x5), "r"(x8)
                         : "memory", "cc");
    return x0;
}

/* ── thread pointer: TCB sits BELOW the TP (Variant I) ─────────── */

static void *ldso_arch_tp_get(void)
{
    uint64_t tp = 0;
    __asm__ __volatile__("mrs %0, tpidr_el0" : "=r"(tp));
    return (void *)(uintptr_t)tp;
}
static void ldso_arch_tp_set(void *tp)
{
    __asm__ __volatile__("msr tpidr_el0, %0"
                         :: "r"((uint64_t)(uintptr_t)tp)
                         : "memory");
}

static os01_tcb_t *ldso_arch_tp_to_tcb(void *tp)
{
    return tp ? (os01_tcb_t *)((uintptr_t)tp - sizeof(os01_tcb_t)) : NULL;
}

static __attribute__((unused)) void *ldso_arch_tcb_to_tp(os01_tcb_t *tcb)
{
    return tcb ? (void *)((uintptr_t)tcb + sizeof(os01_tcb_t)) : NULL;
}

/* ── TLS Variant I layout ──────────────────────────────────────── */

#define LDSO_ARCH_TLS_STATIC_BASE 16ULL

static bool ldso_tls_calc_arch(uint64_t *cur_off, uint64_t memsz,
                               uint64_t align, uint64_t vaddr_mod_align,
                               int64_t *out_tpoff)
{
    return tls_calc_variant_i(cur_off, memsz, align, vaddr_mod_align,
                              out_tpoff);
}

/* Static TLS block: [TCB][static area]; the static area keeps at
 * least the 16-byte two-slot DTV shadow behind the TP. */
static uint64_t ldso_arch_tls_block_size(uint64_t limit, uint64_t align)
{
    if (limit < 16ULL)
        limit = 16ULL;
    return sizeof(os01_tcb_t) + limit;
}

/* TP sits above the TCB at the aligned base; the shadow DTV slots
 * ((void **)tp)[0/1] mirror tcb->dtv for the TLSDESC fast path. */
static int ldso_arch_tls_place_block(uintptr_t bstart, uintptr_t bend,
                                     uint64_t limit, uint64_t align,
                                     void **out_tp, os01_tcb_t **out_tcb)
{
    if (limit < 16ULL)
        limit = 16ULL;
    uint64_t tp_u = 0;
    if (!tls_align_up_checked((uint64_t)bstart + sizeof(os01_tcb_t), align,
                              &tp_u))
        return -1;
    if (tp_u + limit > (uint64_t)bend)
        return -1;
    *out_tp = (void *)(uintptr_t)tp_u;
    *out_tcb = (os01_tcb_t *)(uintptr_t)(tp_u - sizeof(os01_tcb_t));
    return 0;
}

/* Shadow DTV slots behind the TP: install also writes the reserved
 * slot [1]; a grow-in-place replacement only rewrites [0]. */
static void ldso_arch_tls_dtv_install(void *tp, void *dtv)
{
    ((void **)tp)[0] = dtv;
    ((void **)tp)[1] = NULL;
}
static void ldso_arch_tls_dtv_replace(void *tp, void *dtv)
{
    ((void **)tp)[0] = dtv;
}

/* ── TLSDESC resolver trampolines (arch/aarch64/tlsdesc.S) ──────── */

extern void __ldso_tlsdesc_static(void);
extern void __ldso_tlsdesc_dynamic(void);

static const void *ldso_arch_tlsdesc_static(void)
{
    return (const void *)&__ldso_tlsdesc_static;
}
static const void *ldso_arch_tlsdesc_dynamic(void)
{
    return (const void *)&__ldso_tlsdesc_dynamic;
}

/* ── entry handoff: restore the SysV stack, branch to the main image ── */

static __attribute__((noreturn)) void ldso_arch_jump_to_entry(uint64_t orig_rsp,
                                                              uint64_t entry)
{
    __asm__ __volatile__("mov sp, %0\n\t"
                         "br %1"
                         :
                         : "r"(orig_rsp), "r"(entry)
                         : "memory");
    __builtin_unreachable();
}

#endif /* OS01_LDSO_ARCH_AARCH64_H */
