#include <arch/boot.h>
#include <percpu/percpu.h>
#include <arch/aarch64/timer.h>
#include <errno.h>

static inline uint64_t platform_get_tpidr_el1(void)
{
#if defined(OS01_HOST_TEST)
    extern uint64_t mock_a64_tpidr_el1;
    return mock_a64_tpidr_el1;
#else
    uint64_t tpidr;
    __asm__ __volatile__("mrs %0, tpidr_el1" : "=r"(tpidr));
    return tpidr;
#endif
}

static inline uint64_t platform_get_daif(void)
{
#if defined(OS01_HOST_TEST)
    extern uint64_t mock_a64_daif;
    return mock_a64_daif;
#else
    uint64_t daif;
    __asm__ __volatile__("mrs %0, daif" : "=r"(daif));
    return daif;
#endif
}

int arch_boot_contract_check_base(const char **component)
{
    if (platform_get_tpidr_el1() != (uint64_t)&percpu_data[0]) {
        if (component) *component = "tpidr_el1";
        return -EINVAL;
    }
    return 0;
}

int arch_boot_contract_check_stage(enum arch_boot_checkpoint point, const char **component)
{
    if (point == ARCH_BOOT_CHECK_RUNTIME) {
        if (platform_get_daif() & (1UL << 7)) { if (component) *component = "irq_enable"; return -EINVAL; }
        if (!aarch64_timer_config_ready()) { if (component) *component = "timer_config"; return -EAGAIN; }
        if (!aarch64_timer_local_running()) { if (component) *component = "cntp_timer"; return -EIO; }
    }
    return 0;
}
