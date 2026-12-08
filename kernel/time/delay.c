#include <time/delay.h>
#include <time/clocksource.h>
#include <arch/cpu.h>

void udelay(uint32_t us)
{
    if (us == 0)
        return;

    if (clocksource_active) {
        uint64_t start = clocksource_read_ns();
        uint64_t target = start + (uint64_t)us * 1000ULL;
        uint32_t spins = 0;
        while (clocksource_read_ns() < target) {
            arch_cpu_pause();
            if (++spins > 50000000U)
                break;
        }
        return;
    }

    /* Fallback busy-wait when clocksource is not yet calibrated. */
    volatile uint32_t spins = us * 20U;
    if (spins == 0)
        spins = 1;
    while (spins--)
        __asm__ __volatile__("" ::: "memory");
}

void mdelay(uint32_t ms)
{
    while (ms--)
        udelay(1000);
}
