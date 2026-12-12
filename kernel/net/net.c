// kernel/net/net.c — Thin shim over the unified ARCH-9 net layer.
//
// Pre-ARCH-9 this file owned:
//   - net_hw_init(): PCI scan, vendor match, single-instance init of
//     e1000 or virtio-net into one global `struct netif os01_netif`.
//   - net_poll_rx(): dispatch the single instance's RX into the
//     single netif (tcpip-thread context).
//   - net_lwip_init(): tcpip_init + netif_add with the single legacy
//     netif_init callback, then a static 10.0.2.15 fallback.
//
// ARCH-9 collapses all of the above into the device/lwip core
// (kernel/net/{device,lwip}.c).  The PCI drivers (kernel/driver/
// {e1000,virtio-net}.c) register their own `struct net_device`
// instances through the coordinator in kernel/device/boot.c, and the
// unified lwIP adapter publishes ONLINE state via net_service_ready().
//
// This file now exists as a translation-unit shim so existing call
// sites (kernel/arch/x86_64/cpu/sched_boot.c) keep their original symbol names.  The
// bodies are one-liners that forward to the new core APIs.

#include <net/net.h>
#include <net/device.h>
#include <net/lwip.h>
#include <net/arch/sys_arch.h>
#include <percpu/percpu.h>
#include <log/log.h>

/* RX dispatch called from the tcpip thread (see kernel/net/sys_arch.c
 * sys_arch_mbox_fetch).  Sweeps every registered card with the agreed
 * 64-packet budget.  Replaces the legacy is_virtio / e1000_poll_rx
 * dispatch. */
unsigned net_poll_rx_count(void)
{
    return net_device_poll_all_count();
}

void net_poll_rx(void)
{
    (void)net_poll_rx_count();
}

/* Bring up the unified lwIP stack.  Replaces the legacy
 * tcpip_init + netif_add + DHCP sequence; the unified adapter code
 * in kernel/net/lwip.c handles every registered net_device. */
void net_lwip_init(void)
{
    /* P3 (remove-nr-cpus §3.3.1): size lwIP's per-CPU protection state
     * by the approved CPU count before any lwIP code path runs.  The
     * pre-init early table covers the earlier single-digit boot window;
     * a failure here leaves that table in place (still sufficient for
     * the current boot gate) and is logged, not fatal. */
    if (sys_arch_protect_init(num_cpus) != 0)
        log_warn("[net] sys_arch_protect_init failed (num_cpus=%u); "
                 "keeping the early protection table\n",
                 (unsigned)num_cpus);
    net_lwip_start();
}
