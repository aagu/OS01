#include <arch/random.h>
#include <string.h>

static bool fill32(bool (*read64)(uint64_t *), uint8_t out[32])
{
    uint64_t w[4];
    for (int i = 0; i < 4; i++) {
        if (!read64(&w[i])) {
            memset(w, 0, sizeof(w));
            return false;
        }
    }
    memcpy(out, w, 32);
    memset(w, 0, sizeof(w));
    return true;
}

bool arch_random_get_entropy(uint8_t out[32], arch_entropy_source_t *quality)
{
    if (!out || !quality)
        return false;

    static int cached = 0;
    static uint32_t cached_caps = 0;
    uint32_t caps;

    if (__atomic_load_n(&cached, __ATOMIC_ACQUIRE)) {
        caps = __atomic_load_n(&cached_caps, __ATOMIC_RELAXED);
    } else {
        caps = arch_random_probe_caps();
        __atomic_store_n(&cached_caps, caps, __ATOMIC_RELAXED);
        __atomic_store_n(&cached, 1, __ATOMIC_RELEASE);
    }

    /* Step 1: STRONG x 4 -> ARCH_ENTROPY_STRONG (no mixing with WEAK). */
    if ((caps & ARCH_RANDOM_CAP_STRONG) && fill32(arch_random_strong64, out)) {
        *quality = ARCH_ENTROPY_STRONG;
        return true;
    }

    /* Step 2: WEAK x 4 -> ARCH_ENTROPY_WEAK. */
    if ((caps & ARCH_RANDOM_CAP_WEAK) && fill32(arch_random_weak64, out)) {
        *quality = ARCH_ENTROPY_WEAK;
        return true;
    }

    /* Step 3: NONE — clear output buffer and fail closed. */
    memset(out, 0, 32);
    *quality = ARCH_ENTROPY_NONE;
    return false;
}

bool arch_random_get_strong(uint8_t out[32])
{
    arch_entropy_source_t q;
    if (!arch_random_get_entropy(out, &q))
        return false;
    return q == ARCH_ENTROPY_STRONG;
}
