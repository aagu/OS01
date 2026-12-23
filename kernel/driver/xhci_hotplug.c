/* kernel/driver/xhci_hotplug.c — Unified xHCI hotplug & HID service worker
 *
 * Arch-neutral kernel service driving both xHCI Port Status Change (PSC)
 * hotplug reconciliation and Boot HID polling from a single worker thread.
 *
 * Lock order (strict DAG):
 *   s_hid_service_lock -> ctrl->io_lock -> ctrl->psc_queue.lock (leaf)
 *   devfs_lock (leaf) is NEVER acquired while holding ctrl->io_lock.
 */
#include <driver/xhci_hotplug.h>
#include <driver/xhci.h>
#include <driver/xhci_hub.h>
#include <driver/xhci_hid.h>
#include <driver/usb_devfs.h>
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <sync/mutex.h>

#ifndef OS01_HOST_TEST
#include <arch/clocksource.h>
#include <sched/task.h>
extern bool vfs_sched_ready(void);
#else
int kernel_thread_on_cpu(uint64_t (*fn)(uint64_t), uint64_t arg, unsigned cpu);
#endif

#define XHCI_HOTPLUG_WORKER_PERIOD_NS 10000000ULL /* 10 ms */
#define XHCI_HOTPLUG_PUMP_BUDGET      16U

#define XHCI_PORTSC_CHANGE_BITS (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC | \
                                 XHCI_PORTSC_WRC | XHCI_PORTSC_OCC | \
                                 XHCI_PORTSC_PRC | XHCI_PORTSC_PLC | \
                                 XHCI_PORTSC_CEC)

static bool s_hotplug_worker_started = false;

bool xhci_hotplug_worker_started(void)
{
    return s_hotplug_worker_started;
}

static bool xhci_hotplug_try_lock_ctrl(struct xhci_controller *ctrl, bool *did_lock)
{
    *did_lock = false;
    if (!ctrl || !ctrl->io_lock_init)
        return true;
    if (!vfs_sched_ready())
        return true;
    if (!mutex_trylock(&ctrl->io_lock))
        return false;
    *did_lock = true;
    return true;
}

static void xhci_hotplug_unlock_ctrl(struct xhci_controller *ctrl, bool did_lock)
{
    if (did_lock && ctrl)
        mutex_unlock(&ctrl->io_lock);
}

static void xhci_hotplug_handle_port(struct xhci_controller *ctrl,
                                     uint8_t bus_num, uint8_t port_id,
                                     uint64_t now_ns)
{
    if (!ctrl || !ctrl->op_regs || ctrl->poisoned ||
        port_id == 0 || port_id > ctrl->max_ports)
        return;

    bool locked = false;
    if (!xhci_hotplug_try_lock_ctrl(ctrl, &locked)) {
        /* Controller is busy; re-enqueue so the PSC event is not lost. */
        xhci_psc_enqueue(ctrl, port_id, now_ns);
        return;
    }

    uint32_t portsc = xhci_read32(ctrl->op_regs + XHCI_OP_PORTSC(port_id));
    uint32_t change_bits = portsc & XHCI_PORTSC_CHANGE_BITS;
    if (change_bits != 0) {
        /* Acknowledge W1C change bits while preserving PP and leaving PED untouched. */
        uint32_t ack = (portsc & ~XHCI_PORTSC_RW1C_MASK) | change_bits;
        xhci_write32(ctrl->op_regs + XHCI_OP_PORTSC(port_id), ack);
    }

    bool connected = (portsc & XHCI_PORTSC_CCS) != 0;
    bool has_existing = false;
    for (uint8_t sid = 1; sid <= XHCI_MAX_MANAGED_SLOTS; sid++) {
        struct xhci_slot *s = ctrl->slots[sid];
        if (!s) continue;
        uint8_t rp = s->loc.root_port ? s->loc.root_port : s->port_num;
        if (rp == port_id) {
            has_existing = true;
            break;
        }
    }

    uint8_t reclaimed[XHCI_MAX_MANAGED_SLOTS];
    uint8_t reclaimed_cnt = 0;
    uint8_t unreg_ports[XHCI_MAX_MANAGED_SLOTS];
    uint8_t unreg_port_cnt = 0;
    bool need_reclaim = !connected ||
                        (has_existing &&
                         (change_bits & (XHCI_PORTSC_CSC | XHCI_PORTSC_PRC | XHCI_PORTSC_WRC)) != 0);
    if (need_reclaim) {
        for (uint8_t sid = 1; sid <= XHCI_MAX_MANAGED_SLOTS; sid++) {
            struct xhci_slot *s = ctrl->slots[sid];
            if (!s) continue;
            uint8_t rp = s->loc.root_port ? s->loc.root_port : s->port_num;
            if (rp != port_id || s->port_num == 0) continue;
            bool seen = false;
            for (uint8_t j = 0; j < unreg_port_cnt; j++) {
                if (unreg_ports[j] == s->port_num) { seen = true; break; }
            }
            if (!seen && unreg_port_cnt < XHCI_MAX_MANAGED_SLOTS)
                unreg_ports[unreg_port_cnt++] = s->port_num;
        }
        xhci_reclaim_root_port_slots_locked(ctrl, port_id,
                                            reclaimed, &reclaimed_cnt,
                                            XHCI_MAX_MANAGED_SLOTS);
        if (reclaimed_cnt > 0)
            has_existing = false;
    }

    /* Release ctrl->io_lock BEFORE touching devfs or re-probing. */
    xhci_hotplug_unlock_ctrl(ctrl, locked);

    for (uint8_t i = 0; i < unreg_port_cnt; i++) {
        usb_devfs_unregister_slot(bus_num, unreg_ports[i]);
    }

    if (connected && !has_existing) {
        uint8_t new_slots[XHCI_MAX_MANAGED_SLOTS];
        uint8_t new_cnt = 0;
        if (xhci_hub_probe_root_port(ctrl, port_id,
                                     new_slots, &new_cnt,
                                     XHCI_MAX_MANAGED_SLOTS) == 0) {
            for (uint8_t i = 0; i < new_cnt; i++) {
                uint8_t sid = new_slots[i];
                if (sid < 1 || sid > XHCI_MAX_MANAGED_SLOTS)
                    continue;
                bool snap_locked = false;
                if (!xhci_hotplug_try_lock_ctrl(ctrl, &snap_locked))
                    continue;
                struct xhci_slot *slot = ctrl->slots[sid];
                usb_devfs_slot_t *snap = slot ? usb_devfs_snapshot_create(bus_num, slot) : NULL;
                xhci_hotplug_unlock_ctrl(ctrl, snap_locked);
                if (snap) {
                    (void)usb_devfs_register_snapshot(snap);
                    usb_devfs_slot_put(snap);
                }
            }
        }
    }
}

void xhci_hotplug_service_once(uint64_t now_ns)
{
    /* 1. Service bound Boot HID devices (acquires s_hid_service_lock -> ctrl->io_lock). */
    xhci_hid_service_once(now_ns);

    /* 2. Pump event rings and reconcile debounced PSC hotplug events per controller. */
    uint8_t nctrl = xhci_controller_count();
    for (uint8_t c_idx = 0; c_idx < nctrl; c_idx++) {
        struct xhci_controller *ctrl = xhci_controller_get(c_idx);
        if (!ctrl || !ctrl->running || ctrl->poisoned)
            continue;

        bool pump_locked = false;
        if (xhci_hotplug_try_lock_ctrl(ctrl, &pump_locked)) {
            (void)xhci_intr_in_pump_locked(ctrl, XHCI_HOTPLUG_PUMP_BUDGET);
            xhci_hotplug_unlock_ctrl(ctrl, pump_locked);
        }

        uint8_t bus_num = (uint8_t)(c_idx + 1U);
        for (uint8_t iter = 0; iter < XHCI_PSC_QUEUE_CAP; iter++) {
            uint8_t port_id = 0;
            bool overflow_rescan = false;
            if (!xhci_psc_dequeue_ready(ctrl, now_ns, &port_id, &overflow_rescan))
                break;

            if (overflow_rescan) {
                for (uint32_t p = 1; p <= ctrl->max_ports; p++) {
                    xhci_hotplug_handle_port(ctrl, bus_num, (uint8_t)p, now_ns);
                }
                break;
            }

            if (port_id >= 1 && port_id <= ctrl->max_ports) {
                xhci_hotplug_handle_port(ctrl, bus_num, port_id, now_ns);
            }
        }
    }
}

#ifndef OS01_HOST_TEST
static bool xhci_hotplug_wake_check(struct task_struct *waiter)
{
    return arch_clocksource_read_ns() >= waiter->wakeup_ns;
}

static void xhci_hotplug_sleep_ns(uint64_t duration_ns)
{
    uint64_t target_ns = arch_clocksource_read_ns() + duration_ns;
    current->wakeup_ns = target_ns;
    do {
        blocker_wait(xhci_hotplug_wake_check, BLOCKER_NANOSLEEP, false);
    } while (arch_clocksource_read_ns() < target_ns);
    current->wakeup_ns = 0;
}
#endif

static uint64_t xhci_hotplug_worker_fn(uint64_t arg)
{
    (void)arg;
#ifndef OS01_HOST_TEST
    while (!vfs_sched_ready()) {
        xhci_hotplug_sleep_ns(XHCI_HOTPLUG_WORKER_PERIOD_NS);
    }
    for (;;) {
        uint64_t now_ns = arch_clocksource_read_ns();
        xhci_hotplug_service_once(now_ns);
        xhci_hotplug_sleep_ns(XHCI_HOTPLUG_WORKER_PERIOD_NS);
    }
#endif
    return 0;
}

int xhci_hotplug_start_worker(void)
{
    if (s_hotplug_worker_started)
        return 0;
    if (xhci_controller_count() == 0 &&
        !xhci_hid_has_bound_devices() &&
        !xhci_hid_has_pending_unplug())
        return 0;

    int pid = kernel_thread_on_cpu(xhci_hotplug_worker_fn, 0, 0);
    if (pid < 0) {
        log_warn("[xhci-hotplug] failed to start BSP worker (rc=%d)\n", pid);
        return pid;
    }
    s_hotplug_worker_started = true;
    log_info("[xhci-hotplug] BSP worker started, pid=%d\n", pid);
    return 0;
}

#ifdef OS01_HOST_TEST
void xhci_hotplug__test_reset(void)
{
    s_hotplug_worker_started = false;
}
#endif
