#include <arch/boot.h>
#include <percpu/percpu.h>
#include <subsys/subsys.h>
#include <device/boot.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/pic.h>
#include <driver/pit.h>
#include <sched/accounting.h>
#include <arch/irq.h>
#include <arch/x86_64/platform/boot_irq.h>
#include <errno.h>

#if defined(OS01_HOST_TEST)
extern uint64_t mock_x86_gs_base, mock_x86_rflags;
static inline uint64_t platform_get_gs_base(void) { return mock_x86_gs_base; }
static inline uint64_t platform_get_rflags(void) { return mock_x86_rflags; }
#else
static inline uint64_t platform_get_gs_base(void)
{
    uint32_t lo, hi;
    __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000101));
    return ((uint64_t)hi << 32) | lo;
}
static inline uint64_t platform_get_rflags(void)
{
    uint64_t rflags;
    __asm__ __volatile__("pushfq; popq %0" : "=r"(rflags) :: "memory");
    return rflags;
}
#endif

int arch_boot_contract_check_base(const char **component)
{
    if (platform_get_gs_base() != (uint64_t)&percpu_data[0]) { if (component) *component = "gs_base"; return -EINVAL; }
    return 0;
}

int arch_boot_contract_check_stage(enum arch_boot_checkpoint point, const char **component)
{
    if (point == ARCH_BOOT_CHECK_DEVICES) {
        if (subsys_status("apic") != 1) { if (component) *component = "apic"; return -ENODEV; }
        if (!x86_boot_irq_runtime_opened()) { if (component) *component = "irq_runtime"; return -EBUSY; }
        int dev_res = device_boot_result();
        if (dev_res != 0) { if (component) *component = "device_result"; return dev_res; }
    } else if (point == ARCH_BOOT_CHECK_PRE_SMP) {
        if (!sched_accounting_is_ready()) { if (component) *component = "sched_accounting"; return -EAGAIN; }
        bool lapic_on = lapic_timer_local_running();
        bool pit_on = pit_started() && (ioapic_available() ? ioapic_irq_unmasked(arch_irq_isa_to_gsi(0)) : pic_irq_unmasked(0));
        if (lapic_on == pit_on) { if (component) *component = "tick_source"; return -EINVAL; }
    } else if (point == ARCH_BOOT_CHECK_RUNTIME) {
        if (!(platform_get_rflags() & (1UL << 9))) { if (component) *component = "irq_enable"; return -EINVAL; }
    }
    return 0;
}
