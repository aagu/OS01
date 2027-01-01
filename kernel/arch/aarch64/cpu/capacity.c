#include <arch/aarch64/capacity.h>
#include <sched/capacity.h>
#if !defined(OS01_HOST_TEST) && !__STDC_HOSTED__
#include <arch/aarch64/reg.h>
#endif

#define ARM_MIDR_IMPLEMENTER_ARM  0x41u

/* ARM Ltd Cortex part numbers (MIDR_EL1[15:4]). */
#define ARM_PART_CORTEX_A53   0xD03u
#define ARM_PART_CORTEX_A55   0xD05u
#define ARM_PART_CORTEX_A72   0xD08u
#define ARM_PART_CORTEX_A76   0xD0Bu
#define ARM_PART_CORTEX_A78   0xD41u
#define ARM_PART_CORTEX_X1    0xD44u
#define ARM_PART_CORTEX_A510  0xD46u
#define ARM_PART_CORTEX_A710  0xD47u
#define ARM_PART_CORTEX_X2    0xD48u
#define ARM_PART_CORTEX_A715  0xD4Du
#define ARM_PART_CORTEX_X3    0xD4Eu
#define ARM_PART_CORTEX_A520  0xD80u
#define ARM_PART_CORTEX_A720  0xD81u
#define ARM_PART_CORTEX_X4    0xD82u
#define ARM_PART_CORTEX_X925  0xD85u
#define ARM_PART_CORTEX_A725  0xD87u

uint32_t aarch64_midr_raw_capacity(uint32_t midr)
{
    uint32_t implementer = (midr >> 24) & 0xFFu;
    uint32_t part = (midr >> 4) & 0xFFFu;

    if (implementer != ARM_MIDR_IMPLEMENTER_ARM)
        return SCHED_CAPACITY_SCALE;

    switch (part) {
    /* Prime cores */
    case ARM_PART_CORTEX_X1:
    case ARM_PART_CORTEX_X2:
    case ARM_PART_CORTEX_X3:
    case ARM_PART_CORTEX_X4:
    case ARM_PART_CORTEX_X925:
        return 1024u;

    /* Big / Performance cores (normalizes to 1024 when highest tier, e.g. Sky1) */
    case ARM_PART_CORTEX_A72:
    case ARM_PART_CORTEX_A76:
    case ARM_PART_CORTEX_A78:
    case ARM_PART_CORTEX_A710:
    case ARM_PART_CORTEX_A715:
    case ARM_PART_CORTEX_A720:
    case ARM_PART_CORTEX_A725:
        return 900u;

    /* Modern Little / Efficiency cores (340/900 -> 386 on 1024 scale) */
    case ARM_PART_CORTEX_A510:
    case ARM_PART_CORTEX_A520:
        return 340u;

    /* Legacy Little cores */
    case ARM_PART_CORTEX_A53:
    case ARM_PART_CORTEX_A55:
        return 300u;

    default:
        return SCHED_CAPACITY_SCALE;
    }
}

void aarch64_cpu_capacity_record_self(uint32_t cpu_id)
{
#if !defined(OS01_HOST_TEST) && !__STDC_HOSTED__
    uint32_t midr = (uint32_t)midr_el1();
    uint32_t raw = aarch64_midr_raw_capacity(midr);
    sched_cpu_capacity_set_raw(cpu_id, raw, midr);
#else
    (void)cpu_id;
#endif
}
