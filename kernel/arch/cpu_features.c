#include <arch/cpu_features.h>

uint64_t arch_cpu_features(void)
{
    static int cached = 0;
    static uint64_t cached_features = 0;

    if (__atomic_load_n(&cached, __ATOMIC_ACQUIRE))
        return __atomic_load_n(&cached_features, __ATOMIC_RELAXED);

    uint64_t feat = arch_cpu_features_probe();
    __atomic_store_n(&cached_features, feat, __ATOMIC_RELAXED);
    __atomic_store_n(&cached, 1, __ATOMIC_RELEASE);
    return feat;
}
