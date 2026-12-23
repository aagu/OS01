/* kernel/driver/xhci_hotplug.c — Unified xHCI hotplug & HID service worker
 *
 * Arch-neutral kernel service driving xHCI Port Status Change (PSC) root-port
 * reconciliation, runtime multi-level Hub downstream port monitoring, bottom-up
 * subtree teardown, dynamic HID attach/detach, and Boot HID polling from a
 * single worker thread.
 *
 * Lock order (strict DAG):
 *   s_hid_service_lock -> ctrl->io_lock -> ctrl->psc_queue.lock (leaf)
 *   devfs_lock (leaf) is NEVER acquired while holding ctrl->io_lock or s_hid_service_lock.
 *   UDM s_registry_lock / s_class_lock are NEVER acquired under ctrl->io_lock or s_hid_service_lock.
 */
#include <driver/xhci_hotplug.h>
#include <driver/xhci.h>
#include <driver/xhci_hub.h>
#include <driver/xhci_hid.h>
#include <driver/xhci_msc.h>
#include <driver/usb_devfs.h>

extern int xhci_msc_attach_slot(struct xhci_controller *ctrl, uint8_t slot_id,
                                bool publish_runtime) __attribute__((weak));
extern void xhci_msc_detach_slot(struct xhci_controller *ctrl,
                                 uint8_t slot_id) __attribute__((weak));
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <sync/mutex.h>

#ifndef OS01_HOST_TEST
#include <arch/clocksource.h>
#include <sched/task.h>
#include <sync/wait.h>
#include <time/timer.h>
#include <arch/irq.h>
extern bool vfs_sched_ready(void);
#else
int kernel_thread_on_cpu(uint64_t (*fn)(uint64_t), uint64_t arg, unsigned cpu);
#endif

#define XHCI_HOTPLUG_WORKER_PERIOD_NS 10000000ULL  /* 10 ms */
#define XHCI_HOTPLUG_HUB_POLL_NS      200000000ULL /* 200 ms */
#define XHCI_HOTPLUG_HUB_OP_TIMEOUT   500000000ULL /* 500 ms */
#define XHCI_HOTPLUG_PUMP_BUDGET      16U

#define XHCI_PORTSC_CHANGE_BITS (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC | \
                                 XHCI_PORTSC_WRC | XHCI_PORTSC_OCC | \
                                 XHCI_PORTSC_PRC | XHCI_PORTSC_PLC | \
                                 XHCI_PORTSC_CEC)

struct xhci_hotplug_devfs_loc {
    uint8_t root_port;
    uint8_t depth;
    uint32_t route;
};

static bool s_hotplug_worker_started = false;
static uint64_t s_last_hub_poll_ns = 0;
#ifndef OS01_HOST_TEST
static wait_queue_t s_hotplug_wq;
#endif
static bool s_hotplug_wq_init = false;
static volatile uint32_t s_hotplug_irq_pending = 0;
static volatile uint32_t s_hotplug_timer_pending = 0;
static volatile uint64_t s_hotplug_irq_wakes = 0;
static volatile uint64_t s_hotplug_timer_wakes = 0;
static volatile uint64_t s_hotplug_irq_events = 0;

static void xhci_hotplug_wq_ensure_init(void)
{
    if (s_hotplug_wq_init)
        return;
#ifndef OS01_HOST_TEST
    wait_queue_init(&s_hotplug_wq);
#endif
    s_hotplug_wq_init = true;
}

void xhci_hotplug_notify_irq(struct xhci_controller *ctrl)
{
    (void)ctrl;
    __atomic_fetch_add(&s_hotplug_irq_events, 1ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&s_hotplug_irq_pending, 1U, __ATOMIC_RELEASE);
#ifndef OS01_HOST_TEST
    if (s_hotplug_wq_init)
        wait_queue_wake_all(&s_hotplug_wq);
#endif
}

void xhci_hotplug_stats_get(struct xhci_hotplug_stats *out)
{
    if (!out)
        return;
    out->irq_wakes   = __atomic_load_n(&s_hotplug_irq_wakes, __ATOMIC_RELAXED);
    out->timer_wakes = __atomic_load_n(&s_hotplug_timer_wakes, __ATOMIC_RELAXED);
    out->irq_events  = __atomic_load_n(&s_hotplug_irq_events, __ATOMIC_RELAXED);
}

uint64_t xhci_hotplug_next_wait_ns(uint64_t now_ns)
{
    if (__atomic_load_n(&s_hotplug_irq_pending, __ATOMIC_ACQUIRE) != 0U ||
        xhci_hid_has_pending_unplug())
        return 0;

    uint64_t wait_ns = UINT64_MAX;
    uint8_t nctrl = xhci_controller_count();
    for (uint8_t i = 0; i < nctrl; i++) {
        struct xhci_controller *ctrl = xhci_controller_get(i);
        if (!ctrl || !ctrl->running || ctrl->poisoned)
            continue;

        if (ctrl->irq_mode == XHCI_IRQ_MODE_POLL || !ctrl->irq_enabled) {
            if (XHCI_HOTPLUG_WORKER_PERIOD_NS < wait_ns)
                wait_ns = XHCI_HOTPLUG_WORKER_PERIOD_NS;
        }

        uint64_t psc_dl = 0;
        if (xhci_psc_next_deadline_ns(ctrl, now_ns, &psc_dl)) {
            uint64_t rem = (psc_dl > now_ns) ? (psc_dl - now_ns) : 0;
            if (rem == 0)
                return 0;
            if (rem < wait_ns)
                wait_ns = rem;
        }

        if (xhci_ctrl_has_active_hub(ctrl)) {
            uint64_t next_hub = s_last_hub_poll_ns + XHCI_HOTPLUG_HUB_POLL_NS;
            uint64_t rem = (s_last_hub_poll_ns == 0 || now_ns >= next_hub)
                           ? 0 : (next_hub - now_ns);
            if (rem == 0)
                return 0;
            if (rem < wait_ns)
                wait_ns = rem;
        }
    }
    return wait_ns;
}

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

static void xhci_hotplug_record_locs_locked(const struct xhci_controller *ctrl,
                                            const uint8_t *slots, uint8_t count,
                                            struct xhci_hotplug_devfs_loc *out_locs,
                                            uint8_t *out_cnt)
{
    uint8_t n = 0;
    for (uint8_t i = 0; i < count; i++) {
        uint8_t sid = slots[i];
        if (sid < 1 || sid > XHCI_MAX_MANAGED_SLOTS)
            continue;
        const struct xhci_slot *s = ctrl->slots[sid];
        if (!s)
            continue;
        uint8_t rp = s->loc.root_port ? s->loc.root_port : s->port_num;
        if (rp == 0)
            continue;
        out_locs[n++] = (struct xhci_hotplug_devfs_loc){
            .root_port = rp,
            .depth = s->loc.depth,
            .route = s->loc.route,
        };
    }
    *out_cnt = n;
}

static void xhci_hotplug_unregister_locs(uint8_t bus_num,
                                         const struct xhci_hotplug_devfs_loc *locs,
                                         uint8_t count)
{
    for (uint8_t i = 0; i < count; i++) {
        (void)usb_devfs_unregister_location(bus_num, locs[i].root_port,
                                            locs[i].depth, locs[i].route);
    }
}

static void xhci_hotplug_publish_new_slots(struct xhci_controller *ctrl,
                                           uint8_t bus_num,
                                           const uint8_t *new_slots,
                                           uint8_t new_cnt)
{
    /* Publish /dev/usb snapshots outside ctrl->io_lock */
    for (uint8_t i = 0; i < new_cnt; i++) {
        uint8_t sid = new_slots[i];
        if (sid < 1 || sid > XHCI_MAX_MANAGED_SLOTS)
            continue;
        bool snap_locked = false;
        if (!xhci_hotplug_try_lock_ctrl(ctrl, &snap_locked))
            continue;
        struct xhci_slot *slot = ctrl->slots[sid];
        usb_devfs_slot_t *snap = (slot && slot->active && slot->configured)
                                 ? usb_devfs_snapshot_create(bus_num, slot)
                                 : NULL;
        xhci_hotplug_unlock_ctrl(ctrl, snap_locked);
        if (snap) {
            (void)usb_devfs_register_snapshot(snap);
            usb_devfs_slot_put(snap);
        }
    }

    /* Dynamically bind Boot HID and Mass Storage interfaces on newly enumerated slots */
    for (uint8_t i = 0; i < new_cnt; i++) {
        uint8_t sid = new_slots[i];
        if (sid < 1 || sid > XHCI_MAX_MANAGED_SLOTS)
            continue;
        (void)xhci_hid_attach_slot(ctrl, sid);
        if (xhci_msc_attach_slot)
            (void)xhci_msc_attach_slot(ctrl, sid, true);
    }
}

static __attribute__((noinline)) uint8_t xhci_hotplug_detach_subtree(struct xhci_controller *ctrl,
                                           uint8_t bus_num,
                                           uint8_t subtree_root_slot,
                                           const char *reason)
{
    uint8_t victims[XHCI_MAX_MANAGED_SLOTS];
    uint8_t victim_cnt = 0;
    struct xhci_hotplug_devfs_loc locs[XHCI_MAX_MANAGED_SLOTS];
    uint8_t loc_cnt = 0;

    bool locked = false;
    if (!xhci_hotplug_try_lock_ctrl(ctrl, &locked))
        return 0;
    victim_cnt = xhci_collect_subtree_slots_locked(ctrl, subtree_root_slot,
                                                   victims, XHCI_MAX_MANAGED_SLOTS);
    xhci_hotplug_record_locs_locked(ctrl, victims, victim_cnt, locs, &loc_cnt);
    xhci_hotplug_unlock_ctrl(ctrl, locked);

    if (victim_cnt == 0)
        return 0;

    /* 1. Detach HID and MSC bindings bottom-up (outside ctrl->io_lock to preserve lock DAG). */
    for (uint8_t i = 0; i < victim_cnt; i++) {
        xhci_hid_detach_slot(ctrl, victims[i], reason);
        if (xhci_msc_detach_slot)
            xhci_msc_detach_slot(ctrl, victims[i]);
    }

    /* 2. Reclaim xHCI slots bottom-up (children disabled/freed before parent Hub). */
    uint8_t reclaimed[XHCI_MAX_MANAGED_SLOTS];
    uint8_t reclaimed_cnt = 0;
    locked = false;
    if (xhci_hotplug_try_lock_ctrl(ctrl, &locked)) {
        xhci_reclaim_subtree_locked(ctrl, subtree_root_slot,
                                    reclaimed, &reclaimed_cnt,
                                    XHCI_MAX_MANAGED_SLOTS);
        xhci_hotplug_unlock_ctrl(ctrl, locked);
    }

    /* 3. Unregister /dev/usb topology paths outside all locks. */
    xhci_hotplug_unregister_locs(bus_num, locs, loc_cnt);
    return reclaimed_cnt;
}

static __attribute__((noinline)) void xhci_hotplug_handle_port(struct xhci_controller *ctrl,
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
    uint8_t victims[XHCI_MAX_MANAGED_SLOTS];
    uint8_t victim_cnt = xhci_collect_root_port_slots_locked(ctrl, port_id,
                                                             victims,
                                                             XHCI_MAX_MANAGED_SLOTS);
    bool has_existing = (victim_cnt > 0);
    bool need_reclaim = !connected ||
                        (has_existing &&
                         (change_bits & (XHCI_PORTSC_CSC | XHCI_PORTSC_PRC | XHCI_PORTSC_WRC)) != 0);

    struct xhci_hotplug_devfs_loc locs[XHCI_MAX_MANAGED_SLOTS];
    uint8_t loc_cnt = 0;
    if (need_reclaim && victim_cnt > 0) {
        xhci_hotplug_record_locs_locked(ctrl, victims, victim_cnt, locs, &loc_cnt);
    }

    /* Release ctrl->io_lock BEFORE detaching HID, touching devfs, or re-probing. */
    xhci_hotplug_unlock_ctrl(ctrl, locked);

    if (need_reclaim && victim_cnt > 0) {
        for (uint8_t i = 0; i < victim_cnt; i++) {
            xhci_hid_detach_slot(ctrl, victims[i], "root-port-detach");
            if (xhci_msc_detach_slot)
                xhci_msc_detach_slot(ctrl, victims[i]);
        }

        uint8_t reclaimed[XHCI_MAX_MANAGED_SLOTS];
        uint8_t reclaimed_cnt = 0;
        bool relock = false;
        if (xhci_hotplug_try_lock_ctrl(ctrl, &relock)) {
            xhci_reclaim_root_port_slots_locked(ctrl, port_id,
                                                reclaimed, &reclaimed_cnt,
                                                XHCI_MAX_MANAGED_SLOTS);
            xhci_hotplug_unlock_ctrl(ctrl, relock);
        }
        if (reclaimed_cnt > 0)
            has_existing = false;

        xhci_hotplug_unregister_locs(bus_num, locs, loc_cnt);
    }

    if (connected && !has_existing) {
        uint8_t new_slots[XHCI_MAX_MANAGED_SLOTS];
        uint8_t new_cnt = 0;
        if (xhci_hub_probe_root_port(ctrl, port_id,
                                     new_slots, &new_cnt,
                                     XHCI_MAX_MANAGED_SLOTS) == 0) {
            xhci_hotplug_publish_new_slots(ctrl, bus_num, new_slots, new_cnt);
        }
    }
}

static __attribute__((noinline)) void xhci_hotplug_poll_hubs(struct xhci_controller *ctrl,
                                   uint8_t bus_num, uint64_t now_ns)
{
    if (!ctrl || !ctrl->running || ctrl->poisoned)
        return;

    /* Scan active Hubs strictly top-down (depth 0 -> 4) so disconnecting an
     * upstream Hub port immediately cascades bottom-up teardown before any
     * child Hub would be polled. */
    for (uint8_t depth = 0; depth < 5U; depth++) {
        uint8_t hubs[XHCI_MAX_MANAGED_SLOTS];
        uint8_t hub_cnt = 0;

        bool locked = false;
        if (!xhci_hotplug_try_lock_ctrl(ctrl, &locked))
            return;
        for (uint8_t sid = 1; sid <= XHCI_MAX_MANAGED_SLOTS; sid++) {
            struct xhci_slot *s = ctrl->slots[sid];
            if (!s || !s->active || !s->configured || !s->is_hub ||
                s->disabled || s->poisoned || s->hub_nports == 0 ||
                s->loc.depth != depth) {
                continue;
            }
            hubs[hub_cnt++] = sid;
        }
        xhci_hotplug_unlock_ctrl(ctrl, locked);

        for (uint8_t hi = 0; hi < hub_cnt; hi++) {
            uint8_t hub_sid = hubs[hi];
            uint8_t nports = 0;
            bool hub_ss = false;

            locked = false;
            if (!xhci_hotplug_try_lock_ctrl(ctrl, &locked))
                continue;
            struct xhci_slot *hub = ctrl->slots[hub_sid];
            if (hub && hub->active && hub->configured && hub->is_hub &&
                !hub->disabled && !hub->poisoned) {
                nports = hub->hub_nports;
                hub_ss = hub->hub_ss;
            }
            xhci_hotplug_unlock_ctrl(ctrl, locked);

            if (nports == 0 || nports > 15U)
                continue;

            for (uint8_t port = 1; port <= nports; port++) {
                uint16_t status = 0;
                uint16_t change = 0;
                uint64_t deadline = now_ns + XHCI_HOTPLUG_HUB_OP_TIMEOUT;
                if (xhci_hub_poll_port_status(ctrl, hub_sid, port,
                                              &status, &change, deadline) != 0) {
                    /* Hub likely disconnected; stop polling this Hub. */
                    break;
                }
                if (change != 0) {
                    (void)xhci_hub_clear_port_changes(ctrl, hub_sid, port,
                                                      hub_ss, change,
                                                      now_ns + XHCI_HOTPLUG_HUB_OP_TIMEOUT);
                }

                uint8_t child_sid = 0;
                bool probed = false;
                locked = false;
                if (!xhci_hotplug_try_lock_ctrl(ctrl, &locked))
                    continue;
                hub = ctrl->slots[hub_sid];
                if (!hub || !hub->active || hub->disabled || hub->poisoned) {
                    xhci_hotplug_unlock_ctrl(ctrl, locked);
                    break;
                }
                child_sid = xhci_find_child_slot_locked(ctrl, hub_sid, port);
                probed = (hub->hub_port_probed_mask & (uint16_t)(1U << port)) != 0;
                xhci_hotplug_unlock_ctrl(ctrl, locked);

                bool connected = (status & USB_PORT_STAT_CONNECTION) != 0;
                bool enabled = (status & USB_PORT_STAT_ENABLE) != 0;
                bool conn_changed = (change & USB_PORT_STAT_C_CONNECTION) != 0;

                if (child_sid != 0 && (!connected || !enabled || conn_changed)) {
                    (void)xhci_hotplug_detach_subtree(ctrl, bus_num, child_sid,
                                                      "hub-port-detach");
                    locked = false;
                    if (xhci_hotplug_try_lock_ctrl(ctrl, &locked)) {
                        if (ctrl->slots[hub_sid]) {
                            ctrl->slots[hub_sid]->hub_port_probed_mask &=
                                (uint16_t)~(1U << port);
                        }
                        xhci_hotplug_unlock_ctrl(ctrl, locked);
                    }
                    child_sid = 0;
                    probed = false;
                } else if (!connected && probed) {
                    locked = false;
                    if (xhci_hotplug_try_lock_ctrl(ctrl, &locked)) {
                        if (ctrl->slots[hub_sid]) {
                            ctrl->slots[hub_sid]->hub_port_probed_mask &=
                                (uint16_t)~(1U << port);
                        }
                        xhci_hotplug_unlock_ctrl(ctrl, locked);
                    }
                    probed = false;
                }

                if (connected && child_sid == 0 && (conn_changed || !probed)) {
                    uint8_t new_slots[XHCI_MAX_MANAGED_SLOTS];
                    uint8_t new_cnt = 0;
                    if (xhci_hub_probe_port(ctrl, hub_sid, port,
                                            new_slots, &new_cnt,
                                            XHCI_MAX_MANAGED_SLOTS) == 0 &&
                        new_cnt > 0) {
                        xhci_hotplug_publish_new_slots(ctrl, bus_num,
                                                       new_slots, new_cnt);
                    }
                }
            }
        }
    }
}

void xhci_hotplug_service_once(uint64_t now_ns)
{
    /* 1. Service bound Boot HID devices (acquires s_hid_service_lock -> ctrl->io_lock). */
    xhci_hid_service_once(now_ns);

    bool do_hub_poll = (s_last_hub_poll_ns == 0 ||
                        now_ns >= s_last_hub_poll_ns + XHCI_HOTPLUG_HUB_POLL_NS);
    if (do_hub_poll)
        s_last_hub_poll_ns = now_ns;

    /* 2. Pump event rings, reconcile debounced PSC hotplug events, and poll active Hubs. */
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

        if (do_hub_poll) {
            xhci_hotplug_poll_hubs(ctrl, bus_num, now_ns);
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

static void xhci_hotplug_timer_cb(void *data)
{
    (void)data;
    __atomic_store_n(&s_hotplug_timer_pending, 1U, __ATOMIC_RELEASE);
    if (s_hotplug_wq_init)
        wait_queue_wake_all(&s_hotplug_wq);
}

static void xhci_hotplug_wait_event(uint64_t wait_ns)
{
    if (wait_ns == 0) {
        if (__atomic_exchange_n(&s_hotplug_irq_pending, 0U, __ATOMIC_ACQ_REL) != 0U)
            __atomic_fetch_add(&s_hotplug_irq_wakes, 1ULL, __ATOMIC_RELAXED);
        return;
    }

    if (wait_ns == UINT64_MAX) {
        /* Pure IRQ-driven idle sleep: zero kernel timers armed. */
        wait_queue_arm(&s_hotplug_wq);
        if (__atomic_load_n(&s_hotplug_irq_pending, __ATOMIC_ACQUIRE) == 0U) {
            schedule();
            arch_local_irq_enable();
        }
        wait_queue_disarm_wq(&s_hotplug_wq);
        if (__atomic_exchange_n(&s_hotplug_irq_pending, 0U, __ATOMIC_ACQ_REL) != 0U)
            __atomic_fetch_add(&s_hotplug_irq_wakes, 1ULL, __ATOMIC_RELAXED);
        return;
    }

    __atomic_store_n(&s_hotplug_timer_pending, 0U, __ATOMIC_RELEASE);
    uint64_t ticks = (wait_ns + 9999999ULL) / 10000000ULL;
    if (ticks == 0)
        ticks = 1;
    struct timer *t = create_timer(xhci_hotplug_timer_cb, NULL, ticks);
    if (t)
        add_timer(t);
    wait_queue_arm(&s_hotplug_wq);
    if (__atomic_load_n(&s_hotplug_irq_pending, __ATOMIC_ACQUIRE) == 0U &&
        __atomic_load_n(&s_hotplug_timer_pending, __ATOMIC_ACQUIRE) == 0U) {
        schedule();
        arch_local_irq_enable();
    }
    wait_queue_disarm_wq(&s_hotplug_wq);
    if (t)
        destroy_timer(t);
    if (__atomic_exchange_n(&s_hotplug_irq_pending, 0U, __ATOMIC_ACQ_REL) != 0U)
        __atomic_fetch_add(&s_hotplug_irq_wakes, 1ULL, __ATOMIC_RELAXED);
    else if (__atomic_exchange_n(&s_hotplug_timer_pending, 0U, __ATOMIC_ACQ_REL) != 0U)
        __atomic_fetch_add(&s_hotplug_timer_wakes, 1ULL, __ATOMIC_RELAXED);
}
#endif

static uint64_t xhci_hotplug_worker_fn(uint64_t arg)
{
    (void)arg;
#ifndef OS01_HOST_TEST
    xhci_hotplug_wq_ensure_init();
    while (!vfs_sched_ready()) {
        xhci_hotplug_sleep_ns(XHCI_HOTPLUG_WORKER_PERIOD_NS);
    }
    for (;;) {
        uint64_t now_ns = arch_clocksource_read_ns();
        xhci_hotplug_service_once(now_ns);
        uint64_t wait_ns = xhci_hotplug_next_wait_ns(arch_clocksource_read_ns());
        xhci_hotplug_wait_event(wait_ns);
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

    xhci_hotplug_wq_ensure_init();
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
    s_last_hub_poll_ns = 0;
    s_hotplug_wq_init = false;
    s_hotplug_irq_pending = 0;
    s_hotplug_timer_pending = 0;
    s_hotplug_irq_wakes = 0;
    s_hotplug_timer_wakes = 0;
    s_hotplug_irq_events = 0;
}
#endif
