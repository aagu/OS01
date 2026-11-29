#ifndef _KERNEL_ARCH_X86_64_TSS_H
#define _KERNEL_ARCH_X86_64_TSS_H

#include <stdint.h>
#include <stddef.h>
#include <arch/cpu.h>

struct tss_struct
{
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist1;
    uint64_t ist2;
    uint64_t ist3;
    uint64_t ist4;
    uint64_t ist5;
    uint64_t ist6;
    uint64_t ist7;
    uint32_t reserved2;
    uint16_t reserved3;
    uint16_t iomapbaseaddr;
} __attribute__((packed));

#define INIT_TSS \
{ \
    .reserved0 = 0, \
    .rsp0 = 0xffff800000007c00, \
    .rsp1 = 0xffff800000007c00, \
    .rsp2 = 0xffff800000007c00, \
    .reserved1 = 0, \
    .ist1 = 0xffff800000007c00, /* exception stack (4KB from 0x6c00) */ \
    .ist2 = 0xffff800000006c00, /* IRQ stack (4KB from 0x5c00) */ \
    .ist3 = 0xffff800000005c00, /* double fault stack (4KB from 0x4c00) */ \
    .ist4 = 0, \
    .ist5 = 0, \
    .ist6 = 0, \
    .ist7 = 0, \
    .reserved2 = 0, \
    .reserved3 = 0, \
    .iomapbaseaddr = 0 \
}

/* The BSP keeps its static hardware TSS (TSS64_Table in head.S); this
 * struct is its C shadow/template.  APs get independent, dynamically
 * allocated GDT + TSS + IST stacks (remove-nr-cpus P4 Task 9) so no
 * static per-CPU TSS array and no shared-GDT slot budget remain. */
extern struct tss_struct init_tss;

/* ── Per-AP boot descriptor: independent GDT + TSS + IST stacks ──
 *
 * The AP's own GDT mirrors the BSP's first eight descriptors (null,
 * kernel/user code+data) so every selector already in use keeps its
 * value; the TSS descriptor sits at the same fixed index 8 the BSP uses,
 * hence the same fixed selector 0x40.  IST1..IST7 get one dedicated
 * 4 KiB stack each — never the BSP's static 0x7c00/0x6c00/0x5c00 stacks
 * and never another AP's stacks.
 */
#define X86_AP_GDT_DESCRIPTORS  10u   /* 8 fixed + 16-byte TSS descriptor */
#define X86_AP_TSS_INDEX        8u    /* fixed selector 0x40, same as BSP */
#define X86_AP_TSS_SELECTOR     (X86_AP_TSS_INDEX << 3)
#define X86_AP_TSS_LIMIT        103u  /* sizeof(TSS) - 1 */
#define X86_AP_IST_STACK_COUNT  7u
#define X86_AP_IST_STACK_SIZE   4096u
#define X86_AP_BOOT_STATE_MAGIC 0x41505453u   /* "APTS" */

struct x86_ap_boot_state
{
    uint32_t magic;
    uint32_t cpu_id;
    struct tss_struct tss;
    uint64_t gdt[X86_AP_GDT_DESCRIPTORS];
    uint8_t ist_stacks[X86_AP_IST_STACK_COUNT][X86_AP_IST_STACK_SIZE]
        __attribute__((aligned(16)));
};

/* ── Raw TSS writer ─────────────────────────────────────────────
 *
 * Writes the hardware TSS fields at their architectural offsets.  The
 * argument is the TSS BASE (TSS64_Table for the BSP, &state->tss for an
 * AP) — never the enclosing state block: passing the block would land
 * every write 8 bytes early and corrupt cpu_id/IST slots.
 */
static inline void set_tss64(void *tss_base,
    unsigned long rsp0,unsigned long rsp1,unsigned long rsp2,
    unsigned long ist1,unsigned long ist2,unsigned long ist3,
    unsigned long ist4,unsigned long ist5,unsigned long ist6,unsigned long ist7)
{
    unsigned int *tss = (unsigned int *)tss_base;
    *(unsigned long *)(tss+1) = rsp0;
    *(unsigned long *)(tss+3) = rsp1;
    *(unsigned long *)(tss+5) = rsp2;

    *(unsigned long *)(tss+9) = ist1;
    *(unsigned long *)(tss+11) = ist2;
    *(unsigned long *)(tss+13) = ist3;
    *(unsigned long *)(tss+15) = ist4;
    *(unsigned long *)(tss+17) = ist5;
    *(unsigned long *)(tss+19) = ist6;
    *(unsigned long *)(tss+21) = ist7;
}

/* Encode a 16-byte x86_64 TSS/system descriptor (type 0x89: present,
 * DPL 0, available 64-bit TSS) into two raw 8-byte GDT slots.  Shared by
 * the BSP's set_tss_descriptor() and the per-AP GDT builder. */
static inline void x86_tss_descriptor_encode(uint64_t base, uint64_t limit,
                                             uint64_t out[2])
{
    out[0] = (limit & 0xffffu)
           | ((base & 0xffffu) << 16)
           | (((base >> 16) & 0xffu) << 32)
           | ((uint64_t)0x89u << 40)
           | (((limit >> 16) & 0xfu) << 48)
           | (((base >> 24) & 0xffu) << 56);
    out[1] = (base >> 32) & 0xffffffffu;
}

/* Build cpu's independent GDT/TSS/IST state.
 *
 * `bsp_gdt` supplies the first X86_AP_TSS_INDEX descriptors of the BSP
 * GDT; `bsp_tss` supplies the reserved fields/template values.  The TSS
 * descriptor points at this state's own TSS, rsp0/rsp1/rsp2 stay zero
 * until the AP has an idle stack, and IST1..7 point at this state's
 * dedicated stacks.  Pure computation: safe to unit test on the host. */
static inline void x86_ap_boot_state_build(struct x86_ap_boot_state *st,
                                           uint32_t cpu_id,
                                           const uint64_t *bsp_gdt,
                                           const struct tss_struct *bsp_tss)
{
    st->magic = X86_AP_BOOT_STATE_MAGIC;
    st->cpu_id = cpu_id;
    st->tss = *bsp_tss;
    st->tss.rsp0 = 0;
    st->tss.rsp1 = 0;
    st->tss.rsp2 = 0;
    st->tss.ist1 = (uint64_t)(uintptr_t)&st->ist_stacks[0][X86_AP_IST_STACK_SIZE];
    st->tss.ist2 = (uint64_t)(uintptr_t)&st->ist_stacks[1][X86_AP_IST_STACK_SIZE];
    st->tss.ist3 = (uint64_t)(uintptr_t)&st->ist_stacks[2][X86_AP_IST_STACK_SIZE];
    st->tss.ist4 = (uint64_t)(uintptr_t)&st->ist_stacks[3][X86_AP_IST_STACK_SIZE];
    st->tss.ist5 = (uint64_t)(uintptr_t)&st->ist_stacks[4][X86_AP_IST_STACK_SIZE];
    st->tss.ist6 = (uint64_t)(uintptr_t)&st->ist_stacks[5][X86_AP_IST_STACK_SIZE];
    st->tss.ist7 = (uint64_t)(uintptr_t)&st->ist_stacks[6][X86_AP_IST_STACK_SIZE];

    for (uint32_t i = 0; i < X86_AP_TSS_INDEX; i++)
        st->gdt[i] = bsp_gdt[i];
    x86_tss_descriptor_encode((uint64_t)(uintptr_t)&st->tss, X86_AP_TSS_LIMIT,
                              &st->gdt[X86_AP_TSS_INDEX]);
}

/* Seed an AP's hardware TSS with its idle-stack rsp0 and publish the
 * full register set through set_tss64().  This is the exact seam the AP
 * bring-up uses; passing the TSS base (not the enclosing state, whose
 * tss member is at offset 8) is the invariant the host fixture pins. */
static inline void x86_ap_tss_install(struct x86_ap_boot_state *st,
                                      uint64_t rsp0)
{
    if (!st)
        return;
    st->tss.rsp0 = rsp0;
    st->tss.rsp1 = 0;
    st->tss.rsp2 = 0;
    set_tss64(&st->tss, st->tss.rsp0, st->tss.rsp1, st->tss.rsp2,
              st->tss.ist1, st->tss.ist2, st->tss.ist3,
              st->tss.ist4, st->tss.ist5, st->tss.ist6,
              st->tss.ist7);
}

/* Recover the AP state from a TSS pointer after checking its identity
 * magic.  Returns NULL for the BSP's static TSS, NULL, or any pointer
 * that is not a live AP descriptor. */
static inline struct x86_ap_boot_state *x86_ap_boot_state_from_tss(
    const struct tss_struct *tss)
{
    if (!tss)
        return NULL;
    struct x86_ap_boot_state *st =
        (struct x86_ap_boot_state *)((uintptr_t)tss - offsetof(struct x86_ap_boot_state, tss));
    if (st->magic != X86_AP_BOOT_STATE_MAGIC)
        return NULL;
    return st;
}

#endif /* _KERNEL_ARCH_X86_64_TSS_H */
