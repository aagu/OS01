#include <memory/aslr.h>
#include <arch/user_layout.h>
#include <random/random.h>
#include <sched/task.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>

_Static_assert((ARCH_USER_MMAP_RND_BASE & 0xFFFULL) == 0,
               "ASLR mmap base must be 4 KiB aligned");
_Static_assert(ARCH_USER_MMAP_RND_BITS >= 20U && ARCH_USER_MMAP_RND_BITS <= 32U,
               "ASLR mmap entropy width out of supported range");
_Static_assert(ARCH_USER_MMAP_RND_END > ARCH_USER_MMAP_RND_BASE,
               "ASLR mmap window must not wrap");

_Static_assert((ARCH_USER_STACK_RND_BASE & ((UINT64_C(1) << ARCH_USER_STACK_RND_SHIFT) - 1U)) == 0,
               "ASLR stack base must match slot alignment");
_Static_assert(ARCH_USER_STACK_RND_BITS >= 12U && ARCH_USER_STACK_RND_BITS <= 24U,
               "ASLR stack entropy width out of supported range");
_Static_assert(ARCH_USER_STACK_RND_END > ARCH_USER_STACK_RND_BASE,
               "ASLR stack window must not wrap");

_Static_assert(ARCH_USER_PIE_LINK_END > 0 && (ARCH_USER_PIE_LINK_END & 0xFFFULL) == 0,
               "PIE link end must be nonzero and 4 KiB aligned");
_Static_assert(ARCH_USER_PIE_BIAS_BASE >= ARCH_USER_MIN_ADDR &&
               (ARCH_USER_PIE_BIAS_BASE & 0xFFFULL) == 0,
               "PIE bias base must be >= MIN_ADDR and 4 KiB aligned");
_Static_assert(ARCH_USER_PIE_BIAS_BITS == 16U &&
               ARCH_USER_PIE_BIAS_END > ARCH_USER_PIE_BIAS_BASE,
               "PIE bias window invalid");
_Static_assert((ARCH_USER_INTERP_BIAS_BASE & 0xFFFULL) == 0 &&
               ARCH_USER_INTERP_BIAS_END > ARCH_USER_INTERP_BIAS_BASE &&
               ARCH_USER_INTERP_BIAS_BITS > 0U &&
               ARCH_USER_INTERP_BIAS_BITS <= 24U,
               "ASLR interpreter bias window invalid");

static void aslr_wipe_bytes(uint8_t *buf, size_t len)
{
    volatile uint8_t *p = buf;
    for (size_t i = 0; i < len; i++)
        p[i] = 0;
}

static int aslr_sample_strong_u64(uint64_t *out_raw)
{
    uint8_t entropy[32];
    if (!kernel_random_get_strong(entropy)) {
        /* WEAK fallback paths may have written DRBG bytes into entropy[]. */
        aslr_wipe_bytes(entropy, sizeof(entropy));
        return -EAGAIN;
    }

    uint64_t raw = 0;
    for (size_t i = 0; i < 8; i++)
        raw |= ((uint64_t)entropy[i]) << (i * 8U);

    aslr_wipe_bytes(entropy, sizeof(entropy));
    *out_raw = raw;
    return 0;
}

uint64_t aslr_derive_mmap_base(uint64_t raw_entropy)
{
    uint64_t mask = (UINT64_C(1) << ARCH_USER_MMAP_RND_BITS) - 1U;
    return ARCH_USER_MMAP_RND_BASE + ((raw_entropy & mask) << 12U);
}

int aslr_init_mmap_base(mm_t *mm)
{
    if (!mm)
        return -EINVAL;

    uint64_t raw = 0;
    int rc = aslr_sample_strong_u64(&raw);
    if (rc != 0)
        return rc;

    mm->mmap_base = aslr_derive_mmap_base(raw);
    return 0;
}

uint64_t aslr_derive_stack_base(uint64_t raw_entropy)
{
    uint64_t mask = (UINT64_C(1) << ARCH_USER_STACK_RND_BITS) - 1U;
    return ARCH_USER_STACK_RND_BASE + ((raw_entropy & mask) << ARCH_USER_STACK_RND_SHIFT);
}

int aslr_init_stack_base(mm_t *mm)
{
    if (!mm)
        return -EINVAL;

    uint64_t raw = 0;
    int rc = aslr_sample_strong_u64(&raw);
    if (rc != 0)
        return rc;

    mm->start_stack = aslr_derive_stack_base(raw);
    return 0;
}

int aslr_get_pie_bias(uint64_t *out_bias)
{
    if (!out_bias)
        return -EINVAL;

    uint64_t raw = 0;
    int rc = aslr_sample_strong_u64(&raw);
    if (rc != 0)
        return rc;

    uint64_t mask = (UINT64_C(1) << ARCH_USER_PIE_BIAS_BITS) - 1U;
    *out_bias = ARCH_USER_PIE_BIAS_BASE + ((raw & mask) << 12U);
    return 0;
}

int aslr_get_interp_bias(uint64_t *out_bias)
{
    return aslr_get_bias_window(out_bias,
                                ARCH_USER_INTERP_BIAS_BASE,
                                ARCH_USER_INTERP_BIAS_BITS);
}

int aslr_get_bias_window(uint64_t *out_bias, uint64_t base, uint32_t bits)
{
    if (!out_bias || base == 0 || (base & 0xFFFULL) != 0 ||
        bits == 0 || bits > 24U)
        return -EINVAL;

    uint64_t raw = 0;
    int rc = aslr_sample_strong_u64(&raw);
    if (rc != 0)
        return rc;

    uint64_t mask = (UINT64_C(1) << bits) - 1U;
    *out_bias = base + ((raw & mask) << 12U);
    return 0;
}
