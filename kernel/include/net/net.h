// kernel/include/net/net.h — network subsystem interface (ARCH-9 shim)
#ifndef _NET_NET_H
#define _NET_NET_H

// Stage B: Post-SMP, inside task_init() after user init spawn and before sched_boot_start()
#include <stdint.h>

struct net_wake_stats {
    uint64_t irq_wakes;
    uint64_t timer_wakes;
    uint64_t irq_rx_frames;
    uint64_t timer_rx_frames;
};

void net_lwip_init(void);
void net_poll_rx(void);
unsigned net_poll_rx_count(void);
void net_wake_stats_get(struct net_wake_stats *out);

#endif // _NET_NET_H