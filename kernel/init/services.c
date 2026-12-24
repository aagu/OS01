/* kernel/init/services.c — boot services preparation and start.
 *
 * Part of BOOT-5 scheduler and services decoupling.
 */

#include <init/services.h>
#include <arch/features.h>
#include <net/net.h>
#include <log/log.h>
#include <arch/thermal.h>
#include <acpi/acpi_core.h>

__attribute__((weak)) int xhci_hotplug_start_worker(void)
{
    return 0;
}

void boot_services_prepare(void)
{
#if OS01_HAS_NET
    net_lwip_init();
#endif
}

void boot_services_start(void)
{
    int wrc = arch_thermal_start_worker();
    if (wrc != 0) {
        log_warn("[sched] thermal worker start returned %d (cached in thermal cache as READ_ERROR/WORKER_START)\n", wrc);
    }

    int hrc = xhci_hotplug_start_worker();
    if (hrc != 0) {
        log_warn("[sched] usb-hotplug worker start returned %d (optional service failed)\n", hrc);
    }

    int arc = acpi_aml_start_async();
    if (arc != 0) {
        log_warn("[sched] acpi_aml_start_async returned %d (optional service failed)\n", arc);
    }
}
