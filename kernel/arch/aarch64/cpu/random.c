// kernel/arch/aarch64/cpu/random.c — aarch64 硬件熵原语
//
// 降级状态机（STRONG×4 → WEAK×4 → NONE）在 kernel/arch/random.c 统一实现。
#include <arch/random.h>
#include <arch/aarch64/regs.h>   // ID_AA64ISAR0_EL1_RNDR_*

#define RNDR_RETRY_MAX 10   // ARM ARM D17.1.5

/* RNDR / RNDRRS 系统寄存器编码（ARM ARM D17.1.5 / D17.1.6）：
 *   RNDR   = S3_3_C2_C4_0  (op0=3, op1=3, CRn=2, CRm=4, op2=0)
 *   RNDRRS = S3_3_C2_C4_1  (op0=3, op1=3, CRn=2, CRm=4, op2=1)
 *
 * 成功/失败判定（ARM ARM D17.1.5 RNDR pseudocode）：
 *   成功: NZCV = 0b0000 — Z flag = 0 (`cset %w1, ne` ⇒ 1)
 *   失败: NZCV = 0b0100 — Z flag = 1 (`cset %w1, ne` ⇒ 0) */
bool arch_random_weak64(uint64_t *out)
{
    for (int i = 0; i < RNDR_RETRY_MAX; i++) {
        uint64_t v;
        uint64_t success;
        __asm__ __volatile__(
            "mrs %0, s3_3_c2_c4_0\n\t"   /* RNDR (op2=0) */
            "cset %w1, ne"              /* Z==0 (success) ⇒ 1 */
            : "=r"(v), "=r"(success)
            :
            : "cc");
        if (success) {
            *out = v;
            return true;
        }
    }
    return false;
}

bool arch_random_strong64(uint64_t *out)
{
    for (int i = 0; i < RNDR_RETRY_MAX; i++) {
        uint64_t v;
        uint64_t success;
        __asm__ __volatile__(
            "mrs %0, s3_3_c2_c4_1\n\t"   /* RNDRRS (op2=1) */
            "cset %w1, ne"              /* Z==0 (success) ⇒ 1 */
            : "=r"(v), "=r"(success)
            :
            : "cc");
        if (success) {
            *out = v;
            return true;
        }
    }
    return false;
}

uint32_t arch_random_probe_caps(void)
{
    uint64_t isar0;
    __asm__ __volatile__("mrs %0, id_aa64isar0_el1" : "=r"(isar0));
    uint64_t rndr_field = (isar0 & ID_AA64ISAR0_EL1_RNDR_MASK)
                          >> ID_AA64ISAR0_EL1_RNDR_SHIFT;
    uint32_t caps = 0;

    if (rndr_field >= 1)
        caps |= ARCH_RANDOM_CAP_WEAK;
#ifndef KERNEL_TEST_FORCE_NO_RNDRRS
    if (rndr_field == 1)   // 仅 0b0001 同时支持 RNDRRS
        caps |= ARCH_RANDOM_CAP_STRONG;
#endif

    return caps;
}
