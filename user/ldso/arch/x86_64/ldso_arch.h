/*
 * arch/x86_64/ldso_arch.h — x86_64 ABI implementation for the OS01
 * dynamic linker (ABS-S18).  Included into ldso.c's single TU by
 * arch/ldso_arch.h; every definition is static so the host unit test
 * (test_ldso_units, single-TU include) keeps reachability.
 *
 * Bodies moved verbatim from ldso.c's former x86_64 (#else) branches.
 */

#ifndef OS01_LDSO_ARCH_X86_64_H
#define OS01_LDSO_ARCH_X86_64_H

/* ── ABI mapping: relocation numbers and machine type ──────────── */

#define LDSO_EM_MACHINE EM_X86_64

#define LDSO_R_NONE      R_X86_64_NONE
#define LDSO_R_ABS64     R_X86_64_64
#define LDSO_R_COPY      R_X86_64_COPY
#define LDSO_R_GLOB_DAT  R_X86_64_GLOB_DAT
#define LDSO_R_JUMP_SLOT R_X86_64_JUMP_SLOT
#define LDSO_R_RELATIVE  R_X86_64_RELATIVE
#define LDSO_R_TLS_DTPMOD64 R_X86_64_DTPMOD64
#define LDSO_R_TLS_DTPOFF64 R_X86_64_DTPOFF64
#define LDSO_R_TLS_TPOFF64  R_X86_64_TPOFF64
#define LDSO_R_TLS_DESC     0U   /* no TLSDESC on x86_64 */
#define LDSO_R_IRELATIVE    R_X86_64_IRELATIVE

/* ── raw system calls (OS01 native int $0x80 ABI) ──────────────── */

#define SYS_arch_prctl 79L
#define OS01_ARCH_SET_FS 0x1002ULL

static long ldso_arch_sysc3(long n, long a, long b, long c)
{
    long r;
    __asm__ __volatile__("int $0x80"
                         : "=a"(r)
                         : "a"(n), "D"(a), "S"(b), "d"(c)
                         : "memory");
    return r;
}

static long ldso_arch_sysc6(long n, long a, long b, long c, long d, long e, long f)
{
    long r;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ __volatile__("int $0x80"
                         : "=a"(r)
                         : "a"(n), "D"(a), "S"(b), "d"(c),
                           "r"(r10), "r"(r8), "r"(r9)
                         : "memory");
    return r;
}

/* ── thread pointer: the TP doubles as the TCB address ─────────── */

/* Only the OS01_HOST_TEST build leaves these unreferenced (the ldso.c
 * host mock intercepts TP access); unused-attr keeps -Wextra quiet. */
static __attribute__((unused)) void *ldso_arch_tp_get(void)
{
    void *tp = NULL;
    __asm__ __volatile__("movq %%fs:0, %0" : "=r"(tp));
    return tp;
}
static __attribute__((unused)) void ldso_arch_tp_set(void *tp)
{
    (void)ldso_arch_sysc3(SYS_arch_prctl, (long)OS01_ARCH_SET_FS,
                          (long)(uintptr_t)tp, 0);
}

static os01_tcb_t *ldso_arch_tp_to_tcb(void *tp)
{
    return (os01_tcb_t *)tp;
}

static __attribute__((unused)) void *ldso_arch_tcb_to_tp(os01_tcb_t *tcb)
{
    return (void *)tcb;
}

/* ── TLS Variant II layout ─────────────────────────────────────── */

#define LDSO_ARCH_TLS_STATIC_BASE 0ULL

static bool ldso_tls_calc_arch(uint64_t *cur_off, uint64_t memsz,
                               uint64_t align, uint64_t vaddr_mod_align,
                               int64_t *out_tpoff)
{
    return tls_calc_variant_ii(cur_off, memsz, align, vaddr_mod_align,
                               out_tpoff);
}

/* Static TLS block: [aligned static area][TCB].  Falls back to the
 * unaligned limit when the checked align-up overflows. */
static uint64_t ldso_arch_tls_block_size(uint64_t limit, uint64_t align)
{
    uint64_t pre = 0;
    if (!tls_align_up_checked(limit, align, &pre))
        pre = limit;
    return pre + sizeof(os01_tcb_t);
}

/* TP == TCB: the TCB sits at the aligned TP near the block tail. */
static int ldso_arch_tls_place_block(uintptr_t bstart, uintptr_t bend,
                                     uint64_t limit, uint64_t align,
                                     void **out_tp, os01_tcb_t **out_tcb)
{
    uint64_t tp_u = 0;
    if (!tls_align_up_checked((uint64_t)bstart + limit, align, &tp_u))
        return -1;
    if (tp_u + sizeof(os01_tcb_t) > (uint64_t)bend)
        return -1;
    *out_tp = (void *)(uintptr_t)tp_u;
    *out_tcb = (os01_tcb_t *)(uintptr_t)tp_u;
    return 0;
}

/* x86_64 keeps no DTV shadow slots behind the TP. */
static void ldso_arch_tls_dtv_install(void *tp, void *dtv)
{
    (void)tp;
    (void)dtv;
}
static void ldso_arch_tls_dtv_replace(void *tp, void *dtv)
{
    (void)tp;
    (void)dtv;
}

/* ── TLSDESC: not present on x86_64 ──────────────────────────────
 * Dead on this arch (LDSO_R_TLS_DESC == 0U); the zero getters keep
 * apply_tls_desc_reloc() link-clean at any optimization level. */
static const void *ldso_arch_tlsdesc_static(void)
{
    return 0;
}
static const void *ldso_arch_tlsdesc_dynamic(void)
{
    return 0;
}

/* ── entry handoff: restore the SysV stack, jump to the main image ── */

static __attribute__((noreturn)) void ldso_arch_jump_to_entry(uint64_t orig_rsp,
                                                              uint64_t entry)
{
    __asm__ __volatile__("movq %0, %%rsp\n\t"
                         "jmp *%1"
                         :
                         : "r"(orig_rsp), "r"(entry)
                         : "memory");
    __builtin_unreachable();
}

#endif /* OS01_LDSO_ARCH_X86_64_H */
