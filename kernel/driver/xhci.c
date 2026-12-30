/* kernel/driver/xhci.c — xHCI Host Controller Driver (Phase 1) */
#include <driver/xhci.h>
#include <driver/xhci_hub.h>
#include <arch/clocksource.h>
#ifndef OS01_HOST_TEST
#include <time/timer.h>
#include <sched/task.h>
#include <arch/irq.h>
#endif
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <errno.h>
#include <string.h>
#include <arch/cpu.h>
#include <time/delay.h>

#ifndef OS01_HOST_TEST
#include <fs/vfs.h>
#else
__attribute__((weak)) uint64_t arch_clocksource_read_ns(void) { return 0; }
#endif

#define XHCI_TIMEOUT_LOOPS 500000

#define XHCI_MAX_CONTROLLERS 16
static struct xhci_controller *s_xhci_controllers[XHCI_MAX_CONTROLLERS];
static uint8_t s_xhci_controller_count = 0;

static inline void xhci_dma_wmb(void)
{
    __sync_synchronize();
}

static inline bool xhci_lock(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->io_lock_init) return false;
    bool take = vfs_sched_ready();
    if (take) {
        mutex_lock(&ctrl->io_lock);
    }
    return take;
}

static inline void xhci_unlock(struct xhci_controller *ctrl, bool locked)
{
    if (locked && ctrl) {
        mutex_unlock(&ctrl->io_lock);
    }
}

static int xhci_ring_enqueue_trb(const struct xhci_controller *ctrl,
                                 const struct xhci_dma_buf *ring_buf,
                                 uint32_t *enqueue, uint8_t *cycle,
                                 const struct xhci_trb *trb, uint64_t *out_trb_bus)
{
    if (!ring_buf || !ring_buf->cpu || !ring_buf->bus || !enqueue || !cycle || !trb)
        return -EINVAL;

    struct xhci_trb *ring_virt = (struct xhci_trb *)ring_buf->cpu;

    if (*enqueue == XHCI_TRB_RING_SIZE - 1) {
        struct xhci_trb *link = &ring_virt[XHCI_TRB_RING_SIZE - 1];
        link->control &= ~(1U << 4); /* Link CH=0 */
        if (*cycle) {
            link->control |= XHCI_TRB_CYCLE_BIT;
        } else {
            link->control &= ~XHCI_TRB_CYCLE_BIT;
        }
        xhci_dma_wmb();
        xhci_dma_sync(ctrl, ring_buf,
                      (XHCI_TRB_RING_SIZE - 1U) * sizeof(struct xhci_trb),
                      sizeof(struct xhci_trb), XHCI_DMA_TO_DEVICE);
        *cycle ^= 1;
        *enqueue = 0;
    }

    uint32_t idx = *enqueue;
    struct xhci_trb *dst = &ring_virt[idx];
    dst->parameter = trb->parameter;
    dst->status = trb->status;
    xhci_dma_sync(ctrl, ring_buf, (size_t)idx * sizeof(struct xhci_trb),
                  offsetof(struct xhci_trb, control), XHCI_DMA_TO_DEVICE);
    xhci_dma_wmb();
    dst->control = (trb->control & ~XHCI_TRB_CYCLE_BIT) |
                   (*cycle ? XHCI_TRB_CYCLE_BIT : 0);
    xhci_dma_sync(ctrl, ring_buf, (size_t)idx * sizeof(struct xhci_trb) + offsetof(struct xhci_trb, control),
                  sizeof(uint32_t), XHCI_DMA_TO_DEVICE);

    if (out_trb_bus) {
        *out_trb_bus = ring_buf->bus + (uint64_t)idx * sizeof(struct xhci_trb);
    }
    *enqueue = idx + 1;
    return 0;
}

#ifdef OS01_HOST_TEST
__attribute__((weak))
#endif
uint8_t xhci_controller_count(void)
{
    return s_xhci_controller_count;
}

#ifdef OS01_HOST_TEST
__attribute__((weak))
#endif
struct xhci_controller *xhci_controller_get(uint8_t index)
{
    if (index >= s_xhci_controller_count) return NULL;
    return s_xhci_controllers[index];
}

void xhci_psc_queue_init(struct xhci_controller *ctrl)
{
    if (!ctrl) return;
    memset(&ctrl->psc_queue, 0, sizeof(ctrl->psc_queue));
    spin_init(&ctrl->psc_queue.lock);
    ctrl->psc_queue.lock_init = true;
}

static inline void xhci_psc_ensure_lock_init(struct xhci_controller *ctrl)
{
    if (!ctrl->psc_queue.lock_init) {
        spin_init(&ctrl->psc_queue.lock);
        ctrl->psc_queue.lock_init = true;
    }
}

void xhci_psc_enqueue(struct xhci_controller *ctrl, uint8_t port_id, uint64_t now_ns)
{
    if (!ctrl || port_id == 0) return;
    xhci_psc_ensure_lock_init(ctrl);

    uint64_t flags = spin_lock_irqsave(&ctrl->psc_queue.lock);
    struct xhci_psc_queue *q = &ctrl->psc_queue;

    /* Coalesce repeated PSC events for the same port: refresh debounce timer. */
    for (uint8_t i = 0; i < q->count; i++) {
        uint8_t idx = (uint8_t)((q->head + i) % XHCI_PSC_QUEUE_CAP);
        if (q->items[idx].port_id == port_id) {
            q->items[idx].timestamp_ns = now_ns;
            spin_unlock_irqrestore(&q->lock, flags);
            return;
        }
    }

    if (q->count >= XHCI_PSC_QUEUE_CAP) {
        q->overflow_rescan = true;
        spin_unlock_irqrestore(&q->lock, flags);
        return;
    }

    q->items[q->tail].port_id = port_id;
    q->items[q->tail].timestamp_ns = now_ns;
    q->tail = (uint8_t)((q->tail + 1U) % XHCI_PSC_QUEUE_CAP);
    q->count++;
    spin_unlock_irqrestore(&q->lock, flags);
}

bool xhci_psc_next_deadline_ns(struct xhci_controller *ctrl, uint64_t now_ns,
                               uint64_t *out_deadline_ns)
{
    if (!ctrl || !out_deadline_ns)
        return false;
    xhci_psc_ensure_lock_init(ctrl);
    uint64_t flags = spin_lock_irqsave(&ctrl->psc_queue.lock);
    struct xhci_psc_queue *q = &ctrl->psc_queue;
    if (q->overflow_rescan) {
        spin_unlock_irqrestore(&q->lock, flags);
        *out_deadline_ns = now_ns;
        return true;
    }
    if (q->count == 0) {
        spin_unlock_irqrestore(&q->lock, flags);
        return false;
    }
    uint64_t earliest = UINT64_MAX;
    for (uint8_t i = 0; i < q->count; i++) {
        uint8_t idx = (uint8_t)((q->head + i) % XHCI_PSC_QUEUE_CAP);
        uint64_t dl = q->items[idx].timestamp_ns + XHCI_PSC_DEBOUNCE_NS;
        if (dl < earliest)
            earliest = dl;
    }
    spin_unlock_irqrestore(&q->lock, flags);
    *out_deadline_ns = earliest;
    return true;
}

bool xhci_ctrl_has_active_hub(const struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->running || ctrl->poisoned)
        return false;
    for (uint8_t s = 1; s <= XHCI_MAX_MANAGED_SLOTS; s++) {
        const struct xhci_slot *slot = ctrl->slots[s];
        if (slot && slot->active && slot->configured && !slot->disabled &&
            !slot->poisoned && slot->is_hub && slot->hub_nports > 0)
            return true;
    }
    return false;
}

__attribute__((weak)) void xhci_hotplug_notify_irq(struct xhci_controller *ctrl)
{
    (void)ctrl;
}

static void xhci_event_wq_ensure_init(struct xhci_controller *ctrl)
{
    if (!ctrl || ctrl->event_wq_init)
        return;
#ifndef OS01_HOST_TEST
    wait_queue_init(&ctrl->event_wq);
#endif
    ctrl->event_wq_init = true;
}

const char *xhci_irq_mode_name(enum xhci_irq_mode mode)
{
    switch (mode) {
    case XHCI_IRQ_MODE_MSIX:     return "msix";
    case XHCI_IRQ_MODE_MSI:      return "msi";
    case XHCI_IRQ_MODE_INTX:     return "intx";
    case XHCI_IRQ_MODE_PLATFORM: return "platform";
    case XHCI_IRQ_MODE_POLL:
    default:                     return "poll";
    }
}

int xhci_irq_enable(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->op_regs || !ctrl->rt_regs)
        return -EINVAL;
    if (ctrl->irq_mode == XHCI_IRQ_MODE_POLL)
        return 0;
    xhci_event_wq_ensure_init(ctrl);
    volatile uint8_t *ir0 = ctrl->rt_regs + 0x20;
    /* Clear any stale pending interrupt flags before unmasking. */
    uint32_t sts = xhci_read32(ctrl->op_regs + XHCI_OP_USBSTS);
    if (sts & XHCI_STS_EINT)
        xhci_write32(ctrl->op_regs + XHCI_OP_USBSTS, XHCI_STS_EINT);
    xhci_write32(ir0 + XHCI_INTR_IMOD, XHCI_IMOD_DEFAULT);
    xhci_write32(ir0 + XHCI_INTR_IMAN, XHCI_IMAN_IP | XHCI_IMAN_IE);
    uint32_t cmd = xhci_read32(ctrl->op_regs + XHCI_OP_USBCMD);
    cmd |= XHCI_CMD_INTE;
    xhci_write32(ctrl->op_regs + XHCI_OP_USBCMD, cmd);
    ctrl->irq_enabled = true;
    ctrl->irq_silent_misses = 0;
    return 0;
}

void xhci_irq_disable(struct xhci_controller *ctrl)
{
    if (!ctrl)
        return;
    ctrl->irq_enabled = false;
    if (ctrl->op_regs) {
        uint32_t cmd = xhci_read32(ctrl->op_regs + XHCI_OP_USBCMD);
        if (cmd & XHCI_CMD_INTE)
            xhci_write32(ctrl->op_regs + XHCI_OP_USBCMD, cmd & ~XHCI_CMD_INTE);
    }
    if (ctrl->rt_regs) {
        volatile uint8_t *ir0 = ctrl->rt_regs + 0x20;
        xhci_write32(ir0 + XHCI_INTR_IMAN, XHCI_IMAN_IP);
    }
}

bool xhci_irq_handle(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->op_regs || !ctrl->rt_regs || ctrl->poisoned)
        return false;
    volatile uint8_t *ir0 = ctrl->rt_regs + 0x20;
    uint32_t sts = xhci_read32(ctrl->op_regs + XHCI_OP_USBSTS);
    uint32_t iman = xhci_read32(ir0 + XHCI_INTR_IMAN);
    bool pending = ((sts & XHCI_STS_EINT) != 0U) || ((iman & XHCI_IMAN_IP) != 0U);
    if (ctrl->irq_mode == XHCI_IRQ_MODE_INTX && !pending)
        return false;
    if (sts & XHCI_STS_EINT)
        xhci_write32(ctrl->op_regs + XHCI_OP_USBSTS, XHCI_STS_EINT);
    if (ctrl->irq_enabled)
        xhci_write32(ir0 + XHCI_INTR_IMAN, XHCI_IMAN_IP | XHCI_IMAN_IE);
    else if (iman & XHCI_IMAN_IP)
        xhci_write32(ir0 + XHCI_INTR_IMAN, XHCI_IMAN_IP);
    __atomic_fetch_add(&ctrl->irq_count, 1ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&ctrl->irq_pending, 1U, __ATOMIC_RELEASE);
#ifndef OS01_HOST_TEST
    if (ctrl->event_wq_init)
        wait_queue_wake_all(&ctrl->event_wq);
#endif
    xhci_hotplug_notify_irq(ctrl);
    return true;
}

void xhci_irq_fallback_to_poll(struct xhci_controller *ctrl, const char *reason)
{
    if (!ctrl || ctrl->irq_mode == XHCI_IRQ_MODE_POLL)
        return;
    const char *old_mode = xhci_irq_mode_name(ctrl->irq_mode);
    (void)old_mode;
    xhci_irq_disable(ctrl);
    ctrl->irq_mode = XHCI_IRQ_MODE_POLL;
    ctrl->poll_fallback_count++;
    ctrl->irq_silent_misses = 0;
    log_warn("[xhci] %s IRQ (%s) demoted to polling (%s, fallbacks=%u)\n",
             xhci_ctrl_loc(ctrl), old_mode, reason ? reason : "anomaly",
             ctrl->poll_fallback_count);
#ifndef OS01_HOST_TEST
    if (ctrl->event_wq_init)
        wait_queue_wake_all(&ctrl->event_wq);
#endif
    xhci_hotplug_notify_irq(ctrl);
}

bool xhci_irq_note_silent_event(struct xhci_controller *ctrl)
{
    if (!ctrl || ctrl->irq_mode == XHCI_IRQ_MODE_POLL)
        return false;
    ctrl->irq_silent_misses++;
    if (ctrl->irq_silent_misses >= XHCI_IRQ_SILENT_FALLBACK_THRESHOLD) {
        xhci_irq_fallback_to_poll(ctrl, "silent-irq");
        return true;
    }
    return false;
}

#ifndef OS01_HOST_TEST
struct xhci_event_wait_timer {
    wait_queue_t *wq;
    volatile uint32_t fired;
};

static void xhci_event_wait_timer_cb(void *data)
{
    struct xhci_event_wait_timer *wt = (struct xhci_event_wait_timer *)data;
    if (!wt)
        return;
    __atomic_store_n(&wt->fired, 1U, __ATOMIC_RELEASE);
    if (wt->wq)
        wait_queue_wake_all(wt->wq);
}

static bool xhci_can_sleep_irq(const struct xhci_controller *ctrl)
{
    return ctrl && ctrl->irq_mode != XHCI_IRQ_MODE_POLL && ctrl->irq_enabled &&
           ctrl->event_wq_init && vfs_sched_ready() && current && current->pid != 0;
}

/* Sleep up to wait_ms waiting for an xHCI IRQ on ctrl->event_wq.
 * Returns true if woken by an IRQ, false if woken by safety timer. */
static bool xhci_wait_irq_window(struct xhci_controller *ctrl, uint64_t wait_ns)
{
    if (__atomic_exchange_n(&ctrl->irq_pending, 0U, __ATOMIC_ACQ_REL) != 0U)
        return true;
    uint64_t ticks = (wait_ns + 9999999ULL) / 10000000ULL;
    if (ticks == 0)
        ticks = 1;
    if (ticks > 5)
        ticks = 5; /* cap at 50ms per safety window */
    struct xhci_event_wait_timer wt = { .wq = &ctrl->event_wq, .fired = 0 };
    struct timer *t = create_timer(xhci_event_wait_timer_cb, &wt, ticks);
    if (t)
        add_timer(t);
    wait_queue_arm(&ctrl->event_wq);
    if (__atomic_load_n(&ctrl->irq_pending, __ATOMIC_ACQUIRE) == 0U &&
        __atomic_load_n(&wt.fired, __ATOMIC_ACQUIRE) == 0U) {
        schedule();
        arch_local_irq_enable();
    }
    wait_queue_disarm_wq(&ctrl->event_wq);
    if (t)
        destroy_timer(t);
    return __atomic_exchange_n(&ctrl->irq_pending, 0U, __ATOMIC_ACQ_REL) != 0U;
}
#endif

bool xhci_psc_dequeue_ready(struct xhci_controller *ctrl, uint64_t now_ns,
                            uint8_t *out_port_id, bool *out_overflow_rescan)
{
    if (out_port_id) *out_port_id = 0;
    if (out_overflow_rescan) *out_overflow_rescan = false;
    if (!ctrl) return false;
    xhci_psc_ensure_lock_init(ctrl);

    uint64_t flags = spin_lock_irqsave(&ctrl->psc_queue.lock);
    struct xhci_psc_queue *q = &ctrl->psc_queue;

    if (q->overflow_rescan) {
        q->overflow_rescan = false;
        q->head = 0;
        q->tail = 0;
        q->count = 0;
        if (out_overflow_rescan) *out_overflow_rescan = true;
        spin_unlock_irqrestore(&q->lock, flags);
        return true;
    }

    for (uint8_t i = 0; i < q->count; i++) {
        uint8_t idx = (uint8_t)((q->head + i) % XHCI_PSC_QUEUE_CAP);
        uint64_t ts = q->items[idx].timestamp_ns;
        if (now_ns >= ts && (now_ns - ts) >= XHCI_PSC_DEBOUNCE_NS) {
            uint8_t port_id = q->items[idx].port_id;
            /* Compact ring by shifting [i+1..count-1] left by one slot. */
            for (uint8_t j = i; (uint8_t)(j + 1U) < q->count; j++) {
                uint8_t dst = (uint8_t)((q->head + j) % XHCI_PSC_QUEUE_CAP);
                uint8_t src = (uint8_t)((q->head + j + 1U) % XHCI_PSC_QUEUE_CAP);
                q->items[dst] = q->items[src];
            }
            q->count--;
            q->tail = (uint8_t)((q->head + q->count) % XHCI_PSC_QUEUE_CAP);
            if (out_port_id) *out_port_id = port_id;
            spin_unlock_irqrestore(&q->lock, flags);
            return true;
        }
    }

    spin_unlock_irqrestore(&q->lock, flags);
    return false;
}

/* Range validation lives in xhci_dma_addr_ok() (kernel/driver/xhci_dma.c). */

int xhci_parse_capabilities(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->mmio_virt) return -EINVAL;
    if (ctrl->mmio_len == 0)
        ctrl->mmio_len = 0x1000;

    /* Read CAPLENGTH and HCIVERSION via a single 32-bit MMIO read: some ARM64
     * xHCI controllers (e.g. CIX Sky1) fault or hang on sub-word MMIO reads. */
    uint32_t cap0 = xhci_read32(ctrl->mmio_virt + XHCI_CAP_CAPLENGTH);
    ctrl->cap_length = (uint8_t)(cap0 & 0xFFU);
    ctrl->hci_version = (uint16_t)((cap0 >> 16) & 0xFFFFU);

    uint32_t hcsparams1 = xhci_read32(ctrl->mmio_virt + XHCI_CAP_HCSPARAMS1);
    ctrl->max_slots = hcsparams1 & 0xFF;
    ctrl->max_intrs = (hcsparams1 >> 8) & 0x7FF;
    ctrl->max_ports = (hcsparams1 >> 24) & 0xFF;

    uint32_t hcsparams2 = xhci_read32(ctrl->mmio_virt + XHCI_CAP_HCSPARAMS2);
    ctrl->max_scratchpads = (((hcsparams2 >> 21) & 0x1F) << 5) | ((hcsparams2 >> 27) & 0x1F);

    uint32_t hccparams1 = xhci_read32(ctrl->mmio_virt + XHCI_CAP_HCCPARAMS1);
    ctrl->csz = (hccparams1 >> 2) & 1;
    ctrl->ac64 = (hccparams1 & 1U) != 0;
    ctrl->ac64_valid = true;

    ctrl->dboff = xhci_read32(ctrl->mmio_virt + XHCI_CAP_DBOFF) & ~0x03U;
    ctrl->rtsoff = xhci_read32(ctrl->mmio_virt + XHCI_CAP_RTSOFF) & ~0x1FU;

    if (ctrl->cap_length < 0x20 ||
        (uint64_t)ctrl->cap_length + 0x400ULL + (uint64_t)ctrl->max_ports * 0x10ULL > ctrl->mmio_len) {
        log_err("[xhci] operational/port registers exceed mapped aperture (%lu)\n",
                (unsigned long)ctrl->mmio_len);
        return -EIO;
    }
    uint64_t intr_end = (uint64_t)ctrl->rtsoff + 0x20ULL +
                        (ctrl->max_intrs ? (uint64_t)ctrl->max_intrs * 0x20ULL : 0x20ULL);
    uint64_t db_end = (uint64_t)ctrl->dboff + ((uint64_t)ctrl->max_slots + 1ULL) * 4ULL;
    if (ctrl->rtsoff < 0x20 || intr_end > ctrl->mmio_len ||
        ctrl->dboff < 0x20 || db_end > ctrl->mmio_len) {
        log_err("[xhci] runtime/doorbell registers exceed mapped aperture\n");
        return -EIO;
    }

    ctrl->op_regs = ctrl->mmio_virt + ctrl->cap_length;
    ctrl->rt_regs = ctrl->mmio_virt + ctrl->rtsoff;
    ctrl->db_regs = ctrl->mmio_virt + ctrl->dboff;

    if (ctrl->max_scratchpads > (4096U / sizeof(uint64_t))) {
        log_warn("[xhci] scratchpad buffers requested (%u) exceed 1-page array limit\n",
                 ctrl->max_scratchpads);
        return -ENOTSUP;
    }

    return xhci_parse_ext_caps(ctrl, hccparams1);
}

int xhci_parse_ext_caps(struct xhci_controller *ctrl, uint32_t hccparams1)
{
    if (!ctrl || !ctrl->mmio_virt) return -EINVAL;

    ctrl->has_legsup = false;
    ctrl->legsup_offset = 0;
    memset(ctrl->port_proto, 0, sizeof(ctrl->port_proto));
    memset(ctrl->psi_speed_class, 0, sizeof(ctrl->psi_speed_class));
    memset(ctrl->proto_caps, 0, sizeof(ctrl->proto_caps));
    ctrl->num_proto_caps = 0;
    memset(ctrl->port_cap_idx, 0, sizeof(ctrl->port_cap_idx));

    uint32_t xecp = (hccparams1 >> 16) & 0xFFFFU;
    if (xecp == 0)
        return 0;

    uint64_t off = (uint64_t)xecp << 2;
    uint64_t max_steps = ctrl->mmio_len / 4;
    while (off != 0) {
        if (max_steps-- == 0 || off + 4 > ctrl->mmio_len) {
            log_err("[xhci] xECP capability offset 0x%lx outside aperture\n",
                    (unsigned long)off);
            return -EIO;
        }
        uint32_t cap = xhci_read32(ctrl->mmio_virt + off);
        uint8_t cap_id = cap & 0xFFU;
        uint8_t next_dw = (cap >> 8) & 0xFFU;

        if (cap_id == XHCI_EXT_CAP_LEGACY) {
            if (off + 8 > ctrl->mmio_len)
                return -EIO;
            ctrl->has_legsup = true;
            ctrl->legsup_offset = (uint32_t)off;
        } else if (cap_id == XHCI_EXT_CAP_PROTOCOL) {
            if (off + 16 > ctrl->mmio_len)
                return -EIO;
            uint8_t rev_major = (cap >> 24) & 0xFFU;
            uint8_t rev_minor = (cap >> 16) & 0xFFU;
            uint32_t dw2 = xhci_read32(ctrl->mmio_virt + off + 8);
            uint8_t port_off = dw2 & 0xFFU;
            uint8_t port_cnt = (dw2 >> 8) & 0xFFU;
            uint8_t psic = (dw2 >> 28) & 0x0FU;
            if (off + 16 + (uint64_t)psic * 4ULL > ctrl->mmio_len)
                return -EIO;

            struct xhci_proto_cap *pcap = NULL;
            uint8_t cap_idx = 0;
            if (ctrl->num_proto_caps < XHCI_MAX_PROTO_CAPS) {
                pcap = &ctrl->proto_caps[ctrl->num_proto_caps];
                pcap->rev_major = rev_major;
                pcap->rev_minor = rev_minor;
                pcap->port_off = port_off;
                pcap->port_cnt = port_cnt;
                pcap->psic = psic;
                cap_idx = (uint8_t)(ctrl->num_proto_caps + 1);
                ctrl->num_proto_caps++;
            }

            for (uint32_t i = 0; i < psic; i++) {
                uint32_t psi = xhci_read32(ctrl->mmio_virt + off + 16 + (uint64_t)i * 4ULL);
                uint8_t psiv = psi & 0x0FU;
                uint8_t psie = (psi >> 4) & 0x03U;
                uint8_t plt = (psi >> 6) & 0x03U;
                uint16_t psim = (uint16_t)((psi >> 16) & 0xFFFFU);
                if (psiv == 0 || (rev_major != 2 && rev_major != 3))
                    continue;
                uint64_t kbps = 0;
                switch (psie) {
                case 0: kbps = (uint64_t)psim / 1000ULL; break;
                case 1: kbps = (uint64_t)psim; break;
                case 2: kbps = (uint64_t)psim * 1000ULL; break;
                case 3: kbps = (uint64_t)psim * 1000000ULL; break;
                }
                uint8_t cls = 0;
                if (kbps > 1000000ULL)      cls = XHCI_PORT_SPEED_SUPER;
                else if (kbps > 20000ULL)   cls = XHCI_PORT_SPEED_HIGH;
                else if (kbps > 2000ULL)    cls = XHCI_PORT_SPEED_FULL;
                else if (kbps > 0)          cls = XHCI_PORT_SPEED_LOW;
                if (cls != 0) {
                    ctrl->psi_speed_class[rev_major == 3 ? 1 : 0][psiv] = cls;
                    if (pcap) {
                        pcap->psi[psiv].valid = 1;
                        pcap->psi[psiv].speed_class = cls;
                        pcap->psi[psiv].psie = psie;
                        pcap->psi[psiv].psim = psim;
                        pcap->psi[psiv].plt = plt;
                    }
                }
            }
            if (port_cnt > 0) {
                if (port_off == 0 || (uint32_t)port_off + port_cnt - 1 > ctrl->max_ports)
                    return -EIO;
                if (rev_major == 2 || rev_major == 3) {
                    for (uint32_t p = port_off; p < (uint32_t)port_off + port_cnt; p++) {
                        ctrl->port_proto[p] = rev_major;
                        if (cap_idx && p < 256)
                            ctrl->port_cap_idx[p] = cap_idx;
                    }
                }
            }
        }

        if (next_dw == 0)
            break;
        uint64_t next_off = off + ((uint64_t)next_dw << 2);
        if (next_off <= off || next_off + 4 > ctrl->mmio_len)
            return -EIO;
        off = next_off;
    }

    return 0;
}

int xhci_claim_legacy(struct xhci_controller *c)
{
    if (!c || !c->mmio_virt) return -EINVAL;
    if (!c->has_legsup) return 0;

    volatile uint8_t *leg = c->mmio_virt + c->legsup_offset;
    uint32_t legsup = xhci_read32(leg + 0);
    if (legsup & XHCI_LEGSUP_BIOS_OWNED) {
        xhci_write32(leg + 0, legsup | XHCI_LEGSUP_OS_OWNED);
        uint64_t start_ns = arch_clocksource_read_ns();
        bool bios_cleared = false;
        for (uint32_t i = 0; i < 1000000U; i++) {
            if ((xhci_read32(leg + 0) & XHCI_LEGSUP_BIOS_OWNED) == 0) {
                bios_cleared = true;
                break;
            }
            uint64_t now_ns = arch_clocksource_read_ns();
            if ((uint64_t)(now_ns - start_ns) >= 1000000000ULL)
                break;
        }
        if (!bios_cleared) {
            log_warn("[xhci] BIOS did not release legacy ownership within 1s\n");
            return -ETIMEDOUT;
        }
    }

    uint32_t ctl = xhci_read32(leg + 4);
    xhci_write32(leg + 4, (ctl & ~XHCI_LEGCTL_SMI_ENABLES) | XHCI_LEGCTL_RW1C);
    return 0;
}

static int xhci_wait_bit(volatile void *reg, uint32_t mask, bool expected, volatile uint8_t *op_regs)
{
    for (uint32_t i = 0; i < XHCI_TIMEOUT_LOOPS; i++) {
        uint32_t val = xhci_read32(reg);
        if (op_regs) {
            uint32_t sts = xhci_read32(op_regs + XHCI_OP_USBSTS);
            if (sts & XHCI_STS_HSE) {
                log_err("[xhci] fatal: Host System Error (HSE) asserted\n");
                return -EIO;
            }
        }
        if (((val & mask) != 0) == expected) {
            return 0;
        }
    }
    return -ETIMEDOUT;
}

int xhci_reset(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->op_regs) return -EINVAL;

    volatile uint8_t *op = ctrl->op_regs;

    /* Step 1: Wait for CNR == 0 */
    int rc = xhci_wait_bit(op + XHCI_OP_USBSTS, XHCI_STS_CNR, false, op);
    if (rc != 0) {
        log_err("[xhci] reset error: CNR wait failed (%d)\n", rc);
        return rc;
    }

    /* Step 2: Ensure controller is halted (HCH == 1) before resetting */
    uint32_t cmd = xhci_read32(op + XHCI_OP_USBCMD);
    uint32_t sts = xhci_read32(op + XHCI_OP_USBSTS);
    if ((cmd & XHCI_CMD_RS) || !(sts & XHCI_STS_HCH)) {
        xhci_write32(op + XHCI_OP_USBCMD, cmd & ~XHCI_CMD_RS);
        rc = xhci_wait_bit(op + XHCI_OP_USBSTS, XHCI_STS_HCH, true, op);
        if (rc != 0) {
            log_err("[xhci] reset error: HCH halt wait failed (%d)\n", rc);
            return rc;
        }
    }

    /* Step 3: Write HCRST = 1 */
    cmd = xhci_read32(op + XHCI_OP_USBCMD);
    xhci_write32(op + XHCI_OP_USBCMD, cmd | XHCI_CMD_HCRST);

    /* Step 4: Wait for HCRST == 0 */
    rc = xhci_wait_bit(op + XHCI_OP_USBCMD, XHCI_CMD_HCRST, false, op);
    if (rc != 0) {
        log_err("[xhci] reset error: HCRST completion wait failed (%d)\n", rc);
        return rc;
    }

    /* Step 5: Wait for CNR == 0 */
    rc = xhci_wait_bit(op + XHCI_OP_USBSTS, XHCI_STS_CNR, false, op);
    if (rc != 0) {
        log_err("[xhci] reset error: post-reset CNR wait failed (%d)\n", rc);
        return rc;
    }

    return 0;
}

static void xhci_free_scratchpads(struct xhci_controller *ctrl)
{
    if (!ctrl) return;
    if (ctrl->scratchpad_bufs) {
        for (uint32_t i = 0; i < ctrl->scratchpad_count; i++) {
            xhci_dma_free(ctrl, &ctrl->scratchpad_bufs[i]);
        }
        kfree(ctrl->scratchpad_bufs);
        ctrl->scratchpad_bufs = NULL;
    }
    ctrl->scratchpad_count = 0;
    xhci_dma_free(ctrl, &ctrl->scratchpad_array_dma);
    if (ctrl->dcbaa_dma.cpu) {
        ((uint64_t *)ctrl->dcbaa_dma.cpu)[0] = 0;
        xhci_dma_sync(ctrl, &ctrl->dcbaa_dma, 0, sizeof(uint64_t), XHCI_DMA_TO_DEVICE);
    }
}

static int xhci_alloc_scratchpads(struct xhci_controller *ctrl)
{
    if (ctrl->max_scratchpads == 0)
        return 0;

    if (ctrl->max_scratchpads > (4096U / sizeof(uint64_t)))
        return -ENOTSUP;

    if (ctrl->op_regs) {
        uint32_t pagesize = xhci_read32(ctrl->op_regs + XHCI_OP_PAGESIZE) & 0xFFFFU;
        if ((pagesize & 1U) == 0) {
            log_warn("[xhci] controller PAGESIZE=0x%x does not support 4KB scratchpads\n",
                     pagesize);
            return -ENOTSUP;
        }
    }

    int rc = xhci_dma_alloc(ctrl, 4096U, 4096U, 0, &ctrl->scratchpad_array_dma);
    if (rc != 0)
        return rc;
    memset(ctrl->scratchpad_array_dma.cpu, 0, 4096U);

    ctrl->scratchpad_bufs = (struct xhci_dma_buf *)kmalloc(
        (size_t)ctrl->max_scratchpads * sizeof(struct xhci_dma_buf));
    if (!ctrl->scratchpad_bufs) {
        xhci_free_scratchpads(ctrl);
        return -ENOMEM;
    }
    memset(ctrl->scratchpad_bufs, 0,
           (size_t)ctrl->max_scratchpads * sizeof(struct xhci_dma_buf));
    ctrl->scratchpad_count = 0;

    uint64_t *arr = (uint64_t *)ctrl->scratchpad_array_dma.cpu;
    for (uint32_t i = 0; i < ctrl->max_scratchpads; i++) {
        rc = xhci_dma_alloc(ctrl, 4096U, 4096U, 0, &ctrl->scratchpad_bufs[i]);
        if (rc != 0) {
            xhci_free_scratchpads(ctrl);
            return rc;
        }
        memset(ctrl->scratchpad_bufs[i].cpu, 0, 4096U);
        xhci_dma_sync(ctrl, &ctrl->scratchpad_bufs[i], 0, 4096U, XHCI_DMA_TO_DEVICE);
        arr[i] = ctrl->scratchpad_bufs[i].bus;
        ctrl->scratchpad_count = i + 1;
    }

    xhci_dma_sync(ctrl, &ctrl->scratchpad_array_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);
    ((uint64_t *)ctrl->dcbaa_dma.cpu)[0] = ctrl->scratchpad_array_dma.bus;
    xhci_dma_sync(ctrl, &ctrl->dcbaa_dma, 0, sizeof(uint64_t), XHCI_DMA_TO_DEVICE);
    return 0;
}

int xhci_alloc_dma(struct xhci_controller *ctrl)
{
    if (!ctrl) return -EINVAL;

    /* 1. DCBAA (Device Context Base Address Array) */
    int rc = xhci_dma_alloc(ctrl, 4096U, 4096U, 0, &ctrl->dcbaa_dma);
    if (rc != 0) return rc;
    memset(ctrl->dcbaa_dma.cpu, 0, 4096U);
    xhci_dma_sync(ctrl, &ctrl->dcbaa_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);

    /* 1b. Scratchpad Buffers (DCBAA[0] -> Scratchpad Buffer Array) */
    int sp_rc = xhci_alloc_scratchpads(ctrl);
    if (sp_rc < 0)
        return sp_rc;

    /* 2. Command Ring (256 TRBs) */
    rc = xhci_dma_alloc(ctrl, 4096U, 4096U, 65536U, &ctrl->cmd_ring_dma);
    if (rc != 0) return rc;
    memset(ctrl->cmd_ring_dma.cpu, 0, 4096U);
    ctrl->cmd_ring_enqueue = 0;
    ctrl->cmd_ring_cycle = 1;

    /* Configure TRB 255 as Link TRB */
    struct xhci_trb *cmd_ring = (struct xhci_trb *)ctrl->cmd_ring_dma.cpu;
    struct xhci_trb *link = &cmd_ring[255];
    link->parameter = ctrl->cmd_ring_dma.bus;
    link->status = 0;
    link->control = (XHCI_TRB_TYPE_LINK << 10) | XHCI_TRB_LINK_TC;
    xhci_dma_sync(ctrl, &ctrl->cmd_ring_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);

    /* 3. Event Ring (256 TRBs) */
    rc = xhci_dma_alloc(ctrl, 4096U, 4096U, 65536U, &ctrl->event_ring_dma);
    if (rc != 0) return rc;
    memset(ctrl->event_ring_dma.cpu, 0, 4096U);
    ctrl->event_ring_dequeue = 0;
    ctrl->event_ring_cycle = 1;
    xhci_dma_sync(ctrl, &ctrl->event_ring_dma, 0, 4096U, XHCI_DMA_PREPARE_FROM_DEVICE);

    /* 4. Event Ring Segment Table (ERST) */
    rc = xhci_dma_alloc(ctrl, 4096U, 4096U, 0, &ctrl->erst_dma);
    if (rc != 0) return rc;
    memset(ctrl->erst_dma.cpu, 0, 4096U);
    struct xhci_erst_entry *erst = (struct xhci_erst_entry *)ctrl->erst_dma.cpu;
    erst[0].ring_segment_base_address = ctrl->event_ring_dma.bus;
    erst[0].ring_segment_size = XHCI_TRB_RING_SIZE;
    xhci_dma_sync(ctrl, &ctrl->erst_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);

    return 0;
}

void xhci_setup_interrupter0(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->rt_regs) return;

    volatile uint8_t *ir0 = ctrl->rt_regs + 0x20;

    /* Clear pending interrupts (RW1C), keep IE=0 */
    xhci_write32(ir0 + XHCI_INTR_IMAN, XHCI_IMAN_IP);
    xhci_write32(ir0 + XHCI_INTR_IMOD, 0);

    /* Configure ERST */
    xhci_write32(ir0 + XHCI_INTR_ERSTSZ, 1);
    xhci_write64(ir0 + XHCI_INTR_ERSTBA, ctrl->erst_dma.bus);

    /* Configure ERDP with EHB set to clear busy */
    xhci_write64(ir0 + XHCI_INTR_ERDP, ctrl->event_ring_dma.bus | XHCI_ERDP_EHB);
}

void xhci_delay_ms(uint32_t ms)
{
    mdelay(ms);
}

static bool xhci_event_pop_locked(struct xhci_controller *ctrl, struct xhci_trb *out)
{
    if (!ctrl || !ctrl->event_ring_dma.cpu || !ctrl->rt_regs || !out)
        return false;

    xhci_dma_sync(ctrl, &ctrl->event_ring_dma,
                  (size_t)ctrl->event_ring_dequeue * sizeof(struct xhci_trb),
                  sizeof(struct xhci_trb), XHCI_DMA_COMPLETE_FROM_DEVICE);

    volatile struct xhci_trb *event_ring = (volatile struct xhci_trb *)ctrl->event_ring_dma.cpu;
    volatile struct xhci_trb *trb = &event_ring[ctrl->event_ring_dequeue];
    const uint32_t *ctrl_ptr =
        (const uint32_t *)((const uint8_t *)trb + offsetof(struct xhci_trb, control));
    uint32_t ctrl_word = __atomic_load_n(ctrl_ptr, __ATOMIC_ACQUIRE);

    /* Cycle bit not written by the controller yet: no fresh event. */
    if ((ctrl_word & XHCI_TRB_CYCLE_BIT) != ctrl->event_ring_cycle)
        return false;

    out->parameter = trb->parameter;
    out->status = trb->status;
    out->control = ctrl_word;

    xhci_dma_sync(ctrl, &ctrl->event_ring_dma,
                  (size_t)ctrl->event_ring_dequeue * sizeof(struct xhci_trb),
                  sizeof(struct xhci_trb), XHCI_DMA_PREPARE_FROM_DEVICE);

    ctrl->event_ring_dequeue = (ctrl->event_ring_dequeue + 1) % XHCI_TRB_RING_SIZE;
    if (ctrl->event_ring_dequeue == 0) {
        ctrl->event_ring_cycle ^= 1;
    }

    /* Advance ERDP with EHB set to clear the interrupt-pending state. */
    uint64_t erdp = ctrl->event_ring_dma.bus +
                    (uint64_t)ctrl->event_ring_dequeue * sizeof(struct xhci_trb);
    xhci_write64(ctrl->rt_regs + 0x20 + XHCI_INTR_ERDP, erdp | XHCI_ERDP_EHB);
    return true;
}

static bool xhci_intr_in_dispatch_locked(struct xhci_controller *ctrl,
                                         const struct xhci_trb *event)
{
    if (!ctrl || !event)
        return false;

    uint32_t evt_type = (event->control >> 10) & 0x3FU;
    if (evt_type != XHCI_TRB_TYPE_TRANSFER_EVT)
        return false;

    uint8_t slot_id = (event->control >> 24) & 0xFFU;
    uint8_t dci = (event->control >> 16) & 0x1FU;
    if (slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS ||
        dci < XHCI_MIN_ENDPOINT_DCI || dci > XHCI_MAX_ENDPOINT_DCI)
        return false;

    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (!slot || !slot->ep_rings || dci > slot->max_dci)
        return false;

    struct xhci_ep_ring *ring = slot->ep_rings[dci];
    if (!ring || (!ring->intr_bound && !ring->intr_retired))
        return false;

    uint32_t cc = (event->status >> 24) & 0xFFU;
    if (cc == XHCI_COMP_STOPPED ||
        cc == XHCI_COMP_STOPPED_LENGTH_INVALID ||
        cc == XHCI_COMP_STOPPED_SHORT_PACKET)
        return false;

    if (ring->intr_retired || !ring->intr_bound)
        return true;

    if ((event->control & (1U << 2)) != 0)
        return true;

    if (!ring->intr_pending || event->parameter != ring->intr_pending_trb_bus)
        return true;

    ring->intr_pending = false;
    ring->intr_pending_trb_bus = 0;

    uint32_t residual = event->status & 0xFFFFFFU;
    bool bad_length = (residual > ring->max_packet_size);
    uint16_t actual = bad_length ? 0U : (uint16_t)(ring->max_packet_size - residual);

    if (ring->intr_buf_dma.cpu && actual > 0) {
        xhci_dma_sync(ctrl, &ring->intr_buf_dma, 0, actual,
                      XHCI_DMA_COMPLETE_FROM_DEVICE);
    }

    ring->intr_result.cc = cc;
    ring->intr_result.actual = actual;
    ring->intr_result.bad_length = bad_length;
    ring->intr_result_valid = true;
    return true;
}

static int xhci_poll_event_internal(struct xhci_controller *ctrl, uint32_t target_type,
                                    uint64_t expect_param, uint8_t expect_slot,
                                    uint8_t expect_dci, const uint64_t *expect_trbs,
                                    size_t expect_count, size_t *out_match_idx,
                                    struct xhci_trb *out_evt, uint32_t timeout_loops,
                                    uint64_t deadline_ns)
{
    if (!ctrl || !ctrl->event_ring_dma.cpu || !ctrl->rt_regs) return -EINVAL;

    uint64_t start_ns = arch_clocksource_read_ns();
    if (deadline_ns != 0 && (int64_t)(start_ns - deadline_ns) >= 0)
        return -ETIMEDOUT;

    for (uint32_t i = 0; ; i++) {
        if (i > 0) {
            uint64_t now_ns = arch_clocksource_read_ns();
            if (now_ns != start_ns) {
                if (deadline_ns != 0) {
                    if ((int64_t)(now_ns - deadline_ns) >= 0)
                        break;
                } else if ((uint64_t)(now_ns - start_ns) >= 5000000000ULL) {
                    break;
                }
            } else if (i >= timeout_loops) {
                break;
            }
        }

        struct xhci_trb evt;
        if (!xhci_event_pop_locked(ctrl, &evt)) {
#ifndef OS01_HOST_TEST
            if (xhci_can_sleep_irq(ctrl)) {
                uint64_t now_ns = arch_clocksource_read_ns();
                uint64_t rem_ns = 50000000ULL;
                if (deadline_ns != 0) {
                    if ((int64_t)(now_ns - deadline_ns) >= 0)
                        break;
                    uint64_t d = deadline_ns - now_ns;
                    if (d < rem_ns) rem_ns = d;
                }
                bool got_irq = xhci_wait_irq_window(ctrl, rem_ns);
                if (got_irq) {
                    ctrl->irq_silent_misses = 0;
                    continue;
                }
                /* Safety timer expired without an IRQ: probe ring for silent completion. */
                if (!xhci_event_pop_locked(ctrl, &evt))
                    continue;
                (void)xhci_irq_note_silent_event(ctrl);
            } else
#endif
            {
                if (i >= 1000)
                    arch_cpu_pause();
                continue;
            }
        }

        if (xhci_intr_in_dispatch_locked(ctrl, &evt))
            continue;

        uint32_t evt_type = (evt.control >> 10) & 0x3F;
        bool matched = (evt_type == target_type || target_type == 0);
        if (matched && expect_param && evt.parameter != expect_param) {
            /* Completion of an earlier command that timed out: not ours. */
            log_warn("[xhci] dropping stale completion event (trb=%lx, expected %lx)\n",
                     (unsigned long)evt.parameter, (unsigned long)expect_param);
            matched = false;
        }
        if (matched && expect_slot && ((evt.control >> 24) & 0xFF) != expect_slot) {
            /* Transfer event belonging to another endpoint/slot. */
            log_warn("[xhci] dropping transfer event for slot %u (waiting for slot %u)\n",
                     (unsigned)((evt.control >> 24) & 0xFF), expect_slot);
            matched = false;
        }
        if (matched && expect_dci && ((evt.control >> 16) & 0x1F) != expect_dci) {
            log_warn("[xhci] dropping transfer event for DCI %u (waiting for DCI %u)\n",
                     (unsigned)((evt.control >> 16) & 0x1F), expect_dci);
            matched = false;
        }
        if (matched && expect_trbs && expect_count > 0) {
            if ((evt.control & (1U << 2)) != 0) {
                matched = false; /* Event Data (ED=1) does not carry a TRB pointer */
            } else {
                bool found = false;
                for (size_t k = 0; k < expect_count; k++) {
                    if (evt.parameter == expect_trbs[k]) {
                        if (out_match_idx) *out_match_idx = k;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    log_warn("[xhci] dropping transfer event with unexpected TRB %lx\n",
                             (unsigned long)evt.parameter);
                    matched = false;
                }
            }
        }
        if (matched) {
            if (out_evt) *out_evt = evt;
            return 0;
        }
        if (evt_type == XHCI_TRB_TYPE_PORT_STATUS_EVT) {
            /* Intervening asynchronous port event: enqueue for hotplug worker
             * and keep waiting for the target event. */
            uint8_t port_id = xhci_extract_psc_port_id(&evt);
            log_debug("[xhci] queued asynchronous Port Status Change Event (port %u)\n",
                      (unsigned)port_id);
            xhci_psc_enqueue(ctrl, port_id, arch_clocksource_read_ns());
            continue;
        }
        log_warn("[xhci] unexpected event type %u while waiting for type %u\n",
                 evt_type, target_type);
    }

    return -ETIMEDOUT;
}

int xhci_poll_event_filtered(struct xhci_controller *ctrl, uint32_t target_type,
                             struct xhci_trb *out_evt, uint32_t timeout_loops)
{
    return xhci_poll_event_internal(ctrl, target_type, 0, 0, 0, NULL, 0, NULL,
                                    out_evt, timeout_loops, 0);
}

int xhci_poll_cmd_completion(struct xhci_controller *ctrl, uint64_t expect_trb_phys,
                             struct xhci_trb *out_evt, uint32_t timeout_loops)
{
    return xhci_poll_event_internal(ctrl, XHCI_TRB_TYPE_CMD_CMPL_EVT, expect_trb_phys,
                                    0, 0, NULL, 0, NULL, out_evt, timeout_loops, 0);
}

int xhci_poll_transfer(struct xhci_controller *ctrl, uint8_t slot_id,
                       struct xhci_trb *out_evt, uint32_t timeout_loops)
{
    return xhci_poll_event_internal(ctrl, XHCI_TRB_TYPE_TRANSFER_EVT, 0, slot_id,
                                    0, NULL, 0, NULL, out_evt, timeout_loops, 0);
}

static int xhci_poll_transfer_matched_until(struct xhci_controller *ctrl, uint8_t slot_id,
                                            uint8_t dci, const uint64_t *expect_trbs,
                                            size_t expect_count, struct xhci_trb *out_evt,
                                            size_t *out_match_idx, uint32_t timeout_loops,
                                            uint64_t deadline_ns)
{
    return xhci_poll_event_internal(ctrl, XHCI_TRB_TYPE_TRANSFER_EVT, 0, slot_id,
                                    dci, expect_trbs, expect_count, out_match_idx,
                                    out_evt, timeout_loops, deadline_ns);
}

static int xhci_poll_transfer_matched(struct xhci_controller *ctrl, uint8_t slot_id,
                                      uint8_t dci, const uint64_t *expect_trbs,
                                      size_t expect_count, struct xhci_trb *out_evt,
                                      size_t *out_match_idx, uint32_t timeout_loops)
{
    return xhci_poll_transfer_matched_until(ctrl, slot_id, dci, expect_trbs, expect_count,
                                            out_evt, out_match_idx, timeout_loops, 0);
}

/* Map a hardware PORTSC.PortSpeed (PSIV) value on `port_num` to the
 * canonical xHCI speed class (XHCI_PORT_SPEED_FULL/LOW/HIGH/SUPER),
 * consulting any custom PSI table parsed from XHCI_EXT_CAP_PROTOCOL.
 * Returns 0 if unknown/invalid. */
uint8_t xhci_speed_class(const struct xhci_controller *ctrl,
                         uint32_t port_num, uint8_t speed)
{
    if (speed == 0 || speed >= 16)
        return 0;
    if (ctrl && port_num < 256) {
        if (ctrl->port_cap_idx[port_num] != 0) {
            const struct xhci_proto_cap *cap =
                &ctrl->proto_caps[ctrl->port_cap_idx[port_num] - 1];
            if (cap->psic > 0)
                return cap->psi[speed].valid ? cap->psi[speed].speed_class : 0;
        } else {
            uint8_t proto = ctrl->port_proto[port_num];
            if (proto == 2 || proto == 3) {
                uint8_t cls = ctrl->psi_speed_class[proto == 3 ? 1 : 0][speed];
                if (cls != 0)
                    return cls;
            }
        }
    }
    if (speed >= XHCI_PORT_SPEED_FULL && speed <= XHCI_PORT_SPEED_SUPER)
        return speed;
    return 0;
}

static int xhci_psiv_for_speed_class(const struct xhci_controller *ctrl,
                                     uint8_t root_port, uint8_t speed_class)
{
    if (speed_class < XHCI_PORT_SPEED_FULL || speed_class > XHCI_PORT_SPEED_SUPER)
        return -EINVAL;
    if (ctrl && root_port < 256 && ctrl->port_cap_idx[root_port] != 0) {
        const struct xhci_proto_cap *cap =
            &ctrl->proto_caps[ctrl->port_cap_idx[root_port] - 1];
        if (cap->psic > 0) {
            int match = -ENOENT;
            int count = 0;
            for (uint8_t psiv = 1; psiv < 16; psiv++) {
                if (cap->psi[psiv].valid && cap->psi[psiv].speed_class == speed_class) {
                    match = (int)psiv;
                    count++;
                }
            }
            if (count == 0)
                return -ENOENT;
            if (count > 1)
                return -EINVAL;
            return match;
        }
    }
    return (int)speed_class;
}

int xhci_child_location(const struct xhci_controller *ctrl, uint8_t parent_slot,
                        uint8_t port, uint8_t speed_class,
                        struct xhci_location *out_loc)
{
    if (!ctrl || !out_loc)
        return -EINVAL;
    if (parent_slot < 1 || parent_slot > XHCI_MAX_MANAGED_SLOTS ||
        !ctrl->slots[parent_slot])
        return -EINVAL;
    const struct xhci_slot *parent = ctrl->slots[parent_slot];
    if (!parent->active || parent->disabled || parent->poisoned)
        return -EINVAL;
    if (port < 1 || port > 15)
        return -ERANGE;
    if (parent->loc.depth >= 5)
        return -ERANGE;

    int psiv = xhci_psiv_for_speed_class(ctrl, parent->loc.root_port, speed_class);
    if (psiv < 0)
        return psiv;

    memset(out_loc, 0, sizeof(*out_loc));
    out_loc->root_port = parent->loc.root_port ? parent->loc.root_port : parent->port_num;
    out_loc->parent_slot = parent_slot;
    out_loc->parent_port = port;
    out_loc->depth = (uint8_t)(parent->loc.depth + 1);
    out_loc->route = parent->loc.route | ((uint32_t)port << (parent->loc.depth * 4));
    out_loc->speed_id = (uint8_t)psiv;
    out_loc->speed_class = speed_class;

    if (speed_class == XHCI_PORT_SPEED_LOW || speed_class == XHCI_PORT_SPEED_FULL) {
        if (parent->loc.speed_class == XHCI_PORT_SPEED_HIGH) {
            out_loc->tt_hub_slot = parent_slot;
            out_loc->tt_port = port;
        } else if (parent->loc.tt_hub_slot != 0) {
            out_loc->tt_hub_slot = parent->loc.tt_hub_slot;
            out_loc->tt_port = parent->loc.tt_port;
        }
    }
    return 0;
}

static int xhci_port_reset_impl(struct xhci_controller *ctrl, uint32_t port_num,
                                uint8_t *out_speed, bool force_reset)
{
    if (!ctrl || !ctrl->op_regs || port_num < 1 || port_num > ctrl->max_ports)
        return -EINVAL;

    volatile uint8_t *port_reg = ctrl->op_regs + 0x400 + (port_num - 1) * 0x10;

    uint32_t portsc = xhci_read32(port_reg);
    if (!(portsc & XHCI_PORTSC_CCS)) {
        return -ENODEV;
    }

    /* Power the port on first. */
    if (!(portsc & XHCI_PORTSC_PP)) {
        xhci_write32(port_reg, (portsc & ~XHCI_PORTSC_RW1C_MASK) | XHCI_PORTSC_PP);
        xhci_delay_ms(20);
        portsc = xhci_read32(port_reg);
    }

    /* Clear initial CSC before reset without writing PED (RW1C). */
    if (portsc & XHCI_PORTSC_CSC) {
        xhci_write32(port_reg, (portsc & ~XHCI_PORTSC_RW1C_MASK) | XHCI_PORTSC_CSC);
        portsc = xhci_read32(port_reg);
    }

    bool is_usb3 = (port_num < 256 && ctrl->port_proto[port_num] == 3);
    uint32_t pls = (portsc & XHCI_PORTSC_PLS_MASK) >> 5;

    if (!force_reset && is_usb3 && (portsc & XHCI_PORTSC_PED) && pls == XHCI_PLS_U0) {
        uint8_t speed = (portsc & XHCI_PORTSC_SPEED_MASK) >> 10;
        if (xhci_speed_class(ctrl, port_num, speed) == 0) {
            log_warn("[xhci] port %u: unknown speed ID %u\n", port_num, speed);
            return -ENOTSUP;
        }
        if (out_speed) *out_speed = speed;
        log_info("[xhci] port %u: USB 3 already enabled in U0, speed=%u\n",
                 port_num, (unsigned)speed);
        return 0;
    }

    if (is_usb3 && (pls == XHCI_PLS_INACTIVE || pls == XHCI_PLS_COMPLIANCE)) {
        xhci_write32(port_reg, (portsc & ~XHCI_PORTSC_RW1C_MASK) | XHCI_PORTSC_WPR);
        int rc = -ETIMEDOUT;
        uint64_t start_ns = arch_clocksource_read_ns();
        for (uint32_t i = 0; i < XHCI_TIMEOUT_LOOPS; i++) {
            portsc = xhci_read32(port_reg);
            if (!(portsc & XHCI_PORTSC_WPR) &&
                ((portsc & XHCI_PORTSC_WRC) || (portsc & XHCI_PORTSC_PED))) {
                rc = 0;
                break;
            }
            if ((uint64_t)(arch_clocksource_read_ns() - start_ns) >= 1000000000ULL)
                break;
        }
        if (rc != 0) {
            log_err("[xhci] port %u: warm reset did not complete\n", port_num);
            return rc;
        }
        xhci_write32(port_reg, (portsc & ~XHCI_PORTSC_RW1C_MASK) | XHCI_PORTSC_WRC);
    } else {
        /* Issue hot/USB2 reset, preserving RW1C bits and read-only state. */
        xhci_write32(port_reg, (portsc & ~XHCI_PORTSC_RW1C_MASK) | XHCI_PORTSC_PR);

        /* Wait for reset completion: PR self-clears and PRC (or PED) reports it. */
        int rc = -ETIMEDOUT;
        uint64_t start_ns = arch_clocksource_read_ns();
        for (uint32_t i = 0; i < XHCI_TIMEOUT_LOOPS; i++) {
            portsc = xhci_read32(port_reg);
            if (!(portsc & XHCI_PORTSC_PR) &&
                ((portsc & XHCI_PORTSC_PRC) || (portsc & XHCI_PORTSC_PED))) {
                rc = 0;
                break;
            }
            if ((uint64_t)(arch_clocksource_read_ns() - start_ns) >= 1000000000ULL)
                break;
        }
        if (rc != 0) {
            log_err("[xhci] port %u: reset did not complete\n", port_num);
            return rc;
        }

        /* Acknowledge the reset change flag. */
        xhci_write32(port_reg, (portsc & ~XHCI_PORTSC_RW1C_MASK) | XHCI_PORTSC_PRC);
    }

    portsc = xhci_read32(port_reg);
    if (!(portsc & XHCI_PORTSC_PED)) {
        log_warn("[xhci] port %u: reset completed but port not enabled (PED=0)\n", port_num);
        return -EIO;
    }

    /* USB 2.0 reset recovery (T_RSTRCY >= 10ms). */
    xhci_delay_ms(10);

    uint8_t speed = (portsc & XHCI_PORTSC_SPEED_MASK) >> 10;
    if (xhci_speed_class(ctrl, port_num, speed) == 0) {
        log_warn("[xhci] port %u: unknown speed ID %u\n", port_num, speed);
        return -ENOTSUP;
    }
    if (out_speed) *out_speed = speed;
    log_info("[xhci] port %u: connected, reset complete, speed=%u\n",
             port_num, (unsigned)speed);
    return 0;
}

int xhci_port_reset(struct xhci_controller *ctrl, uint32_t port_num, uint8_t *out_speed)
{
    return xhci_port_reset_impl(ctrl, port_num, out_speed, false);
}

int xhci_port_reset_force(struct xhci_controller *ctrl, uint32_t port_num, uint8_t *out_speed)
{
    return xhci_port_reset_impl(ctrl, port_num, out_speed, true);
}

int xhci_wait_min_ns(uint64_t duration_ns, uint64_t deadline_ns)
{
    uint64_t start = arch_clocksource_read_ns();
    if (deadline_ns != 0 && (int64_t)(start - deadline_ns) >= 0)
        return -ETIMEDOUT;
    if (duration_ns == 0)
        return 0;

    uint32_t frozen_loops = 0;
    for (;;) {
        uint64_t now = arch_clocksource_read_ns();
        if (deadline_ns != 0 && (int64_t)(now - deadline_ns) >= 0)
            return -ETIMEDOUT;
        if ((uint64_t)(now - start) >= duration_ns)
            return 0;
        if (now == start) {
            if (++frozen_loops >= 10000U)
                return 0;
        } else {
            frozen_loops = 0;
        }
        arch_cpu_pause();
    }
}

int xhci_submit_cmd_until_locked(struct xhci_controller *ctrl,
                                 const struct xhci_trb *trb,
                                 uint64_t deadline_ns,
                                 struct xhci_cmd_result *out_res)
{
    if (out_res)
        memset(out_res, 0, sizeof(*out_res));
    if (!ctrl || !ctrl->cmd_ring_dma.cpu || !ctrl->db_regs || !trb)
        return -EINVAL;
    if (ctrl->poisoned)
        return -EIO;

    if (deadline_ns != 0 && (int64_t)(arch_clocksource_read_ns() - deadline_ns) >= 0) {
        if (out_res)
            out_res->state = XHCI_CMD_NOT_SUBMITTED;
        return -ETIMEDOUT;
    }

    uint64_t expect_trb = ctrl->cmd_ring_dma.bus +
                          (uint64_t)ctrl->cmd_ring_enqueue * sizeof(struct xhci_trb);

    int rc = xhci_cmd_ring_enqueue(ctrl, trb);
    if (rc != 0) {
        if (out_res)
            out_res->state = XHCI_CMD_NOT_SUBMITTED;
        return rc;
    }

    xhci_dma_wmb();
    xhci_write32(ctrl->db_regs, 0);

    struct xhci_trb evt;
    rc = xhci_poll_event_internal(ctrl, XHCI_TRB_TYPE_CMD_CMPL_EVT, expect_trb,
                                  0, 0, NULL, 0, NULL, &evt,
                                  XHCI_TIMEOUT_LOOPS, deadline_ns);
    if (rc == -ETIMEDOUT) {
        ctrl->poisoned = true;
        ctrl->dma_retained = true;
        if (out_res)
            out_res->state = XHCI_CMD_IN_FLIGHT_UNKNOWN;
        log_err("[xhci] command timed out (trb=%lx): controller poisoned\n",
                (unsigned long)expect_trb);
        return -ETIMEDOUT;
    }
    if (rc != 0) {
        if (out_res)
            out_res->state = XHCI_CMD_IN_FLIGHT_UNKNOWN;
        return rc;
    }
    if (out_res) {
        out_res->state = XHCI_CMD_COMPLETED;
        out_res->event = evt;
    }
    return 0;
}

static int xhci_submit_cmd_locked(struct xhci_controller *ctrl, const struct xhci_trb *trb,
                                  struct xhci_trb *out_evt)
{
    struct xhci_cmd_result res;
    int rc = xhci_submit_cmd_until_locked(ctrl, trb, 0, &res);
    if (rc != 0)
        return rc;
    if (out_evt)
        *out_evt = res.event;
    return 0;
}

static int xhci_disable_slot_locked(struct xhci_controller *ctrl, uint8_t slot_id)
{
    if (!ctrl || slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS || !ctrl->slots[slot_id])
        return -EINVAL;

    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (slot->disabled) return 0;
    if (ctrl->poisoned || !ctrl->cmd_ring_dma.cpu || !ctrl->db_regs) return -EIO;

    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.control = ((uint32_t)slot_id << 24) | (XHCI_TRB_TYPE_DISABLE_SLOT << 10) |
                  ctrl->cmd_ring_cycle;

    struct xhci_trb evt;
    int rc = xhci_submit_cmd_locked(ctrl, &trb, &evt);
    if (rc != 0) return rc;
    if (((evt.status >> 24) & 0xFF) != XHCI_COMP_SUCCESS) {
        log_err("[xhci] disable slot %u failed (cc=%u)\n",
                slot_id, (unsigned)((evt.status >> 24) & 0xFF));
        return -EIO;
    }
    slot->disabled = true;
    return 0;
}

int xhci_enable_slot(struct xhci_controller *ctrl, uint8_t port_num, uint8_t speed,
                     uint8_t *out_slot_id)
{
    if (!ctrl || !ctrl->cmd_ring_dma.cpu || !ctrl->db_regs) return -EINVAL;
    bool locked = xhci_lock(ctrl);
    if (ctrl->poisoned) {
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.control = (XHCI_TRB_TYPE_ENABLE_SLOT << 10) | ctrl->cmd_ring_cycle;

    struct xhci_trb evt;
    int rc = xhci_submit_cmd_locked(ctrl, &trb, &evt);
    if (rc != 0) {
        xhci_unlock(ctrl, locked);
        return rc;
    }
    if (((evt.status >> 24) & 0xFF) != XHCI_COMP_SUCCESS) {
        log_err("[xhci] enable slot command failed (cc=%u)\n",
                (unsigned)((evt.status >> 24) & 0xFF));
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    uint8_t slot_id = (evt.control >> 24) & 0xFF;
    if (slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS) {
        xhci_unlock(ctrl, locked);
        return -ERANGE;
    }

    struct xhci_slot *slot = (struct xhci_slot *)kmalloc(sizeof(struct xhci_slot));
    if (!slot) {
        xhci_unlock(ctrl, locked);
        return -ENOMEM;
    }
    memset(slot, 0, sizeof(*slot));
    slot->ctrl = ctrl;
    slot->slot_id = slot_id;
    slot->port_num = port_num;
    slot->speed = speed;
    slot->loc.root_port = port_num;
    slot->loc.speed_id = speed;
    slot->loc.speed_class = xhci_speed_class(ctrl, port_num, speed);
    slot->active = true;
    ctrl->slots[slot_id] = slot;

    log_info("[xhci] slot %u allocated (port %u)\n", slot_id, port_num);
    if (out_slot_id) *out_slot_id = slot_id;
    xhci_unlock(ctrl, locked);
    return 0;
}

static int xhci_control_no_data_until_locked(struct xhci_controller *ctrl, uint8_t slot_id,
                                             const struct xhci_setup *setup,
                                             uint64_t deadline_ns);

bool xhci_slot_transport_usable(const struct xhci_controller *ctrl, uint8_t slot_id)
{
    if (!ctrl || ctrl->poisoned || ctrl->halted_confirmed)
        return false;
    if (slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS)
        return false;

    const struct xhci_slot *slot = ctrl->slots[slot_id];
    if (!slot || slot->disabled || slot->poisoned)
        return false;

    if (slot->loc.tt_hub_slot != 0) {
        if (slot->loc.tt_hub_slot > XHCI_MAX_MANAGED_SLOTS)
            return false;
        const struct xhci_slot *tt_hub = ctrl->slots[slot->loc.tt_hub_slot];
        if (!tt_hub || !tt_hub->active || tt_hub->disabled || tt_hub->poisoned ||
            tt_hub->tt_state != XHCI_TT_READY)
            return false;
    }

    uint8_t cur_parent = slot->loc.parent_slot;
    for (uint8_t depth = 0; depth < 6 && cur_parent != 0; depth++) {
        if (cur_parent > XHCI_MAX_MANAGED_SLOTS)
            return false;
        const struct xhci_slot *anc = ctrl->slots[cur_parent];
        if (!anc || !anc->active || anc->disabled || anc->poisoned)
            return false;
        if (anc->loc.tt_hub_slot != 0) {
            if (anc->loc.tt_hub_slot > XHCI_MAX_MANAGED_SLOTS)
                return false;
            const struct xhci_slot *anc_tt = ctrl->slots[anc->loc.tt_hub_slot];
            if (!anc_tt || !anc_tt->active || anc_tt->disabled || anc_tt->poisoned ||
                anc_tt->tt_state != XHCI_TT_READY)
                return false;
        }
        cur_parent = anc->loc.parent_slot;
    }

    return true;
}

static uint8_t xhci_slot_dev_addr(const struct xhci_controller *ctrl,
                                  const struct xhci_slot *slot)
{
    if (!ctrl || !slot || !slot->dev_ctx_dma.cpu)
        return 0;
    xhci_dma_sync(ctrl, &slot->dev_ctx_dma, 0, slot->dev_ctx_dma.size,
                  XHCI_DMA_COMPLETE_FROM_DEVICE);
    volatile uint32_t *out_slot_ctx =
        (volatile uint32_t *)xhci_dev_slot_ctx(slot->dev_ctx_dma.cpu, ctrl->csz);
    return (uint8_t)(out_slot_ctx[3] & 0x7FU);
}

int xhci_tt_clear_locked(struct xhci_controller *ctrl, const struct xhci_location *loc,
                         uint8_t dev_addr, uint8_t ep_addr, uint8_t ep_type,
                         uint64_t cleanup_deadline_ns)
{
    if (!ctrl || !loc)
        return -EINVAL;
    if (loc->tt_hub_slot == 0 || loc->tt_port == 0)
        return 0;
    if (loc->tt_hub_slot > XHCI_MAX_MANAGED_SLOTS)
        return -EINVAL;

    struct xhci_slot *tt_hub = ctrl->slots[loc->tt_hub_slot];
    if (!tt_hub || !tt_hub->active || tt_hub->disabled || tt_hub->poisoned ||
        tt_hub->loc.tt_hub_slot != 0)
        return -EIO;
    if (tt_hub->tt_state == XHCI_TT_QUARANTINED)
        return -EIO;
    if (tt_hub->tt_state == XHCI_TT_CLEARING)
        return -EBUSY;

    tt_hub->tt_state = XHCI_TT_CLEARING;

    uint16_t dir = (ep_addr & 0x80U) ? 1U : 0U;
    uint16_t wval = (uint16_t)((ep_addr & 0x0FU) |
                               (((uint16_t)(dev_addr & 0x7FU)) << 4) |
                               (((uint16_t)(ep_type & 0x03U)) << 11) |
                               (dir << 15));
    struct xhci_setup st = {
        .type = 0x23,
        .request = 0x08,
        .value = wval,
        .index = loc->tt_port,
        .length = 0
    };
    int rc = xhci_control_no_data_until_locked(ctrl, loc->tt_hub_slot, &st,
                                               cleanup_deadline_ns);
    if (rc == 0) {
        tt_hub->tt_state = XHCI_TT_READY;
        return 0;
    }

    tt_hub->tt_state = XHCI_TT_QUARANTINED;
    return rc;
}

static int xhci_submit_ep_cmd_until_locked(struct xhci_controller *ctrl, uint32_t type,
                                           uint8_t slot_id, uint8_t dci, uint64_t param,
                                           uint64_t deadline_ns)
{
    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.parameter = param;
    trb.control = ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16) |
                  (type << 10) | ctrl->cmd_ring_cycle;

    struct xhci_cmd_result res;
    int rc = xhci_submit_cmd_until_locked(ctrl, &trb, deadline_ns, &res);
    if (rc != 0 || res.state != XHCI_CMD_COMPLETED)
        return rc != 0 ? rc : -EIO;
    uint32_t cc = (res.event.status >> 24) & 0xFF;
    if (cc != XHCI_COMP_SUCCESS) {
        log_err("[xhci] slot %u dci %u cmd type %u failed (cc=%u)\n",
                slot_id, dci, type, cc);
        return -EIO;
    }
    return 0;
}

static int xhci_stop_ep_and_wait_locked(struct xhci_controller *ctrl, uint8_t slot_id,
                                        uint8_t dci, uint64_t deadline_ns,
                                        bool *out_saw_stopped, uint32_t *out_cmd_cc)
{
    if (out_saw_stopped) *out_saw_stopped = false;
    if (out_cmd_cc) *out_cmd_cc = XHCI_COMP_INVALID;

    if (!ctrl || !ctrl->cmd_ring_dma.cpu || !ctrl->event_ring_dma.cpu ||
        !ctrl->db_regs || !ctrl->rt_regs)
        return -EINVAL;
    if (ctrl->poisoned)
        return -EIO;
    if (deadline_ns != 0 && (int64_t)(arch_clocksource_read_ns() - deadline_ns) >= 0)
        return -ETIMEDOUT;

    uint64_t expect_cmd_trb = ctrl->cmd_ring_dma.bus +
                              (uint64_t)ctrl->cmd_ring_enqueue * sizeof(struct xhci_trb);
    struct xhci_trb stop_trb;
    memset(&stop_trb, 0, sizeof(stop_trb));
    stop_trb.control = ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16) |
                       (XHCI_TRB_TYPE_STOP_EP << 10) | ctrl->cmd_ring_cycle;

    int rc = xhci_cmd_ring_enqueue(ctrl, &stop_trb);
    if (rc != 0)
        return rc;
    xhci_dma_wmb();
    xhci_write32(ctrl->db_regs, 0);

    bool saw_stopped = false;
    bool got_cmd = false;
    struct xhci_trb cmd_evt;
    memset(&cmd_evt, 0, sizeof(cmd_evt));

    uint64_t start_ns = arch_clocksource_read_ns();
    for (uint32_t i = 0; ; i++) {
        if (i > 0) {
            uint64_t now_ns = arch_clocksource_read_ns();
            if (now_ns != start_ns) {
                if (deadline_ns != 0) {
                    if ((int64_t)(now_ns - deadline_ns) >= 0)
                        break;
                } else if ((uint64_t)(now_ns - start_ns) >= 5000000000ULL) {
                    break;
                }
            } else if (i >= XHCI_TIMEOUT_LOOPS) {
                break;
            }
        }

        struct xhci_trb evt;
        if (!xhci_event_pop_locked(ctrl, &evt)) {
            if (i >= 1000)
                arch_cpu_pause();
            continue;
        }

        if (xhci_intr_in_dispatch_locked(ctrl, &evt))
            continue;

        uint32_t evt_type = (evt.control >> 10) & 0x3F;
        if (evt_type == XHCI_TRB_TYPE_TRANSFER_EVT) {
            uint8_t evt_slot = (evt.control >> 24) & 0xFF;
            uint8_t evt_dci = (evt.control >> 16) & 0x1F;
            uint32_t evt_cc = (evt.status >> 24) & 0xFF;
            if (evt_slot == slot_id && evt_dci == dci &&
                (evt_cc == XHCI_COMP_STOPPED ||
                 evt_cc == XHCI_COMP_STOPPED_LENGTH_INVALID ||
                 evt_cc == XHCI_COMP_STOPPED_SHORT_PACKET)) {
                saw_stopped = true;
            }
        } else if (evt_type == XHCI_TRB_TYPE_CMD_CMPL_EVT) {
            if (evt.parameter == expect_cmd_trb) {
                cmd_evt = evt;
                got_cmd = true;
                break;
            }
        }
    }

    if (!got_cmd) {
        ctrl->poisoned = true;
        ctrl->dma_retained = true;
        return -ETIMEDOUT;
    }

    if (out_saw_stopped) *out_saw_stopped = saw_stopped;
    if (out_cmd_cc) *out_cmd_cc = (cmd_evt.status >> 24) & 0xFF;
    return 0;
}

static void xhci_quarantine_split_tt_locked(struct xhci_controller *ctrl,
                                            const struct xhci_location *loc)
{
    if (!ctrl || !loc || loc->tt_hub_slot == 0 || loc->tt_hub_slot > XHCI_MAX_MANAGED_SLOTS)
        return;
    struct xhci_slot *tt_hub = ctrl->slots[loc->tt_hub_slot];
    if (tt_hub && tt_hub->loc.tt_hub_slot == 0)
        tt_hub->tt_state = XHCI_TT_QUARANTINED;
}

static void xhci_settle_split_ep0_locked(struct xhci_controller *ctrl,
                                         struct xhci_slot *slot,
                                         uint64_t cleanup_deadline_ns)
{
    if (!ctrl || !slot || slot->loc.tt_hub_slot == 0)
        return;

    uint8_t dev_addr = xhci_slot_dev_addr(ctrl, slot);
    uint32_t ep_state = XHCI_EP_STATE_RUNNING;
    if (slot->dev_ctx_dma.cpu) {
        xhci_dma_sync(ctrl, &slot->dev_ctx_dma, 0, slot->dev_ctx_dma.size,
                      XHCI_DMA_COMPLETE_FROM_DEVICE);
        volatile uint32_t *out_ep0_ctx =
            (volatile uint32_t *)xhci_dev_ep_ctx(slot->dev_ctx_dma.cpu, ctrl->csz, 1);
        ep_state = out_ep0_ctx[0] & 0x7U;
    }

    bool stopped_proven = false;
    if (ep_state == XHCI_EP_STATE_HALTED) {
        if (xhci_submit_ep_cmd_until_locked(ctrl, XHCI_TRB_TYPE_RESET_EP,
                                            slot->slot_id, 1, 0,
                                            cleanup_deadline_ns) == 0) {
            stopped_proven = true;
        }
    } else if (ep_state == XHCI_EP_STATE_STOPPED) {
        stopped_proven = true;
    } else {
        bool saw_stopped = false;
        uint32_t cmd_cc = 0;
        if (xhci_stop_ep_and_wait_locked(ctrl, slot->slot_id, 1, cleanup_deadline_ns,
                                         &saw_stopped, &cmd_cc) == 0 &&
            cmd_cc == XHCI_COMP_SUCCESS && saw_stopped) {
            stopped_proven = true;
        }
    }

    if (stopped_proven) {
        if (xhci_tt_clear_locked(ctrl, &slot->loc, dev_addr, 0x00, 0,
                                 cleanup_deadline_ns) == 0) {
            (void)xhci_tt_clear_locked(ctrl, &slot->loc, dev_addr, 0x80, 0,
                                       cleanup_deadline_ns);
        }
    } else {
        xhci_quarantine_split_tt_locked(ctrl, &slot->loc);
    }

    /* Abandoned split EP0 is never restarted. */
    slot->poisoned = true;
    slot->dma_retained = true;
}

static void xhci_fill_input_slot_ctx(const struct xhci_controller *ctrl,
                                     struct xhci_slot *slot, uint32_t context_entries)
{
    uint32_t *slot_ctx = (uint32_t *)xhci_input_slot_ctx(slot->input_ctx_dma.cpu, ctrl->csz);
    uint8_t speed_id = slot->loc.speed_id ? slot->loc.speed_id : slot->speed;
    uint8_t root_port = slot->loc.root_port ? slot->loc.root_port : slot->port_num;
    uint8_t speed_cls = slot->loc.speed_class ? slot->loc.speed_class
                                              : xhci_speed_class(ctrl, root_port, speed_id);

    slot_ctx[0] = ((uint32_t)speed_id << 20) |
                  ((context_entries & 0x1FU) << 27) |
                  (slot->loc.route & 0xFFFFFU);
    slot_ctx[1] = ((uint32_t)root_port << 16);
    if ((speed_cls == XHCI_PORT_SPEED_LOW || speed_cls == XHCI_PORT_SPEED_FULL) &&
        slot->loc.tt_hub_slot != 0) {
        slot_ctx[2] = ((uint32_t)slot->loc.tt_port << 8) |
                      (uint32_t)slot->loc.tt_hub_slot;
    } else {
        slot_ctx[2] = 0;
    }
    if (slot->is_hub) {
        slot_ctx[0] |= (1U << 26);
        slot_ctx[1] = (slot_ctx[1] & ~(0xFFU << 24)) |
                      ((uint32_t)slot->hub_nports << 24);
        if (speed_cls == XHCI_PORT_SPEED_HIGH) {
            slot_ctx[2] = (slot_ctx[2] & ~(0x3U << 16)) |
                          (((uint32_t)slot->hub_ttt & 0x3U) << 16);
        }
    }
}

static int xhci_address_device_until_locked(struct xhci_controller *ctrl,
                                            uint8_t slot_id, uint64_t deadline_ns)
{
    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (ctrl->poisoned || slot->poisoned || slot->disabled ||
        !xhci_slot_transport_usable(ctrl, slot_id))
        return -EIO;

    int rc = -ENOMEM;

    if (!slot->dev_ctx_dma.bus) {
        rc = xhci_dma_alloc(ctrl, 4096U, 4096U, 0, &slot->dev_ctx_dma);
        if (rc != 0) return rc;
        memset(slot->dev_ctx_dma.cpu, 0, 4096U);
        xhci_dma_sync(ctrl, &slot->dev_ctx_dma, 0, 4096U, XHCI_DMA_PREPARE_FROM_DEVICE);
    }

    if (!slot->input_ctx_dma.bus) {
        rc = xhci_dma_alloc(ctrl, 4096U, 4096U, 0, &slot->input_ctx_dma);
        if (rc != 0) goto err_input;
    }

    if (!slot->ep0_ring_dma.bus) {
        rc = xhci_dma_alloc(ctrl, 4096U, 4096U, 65536U, &slot->ep0_ring_dma);
        if (rc != 0) goto err_ep0;
    }

    if (!slot->data_dma.bus) {
        rc = xhci_dma_alloc(ctrl, 4096U, 4096U, 65536U, &slot->data_dma);
        if (rc != 0) goto err_dma;
    }

    memset(slot->input_ctx_dma.cpu, 0, 4096U);
    memset(slot->ep0_ring_dma.cpu, 0, 4096U);
    memset(slot->data_dma.cpu, 0, 4096U);

    /* Output device context must be registered before the command. */
    ((uint64_t *)ctrl->dcbaa_dma.cpu)[slot_id] = slot->dev_ctx_dma.bus;
    xhci_dma_sync(ctrl, &ctrl->dcbaa_dma, (size_t)slot_id * sizeof(uint64_t),
                  sizeof(uint64_t), XHCI_DMA_TO_DEVICE);

    /* EP0 Transfer Ring: Link TRB wraps index 255 back to the ring base. */
    struct xhci_trb *ep0_ring = (struct xhci_trb *)slot->ep0_ring_dma.cpu;
    struct xhci_trb *link = &ep0_ring[XHCI_TRB_RING_SIZE - 1];
    link->parameter = slot->ep0_ring_dma.bus;
    link->status = 0;
    link->control = (XHCI_TRB_TYPE_LINK << 10) | XHCI_TRB_LINK_TC;
    xhci_dma_sync(ctrl, &slot->ep0_ring_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);
    slot->ep0_ring_cycle = 1;
    slot->ep0_ring_enqueue = 0;

    uint16_t max_packet_size;
    uint8_t root_port = slot->loc.root_port ? slot->loc.root_port : slot->port_num;
    uint8_t speed_id = slot->loc.speed_id ? slot->loc.speed_id : slot->speed;
    uint8_t speed_cls = slot->loc.speed_class ? slot->loc.speed_class
                                              : xhci_speed_class(ctrl, root_port, speed_id);
    switch (speed_cls) {
    case XHCI_PORT_SPEED_LOW:
    case XHCI_PORT_SPEED_FULL:
        max_packet_size = 8;
        break;
    case XHCI_PORT_SPEED_SUPER:
        max_packet_size = 512;
        break;
    case XHCI_PORT_SPEED_HIGH:
    default:
        max_packet_size = 64;
        break;
    }
    slot->max_packet_size = max_packet_size;

    uint32_t *ctrl_ctx = (uint32_t *)xhci_input_ctrl_ctx(slot->input_ctx_dma.cpu, ctrl->csz);
    ctrl_ctx[0] = 0;                        /* Drop Flags */
    ctrl_ctx[1] = (1U << 0) | (1U << 1);    /* Add Flags: Slot + EP0 */

    xhci_fill_input_slot_ctx(ctrl, slot, 1);

    uint32_t *ep0_ctx = (uint32_t *)xhci_input_ep0_ctx(slot->input_ctx_dma.cpu, ctrl->csz);
    ep0_ctx[0] = 0;                                              /* EP State */
    ep0_ctx[1] = (3U << 1) | (4U << 3) | ((uint32_t)max_packet_size << 16); /* CErr, EP Type=Control, MPS */
    ep0_ctx[2] = (uint32_t)(slot->ep0_ring_dma.bus & 0xFFFFFFF0ULL) | 1U;      /* TR Dequeue Lo, DCS=1 */
    ep0_ctx[3] = (uint32_t)(slot->ep0_ring_dma.bus >> 32);                     /* TR Dequeue Hi */
    ep0_ctx[4] = 8U;                                             /* Average TRB Length */
    xhci_dma_sync(ctrl, &slot->input_ctx_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);

    if (deadline_ns != 0 && (int64_t)(arch_clocksource_read_ns() - deadline_ns) >= 0) {
        rc = -ETIMEDOUT;
        goto err_dma;
    }

    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.parameter = slot->input_ctx_dma.bus;
    trb.control = ((uint32_t)slot_id << 24) | (XHCI_TRB_TYPE_ADDRESS_DEV << 10) | ctrl->cmd_ring_cycle;

    uint64_t expect_trb = ctrl->cmd_ring_dma.bus +
                          (uint64_t)ctrl->cmd_ring_enqueue * sizeof(struct xhci_trb);

    rc = xhci_cmd_ring_enqueue(ctrl, &trb);
    if (rc != 0) goto err_dma;

    /* Once doorbell 0 is rung, xHC may own DCBAA[slot_id] and all context/ring pages. */
    slot->ctx_published = true;
    xhci_dma_wmb();
    xhci_write32(ctrl->db_regs, 0);

    struct xhci_trb evt;
    rc = xhci_poll_event_internal(ctrl, XHCI_TRB_TYPE_CMD_CMPL_EVT, expect_trb,
                                  0, 0, NULL, 0, NULL, &evt,
                                  XHCI_TIMEOUT_LOOPS, deadline_ns);
    if (rc == -ETIMEDOUT) {
        ctrl->poisoned = true;
        ctrl->dma_retained = true;
        slot->poisoned = true;
        slot->dma_retained = true;
        log_err("[xhci] slot %u: address device timed out; retaining DMA\n", slot_id);
        return -ETIMEDOUT;
    }
    if (rc != 0 || ((evt.status >> 24) & 0xFF) != XHCI_COMP_SUCCESS) {
        if (rc == 0) {
            uint32_t cc = (evt.status >> 24) & 0xFF;
            log_err("[xhci] address device command failed (cc=%u)\n",
                    (unsigned)cc);
            if (cc == XHCI_COMP_TX_ERR && slot->loc.tt_hub_slot != 0) {
                uint64_t cleanup_deadline = arch_clocksource_read_ns() + 500000000ULL;
                if (xhci_tt_clear_locked(ctrl, &slot->loc, 0, 0x00, 0,
                                         cleanup_deadline) == 0) {
                    (void)xhci_tt_clear_locked(ctrl, &slot->loc, 0, 0x80, 0,
                                               cleanup_deadline);
                }
            }
            rc = -EIO;
        }
        /* Require Disable Slot before clearing DCBAA or freeing context pages. */
        if (xhci_disable_slot_locked(ctrl, slot_id) != 0) {
            slot->poisoned = true;
            slot->dma_retained = true;
            return rc;
        }
        slot->ctx_published = false;
        ((uint64_t *)ctrl->dcbaa_dma.cpu)[slot_id] = 0;
        xhci_dma_sync(ctrl, &ctrl->dcbaa_dma, (size_t)slot_id * sizeof(uint64_t),
                      sizeof(uint64_t), XHCI_DMA_TO_DEVICE);
        goto err_dma;
    }

    slot->addr_completed = true;
    if (speed_cls == XHCI_PORT_SPEED_LOW ||
        speed_cls == XHCI_PORT_SPEED_FULL ||
        speed_cls == XHCI_PORT_SPEED_HIGH) {
        int wrc = xhci_wait_min_ns(2000000ULL, deadline_ns);
        if (wrc != 0) return wrc;
    }

    log_info("[xhci] slot %u addressed successfully\n", slot_id);
    return 0;

err_dma:
    xhci_dma_free(ctrl, &slot->data_dma);
err_ep0:
    xhci_dma_free(ctrl, &slot->ep0_ring_dma);
err_input:
    xhci_dma_free(ctrl, &slot->input_ctx_dma);
    if (!slot->ctx_published) {
        ((uint64_t *)ctrl->dcbaa_dma.cpu)[slot_id] = 0;
        xhci_dma_sync(ctrl, &ctrl->dcbaa_dma, (size_t)slot_id * sizeof(uint64_t),
                      sizeof(uint64_t), XHCI_DMA_TO_DEVICE);
        xhci_dma_free(ctrl, &slot->dev_ctx_dma);
    }
    return rc != 0 ? rc : -EIO;
}

int xhci_address_device(struct xhci_controller *ctrl, uint8_t slot_id)
{
    if (!ctrl || !ctrl->dcbaa_dma.cpu) return -EINVAL;
    if (slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS || !ctrl->slots[slot_id])
        return -EINVAL;

    bool locked = xhci_lock(ctrl);
    int rc = xhci_address_device_until_locked(ctrl, slot_id, 0);
    xhci_unlock(ctrl, locked);
    return rc;
}

void xhci_free_endpoint_rings(struct xhci_slot *slot)
{
    if (!slot) return;

    memset(&slot->msc_candidate, 0, sizeof(slot->msc_candidate));
    memset(&slot->msc_iface, 0, sizeof(slot->msc_iface));
    memset(slot->hid_candidates, 0, sizeof(slot->hid_candidates));
    slot->hub_status_dci = 0;

    if (!slot->ep_rings) return;

    for (uint8_t dci = XHCI_MIN_ENDPOINT_DCI; dci <= slot->max_dci; dci++) {
        if (slot->ep_rings[dci]) {
            xhci_dma_free(slot->ctrl, &slot->ep_rings[dci]->intr_buf_dma);
            xhci_dma_free(slot->ctrl, &slot->ep_rings[dci]->ring_dma);
            kfree(slot->ep_rings[dci]);
            slot->ep_rings[dci] = NULL;
        }
    }

    kfree(slot->ep_rings);
    slot->ep_rings = NULL;
    slot->max_dci = 0;
}

static void xhci_free_64k_staging(struct xhci_slot *slot)
{
    if (!slot) return;
    xhci_dma_free(slot->ctrl, &slot->bulk_staging_dma);
}

static int xhci_alloc_64k_staging(struct xhci_slot *slot)
{
    if (!slot || !slot->ctrl) return -EINVAL;
    if (slot->bulk_staging_dma.cpu) return 0;

    return xhci_dma_alloc(slot->ctrl, 65536U, 65536U, 65536U,
                          &slot->bulk_staging_dma);
}

void xhci_free_slot_locked(struct xhci_controller *ctrl, uint8_t slot_id)
{
    if (!ctrl || slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS) return;

    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (!slot) return;

    /* Once xHC may know a slot/context, require successful Disable Slot or
     * confirmed controller halt before clearing DCBAA or freeing DMA. */
    if (slot->ctx_published && !ctrl->halted_confirmed && !slot->disabled) {
        if (ctrl->running && !ctrl->poisoned && !slot->poisoned && ctrl->cmd_ring_dma.cpu) {
            xhci_disable_slot_locked(ctrl, slot_id);
        }
        if (!slot->disabled &&
            (ctrl->running || ctrl->poisoned || ctrl->dma_retained || slot->poisoned || slot->dma_retained)) {
            slot->poisoned = true;
            slot->dma_retained = true;
            log_warn("[xhci] slot %u: DMA ownership unproven; retaining slot/contexts\n", slot_id);
            return;
        }
    }

    if (ctrl->dcbaa_dma.cpu) {
        ((uint64_t *)ctrl->dcbaa_dma.cpu)[slot_id] = 0;
        xhci_dma_sync(ctrl, &ctrl->dcbaa_dma, (size_t)slot_id * sizeof(uint64_t),
                      sizeof(uint64_t), XHCI_DMA_TO_DEVICE);
    }

    /* Release the dynamically allocated endpoint rings before the base DMA
     * contexts: the endpoint rings are indexed by slot->max_dci. */
    xhci_free_endpoint_rings(slot);
    xhci_free_64k_staging(slot);

    xhci_dma_free(ctrl, &slot->input_ctx_dma);
    xhci_dma_free(ctrl, &slot->dev_ctx_dma);
    xhci_dma_free(ctrl, &slot->ep0_ring_dma);
    xhci_dma_free(ctrl, &slot->data_dma);

    if (slot->raw_descriptors) {
        kfree(slot->raw_descriptors);
        slot->raw_descriptors = NULL;
        slot->raw_descriptors_len = 0;
    }

    kfree(slot);
    ctrl->slots[slot_id] = NULL;
}

void xhci_free_slot(struct xhci_controller *ctrl, uint8_t slot_id)
{
    if (!ctrl || slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS) return;
    bool locked = xhci_lock(ctrl);
    xhci_free_slot_locked(ctrl, slot_id);
    xhci_unlock(ctrl, locked);
}

bool xhci_slot_is_descendant_of(const struct xhci_controller *ctrl,
                                uint8_t slot_id, uint8_t ancestor_slot_id)
{
    if (!ctrl || slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS ||
        ancestor_slot_id < 1 || ancestor_slot_id > XHCI_MAX_MANAGED_SLOTS) {
        return false;
    }
    uint8_t cur = slot_id;
    for (unsigned hop = 0; hop <= 6U; hop++) {
        if (cur == ancestor_slot_id)
            return true;
        if (cur < 1 || cur > XHCI_MAX_MANAGED_SLOTS)
            return false;
        const struct xhci_slot *slot = ctrl->slots[cur];
        if (!slot || slot->loc.parent_slot == 0)
            return false;
        cur = slot->loc.parent_slot;
    }
    return false;
}

uint8_t xhci_find_child_slot_locked(const struct xhci_controller *ctrl,
                                    uint8_t parent_slot, uint8_t parent_port)
{
    if (!ctrl || parent_slot < 1 || parent_slot > XHCI_MAX_MANAGED_SLOTS ||
        parent_port == 0) {
        return 0;
    }
    for (uint8_t sid = 1; sid <= XHCI_MAX_MANAGED_SLOTS; sid++) {
        const struct xhci_slot *slot = ctrl->slots[sid];
        if (!slot) continue;
        if (slot->loc.parent_slot == parent_slot &&
            slot->loc.parent_port == parent_port) {
            return sid;
        }
    }
    return 0;
}

uint8_t xhci_collect_subtree_slots_locked(const struct xhci_controller *ctrl,
                                          uint8_t root_slot_id,
                                          uint8_t *out_slots, uint8_t cap)
{
    if (!ctrl || root_slot_id < 1 || root_slot_id > XHCI_MAX_MANAGED_SLOTS ||
        !ctrl->slots[root_slot_id]) {
        return 0;
    }
    uint8_t count = 0;
    for (int depth = 5; depth >= 0; depth--) {
        for (uint8_t sid = 1; sid <= XHCI_MAX_MANAGED_SLOTS; sid++) {
            const struct xhci_slot *slot = ctrl->slots[sid];
            if (!slot || (int)slot->loc.depth != depth)
                continue;
            if (!xhci_slot_is_descendant_of(ctrl, sid, root_slot_id))
                continue;
            if (out_slots && count < cap)
                out_slots[count] = sid;
            count++;
        }
    }
    return count;
}

uint8_t xhci_collect_root_port_slots_locked(const struct xhci_controller *ctrl,
                                            uint8_t root_port,
                                            uint8_t *out_slots, uint8_t cap)
{
    if (!ctrl || root_port == 0)
        return 0;
    uint8_t count = 0;
    for (int depth = 5; depth >= 0; depth--) {
        for (uint8_t sid = 1; sid <= XHCI_MAX_MANAGED_SLOTS; sid++) {
            const struct xhci_slot *slot = ctrl->slots[sid];
            if (!slot || (int)slot->loc.depth != depth)
                continue;
            uint8_t slot_rp = slot->loc.root_port ? slot->loc.root_port : slot->port_num;
            if (slot_rp != root_port)
                continue;
            if (out_slots && count < cap)
                out_slots[count] = sid;
            count++;
        }
    }
    return count;
}

void xhci_reclaim_subtree_locked(struct xhci_controller *ctrl,
                                 uint8_t root_slot_id,
                                 uint8_t *out_reclaimed_slots,
                                 uint8_t *out_count,
                                 uint8_t cap)
{
    if (out_count) *out_count = 0;
    if (!ctrl || root_slot_id < 1 || root_slot_id > XHCI_MAX_MANAGED_SLOTS)
        return;

    uint8_t order[XHCI_MAX_MANAGED_SLOTS];
    uint8_t n = xhci_collect_subtree_slots_locked(ctrl, root_slot_id, order,
                                                  XHCI_MAX_MANAGED_SLOTS);
    for (uint8_t i = 0; i < n; i++) {
        uint8_t sid = order[i];
        if (out_reclaimed_slots && i < cap)
            out_reclaimed_slots[i] = sid;
        xhci_free_slot_locked(ctrl, sid);
    }
    if (out_count) *out_count = n;
}

void xhci_reclaim_root_port_slots_locked(struct xhci_controller *ctrl,
                                          uint8_t root_port,
                                          uint8_t *out_reclaimed_slots,
                                          uint8_t *out_count,
                                          uint8_t cap)
{
    if (out_count) *out_count = 0;
    if (!ctrl || root_port == 0) return;

    uint8_t order[XHCI_MAX_MANAGED_SLOTS];
    uint8_t n = xhci_collect_root_port_slots_locked(ctrl, root_port, order,
                                                    XHCI_MAX_MANAGED_SLOTS);
    for (uint8_t i = 0; i < n; i++) {
        uint8_t sid = order[i];
        if (out_reclaimed_slots && i < cap)
            out_reclaimed_slots[i] = sid;
        xhci_free_slot_locked(ctrl, sid);
    }
    if (out_count) *out_count = n;
}

int xhci_ep0_ring_enqueue(struct xhci_slot *slot, const struct xhci_trb *trb)
{
    if (!slot || !slot->ep0_ring_dma.cpu) return -EINVAL;
    return xhci_ring_enqueue_trb(slot->ctrl, &slot->ep0_ring_dma,
                                 &slot->ep0_ring_enqueue, &slot->ep0_ring_cycle,
                                 trb, NULL);
}

static void xhci_log_ctrl_in_timeout(const struct xhci_controller *ctrl,
                                     const struct xhci_slot *slot,
                                     const char *stage, uint64_t deadline_ns)
{
    uint32_t sts = ctrl->op_regs ? xhci_read32(ctrl->op_regs + XHCI_OP_USBSTS) : 0;
    uint32_t slot_st = 0, ep0_st = 0;
    if (slot->dev_ctx_dma.cpu) {
        volatile uint32_t *sc = (volatile uint32_t *)xhci_dev_slot_ctx(slot->dev_ctx_dma.cpu, ctrl->csz);
        volatile uint32_t *ec = (volatile uint32_t *)xhci_dev_ep_ctx(slot->dev_ctx_dma.cpu, ctrl->csz, 1);
        slot_st = (sc[3] >> 27) & 0x1F;
        ep0_st = ec[0] & 0x7;
    }
    uint32_t evt_ctrl = ctrl->event_ring_dma.cpu
        ? *(volatile uint32_t *)&((struct xhci_trb *)ctrl->event_ring_dma.cpu)[ctrl->event_ring_dequeue].control
        : 0;
    log_warn("[xhci] ctrl-in timeout %s slot=%u stage=%s sts=0x%x sst=%u ep0=%u ev=(%u,c=%u,w=0x%x) now_ms=%lu dl_ms=%lu\n",
             xhci_ctrl_loc(ctrl), (unsigned)slot->slot_id, stage,
             sts, slot_st, ep0_st, (unsigned)ctrl->event_ring_dequeue,
             (unsigned)ctrl->event_ring_cycle, evt_ctrl,
             (unsigned long)(arch_clocksource_read_ns() / 1000000ULL),
             (unsigned long)(deadline_ns / 1000000ULL));
}

static int xhci_control_in_locked(struct xhci_controller *ctrl, uint8_t slot_id,
                                  const struct xhci_setup *setup, void *dst,
                                  size_t capacity, uint64_t deadline_ns);
static int xhci_ep0_get_descriptor(struct xhci_controller *ctrl, struct xhci_slot *slot,
                                   uint8_t desc_type, uint16_t length);

static bool xhci_valid_ep0_mps(uint8_t speed_cls, uint8_t mps)
{
    if (mps == 0 && speed_cls != XHCI_PORT_SPEED_FULL)
        return true; /* Unpopulated mock device descriptor */
    switch (speed_cls) {
    case 0:
        return true; /* Unspecified mock speed */
    case XHCI_PORT_SPEED_LOW:
        return mps == 8;
    case XHCI_PORT_SPEED_FULL:
        return mps == 8 || mps == 16 || mps == 32 || mps == 64;
    case XHCI_PORT_SPEED_HIGH:
        return mps == 64;
    case XHCI_PORT_SPEED_SUPER:
        return mps == 9;
    default:
        return true;
    }
}

static int xhci_eval_ep0_mps_locked(struct xhci_controller *ctrl, struct xhci_slot *slot,
                                    uint16_t new_mps)
{
    if (!slot->input_ctx_dma.cpu || !slot->input_ctx_dma.bus)
        return -EINVAL;

    memset(slot->input_ctx_dma.cpu, 0, 4096U);

    uint32_t *ctrl_ctx = (uint32_t *)xhci_input_ctrl_ctx(slot->input_ctx_dma.cpu, ctrl->csz);
    ctrl_ctx[0] = 0;           /* Drop Flags */
    ctrl_ctx[1] = (1U << 1);   /* Add Flags: A1 (EP0) only */

    uint32_t *ep0_ctx = (uint32_t *)xhci_input_ep0_ctx(slot->input_ctx_dma.cpu, ctrl->csz);
    ep0_ctx[1] = (3U << 1) | (4U << 3) | ((uint32_t)new_mps << 16);
    xhci_dma_sync(ctrl, &slot->input_ctx_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);

    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.parameter = slot->input_ctx_dma.bus;
    trb.control = ((uint32_t)slot->slot_id << 24) |
                  (XHCI_TRB_TYPE_EVAL_CTX << 10) |
                  ctrl->cmd_ring_cycle;

    struct xhci_trb evt;
    int rc = xhci_submit_cmd_locked(ctrl, &trb, &evt);
    if (rc != 0)
        return rc;
    uint32_t cc = (evt.status >> 24) & 0xFF;
    if (cc != XHCI_COMP_SUCCESS) {
        log_err("[xhci] slot %u: evaluate context (mps=%u) failed (cc=%u)\n",
                slot->slot_id, new_mps, cc);
        return -EIO;
    }
    slot->max_packet_size = new_mps;
    return 0;
}

int xhci_get_device_descriptor(struct xhci_controller *ctrl, uint8_t slot_id,
                               struct usb_device_descriptor *out_desc)
{
    if (!ctrl || !ctrl->db_regs || slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS ||
        !ctrl->slots[slot_id] || !out_desc)
        return -EINVAL;

    bool locked = xhci_lock(ctrl);
    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (ctrl->poisoned || slot->poisoned || slot->disabled) {
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    uint8_t speed_cls = xhci_speed_class(ctrl, slot->port_num, slot->speed);
    if (speed_cls == XHCI_PORT_SPEED_FULL) {
        struct usb_device_descriptor init_desc;
        memset(&init_desc, 0, sizeof(init_desc));
        struct xhci_setup st8 = {
            .type = 0x80,
            .request = 0x06,
            .value = (uint16_t)(USB_DESC_TYPE_DEVICE << 8),
            .index = 0,
            .length = 8
        };
        int rc8 = xhci_control_in_locked(ctrl, slot_id, &st8, &init_desc, 8, 0);
        if (rc8 < 0) {
            xhci_unlock(ctrl, locked);
            return rc8;
        }
        if (rc8 < 8 || !xhci_valid_ep0_mps(speed_cls, init_desc.bMaxPacketSize0)) {
            log_err("[xhci] slot %u: invalid FS initial bMaxPacketSize0=%u (len=%d)\n",
                    slot_id, init_desc.bMaxPacketSize0, rc8);
            xhci_unlock(ctrl, locked);
            return -EPROTO;
        }
        if (init_desc.bMaxPacketSize0 != slot->max_packet_size) {
            int eval_rc = xhci_eval_ep0_mps_locked(ctrl, slot, init_desc.bMaxPacketSize0);
            if (eval_rc != 0) {
                xhci_unlock(ctrl, locked);
                return eval_rc;
            }
        }
    }

    struct usb_device_descriptor local_desc;
    memset(&local_desc, 0, sizeof(local_desc));
    struct xhci_setup st18 = {
        .type = 0x80,
        .request = 0x06,
        .value = (uint16_t)(USB_DESC_TYPE_DEVICE << 8),
        .index = 0,
        .length = 18
    };
    int rc = xhci_control_in_locked(ctrl, slot_id, &st18, &local_desc, sizeof(local_desc), 0);
    if (rc < 0) {
        xhci_unlock(ctrl, locked);
        return rc;
    }

    uint32_t actual = (uint32_t)rc;
    if (actual < 8) {
        log_err("[xhci] slot %u: short descriptor read (%u bytes)\n", slot_id, actual);
        xhci_unlock(ctrl, locked);
        return -EIO;
    }
    if (!xhci_valid_ep0_mps(speed_cls, local_desc.bMaxPacketSize0)) {
        log_err("[xhci] slot %u: invalid bMaxPacketSize0=%u for speed class %u\n",
                slot_id, local_desc.bMaxPacketSize0, speed_cls);
        xhci_unlock(ctrl, locked);
        return -EPROTO;
    }

    slot->desc = local_desc;
    *out_desc = slot->desc;

    log_info("[xhci] slot %u: USB device %04x:%04x (class %02x, subclass %02x, ep0_max=%u)\n",
             slot_id, slot->desc.idVendor, slot->desc.idProduct,
             slot->desc.bDeviceClass, slot->desc.bDeviceSubClass,
             slot->desc.bMaxPacketSize0);
    xhci_unlock(ctrl, locked);
    return 0;
}

uint8_t xhci_calc_interval(uint8_t speed, uint8_t ep_type, uint8_t bInterval)
{
    /* The Interval field is only meaningful for Interrupt endpoints; every
     * other endpoint type must program it as 0 (xHCI 6.2.3.4). */
    if (ep_type != XHCI_EP_TYPE_INTR_IN && ep_type != XHCI_EP_TYPE_INTR_OUT)
        return 0;

    if (bInterval == 0) return 3;

    if (speed == XHCI_PORT_SPEED_HIGH || speed >= XHCI_PORT_SPEED_SUPER) {
        return (bInterval <= 16) ? (uint8_t)(bInterval - 1) : 15;
    }

    /* Full / Low speed Interrupt: the polling period is 2^(interval - 3) ms,
     * so pick the smallest exponent whose period still fits in bInterval ms. */
    uint8_t interval = 3;
    while (interval < 10 && (1U << (interval - 3 + 1)) <= bInterval) {
        interval++;
    }
    return interval;
}

static bool xhci_parse_ss_companion(const uint8_t *buffer, uint32_t total,
                                    uint32_t ep_offset, uint8_t ep_len,
                                    uint8_t *out_max_burst,
                                    uint16_t *out_bytes_per_interval)
{
    uint32_t comp_off = ep_offset + ep_len;
    if (comp_off + 2 > total) return false;
    uint8_t clen = buffer[comp_off];
    uint8_t ctype = buffer[comp_off + 1];
    if (clen < sizeof(struct usb_ss_ep_companion_descriptor) ||
        comp_off + clen > total ||
        ctype != USB_DESC_TYPE_SS_EP_COMPANION) {
        return false;
    }
    const struct usb_ss_ep_companion_descriptor *comp =
        (const struct usb_ss_ep_companion_descriptor *)(buffer + comp_off);
    if (comp->bMaxBurst > 15) return false;
    if (out_max_burst) *out_max_burst = comp->bMaxBurst;
    if (out_bytes_per_interval) *out_bytes_per_interval = comp->wBytesPerInterval;
    return true;
}

static bool xhci_msc_rings_valid(const struct xhci_slot *slot,
                                 const struct xhci_msc_iface *msc)
{
    if (!slot || !msc || !msc->active || !slot->ep_rings) return false;
    if (msc->in_dci < XHCI_MIN_ENDPOINT_DCI || msc->in_dci > slot->max_dci) return false;
    if (msc->out_dci < XHCI_MIN_ENDPOINT_DCI || msc->out_dci > slot->max_dci) return false;

    const struct xhci_ep_ring *in_ring = slot->ep_rings[msc->in_dci];
    const struct xhci_ep_ring *out_ring = slot->ep_rings[msc->out_dci];
    if (!in_ring || !in_ring->active || in_ring->ep_type != XHCI_EP_TYPE_BULK_IN ||
        in_ring->max_packet_size == 0)
        return false;
    if (!out_ring || !out_ring->active || out_ring->ep_type != XHCI_EP_TYPE_BULK_OUT ||
        out_ring->max_packet_size == 0)
        return false;
    return true;
}

int xhci_parse_config_descriptor(struct xhci_slot *slot, const uint8_t *buffer,
                                  uint16_t length)
{
    if (!slot || !buffer || length < 2) return 0;

    memset(&slot->iface, 0, sizeof(slot->iface));
    memset(&slot->msc_candidate, 0, sizeof(slot->msc_candidate));
    memset(&slot->msc_iface, 0, sizeof(slot->msc_iface));

    /* 32-bit arithmetic: offset + len must not wrap around the 16-bit
     * boundary, or the bounds check below could be bypassed. */
    uint32_t offset = 0;
    uint32_t total = length;
    uint8_t max_dci = 1; /* EP0 always exists at DCI 1 */
    bool in_iface = false;
    bool iface_alt0 = false;

    bool msc_found = false;
    bool msc_cur_eligible = false;
    uint8_t msc_cur_iface_num = 0;
    uint8_t msc_cur_in_addr = 0, msc_cur_in_dci = 0;
    uint8_t msc_cur_out_addr = 0, msc_cur_out_dci = 0;

    while (offset + 2 <= total) {
        uint8_t len = buffer[offset];
        uint8_t type = buffer[offset + 1];

        /* Corrupt descriptor: a zero/short length or a length that runs past
         * the buffer end makes the rest of the hierarchy untrustworthy. */
        if (len < 2 || offset + len > total) break;

        if (type == USB_DESC_TYPE_INTERFACE) {
            if (len < sizeof(struct usb_interface_descriptor)) break;
            const struct usb_interface_descriptor *iface =
                (const struct usb_interface_descriptor *)(buffer + offset);
            in_iface = true;
            iface_alt0 = (iface->bAlternateSetting == 0);

            /* Only the primary interface of the active configuration. */
            if (iface->bInterfaceNumber == 0 && iface->bAlternateSetting == 0) {
                slot->iface.interface_num = iface->bInterfaceNumber;
                slot->iface.class_code = iface->bInterfaceClass;
                slot->iface.subclass_code = iface->bInterfaceSubClass;
                slot->iface.protocol = iface->bInterfaceProtocol;
                slot->iface.num_endpoints = iface->bNumEndpoints;
                slot->iface.active = true;
            }

            if (!msc_found && iface_alt0 &&
                iface->bInterfaceClass == 0x08 &&
                iface->bInterfaceSubClass == 0x06 &&
                iface->bInterfaceProtocol == 0x50) {
                msc_cur_eligible = true;
                msc_cur_iface_num = iface->bInterfaceNumber;
                msc_cur_in_addr = 0;
                msc_cur_in_dci = 0;
                msc_cur_out_addr = 0;
                msc_cur_out_dci = 0;
            } else {
                msc_cur_eligible = false;
            }
        } else if (type == USB_DESC_TYPE_ENDPOINT) {
            if (len < sizeof(struct usb_endpoint_descriptor)) {
                msc_cur_eligible = false;
                break;
            }
            if (!in_iface || !iface_alt0) {
                offset += len;
                continue;
            }
            const struct usb_endpoint_descriptor *ep =
                (const struct usb_endpoint_descriptor *)(buffer + offset);
            uint8_t ep_num = ep->bEndpointAddress & 0x0F;
            uint8_t is_in = (ep->bEndpointAddress & 0x80) != 0;
            /* EP0 is owned by the dedicated EP0 ring: a non-EP0 descriptor
             * claiming endpoint number 0 is corrupt. */
            if (ep_num == 0) {
                offset += len;
                continue;
            }
            uint8_t dci = ep_num * 2 + (is_in ? 1 : 0);
            if (dci < XHCI_MIN_ENDPOINT_DCI || dci > XHCI_MAX_ENDPOINT_DCI) {
                offset += len;
                continue;
            }
            uint8_t ep_xfer = ep->bmAttributes & 3;
            uint16_t mps = ep->wMaxPacketSize & 0x7FF;
            if (ep_xfer == 2 && (mps == 0 || mps > 1024)) {
                msc_cur_eligible = false;
                offset += len;
                continue;
            }
            if (dci > max_dci) max_dci = dci;

            if (ep_xfer == 2 && msc_cur_eligible) {
                if (xhci_speed_class(slot->ctrl, slot->port_num, slot->speed) == XHCI_PORT_SPEED_SUPER &&
                    !xhci_parse_ss_companion(buffer, total, offset, len, NULL, NULL)) {
                    msc_cur_eligible = false;
                } else {
                    if (is_in && msc_cur_in_dci == 0) {
                        msc_cur_in_addr = ep->bEndpointAddress;
                        msc_cur_in_dci = dci;
                    } else if (!is_in && msc_cur_out_dci == 0) {
                        msc_cur_out_addr = ep->bEndpointAddress;
                        msc_cur_out_dci = dci;
                    }
                    if (msc_cur_in_dci != 0 && msc_cur_out_dci != 0) {
                        slot->msc_candidate.active = true;
                        slot->msc_candidate.interface_num = msc_cur_iface_num;
                        slot->msc_candidate.in_addr = msc_cur_in_addr;
                        slot->msc_candidate.in_dci = msc_cur_in_dci;
                        slot->msc_candidate.out_addr = msc_cur_out_addr;
                        slot->msc_candidate.out_dci = msc_cur_out_dci;
                        msc_found = true;
                        msc_cur_eligible = false;
                    }
                }
            }
        }

        offset += len;
    }

    return max_dci;
}

int xhci_setup_endpoint_rings(struct xhci_slot *slot, const uint8_t *buffer,
                               uint16_t length)
{
    if (!slot || !buffer) return -EINVAL;

    /* Defensive reset: drop any ring discovered by a previous enumeration
     * before the hierarchy is re-parsed, so a stale table can never be
     * reused with a different max_dci. */
    xhci_free_endpoint_rings(slot);

    uint8_t speed_cls = slot->loc.speed_class ? slot->loc.speed_class
                                              : xhci_speed_class(slot->ctrl, slot->port_num, slot->speed);
    struct xhci_hid_candidate hid_cands[XHCI_HID_KINDS];
    uint32_t hid_skip_dcis = 0;
    int hid_rc = xhci_hid_scan_config(buffer, length, speed_cls, hid_cands, &hid_skip_dcis);
    if (hid_rc < 0) {
        memset(hid_cands, 0, sizeof(hid_cands));
        hid_skip_dcis = ~0U;
    }

    int max_dci = xhci_parse_config_descriptor(slot, buffer, length);
    if (max_dci < XHCI_MIN_ENDPOINT_DCI) {
        memset(&slot->msc_candidate, 0, sizeof(slot->msc_candidate));
        return 0; /* EP0 only: nothing to ring */
    }

    slot->ep_rings = kmalloc(sizeof(struct xhci_ep_ring *) * (max_dci + 1));
    if (!slot->ep_rings) {
        memset(&slot->msc_candidate, 0, sizeof(slot->msc_candidate));
        return -ENOMEM;
    }
    memset(slot->ep_rings, 0, sizeof(struct xhci_ep_ring *) * (max_dci + 1));
    slot->max_dci = (uint8_t)max_dci;
    memcpy(slot->hid_candidates, hid_cands, sizeof(slot->hid_candidates));

    /* Second pass: instantiate one transfer ring per active alt-0 endpoint. */
    uint32_t offset = 0;
    uint32_t total = length;
    bool in_iface = false;
    bool iface_alt0 = false;
    uint8_t cur_iface_num = 0;
    uint8_t cur_iface_class = 0;
    while (offset + 2 <= total) {
        uint8_t len = buffer[offset];
        uint8_t type = buffer[offset + 1];
        if (len < 2 || offset + len > total) break;

        if (type == USB_DESC_TYPE_INTERFACE) {
            if (len < sizeof(struct usb_interface_descriptor)) break;
            const struct usb_interface_descriptor *iface =
                (const struct usb_interface_descriptor *)(buffer + offset);
            in_iface = true;
            iface_alt0 = (iface->bAlternateSetting == 0);
            cur_iface_num = iface->bInterfaceNumber;
            cur_iface_class = iface->bInterfaceClass;
            offset += len;
            continue;
        }

        if (type == USB_DESC_TYPE_ENDPOINT &&
            len >= sizeof(struct usb_endpoint_descriptor)) {
            if (!in_iface || !iface_alt0) {
                offset += len;
                continue;
            }
            const struct usb_endpoint_descriptor *ep =
                (const struct usb_endpoint_descriptor *)(buffer + offset);
            uint8_t ep_num = ep->bEndpointAddress & 0x0F;
            uint8_t is_in = (ep->bEndpointAddress & 0x80) != 0;
            if (ep_num == 0) {
                offset += len;
                continue;
            }
            uint8_t dci = ep_num * 2 + (is_in ? 1 : 0);
            /* Out of range or already defined: skip, never duplicate. */
            if (dci < XHCI_MIN_ENDPOINT_DCI || dci > max_dci || slot->ep_rings[dci]) {
                offset += len;
                continue;
            }

            if (cur_iface_class == USB_CLASS_HID) {
                bool hid_selected = false;
                if ((hid_skip_dcis & (1U << dci)) == 0) {
                    for (int k = 0; k < XHCI_HID_KINDS; k++) {
                        if (slot->hid_candidates[k].valid &&
                            slot->hid_candidates[k].iface == cur_iface_num &&
                            slot->hid_candidates[k].dci == dci) {
                            hid_selected = true;
                            break;
                        }
                    }
                }
                if (!hid_selected) {
                    offset += len;
                    continue;
                }
            }

            uint8_t ep_xfer = ep->bmAttributes & 3;
            uint16_t mps = ep->wMaxPacketSize & 0x7FF;
            uint8_t tx_per_uframe = (ep->wMaxPacketSize >> 11) & 0x3U;
            if (ep_xfer == 2 && (mps == 0 || mps > 1024)) {
                offset += len;
                continue;
            }
            if (ep_xfer == 3 && (tx_per_uframe == 3U || mps == 0 || mps > 1024)) {
                xhci_free_endpoint_rings(slot);
                return -EINVAL;
            }

            /* Isochronous endpoints need a bandwidth allocation that this
             * driver does not model, and their Interval field follows a
             * different encoding: leave them unconfigured instead of
             * programming an endpoint context that cannot work. */
            if (ep_xfer == 1) {
                log_warn("[xhci] slot %u: isochronous endpoint DCI %u not supported\n",
                         slot->slot_id, (unsigned)dci);
                offset += len;
                continue;
            }

            uint8_t max_burst = 0;
            uint16_t max_esit_payload = 0;
            if (ep_xfer == 2 && speed_cls == XHCI_PORT_SPEED_SUPER) {
                xhci_parse_ss_companion(buffer, total, offset, len, &max_burst, NULL);
            } else if (ep_xfer == 3 && speed_cls == XHCI_PORT_SPEED_SUPER) {
                if (!xhci_parse_ss_companion(buffer, total, offset, len, &max_burst,
                                             &max_esit_payload) ||
                    max_esit_payload == 0 || max_esit_payload > 16) {
                    xhci_free_endpoint_rings(slot);
                    return -EINVAL;
                }
            } else if (ep_xfer == 3 && speed_cls == XHCI_PORT_SPEED_HIGH) {
                max_burst = tx_per_uframe;
            }

            struct xhci_ep_ring *ring = kmalloc(sizeof(struct xhci_ep_ring));
            if (!ring) goto oom;
            memset(ring, 0, sizeof(*ring));

            int rrc = xhci_dma_alloc(slot->ctrl, 4096U, 4096U, 65536U, &ring->ring_dma);
            if (rrc != 0) {
                kfree(ring);
                if (rrc == -ENOMEM) goto oom;
                xhci_free_endpoint_rings(slot);
                return rrc;
            }
            memset(ring->ring_dma.cpu, 0, 4096U);

            /* Link TRB at index 255 wraps the ring back to its base. */
            struct xhci_trb *ring_trbs = (struct xhci_trb *)ring->ring_dma.cpu;
            struct xhci_trb *link = &ring_trbs[XHCI_TRB_RING_SIZE - 1];
            link->parameter = ring->ring_dma.bus;
            link->status = 0;
            link->control = (XHCI_TRB_TYPE_LINK << 10) | XHCI_TRB_LINK_TC;
            xhci_dma_sync(slot->ctrl, &ring->ring_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);

            ring->cycle = 1;
            ring->enqueue = 0;
            ring->dci = dci;

            switch (ep_xfer) {
            case 0: /* Control */
                ring->ep_type = XHCI_EP_TYPE_CONTROL;
                break;
            case 2: /* Bulk */
                ring->ep_type = is_in ? XHCI_EP_TYPE_BULK_IN : XHCI_EP_TYPE_BULK_OUT;
                break;
            default: /* Interrupt (isochronous endpoints are skipped above) */
                ring->ep_type = is_in ? XHCI_EP_TYPE_INTR_IN : XHCI_EP_TYPE_INTR_OUT;
                break;
            }

            ring->interval = xhci_calc_interval(speed_cls ? speed_cls : slot->speed,
                                                ring->ep_type, ep->bInterval);
            ring->max_packet_size = mps;
            ring->max_burst = max_burst;
            ring->max_esit_payload = max_esit_payload;
            ring->active = true;

            slot->ep_rings[dci] = ring;

            log_info("[xhci] slot %u: endpoint DCI %u configured (type=%u, mps=%u, interval=%u)\n",
                     slot->slot_id, (unsigned)dci, (unsigned)ring->ep_type,
                     (unsigned)ring->max_packet_size, (unsigned)ring->interval);
        }

        offset += len;
    }

    uint8_t active_max_dci = 0;
    for (uint8_t dci = XHCI_MIN_ENDPOINT_DCI; dci <= slot->max_dci; dci++) {
        if (slot->ep_rings[dci] && slot->ep_rings[dci]->active) {
            active_max_dci = dci;
        }
    }
    slot->max_dci = active_max_dci;

    for (int k = 0; k < XHCI_HID_KINDS; k++) {
        if (slot->hid_candidates[k].valid) {
            uint8_t dci = slot->hid_candidates[k].dci;
            if (dci < XHCI_MIN_ENDPOINT_DCI || dci > slot->max_dci ||
                !slot->ep_rings[dci] || !slot->ep_rings[dci]->active) {
                memset(&slot->hid_candidates[k], 0, sizeof(slot->hid_candidates[k]));
            }
        }
    }

    if (slot->msc_candidate.active && !xhci_msc_rings_valid(slot, &slot->msc_candidate)) {
        memset(&slot->msc_candidate, 0, sizeof(slot->msc_candidate));
    }

    return 0;

oom:
    /* Roll back every ring allocated so far: no page and no struct leaks. */
    xhci_free_endpoint_rings(slot);
    return -ENOMEM;
}

/* Standard IN control transfer on EP0: Setup + Data + Status stages.
 * Reads `length` bytes of the requested descriptor into the slot DMA
 * buffer and returns the number of bytes actually transferred, or a
 * negative errno.
 *
 * The completion event is requested on the Data Stage TRB, because that is
 * the TRB whose Transfer Event Length carries the residual of a short
 * transfer.  A controller that only reported the Status Stage TRB would
 * always announce a zero residual and the short-packet guard below could
 * never fire. */
static int xhci_ep0_cc_to_errno(uint32_t cc)
{
    if (cc == XHCI_COMP_STALL) return -EPIPE;
    return -EIO;
}

static int xhci_control_in_locked(struct xhci_controller *ctrl, uint8_t slot_id,
                                  const struct xhci_setup *setup, void *dst,
                                  size_t capacity, uint64_t deadline_ns)
{
    if (!ctrl || !ctrl->db_regs || !setup || slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS ||
        !ctrl->slots[slot_id])
        return -EINVAL;

    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (!slot->ep0_ring_dma.cpu || !slot->data_dma.cpu || !slot->data_dma.bus)
        return -EINVAL;
    if (setup->length == 0 || setup->length > capacity || setup->length > 4096 || !dst)
        return -EINVAL;
    if ((setup->type & 0x80U) == 0)
        return -EINVAL;
    if (ctrl->poisoned || slot->poisoned || slot->disabled ||
        !xhci_slot_transport_usable(ctrl, slot_id))
        return -EIO;

    if (deadline_ns != 0 && (int64_t)(arch_clocksource_read_ns() - deadline_ns) >= 0) {
        xhci_log_ctrl_in_timeout(ctrl, slot, "pre", deadline_ns);
        return -ETIMEDOUT;
    }

    /* Setup Stage: 8-byte setup packet as immediate data, TRT = 3 (IN). */
    struct xhci_trb setup_trb;
    memset(&setup_trb, 0, sizeof(setup_trb));
    setup_trb.parameter = ((uint64_t)setup->length << 48) |
                          ((uint64_t)setup->index << 32) |
                          ((uint64_t)setup->value << 16) |
                          ((uint64_t)setup->request << 8) |
                          (uint64_t)setup->type;
    setup_trb.status = 8;
    setup_trb.control = (3U << 16) | XHCI_TRB_C_IDT | (XHCI_TRB_TYPE_SETUP_STAGE << 10);

    /* Data Stage: IN, `setup->length` bytes into the slot DMA buffer, IOC=1. */
    xhci_dma_sync(ctrl, &slot->data_dma, 0, setup->length, XHCI_DMA_PREPARE_FROM_DEVICE);
    struct xhci_trb data_trb;
    memset(&data_trb, 0, sizeof(data_trb));
    data_trb.parameter = slot->data_dma.bus;
    data_trb.status = setup->length;
    data_trb.control = XHCI_TRB_C_DIR | XHCI_TRB_C_IOC | (XHCI_TRB_TYPE_DATA_STAGE << 10);

    /* Status Stage: OUT handshake, IOC=1 to retire the request. */
    struct xhci_trb status_trb;
    memset(&status_trb, 0, sizeof(status_trb));
    status_trb.control = XHCI_TRB_C_IOC | (XHCI_TRB_TYPE_STATUS_STAGE << 10);

    uint64_t trbs[3] = { 0, 0, 0 };
    int rc = xhci_ring_enqueue_trb(ctrl, &slot->ep0_ring_dma,
                                   &slot->ep0_ring_enqueue, &slot->ep0_ring_cycle,
                                   &setup_trb, &trbs[0]);
    if (rc != 0) return rc;
    rc = xhci_ring_enqueue_trb(ctrl, &slot->ep0_ring_dma,
                               &slot->ep0_ring_enqueue, &slot->ep0_ring_cycle,
                               &data_trb, &trbs[1]);
    if (rc != 0) return rc;
    rc = xhci_ring_enqueue_trb(ctrl, &slot->ep0_ring_dma,
                               &slot->ep0_ring_enqueue, &slot->ep0_ring_cycle,
                               &status_trb, &trbs[2]);
    if (rc != 0) return rc;

    /* Ring the slot doorbell: Target = 1 (EP0). */
    xhci_dma_wmb();
    xhci_write32(ctrl->db_regs + slot->slot_id * 4, 1);

    /* Wait for Data Stage completion (or Setup/Status error). */
    struct xhci_trb evt;
    size_t match_idx = 0;
    rc = xhci_poll_transfer_matched_until(ctrl, slot->slot_id, 1, trbs, 3, &evt,
                                          &match_idx, XHCI_TIMEOUT_LOOPS, deadline_ns);
    if (rc == -ETIMEDOUT) {
        xhci_log_ctrl_in_timeout(ctrl, slot, "data", deadline_ns);
        slot->poisoned = true;
        slot->dma_retained = true;
        if (slot->loc.tt_hub_slot != 0)
            xhci_settle_split_ep0_locked(ctrl, slot,
                                         arch_clocksource_read_ns() + 500000000ULL);
        return -ETIMEDOUT;
    }
    if (rc != 0) return rc;

    uint32_t cc = (evt.status >> 24) & 0xFF;
    if (match_idx != 1) {
        log_err("[xhci] slot %u: EP0 IN (req=0x%02x) stage %u error (cc=%u)\n",
                slot->slot_id, setup->request, (unsigned)match_idx, cc);
        if (slot->loc.tt_hub_slot != 0)
            xhci_settle_split_ep0_locked(ctrl, slot,
                                         arch_clocksource_read_ns() + 500000000ULL);
        return xhci_ep0_cc_to_errno(cc);
    }
    if (cc != XHCI_COMP_SUCCESS && cc != XHCI_COMP_SHORT_TX) {
        log_err("[xhci] slot %u: EP0 IN (req=0x%02x) data failed (cc=%u)\n",
                slot->slot_id, setup->request, cc);
        if (slot->loc.tt_hub_slot != 0)
            xhci_settle_split_ep0_locked(ctrl, slot,
                                         arch_clocksource_read_ns() + 500000000ULL);
        return xhci_ep0_cc_to_errno(cc);
    }

    uint32_t residual = evt.status & 0xFFFFFF;
    if (residual > setup->length) {
        log_err("[xhci] slot %u: EP0 IN (req=0x%02x) residual %u exceeds %u\n",
                slot->slot_id, setup->request, residual, setup->length);
        return -EIO;
    }
    int actual = (int)(setup->length - residual);

    /* Wait for Status Stage retirement before returning or copying data. */
    rc = xhci_poll_transfer_matched_until(ctrl, slot->slot_id, 1, trbs, 3, &evt,
                                          &match_idx, XHCI_TIMEOUT_LOOPS, deadline_ns);
    if (rc == -ETIMEDOUT) {
        xhci_log_ctrl_in_timeout(ctrl, slot, "status", deadline_ns);
        slot->poisoned = true;
        slot->dma_retained = true;
        if (slot->loc.tt_hub_slot != 0)
            xhci_settle_split_ep0_locked(ctrl, slot,
                                         arch_clocksource_read_ns() + 500000000ULL);
        return -ETIMEDOUT;
    }
    if (rc != 0) return rc;

    cc = (evt.status >> 24) & 0xFF;
    if (match_idx != 2 || cc != XHCI_COMP_SUCCESS) {
        log_err("[xhci] slot %u: EP0 IN (req=0x%02x) status failed (stage=%u, cc=%u)\n",
                slot->slot_id, setup->request, (unsigned)match_idx, cc);
        if (slot->loc.tt_hub_slot != 0)
            xhci_settle_split_ep0_locked(ctrl, slot,
                                         arch_clocksource_read_ns() + 500000000ULL);
        return xhci_ep0_cc_to_errno(cc);
    }

    if (actual > 0) {
        xhci_dma_sync(ctrl, &slot->data_dma, 0, (size_t)actual,
                      XHCI_DMA_COMPLETE_FROM_DEVICE);
        if (dst != slot->data_dma.cpu)
            memcpy(dst, slot->data_dma.cpu, (size_t)actual);
    }

    return actual;
}

int xhci_control_in(struct xhci_controller *ctrl, uint8_t slot_id,
                    const struct xhci_setup *setup, void *dst,
                    size_t capacity, uint64_t deadline_ns)
{
    if (!ctrl) return -EINVAL;
    bool locked = xhci_lock(ctrl);
    int rc = xhci_control_in_locked(ctrl, slot_id, setup, dst, capacity, deadline_ns);
    xhci_unlock(ctrl, locked);
    return rc;
}

static int xhci_ep0_get_descriptor(struct xhci_controller *ctrl, struct xhci_slot *slot,
                                   uint8_t desc_type, uint16_t length)
{
    if (!ctrl || !slot) return -EINVAL;
    struct xhci_setup st = {
        .type = 0x80,
        .request = 0x06,
        .value = (uint16_t)(desc_type << 8),
        .index = 0,
        .length = length
    };
    return xhci_control_in_locked(ctrl, slot->slot_id, &st,
                                  slot->data_dma.cpu, 4096, 0);
}

int xhci_get_config_descriptor(struct xhci_controller *ctrl, uint8_t slot_id,
                                struct usb_config_descriptor *out_desc)
{
    if (!ctrl || !ctrl->db_regs || slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS ||
        !ctrl->slots[slot_id])
        return -EINVAL;

    bool locked = xhci_lock(ctrl);
    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (!slot->ep0_ring_dma.cpu || !slot->data_dma.cpu) {
        xhci_unlock(ctrl, locked);
        return -EINVAL;
    }
    if (ctrl->poisoned || slot->poisoned || slot->disabled) {
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    /* Stage 1: the 9-byte header carries wTotalLength of the whole
     * configuration descriptor hierarchy. */
    int rc = xhci_ep0_get_descriptor(ctrl, slot, USB_DESC_TYPE_CONFIGURATION, 9);
    if (rc < 0) {
        xhci_unlock(ctrl, locked);
        return rc;
    }
    if (rc < (int)sizeof(struct usb_config_descriptor)) {
        log_err("[xhci] slot %u: short configuration descriptor header (%d bytes)\n",
                slot_id, rc);
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    struct usb_config_descriptor temp_cfg;
    memcpy(&temp_cfg, slot->data_dma.cpu, sizeof(temp_cfg));

    if (temp_cfg.bLength != sizeof(struct usb_config_descriptor) ||
        temp_cfg.bDescriptorType != USB_DESC_TYPE_CONFIGURATION) {
        log_err("[xhci] slot %u: invalid configuration descriptor header "
                "(len=%u type=%u)\n", slot_id, temp_cfg.bLength, temp_cfg.bDescriptorType);
        xhci_unlock(ctrl, locked);
        return -EIO;
    }
    if (temp_cfg.wTotalLength < sizeof(struct usb_config_descriptor) ||
        temp_cfg.wTotalLength > 4096) {
        log_err("[xhci] slot %u: configuration descriptor wTotalLength out of range (%u)\n",
                slot_id, temp_cfg.wTotalLength);
        xhci_unlock(ctrl, locked);
        return -EINVAL;
    }

    /* Stage 2: read the whole hierarchy into the DMA buffer. */
    rc = xhci_ep0_get_descriptor(ctrl, slot, USB_DESC_TYPE_CONFIGURATION,
                                 temp_cfg.wTotalLength);
    if (rc < 0) {
        xhci_unlock(ctrl, locked);
        return rc;
    }

    uint32_t actual = (uint32_t)rc;
    if (actual < sizeof(struct usb_config_descriptor)) {
        log_err("[xhci] slot %u: short configuration descriptor body (%u bytes)\n",
                slot_id, actual);
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    /* Only the bytes the device really sent are valid. */
    uint16_t parse_len = (actual < temp_cfg.wTotalLength) ? (uint16_t)actual
                                                          : temp_cfg.wTotalLength;

    slot->config_desc = temp_cfg;
    if (out_desc) *out_desc = temp_cfg;

    log_info("[xhci] slot %u: config %u total_len=%u interfaces=%u\n",
             slot_id, temp_cfg.bConfigurationValue, temp_cfg.wTotalLength,
             temp_cfg.bNumInterfaces);

    xhci_unlock(ctrl, locked);
    return parse_len;
}

static void xhci_fill_input_ep_ctx(uint32_t *ep_ctx, const struct xhci_ep_ring *ring,
                                   uint64_t deq_phys, uint8_t dcs, bool is_hub)
{
    (void)is_hub;
    ep_ctx[0] = (uint32_t)ring->interval << 16;                    /* Interval, MaxPStreams=0 */
    ep_ctx[1] = (3U << 1) | ((uint32_t)ring->ep_type << 3) |
                ((uint32_t)ring->max_burst << 8) |
                ((uint32_t)ring->max_packet_size << 16);          /* CErr, EP Type, MaxBurst, MPS */
    ep_ctx[2] = (uint32_t)(deq_phys & 0xFFFFFFF0ULL) | (uint32_t)(dcs & 1U); /* TR Dequeue Lo, DCS */
    ep_ctx[3] = (uint32_t)(deq_phys >> 32);                        /* TR Dequeue Hi */
    uint32_t max_esit_lo = 0;
    if (ring->max_esit_payload != 0) {
        max_esit_lo = ((uint32_t)ring->max_esit_payload & 0xFFFFU) << 16;
    } else if (ring->ep_type == XHCI_EP_TYPE_INTR_IN ||
               ring->ep_type == XHCI_EP_TYPE_INTR_OUT) {
        uint32_t esit = (uint32_t)ring->max_packet_size * ((uint32_t)ring->max_burst + 1U);
        max_esit_lo = (esit & 0xFFFFU) << 16;
    }
    ep_ctx[4] = max_esit_lo | (uint32_t)ring->max_packet_size;     /* Max ESIT Payload Lo + Avg TRB Length */
}

int xhci_configure_endpoints(struct xhci_controller *ctrl, uint8_t slot_id)
{
    if (!ctrl || !ctrl->cmd_ring_dma.cpu || !ctrl->db_regs ||
        slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS || !ctrl->slots[slot_id])
        return -EINVAL;

    bool locked = xhci_lock(ctrl);
    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (!slot->input_ctx_dma.cpu || !slot->input_ctx_dma.bus) {
        xhci_unlock(ctrl, locked);
        return -EINVAL;
    }
    if (ctrl->poisoned || slot->poisoned || slot->disabled) {
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    memset(slot->input_ctx_dma.cpu, 0, 4096U);

    /* The Configure Endpoint command is what moves the slot from Addressed to
     * Configured, so it is issued even when the device exposes no non-EP0
     * endpoint: in that case only the Slot Context is added.  Context
     * Entries must stay at least 1, because EP0 lives at DCI 1. */
    uint32_t context_entries = slot->max_dci ? slot->max_dci : 1;

    /* Input Control Context: Drop Flags = 0, Add Flags = Slot Context plus
     * every endpoint context that is being configured. */
    uint32_t add_flags = (1U << 0);
    if (slot->ep_rings) {
        for (uint8_t dci = XHCI_MIN_ENDPOINT_DCI; dci <= slot->max_dci; dci++) {
            if (slot->ep_rings[dci] && slot->ep_rings[dci]->active) {
                add_flags |= (1U << dci);
            }
        }
    }

    uint32_t *ctrl_ctx = (uint32_t *)xhci_input_ctrl_ctx(slot->input_ctx_dma.cpu, ctrl->csz);
    ctrl_ctx[0] = 0; /* Drop Flags */
    ctrl_ctx[1] = add_flags;

    /* Slot Context: speed, Context Entries, Route String, Root Hub Port, and TT. */
    xhci_fill_input_slot_ctx(ctrl, slot, context_entries);

    /* Endpoint Contexts. */
    if (slot->ep_rings) {
        for (uint8_t dci = XHCI_MIN_ENDPOINT_DCI; dci <= slot->max_dci; dci++) {
            struct xhci_ep_ring *ring = slot->ep_rings[dci];
            if (!ring || !ring->active) continue;

            uint32_t *ep_ctx = (uint32_t *)xhci_input_ep_ctx(slot->input_ctx_dma.cpu, ctrl->csz, dci);
            xhci_fill_input_ep_ctx(ep_ctx, ring, ring->ring_dma.bus, 1U, slot->is_hub);
        }
    }
    xhci_dma_sync(ctrl, &slot->input_ctx_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);

    /* Configure Endpoint command (TRB type 12). */
    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.parameter = slot->input_ctx_dma.bus;
    trb.control = ((uint32_t)slot_id << 24) | (XHCI_TRB_TYPE_CONFIG_EP << 10) |
                  ctrl->cmd_ring_cycle;

    struct xhci_trb evt;
    int rc = xhci_submit_cmd_locked(ctrl, &trb, &evt);
    if (rc != 0) {
        xhci_unlock(ctrl, locked);
        return rc;
    }
    if (((evt.status >> 24) & 0xFF) != XHCI_COMP_SUCCESS) {
        log_err("[xhci] slot %u: configure endpoint command failed (cc=%u)\n",
                slot_id, (unsigned)((evt.status >> 24) & 0xFF));
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    xhci_unlock(ctrl, locked);
    return 0;
}

static int xhci_control_no_data_until_locked(struct xhci_controller *ctrl, uint8_t slot_id,
                                             const struct xhci_setup *setup,
                                             uint64_t deadline_ns)
{
    if (!ctrl || !ctrl->db_regs || !setup || slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS ||
        !ctrl->slots[slot_id])
        return -EINVAL;

    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (!slot->ep0_ring_dma.cpu) return -EINVAL;
    if (setup->length != 0) return -EINVAL;
    if (ctrl->poisoned || slot->poisoned || slot->disabled ||
        !xhci_slot_transport_usable(ctrl, slot_id)) return -EIO;

    if (deadline_ns != 0 && (int64_t)(arch_clocksource_read_ns() - deadline_ns) >= 0)
        return -ETIMEDOUT;

    /* Setup Stage: 8-byte setup packet as immediate data, TRT = 0 (No Data). */
    struct xhci_trb setup_trb;
    memset(&setup_trb, 0, sizeof(setup_trb));
    setup_trb.parameter = ((uint64_t)setup->index << 32) |
                          ((uint64_t)setup->value << 16) |
                          ((uint64_t)setup->request << 8) |
                          (uint64_t)setup->type;
    setup_trb.status = 8;
    setup_trb.control = (0U << 16) | XHCI_TRB_C_IDT | (XHCI_TRB_TYPE_SETUP_STAGE << 10);

    /* Status Stage: DIR = 1 (IN), IOC = 1. */
    struct xhci_trb status_trb;
    memset(&status_trb, 0, sizeof(status_trb));
    status_trb.control = XHCI_TRB_C_DIR | XHCI_TRB_C_IOC | (XHCI_TRB_TYPE_STATUS_STAGE << 10);

    uint64_t trbs[2] = { 0, 0 };
    int rc = xhci_ring_enqueue_trb(ctrl, &slot->ep0_ring_dma,
                                   &slot->ep0_ring_enqueue, &slot->ep0_ring_cycle,
                                   &setup_trb, &trbs[0]);
    if (rc != 0) return rc;
    rc = xhci_ring_enqueue_trb(ctrl, &slot->ep0_ring_dma,
                               &slot->ep0_ring_enqueue, &slot->ep0_ring_cycle,
                               &status_trb, &trbs[1]);
    if (rc != 0) return rc;

    /* Ring the slot doorbell: Target = 1 (EP0). */
    xhci_dma_wmb();
    xhci_write32(ctrl->db_regs + slot->slot_id * 4, 1);

    struct xhci_trb evt;
    size_t match_idx = 0;
    rc = xhci_poll_transfer_matched_until(ctrl, slot->slot_id, 1, trbs, 2, &evt,
                                          &match_idx, XHCI_TIMEOUT_LOOPS, deadline_ns);
    if (rc == -ETIMEDOUT) {
        slot->poisoned = true;
        slot->dma_retained = true;
        if (slot->loc.tt_hub_slot != 0)
            xhci_settle_split_ep0_locked(ctrl, slot,
                                         arch_clocksource_read_ns() + 500000000ULL);
        return -ETIMEDOUT;
    }
    if (rc != 0) return rc;

    uint32_t cc = (evt.status >> 24) & 0xFF;
    if (match_idx != 1 || cc != XHCI_COMP_SUCCESS) {
        log_err("[xhci] slot %u: control no-data (req=0x%02x) failed (stage=%u, cc=%u)\n",
                slot_id, setup->request, (unsigned)match_idx, cc);
        if (slot->loc.tt_hub_slot != 0)
            xhci_settle_split_ep0_locked(ctrl, slot,
                                         arch_clocksource_read_ns() + 500000000ULL);
        return xhci_ep0_cc_to_errno(cc);
    }

    return 0;
}

static int xhci_control_no_data_locked(struct xhci_controller *ctrl, uint8_t slot_id,
                                       uint8_t type, uint8_t req, uint16_t value,
                                       uint16_t index)
{
    struct xhci_setup st = {
        .type = type,
        .request = req,
        .value = value,
        .index = index,
        .length = 0
    };
    return xhci_control_no_data_until_locked(ctrl, slot_id, &st, 0);
}

int xhci_control_no_data_until(struct xhci_controller *ctrl, uint8_t slot_id,
                               const struct xhci_setup *setup, uint64_t deadline_ns)
{
    if (!ctrl) return -EINVAL;
    bool locked = xhci_lock(ctrl);
    int rc = xhci_control_no_data_until_locked(ctrl, slot_id, setup, deadline_ns);
    xhci_unlock(ctrl, locked);
    return rc;
}

int xhci_control_no_data(struct xhci_controller *c, uint8_t slot, uint8_t type,
                         uint8_t req, uint16_t value, uint16_t index)
{
    if (!c) return -EINVAL;
    bool locked = xhci_lock(c);
    int rc = xhci_control_no_data_locked(c, slot, type, req, value, index);
    xhci_unlock(c, locked);
    return rc;
}

int xhci_set_configuration(struct xhci_controller *ctrl, uint8_t slot_id, uint8_t config_value)
{
    if (!ctrl) return -EINVAL;
    bool locked = xhci_lock(ctrl);

    int rc = xhci_control_no_data_locked(ctrl, slot_id, 0x00, 0x09, config_value, 0);
    if (rc != 0) {
        xhci_unlock(ctrl, locked);
        return rc;
    }

    struct xhci_slot *slot = ctrl->slots[slot_id];
    slot->configured = true;
    if (xhci_msc_rings_valid(slot, &slot->msc_candidate)) {
        slot->msc_iface = slot->msc_candidate;
    } else {
        memset(&slot->msc_iface, 0, sizeof(slot->msc_iface));
    }

    log_info("[xhci] slot %u: configured with config %u (iface class %02x:%02x, ep_count=%u)\n",
             slot_id, config_value, slot->iface.class_code, slot->iface.subclass_code,
             slot->iface.num_endpoints);

    xhci_unlock(ctrl, locked);
    return 0;
}

int xhci_bulk_transfer(struct xhci_controller *c, uint8_t slot_id, uint8_t dci,
                       void *cpu_buf, size_t len, size_t *actual)
{
    if (actual) *actual = 0;
    if (!c || !c->db_regs || !cpu_buf || len == 0 || len > 65536) return -EINVAL;
    if (slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS) return -EINVAL;
    if (dci < XHCI_MIN_ENDPOINT_DCI || dci > XHCI_MAX_ENDPOINT_DCI) return -EINVAL;

    bool locked = xhci_lock(c);
    if (c->poisoned) {
        xhci_unlock(c, locked);
        return -EIO;
    }

    struct xhci_slot *slot = c->slots[slot_id];
    if (!slot || !slot->active || slot->poisoned || slot->disabled ||
        !slot->configured || slot->pending_bulk_dci != 0 ||
        !xhci_slot_transport_usable(c, slot_id)) {
        xhci_unlock(c, locked);
        return -EIO;
    }
    if (!slot->ep_rings || dci > slot->max_dci ||
        !slot->ep_rings[dci] || !slot->ep_rings[dci]->active) {
        xhci_unlock(c, locked);
        return -EINVAL;
    }

    struct xhci_ep_ring *ring = slot->ep_rings[dci];
    if (ring->td_barred) {
        xhci_unlock(c, locked);
        return -EIO;
    }
    if (ring->ep_type != XHCI_EP_TYPE_BULK_IN && ring->ep_type != XHCI_EP_TYPE_BULK_OUT) {
        xhci_unlock(c, locked);
        return -EINVAL;
    }
    bool is_in = (ring->ep_type == XHCI_EP_TYPE_BULK_IN);

    if (!slot->bulk_staging_dma.cpu) {
        int alloc_rc = xhci_alloc_64k_staging(slot);
        if (alloc_rc != 0) {
            xhci_unlock(c, locked);
            return alloc_rc;
        }
    }

    uint64_t staging_bus = slot->bulk_staging_dma.bus;
    if ((staging_bus & 0xFFFFULL) != 0 || !xhci_dma_addr_ok(c, staging_bus, 65536U, 65536U, 65536U)) {
        xhci_unlock(c, locked);
        return -EIO;
    }

    if (!is_in) {
        memcpy(slot->bulk_staging_dma.cpu, cpu_buf, len);
        xhci_dma_sync(c, &slot->bulk_staging_dma, 0, len, XHCI_DMA_TO_DEVICE);
    } else {
        xhci_dma_sync(c, &slot->bulk_staging_dma, 0, len, XHCI_DMA_PREPARE_FROM_DEVICE);
    }

    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.parameter = staging_bus;
    trb.status = (uint32_t)len; /* TD Size=0, Interrupter Target=0 */
    trb.control = (XHCI_TRB_TYPE_NORMAL << 10) | XHCI_TRB_C_IOC |
                  (is_in ? XHCI_TRB_C_ISP : 0);

    uint64_t trb_bus = 0;
    int rc = xhci_ring_enqueue_trb(c, &ring->ring_dma,
                                   &ring->enqueue, &ring->cycle,
                                   &trb, &trb_bus);
    if (rc != 0) {
        xhci_unlock(c, locked);
        return rc;
    }

    xhci_dma_wmb();
    xhci_write32(c->db_regs + slot_id * 4, dci);

    struct xhci_trb evt;
    rc = xhci_poll_transfer_matched(c, slot_id, dci, &trb_bus, 1, &evt,
                                    NULL, XHCI_TIMEOUT_LOOPS);
    if (rc == -ETIMEDOUT) {
        slot->pending_bulk_dci = dci;
        slot->pending_bulk_trb_bus = trb_bus;
        ring->td_barred = true;
        slot->poisoned = true;
        slot->dma_retained = true;

        if (slot->loc.tt_hub_slot != 0) {
            uint64_t cleanup_deadline = arch_clocksource_read_ns() + 500000000ULL;
            bool saw_stopped = false;
            uint32_t cmd_cc = 0;
            int stop_rc = xhci_stop_ep_and_wait_locked(c, slot_id, dci,
                                                       cleanup_deadline,
                                                       &saw_stopped, &cmd_cc);
            uint8_t ep_addr = (uint8_t)((dci >> 1) | (is_in ? 0x80U : 0x00U));
            uint8_t dev_addr = xhci_slot_dev_addr(c, slot);
            int settle_rc = -EIO;

            if (stop_rc == 0 && cmd_cc == XHCI_COMP_SUCCESS && saw_stopped) {
                settle_rc = xhci_tt_clear_locked(c, &slot->loc, dev_addr, ep_addr,
                                                 2, cleanup_deadline);
            } else if (stop_rc == 0 && cmd_cc == XHCI_COMP_CONTEXT_STATE_ERR &&
                       slot->dev_ctx_dma.cpu) {
                xhci_dma_sync(c, &slot->dev_ctx_dma, 0, slot->dev_ctx_dma.size,
                              XHCI_DMA_COMPLETE_FROM_DEVICE);
                volatile uint32_t *out_ep_ctx =
                    (volatile uint32_t *)xhci_dev_ep_ctx(slot->dev_ctx_dma.cpu, c->csz, dci);
                if ((out_ep_ctx[0] & 0x7U) == XHCI_EP_STATE_HALTED &&
                    xhci_submit_ep_cmd_until_locked(c, XHCI_TRB_TYPE_RESET_EP,
                                                    slot_id, dci, 0,
                                                    cleanup_deadline) == 0) {
                    settle_rc = xhci_tt_clear_locked(c, &slot->loc, dev_addr, ep_addr,
                                                     2, cleanup_deadline);
                } else {
                    xhci_quarantine_split_tt_locked(c, &slot->loc);
                }
            } else {
                xhci_quarantine_split_tt_locked(c, &slot->loc);
                if (stop_rc == -ETIMEDOUT)
                    settle_rc = -ETIMEDOUT;
            }
            ring->recovery_half_done = true;
            ring->recovery_rc = settle_rc;
        }

        xhci_unlock(c, locked);
        return -ETIMEDOUT;
    }
    if (rc != 0) {
        xhci_unlock(c, locked);
        return rc;
    }

    uint32_t cc = (evt.status >> 24) & 0xFF;
    if (cc == XHCI_COMP_STALL) {
        xhci_unlock(c, locked);
        return -EPIPE;
    }
    if (cc != XHCI_COMP_SUCCESS && !(is_in && cc == XHCI_COMP_SHORT_TX)) {
        if (slot->loc.tt_hub_slot != 0 && slot->dev_ctx_dma.cpu) {
            xhci_dma_sync(c, &slot->dev_ctx_dma, 0, slot->dev_ctx_dma.size,
                          XHCI_DMA_COMPLETE_FROM_DEVICE);
            volatile uint32_t *out_ep_ctx =
                (volatile uint32_t *)xhci_dev_ep_ctx(slot->dev_ctx_dma.cpu, c->csz, dci);
            if ((out_ep_ctx[0] & 0x7U) == XHCI_EP_STATE_HALTED) {
                uint64_t cleanup_deadline = arch_clocksource_read_ns() + 500000000ULL;
                uint8_t ep_addr = (uint8_t)((dci >> 1) | (is_in ? 0x80U : 0x00U));
                uint8_t dev_addr = xhci_slot_dev_addr(c, slot);
                if (xhci_submit_ep_cmd_until_locked(c, XHCI_TRB_TYPE_RESET_EP,
                                                    slot_id, dci, 0,
                                                    cleanup_deadline) == 0 &&
                    xhci_tt_clear_locked(c, &slot->loc, dev_addr, ep_addr,
                                         2, cleanup_deadline) == 0) {
                    ring->recovery_half_done = true;
                    ring->recovery_rc = 0;
                } else {
                    xhci_quarantine_split_tt_locked(c, &slot->loc);
                    slot->poisoned = true;
                    slot->dma_retained = true;
                }
            }
        }
        xhci_unlock(c, locked);
        return -EIO;
    }

    uint32_t residual = evt.status & 0xFFFFFF;
    if (residual > len) {
        xhci_unlock(c, locked);
        return -EIO;
    }

    size_t xferred = len - residual;
    if (!is_in && xferred != len) {
        xhci_unlock(c, locked);
        return -EIO;
    }

    if (is_in && xferred > 0) {
        xhci_dma_sync(c, &slot->bulk_staging_dma, 0, xferred,
                      XHCI_DMA_COMPLETE_FROM_DEVICE);
        memcpy(cpu_buf, slot->bulk_staging_dma.cpu, xferred);
    }
    if (actual) *actual = xferred;

    xhci_unlock(c, locked);
    return 0;
}

static void xhci_ring_normalize_link(const struct xhci_controller *ctrl,
                                     struct xhci_ep_ring *ring)
{
    if (ring->enqueue >= XHCI_TRB_RING_SIZE - 1) {
        struct xhci_trb *ring_virt = (struct xhci_trb *)ring->ring_dma.cpu;
        struct xhci_trb *link = &ring_virt[XHCI_TRB_RING_SIZE - 1];
        link->control &= ~(1U << 4); /* CH=0 */
        if (ring->cycle) {
            link->control |= XHCI_TRB_CYCLE_BIT;
        } else {
            link->control &= ~XHCI_TRB_CYCLE_BIT;
        }
        xhci_dma_wmb();
        xhci_dma_sync(ctrl, &ring->ring_dma,
                      (XHCI_TRB_RING_SIZE - 1U) * sizeof(struct xhci_trb),
                      sizeof(struct xhci_trb), XHCI_DMA_TO_DEVICE);
        ring->cycle ^= 1;
        ring->enqueue = 0;
    }
}

static int xhci_submit_ep_cmd_locked(struct xhci_controller *ctrl, uint32_t type,
                                     uint8_t slot_id, uint8_t dci, uint64_t param)
{
    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.parameter = param;
    trb.control = ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16) |
                  (type << 10) | ctrl->cmd_ring_cycle;

    struct xhci_trb evt;
    int rc = xhci_submit_cmd_locked(ctrl, &trb, &evt);
    if (rc != 0) return rc;
    uint32_t cc = (evt.status >> 24) & 0xFF;
    if (cc != XHCI_COMP_SUCCESS) {
        log_err("[xhci] slot %u dci %u cmd type %u failed (cc=%u)\n",
                slot_id, dci, type, cc);
        return -EIO;
    }
    return 0;
}

int xhci_clear_halt(struct xhci_controller *c, uint8_t slot_id, uint8_t ep_addr)
{
    if (!c || !c->db_regs || !c->cmd_ring_dma.cpu) return -EINVAL;
    if (slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS) return -EINVAL;

    uint8_t ep_num = ep_addr & 0x0F;
    uint8_t is_in = (ep_addr & 0x80) != 0;
    if (ep_num == 0) return -EINVAL;
    uint8_t dci = (uint8_t)(ep_num * 2 + (is_in ? 1 : 0));
    if (dci < XHCI_MIN_ENDPOINT_DCI || dci > XHCI_MAX_ENDPOINT_DCI) return -EINVAL;

    bool locked = xhci_lock(c);
    if (c->poisoned) {
        xhci_unlock(c, locked);
        return -EIO;
    }

    struct xhci_slot *slot = c->slots[slot_id];
    if (!slot || !slot->active || slot->poisoned || slot->disabled ||
        !slot->configured || !slot->dev_ctx_dma.cpu || !slot->input_ctx_dma.cpu ||
        !xhci_slot_transport_usable(c, slot_id)) {
        xhci_unlock(c, locked);
        return -EIO;
    }
    if (!slot->ep_rings || dci > slot->max_dci ||
        !slot->ep_rings[dci] || !slot->ep_rings[dci]->active) {
        xhci_unlock(c, locked);
        return -EINVAL;
    }

    struct xhci_ep_ring *ring = slot->ep_rings[dci];
    if (ring->ep_type != XHCI_EP_TYPE_BULK_IN && ring->ep_type != XHCI_EP_TYPE_BULK_OUT) {
        xhci_unlock(c, locked);
        return -EINVAL;
    }

    int rc = 0;
    if (ring->recovery_half_done) {
        if (ring->recovery_rc != 0 || !xhci_slot_transport_usable(c, slot_id)) {
            int rrc = ring->recovery_rc ? ring->recovery_rc : -EIO;
            xhci_unlock(c, locked);
            return rrc;
        }
        xhci_ring_normalize_link(c, ring);
        uint64_t next_deq = ring->ring_dma.bus + (uint64_t)ring->enqueue * sizeof(struct xhci_trb);
        uint8_t next_dcs = ring->cycle & 1U;
        int set_rc = xhci_submit_ep_cmd_locked(c, XHCI_TRB_TYPE_SET_TR_DEQ, slot_id, dci,
                                               (next_deq & ~0xFULL) | next_dcs);
        if (set_rc != 0) {
            rc = set_rc;
            goto err_quarantine;
        }

        ring->recovery_half_done = false;
        ring->td_barred = false;
        slot->pending_bulk_dci = 0;
        slot->pending_bulk_trb_bus = 0;
        slot->poisoned = false;
        slot->dma_retained = false;
        xhci_unlock(c, locked);
        return 0;
    }

    xhci_dma_sync(c, &slot->dev_ctx_dma, 0, slot->dev_ctx_dma.size,
                  XHCI_DMA_COMPLETE_FROM_DEVICE);
    volatile uint32_t *out_ep_ctx =
        (volatile uint32_t *)xhci_dev_ep_ctx(slot->dev_ctx_dma.cpu, c->csz, dci);
    uint32_t ep_state = out_ep_ctx[0] & 0x7U;

    xhci_ring_normalize_link(c, ring);
    uint64_t next_deq = ring->ring_dma.bus + (uint64_t)ring->enqueue * sizeof(struct xhci_trb);
    uint8_t next_dcs = ring->cycle & 1U;

    if (ep_state == XHCI_EP_STATE_HALTED) {
        rc = xhci_submit_ep_cmd_locked(c, XHCI_TRB_TYPE_RESET_EP, slot_id, dci, 0);
        if (rc != 0) goto err_quarantine;

        rc = xhci_control_no_data_locked(c, slot_id, 0x02, 0x01, 0, ep_addr);
        if (rc != 0) goto err_quarantine;

        rc = xhci_submit_ep_cmd_locked(c, XHCI_TRB_TYPE_SET_TR_DEQ, slot_id, dci,
                                       (next_deq & ~0xFULL) | next_dcs);
        if (rc != 0) goto err_quarantine;
    } else if (ep_state == XHCI_EP_STATE_STOPPED && ring->recovery_half_done) {
        rc = xhci_control_no_data_locked(c, slot_id, 0x02, 0x01, 0, ep_addr);
        if (rc != 0) goto err_quarantine;

        rc = xhci_submit_ep_cmd_locked(c, XHCI_TRB_TYPE_SET_TR_DEQ, slot_id, dci,
                                       (next_deq & ~0xFULL) | next_dcs);
        if (rc != 0) goto err_quarantine;

        ring->recovery_half_done = false;
        ring->td_barred = false;
    } else if (ep_state == XHCI_EP_STATE_RUNNING || ep_state == XHCI_EP_STATE_STOPPED) {
        rc = xhci_control_no_data_locked(c, slot_id, 0x02, 0x01, 0, ep_addr);
        if (rc != 0) goto err_quarantine;

        memset(slot->input_ctx_dma.cpu, 0, 4096U);
        uint32_t *ctrl_ctx = (uint32_t *)xhci_input_ctrl_ctx(slot->input_ctx_dma.cpu, c->csz);
        ctrl_ctx[0] = (1U << dci);
        ctrl_ctx[1] = (1U << 0) | (1U << dci);

        volatile uint32_t *out_slot_ctx =
            (volatile uint32_t *)xhci_dev_slot_ctx(slot->dev_ctx_dma.cpu, c->csz);
        uint32_t ctx_entries = (out_slot_ctx[0] >> 27) & 0x1FU;
        if (ctx_entries < dci) {
            ctx_entries = (slot->max_dci >= dci) ? slot->max_dci : dci;
        }

        xhci_fill_input_slot_ctx(c, slot, ctx_entries);

        uint32_t *ep_ctx = (uint32_t *)xhci_input_ep_ctx(slot->input_ctx_dma.cpu, c->csz, dci);
        xhci_fill_input_ep_ctx(ep_ctx, ring, next_deq, next_dcs, slot->is_hub);
        xhci_dma_sync(c, &slot->input_ctx_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);

        rc = xhci_submit_ep_cmd_locked(c, XHCI_TRB_TYPE_CONFIG_EP, slot_id, 0,
                                       slot->input_ctx_dma.bus);
        if (rc != 0) goto err_quarantine;
    } else {
        rc = -EIO;
        goto err_quarantine;
    }

    xhci_unlock(c, locked);
    return 0;

err_quarantine:
    slot->poisoned = true;
    slot->dma_retained = true;
    xhci_unlock(c, locked);
    return rc;
}

int xhci_recover_bulk_timeout(struct xhci_controller *c, uint8_t slot_id, uint8_t dci)
{
    if (!c || !c->db_regs || !c->cmd_ring_dma.cpu || !c->event_ring_dma.cpu || !c->rt_regs)
        return -EINVAL;
    if (slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS)
        return -EINVAL;
    if (dci < XHCI_MIN_ENDPOINT_DCI || dci > XHCI_MAX_ENDPOINT_DCI)
        return -EINVAL;

    bool locked = xhci_lock(c);
    if (c->poisoned) {
        xhci_unlock(c, locked);
        return -EIO;
    }

    struct xhci_slot *slot = c->slots[slot_id];
    if (!slot || !slot->active || slot->disabled || !slot->configured ||
        !slot->dev_ctx_dma.cpu || slot->pending_bulk_dci != dci ||
        slot->pending_bulk_trb_bus == 0) {
        xhci_unlock(c, locked);
        return -EIO;
    }
    if (!slot->ep_rings || dci > slot->max_dci ||
        !slot->ep_rings[dci] || !slot->ep_rings[dci]->active) {
        xhci_unlock(c, locked);
        return -EINVAL;
    }

    struct xhci_ep_ring *ring = slot->ep_rings[dci];
    if (ring->ep_type != XHCI_EP_TYPE_BULK_IN && ring->ep_type != XHCI_EP_TYPE_BULK_OUT) {
        xhci_unlock(c, locked);
        return -EINVAL;
    }

    int rc = 0;
    if (ring->recovery_half_done) {
        if (ring->recovery_rc != 0 || !xhci_slot_transport_usable(c, slot_id)) {
            int rrc = ring->recovery_rc ? ring->recovery_rc : -EIO;
            xhci_unlock(c, locked);
            return rrc;
        }
        xhci_ring_normalize_link(c, ring);
        uint64_t next_deq = ring->ring_dma.bus + (uint64_t)ring->enqueue * sizeof(struct xhci_trb);
        uint8_t next_dcs = ring->cycle & 1U;
        int set_rc = xhci_submit_ep_cmd_locked(c, XHCI_TRB_TYPE_SET_TR_DEQ, slot_id, dci,
                                               (next_deq & ~0xFULL) | next_dcs);
        if (set_rc != 0) {
            rc = set_rc;
            goto err_quarantine;
        }

        ring->recovery_half_done = false;
        ring->td_barred = false;
        slot->pending_bulk_dci = 0;
        slot->pending_bulk_trb_bus = 0;
        slot->poisoned = false;
        slot->dma_retained = false;
        xhci_unlock(c, locked);
        return 0;
    }

    uint64_t expect_cmd_trb = c->cmd_ring_dma.bus +
                              (uint64_t)c->cmd_ring_enqueue * sizeof(struct xhci_trb);
    struct xhci_trb stop_trb;
    memset(&stop_trb, 0, sizeof(stop_trb));
    stop_trb.control = ((uint32_t)slot_id << 24) | ((uint32_t)dci << 16) |
                       (XHCI_TRB_TYPE_STOP_EP << 10) | c->cmd_ring_cycle;

    rc = xhci_cmd_ring_enqueue(c, &stop_trb);
    if (rc != 0) {
        slot->poisoned = true;
        slot->dma_retained = true;
        xhci_unlock(c, locked);
        return rc;
    }
    xhci_dma_wmb();
    xhci_write32(c->db_regs, 0);

    bool saw_stopped = false;
    bool got_cmd = false;
    struct xhci_trb cmd_evt;
    memset(&cmd_evt, 0, sizeof(cmd_evt));

    for (uint32_t i = 0; i < XHCI_TIMEOUT_LOOPS; i++) {
        struct xhci_trb evt;
        if (!xhci_event_pop_locked(c, &evt))
            continue;

        if (xhci_intr_in_dispatch_locked(c, &evt))
            continue;

        uint32_t evt_type = (evt.control >> 10) & 0x3F;
        if (evt_type == XHCI_TRB_TYPE_TRANSFER_EVT) {
            uint8_t evt_slot = (evt.control >> 24) & 0xFF;
            uint8_t evt_dci = (evt.control >> 16) & 0x1F;
            uint32_t evt_cc = (evt.status >> 24) & 0xFF;
            if (evt_slot == slot_id && evt_dci == dci &&
                (evt_cc == XHCI_COMP_STOPPED ||
                 evt_cc == XHCI_COMP_STOPPED_LENGTH_INVALID ||
                 evt_cc == XHCI_COMP_STOPPED_SHORT_PACKET)) {
                saw_stopped = true;
            }
        } else if (evt_type == XHCI_TRB_TYPE_CMD_CMPL_EVT) {
            if (evt.parameter == expect_cmd_trb) {
                cmd_evt = evt;
                got_cmd = true;
                break;
            }
        }
    }

    if (!got_cmd) {
        c->poisoned = true;
        c->dma_retained = true;
        slot->poisoned = true;
        slot->dma_retained = true;
        xhci_unlock(c, locked);
        return -ETIMEDOUT;
    }

    uint32_t cmd_cc = (cmd_evt.status >> 24) & 0xFF;
    if (cmd_cc == XHCI_COMP_SUCCESS) {
        if (!saw_stopped) {
            slot->poisoned = true;
            slot->dma_retained = true;
            xhci_unlock(c, locked);
            return -EIO;
        }
        xhci_ring_normalize_link(c, ring);
        uint64_t next_deq = ring->ring_dma.bus + (uint64_t)ring->enqueue * sizeof(struct xhci_trb);
        uint8_t next_dcs = ring->cycle & 1U;
        rc = xhci_submit_ep_cmd_locked(c, XHCI_TRB_TYPE_SET_TR_DEQ, slot_id, dci,
                                       (next_deq & ~0xFULL) | next_dcs);
        if (rc != 0)
            goto err_quarantine;
    } else if (cmd_cc == XHCI_COMP_CONTEXT_STATE_ERR) {
        xhci_dma_sync(c, &slot->dev_ctx_dma, 0, slot->dev_ctx_dma.size,
                      XHCI_DMA_COMPLETE_FROM_DEVICE);
        volatile uint32_t *out_ep_ctx =
            (volatile uint32_t *)xhci_dev_ep_ctx(slot->dev_ctx_dma.cpu, c->csz, dci);
        uint32_t ep_state = out_ep_ctx[0] & 0x7U;
        if (ep_state != XHCI_EP_STATE_HALTED) {
            rc = -EIO;
            goto err_quarantine;
        }
        rc = xhci_submit_ep_cmd_locked(c, XHCI_TRB_TYPE_RESET_EP, slot_id, dci, 0);
        if (rc != 0)
            goto err_quarantine;

        uint8_t ep_addr = (uint8_t)((dci >> 1) |
                                    ((ring->ep_type == XHCI_EP_TYPE_BULK_IN) ? 0x80u : 0x00u));
        slot->poisoned = false;
        rc = xhci_control_no_data_locked(c, slot_id, 0x02, 0x01, 0, ep_addr);
        if (rc != 0)
            goto err_quarantine;

        xhci_ring_normalize_link(c, ring);
        uint64_t next_deq = ring->ring_dma.bus + (uint64_t)ring->enqueue * sizeof(struct xhci_trb);
        uint8_t next_dcs = ring->cycle & 1U;
        rc = xhci_submit_ep_cmd_locked(c, XHCI_TRB_TYPE_SET_TR_DEQ, slot_id, dci,
                                       (next_deq & ~0xFULL) | next_dcs);
        if (rc != 0)
            goto err_quarantine;
    } else {
        rc = -EIO;
        goto err_quarantine;
    }

    slot->pending_bulk_dci = 0;
    slot->pending_bulk_trb_bus = 0;
    slot->poisoned = false;
    slot->dma_retained = false;
    xhci_unlock(c, locked);
    return 0;

err_quarantine:
    slot->poisoned = true;
    slot->dma_retained = true;
    xhci_unlock(c, locked);
    return rc;
}

void xhci_probe_ports(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->op_regs) return;
    xhci_hub_probe_tree(ctrl);
}

int xhci_cmd_ring_enqueue(struct xhci_controller *ctrl, const struct xhci_trb *trb)
{
    if (!ctrl || !ctrl->cmd_ring_dma.cpu || !trb) return -EINVAL;
    if (ctrl->cmd_ring_enqueue >= 255) return -EINVAL;

    struct xhci_trb *ring_virt = (struct xhci_trb *)ctrl->cmd_ring_dma.cpu;
    uint32_t idx = ctrl->cmd_ring_enqueue;
    struct xhci_trb *slot = &ring_virt[idx];
    slot->parameter = trb->parameter;
    slot->status = trb->status;
    xhci_dma_sync(ctrl, &ctrl->cmd_ring_dma, (size_t)idx * sizeof(struct xhci_trb),
                  offsetof(struct xhci_trb, control), XHCI_DMA_TO_DEVICE);
    xhci_dma_wmb();
    slot->control = (trb->control & ~XHCI_TRB_CYCLE_BIT) | (ctrl->cmd_ring_cycle ? XHCI_TRB_CYCLE_BIT : 0);
    xhci_dma_sync(ctrl, &ctrl->cmd_ring_dma,
                  (size_t)idx * sizeof(struct xhci_trb) + offsetof(struct xhci_trb, control),
                  sizeof(uint32_t), XHCI_DMA_TO_DEVICE);

    ctrl->cmd_ring_enqueue++;
    if (ctrl->cmd_ring_enqueue == 255) {
        /* Update Link TRB cycle bit and wrap to 0 */
        struct xhci_trb *link = &ring_virt[255];
        link->control = (link->control & ~XHCI_TRB_CYCLE_BIT) | (ctrl->cmd_ring_cycle ? XHCI_TRB_CYCLE_BIT : 0);
        xhci_dma_wmb();
        xhci_dma_sync(ctrl, &ctrl->cmd_ring_dma,
                      255U * sizeof(struct xhci_trb), sizeof(struct xhci_trb),
                      XHCI_DMA_TO_DEVICE);
        ctrl->cmd_ring_cycle ^= 1;
        ctrl->cmd_ring_enqueue = 0;
    }

    return 0;
}

void xhci_free_dma(struct xhci_controller *ctrl)
{
    if (!ctrl) return;
    if ((ctrl->dma_retained || ctrl->poisoned) && !ctrl->halted_confirmed) {
        log_warn("[xhci] controller halt unproven; retaining controller DMA\n");
        return;
    }
    xhci_dma_free(ctrl, &ctrl->erst_dma);
    xhci_dma_free(ctrl, &ctrl->event_ring_dma);
    xhci_dma_free(ctrl, &ctrl->cmd_ring_dma);
    xhci_free_scratchpads(ctrl);
    xhci_dma_free(ctrl, &ctrl->dcbaa_dma);
}

int xhci_program_rings(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->op_regs || !ctrl->rt_regs) return -EINVAL;

    volatile uint8_t *op = ctrl->op_regs;

    /* 1. Set MaxSlotsEn */
    uint32_t max_slots_en = ctrl->max_slots;
    if (max_slots_en > XHCI_MAX_MANAGED_SLOTS) max_slots_en = XHCI_MAX_MANAGED_SLOTS;
    ctrl->max_slots_en = max_slots_en;
    xhci_write32(op + XHCI_OP_CONFIG, max_slots_en);

    /* 2. Program DCBAAP */
    xhci_write64(op + XHCI_OP_DCBAAP, ctrl->dcbaa_dma.bus);

    /* 3. Program CRCR with initial RCS = 1 */
    xhci_write64(op + XHCI_OP_CRCR, ctrl->cmd_ring_dma.bus | 1);

    /* 4. Program Interrupter 0 (ERSTSZ, ERSTBA, ERDP, IMAN) */
    xhci_setup_interrupter0(ctrl);

    return 0;
}

int xhci_run(struct xhci_controller *ctrl)
{
    if (!ctrl || !ctrl->op_regs) return -EINVAL;

    volatile uint8_t *op = ctrl->op_regs;

    /* Start controller: write USBCMD.RS = 1 */
    uint32_t cmd = xhci_read32(op + XHCI_OP_USBCMD);
    cmd |= XHCI_CMD_RS;
    cmd &= ~XHCI_CMD_INTE; /* Ensure interrupts masked in polling mode */
    xhci_write32(op + XHCI_OP_USBCMD, cmd);

    /* Wait for USBSTS.HCH == 0 */
    int rc = xhci_wait_bit(op + XHCI_OP_USBSTS, XHCI_STS_HCH, false, op);
    if (rc != 0) {
        log_err("[xhci] start error: controller did not run (%d)\n", rc);
        xhci_write32(op + XHCI_OP_USBCMD, cmd & ~XHCI_CMD_RS);
        if (xhci_wait_bit(op + XHCI_OP_USBSTS, XHCI_STS_HCH, true, op) == 0) {
            ctrl->halted_confirmed = true;
        } else {
            ctrl->halted_confirmed = false;
            ctrl->poisoned = true;
            ctrl->dma_retained = true;
        }
        return rc;
    }

    ctrl->halted_confirmed = false;
    ctrl->running = true;
    return 0;
}

int xhci_stop(struct xhci_controller *ctrl)
{
    if (!ctrl) return -EINVAL;

    bool halt_ok = false;
    int rc = 0;
    xhci_irq_disable(ctrl);
    if (ctrl->op_regs) {
        uint32_t cmd = xhci_read32(ctrl->op_regs + XHCI_OP_USBCMD);
        xhci_write32(ctrl->op_regs + XHCI_OP_USBCMD, cmd & ~XHCI_CMD_RS);
        rc = xhci_wait_bit(ctrl->op_regs + XHCI_OP_USBSTS, XHCI_STS_HCH, true, ctrl->op_regs);
        halt_ok = (rc == 0);
    }
    ctrl->running = false;
    ctrl->halted_confirmed = halt_ok;
    if (!halt_ok) {
        ctrl->poisoned = true;
        ctrl->dma_retained = true;
        return rc != 0 ? rc : -ETIMEDOUT;
    }
    return 0;
}

int xhci_start(struct xhci_controller *ctrl)
{
    int rc = xhci_program_rings(ctrl);
    if (rc != 0) return rc;
    return xhci_run(ctrl);
}

int xhci_publish_controller(struct xhci_controller *ctrl)
{
    if (!ctrl) return -EINVAL;
    for (uint8_t i = 0; i < s_xhci_controller_count; i++) {
        if (s_xhci_controllers[i] == ctrl) return 0;
    }
    if (s_xhci_controller_count >= XHCI_MAX_CONTROLLERS) {
        return -ENOSPC;
    }
    xhci_event_wq_ensure_init(ctrl);
    s_xhci_controllers[s_xhci_controller_count++] = ctrl;
    return 0;
}

void xhci_unpublish_controller(struct xhci_controller *ctrl)
{
    if (!ctrl) return;
    if (ctrl->running || !ctrl->halted_confirmed) {
        (void)xhci_stop(ctrl);
    }
    for (uint8_t i = 0; i < s_xhci_controller_count; i++) {
        if (s_xhci_controllers[i] == ctrl) {
            for (uint8_t j = i; j + 1 < s_xhci_controller_count; j++) {
                s_xhci_controllers[j] = s_xhci_controllers[j + 1];
            }
            s_xhci_controller_count--;
            break;
        }
    }
}

static int xhci_raw_disable_slot_locked(struct xhci_controller *ctrl, uint8_t slot_id,
                                        uint64_t cleanup_deadline_ns,
                                        struct xhci_slot_alloc_result *out_res)
{
    if (out_res) {
        out_res->id = slot_id;
        out_res->disable_confirmed = false;
        out_res->uncertain = false;
    }
    if (!ctrl || slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS)
        return -EINVAL;
    if (ctrl->halted_confirmed) {
        if (out_res) out_res->disable_confirmed = true;
        return 0;
    }
    if (ctrl->poisoned || !ctrl->cmd_ring_dma.cpu || !ctrl->db_regs) {
        if (out_res) out_res->uncertain = true;
        return -EIO;
    }

    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.control = ((uint32_t)slot_id << 24) |
                  (XHCI_TRB_TYPE_DISABLE_SLOT << 10) |
                  ctrl->cmd_ring_cycle;

    struct xhci_cmd_result res;
    int rc = xhci_submit_cmd_until_locked(ctrl, &trb, cleanup_deadline_ns, &res);
    if (rc != 0 || res.state != XHCI_CMD_COMPLETED) {
        if (out_res) out_res->uncertain = true;
        return rc != 0 ? rc : -EIO;
    }

    uint32_t cc = (res.event.status >> 24) & 0xFF;
    if (cc == XHCI_COMP_SUCCESS || cc == XHCI_COMP_SLOT_NOT_ENABLED) {
        if (out_res) out_res->disable_confirmed = true;
        return 0;
    }
    if (out_res) out_res->uncertain = true;
    return -EIO;
}

int xhci_usb2_root_isolate(struct xhci_controller *ctrl, uint8_t port_num,
                           uint64_t cleanup_deadline_ns)
{
    if (!ctrl || !ctrl->op_regs || port_num < 1 || port_num > ctrl->max_ports)
        return -EINVAL;

    volatile uint8_t *port_reg = ctrl->op_regs + 0x400 + (uint32_t)(port_num - 1) * 0x10;
    uint32_t portsc = xhci_read32(port_reg);
    if (!(portsc & XHCI_PORTSC_CCS))
        return 0;

    /* Wait for any in-progress Port Reset to finish before trusting PED=0. */
    uint32_t frozen = 0;
    uint64_t start = arch_clocksource_read_ns();
    while (portsc & XHCI_PORTSC_PR) {
        uint64_t now = arch_clocksource_read_ns();
        if (cleanup_deadline_ns != 0 && (int64_t)(now - cleanup_deadline_ns) >= 0)
            return -ETIMEDOUT;
        if (now == start && ++frozen >= 10000U)
            return -ETIMEDOUT;
        arch_cpu_pause();
        portsc = xhci_read32(port_reg);
        if (!(portsc & XHCI_PORTSC_CCS))
            return 0;
    }

    if (portsc & XHCI_PORTSC_PED) {
        uint32_t wr = (portsc & ~XHCI_PORTSC_RW1C_MASK) | XHCI_PORTSC_PED;
        xhci_write32(port_reg, wr);
        for (uint32_t i = 0; i < 1000U; i++) {
            portsc = xhci_read32(port_reg);
            if (!(portsc & XHCI_PORTSC_CCS))
                return 0;
            if ((portsc & XHCI_PORTSC_PR) == 0 && (portsc & XHCI_PORTSC_PED) == 0)
                return 0;
            if (cleanup_deadline_ns != 0 &&
                (int64_t)(arch_clocksource_read_ns() - cleanup_deadline_ns) >= 0)
                return -ETIMEDOUT;
            arch_cpu_pause();
        }
        return -ETIMEDOUT;
    }

    return 0;
}

int xhci_configure_hub_slot(struct xhci_controller *ctrl, uint8_t slot_id,
                            const struct xhci_hub_info *info,
                            uint64_t deadline_ns)
{
    if (!ctrl || !info || !ctrl->cmd_ring_dma.cpu || !ctrl->db_regs ||
        slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS)
        return -EINVAL;

    bool locked = xhci_lock(ctrl);
    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (!slot || !slot->active || slot->disabled || slot->poisoned ||
        ctrl->poisoned || !slot->input_ctx_dma.cpu || !slot->input_ctx_dma.bus ||
        !slot->dev_ctx_dma.cpu) {
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    if (arch_clocksource_read_ns() >= deadline_ns) {
        xhci_unlock(ctrl, locked);
        return -ETIMEDOUT;
    }

    xhci_dma_sync(ctrl, &slot->dev_ctx_dma, 0, slot->dev_ctx_dma.size,
                  XHCI_DMA_COMPLETE_FROM_DEVICE);
    uint32_t *out_slot = (uint32_t *)xhci_dev_slot_ctx(slot->dev_ctx_dma.cpu, ctrl->csz);
    uint32_t orig_ctx_entries = (out_slot[0] >> 27) & 0x1FU;
    if (orig_ctx_entries == 0)
        orig_ctx_entries = slot->max_dci ? slot->max_dci : 1U;

    bool was_hub = slot->is_hub;
    bool was_ss = slot->hub_ss;
    uint8_t prev_nports = slot->hub_nports;
    uint8_t prev_ttt = slot->hub_ttt;

    slot->is_hub = true;
    slot->hub_ss = info->superspeed;
    slot->hub_nports = info->nports;
    slot->hub_ttt = info->ttt;

    memset(slot->input_ctx_dma.cpu, 0, 4096U);
    uint32_t *ctrl_ctx = (uint32_t *)xhci_input_ctrl_ctx(slot->input_ctx_dma.cpu, ctrl->csz);
    ctrl_ctx[0] = 0;
    ctrl_ctx[1] = (1U << 0); /* A0-only: do not modify endpoints */
    xhci_fill_input_slot_ctx(ctrl, slot, orig_ctx_entries);
    xhci_dma_sync(ctrl, &slot->input_ctx_dma, 0, 4096U, XHCI_DMA_TO_DEVICE);

    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.parameter = slot->input_ctx_dma.bus;
    trb.control = ((uint32_t)slot_id << 24) | (XHCI_TRB_TYPE_CONFIG_EP << 10) |
                  ctrl->cmd_ring_cycle;

    struct xhci_cmd_result cmd_res;
    int rc = xhci_submit_cmd_until_locked(ctrl, &trb, deadline_ns, &cmd_res);
    if (rc != 0 || cmd_res.state != XHCI_CMD_COMPLETED) {
        slot->is_hub = was_hub;
        slot->hub_ss = was_ss;
        slot->hub_nports = prev_nports;
        slot->hub_ttt = prev_ttt;
        xhci_unlock(ctrl, locked);
        return rc != 0 ? rc : -EIO;
    }

    uint32_t cc = (cmd_res.event.status >> 24) & 0xFFU;
    if (cc != XHCI_COMP_SUCCESS) {
        slot->is_hub = was_hub;
        slot->hub_ss = was_ss;
        slot->hub_nports = prev_nports;
        slot->hub_ttt = prev_ttt;
        xhci_unlock(ctrl, locked);
        return -EAGAIN;
    }

    uint8_t speed_cls = slot->loc.speed_class ? slot->loc.speed_class
                                              : xhci_speed_class(ctrl, slot->port_num, slot->speed);
    bool ok = ((out_slot[0] & (1U << 26)) != 0) &&
              (((out_slot[1] >> 24) & 0xFFU) == info->nports);
    if (ok && speed_cls == XHCI_PORT_SPEED_HIGH) {
        ok = (((out_slot[2] >> 16) & 0x3U) == (info->ttt & 0x3U));
    }
    if (!ok) {
        slot->is_hub = was_hub;
        slot->hub_ss = was_ss;
        slot->hub_nports = prev_nports;
        slot->hub_ttt = prev_ttt;
        xhci_unlock(ctrl, locked);
        return -EAGAIN;
    }

    xhci_unlock(ctrl, locked);
    return 0;
}

int xhci_enumerate_at(struct xhci_controller *ctrl, const struct xhci_location *loc,
                      const struct xhci_enum_seed *seed,
                      uint64_t deadline_ns, uint8_t *slot_id_out)
{
    if (slot_id_out) *slot_id_out = 0;
    if (!ctrl || !loc || !ctrl->cmd_ring_dma.cpu || !ctrl->db_regs || !ctrl->dcbaa_dma.cpu)
        return -EINVAL;

    bool locked = xhci_lock(ctrl);
    if (ctrl->poisoned || ctrl->default_addr_locked_out || ctrl->default_addr_busy) {
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    /* Pre-allocate slot object and zeroed Output Device Context before Enable Slot. */
    struct xhci_slot *slot = (struct xhci_slot *)kmalloc(sizeof(struct xhci_slot));
    if (!slot) {
        xhci_unlock(ctrl, locked);
        return -ENOMEM;
    }
    memset(slot, 0, sizeof(*slot));

    struct xhci_dma_buf dev_ctx_dma;
    int drc = xhci_dma_alloc(ctrl, 4096U, 4096U, 0, &dev_ctx_dma);
    if (drc != 0) {
        kfree(slot);
        xhci_unlock(ctrl, locked);
        return drc;
    }
    memset(dev_ctx_dma.cpu, 0, 4096U);
    xhci_dma_sync(ctrl, &dev_ctx_dma, 0, 4096U, XHCI_DMA_PREPARE_FROM_DEVICE);

    struct xhci_trb en_trb;
    memset(&en_trb, 0, sizeof(en_trb));
    en_trb.control = (XHCI_TRB_TYPE_ENABLE_SLOT << 10) | ctrl->cmd_ring_cycle;

    struct xhci_cmd_result cmd_res;
    int rc = xhci_submit_cmd_until_locked(ctrl, &en_trb, deadline_ns, &cmd_res);
    if (rc != 0 || cmd_res.state != XHCI_CMD_COMPLETED) {
        log_warn("[xhci] root=%u route=0x%05x: enable slot failed (rc=%d, state=%d)\n",
                 (unsigned)loc->root_port, (unsigned)loc->route,
                 rc, (int)cmd_res.state);
        xhci_dma_free(ctrl, &dev_ctx_dma);
        kfree(slot);
        xhci_unlock(ctrl, locked);
        return rc != 0 ? rc : -EIO;
    }

    uint32_t cc = (cmd_res.event.status >> 24) & 0xFF;
    if (cc != XHCI_COMP_SUCCESS) {
        log_warn("[xhci] root=%u route=0x%05x: enable slot cc=%u\n",
                 (unsigned)loc->root_port, (unsigned)loc->route, (unsigned)cc);
        xhci_dma_free(ctrl, &dev_ctx_dma);
        kfree(slot);
        xhci_unlock(ctrl, locked);
        return (cc == XHCI_COMP_NO_SLOTS) ? -ENOSPC : -EIO;
    }

    uint8_t slot_id = (cmd_res.event.control >> 24) & 0xFF;
    uint64_t *dcbaa = (uint64_t *)ctrl->dcbaa_dma.cpu;
    if (slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS ||
        ctrl->slots[slot_id] != NULL || dcbaa[slot_id] != 0) {
        ctrl->poisoned = true;
        xhci_dma_free(ctrl, &dev_ctx_dma);
        kfree(slot);
        xhci_unlock(ctrl, locked);
        return -EIO;
    }

    /* Publish DCBAA before any further allocation or target-slot command. */
    dcbaa[slot_id] = dev_ctx_dma.bus;
    xhci_dma_sync(ctrl, &ctrl->dcbaa_dma, (size_t)slot_id * sizeof(uint64_t),
                  sizeof(uint64_t), XHCI_DMA_TO_DEVICE);
    xhci_dma_wmb();

    slot->ctrl = ctrl;
    slot->slot_id = slot_id;
    slot->loc = *loc;
    slot->port_num = loc->root_port;
    slot->speed = loc->speed_id;
    slot->dev_ctx_dma = dev_ctx_dma;
    slot->ctx_published = true;
    slot->active = true;
    ctrl->slots[slot_id] = slot;

    ctrl->default_addr_busy = true;
    ctrl->default_addr_root_port = loc->root_port;

    rc = xhci_address_device_until_locked(ctrl, slot_id, deadline_ns);
    if (rc != 0) {
        uint64_t cleanup_deadline = arch_clocksource_read_ns() + 500000000ULL;
        if (!slot->disabled && !slot->poisoned && !ctrl->poisoned) {
            struct xhci_slot_alloc_result dres;
            if (xhci_raw_disable_slot_locked(ctrl, slot_id, cleanup_deadline, &dres) == 0 &&
                dres.disable_confirmed) {
                slot->disabled = true;
                slot->ctx_published = false;
                dcbaa[slot_id] = 0;
                xhci_dma_sync(ctrl, &ctrl->dcbaa_dma, (size_t)slot_id * sizeof(uint64_t),
                              sizeof(uint64_t), XHCI_DMA_TO_DEVICE);
            } else {
                slot->poisoned = true;
                slot->dma_retained = true;
            }
        }
        if (!slot->dma_retained && !slot->ctx_published) {
            ctrl->slots[slot_id] = NULL;
            xhci_dma_free(ctrl, &slot->dev_ctx_dma);
            kfree(slot);
        }
        if (loc->depth == 0 && loc->root_port < 256 && ctrl->port_proto[loc->root_port] == 2) {
            if (xhci_usb2_root_isolate(ctrl, loc->root_port, cleanup_deadline) != 0)
                ctrl->default_addr_locked_out = true;
        }
        ctrl->default_addr_busy = false;
        xhci_unlock(ctrl, locked);
        return rc;
    }

    ctrl->default_addr_busy = false;
    xhci_unlock(ctrl, locked);

    if (seed) {
        struct usb_device_descriptor desc;
        rc = xhci_get_device_descriptor(ctrl, slot_id, &desc);
        if (rc != 0) {
            xhci_free_slot(ctrl, slot_id);
            return rc;
        }
        struct usb_config_descriptor cfg;
        rc = xhci_get_config_descriptor(ctrl, slot_id, &cfg);
        if (rc <= 0) {
            xhci_free_slot(ctrl, slot_id);
            return rc < 0 ? rc : -EIO;
        }
        uint16_t cfg_actual_len = (uint16_t)rc;
        if (!seed->identity ||
            seed->identity_len != sizeof(desc) + cfg_actual_len ||
            memcmp(&desc, seed->identity, sizeof(desc)) != 0 ||
            memcmp(slot->data_dma.cpu, seed->identity + sizeof(desc), cfg_actual_len) != 0) {
            xhci_free_slot(ctrl, slot_id);
            return -EIO;
        }
        rc = xhci_setup_endpoint_rings(slot, (const uint8_t *)slot->data_dma.cpu,
                                       cfg_actual_len);
        if (rc != 0) {
            xhci_free_slot(ctrl, slot_id);
            return rc;
        }
        slot->is_hub = true;
        slot->hub_ss = seed->hub.superspeed;
        slot->hub_nports = seed->hub.nports;
        slot->hub_ttt = seed->hub.ttt;

        rc = xhci_configure_endpoints(ctrl, slot_id);
        if (rc != 0) {
            xhci_free_slot(ctrl, slot_id);
            return rc;
        }
        rc = xhci_set_configuration(ctrl, slot_id, cfg.bConfigurationValue);
        if (rc != 0) {
            xhci_free_slot(ctrl, slot_id);
            return rc;
        }
        struct xhci_hub_info verify_hub;
        rc = xhci_hub_read_info(ctrl, slot_id, deadline_ns, &verify_hub);
        if (rc != 0 || verify_hub.nports != seed->hub.nports ||
            verify_hub.ttt != seed->hub.ttt) {
            xhci_free_slot(ctrl, slot_id);
            return rc != 0 ? rc : -EIO;
        }
        uint16_t total_len = (uint16_t)(sizeof(desc) + cfg_actual_len);
        slot->raw_descriptors = kmalloc(total_len);
        if (slot->raw_descriptors) {
            memcpy(slot->raw_descriptors, &desc, sizeof(desc));
            memcpy(slot->raw_descriptors + sizeof(desc), slot->data_dma.cpu, cfg_actual_len);
            slot->raw_descriptors_len = total_len;
        }
    }

    if (slot_id_out) *slot_id_out = slot_id;
    return 0;
}

static struct xhci_ep_ring *xhci_intr_in_lookup_ring(struct xhci_controller *ctrl,
                                                      uint8_t slot_id, uint8_t dci)
{
    if (!ctrl)
        return NULL;
    if (slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS ||
        dci < XHCI_MIN_ENDPOINT_DCI || dci > XHCI_MAX_ENDPOINT_DCI)
        return NULL;

    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (!slot || !slot->active || slot->disabled || slot->poisoned || !slot->configured)
        return NULL;
    if (!slot->ep_rings || dci > slot->max_dci)
        return NULL;

    struct xhci_ep_ring *ring = slot->ep_rings[dci];
    if (!ring || !ring->active || !ring->ring_dma.cpu || !ring->ring_dma.bus)
        return NULL;
    if (ring->ep_type != XHCI_EP_TYPE_INTR_IN)
        return NULL;

    return ring;
}

int xhci_intr_in_prepare_locked(struct xhci_controller *ctrl, uint8_t slot, uint8_t dci)
{
    if (!ctrl)
        return -EINVAL;
    if (ctrl->poisoned)
        return -EIO;

    struct xhci_ep_ring *ring = xhci_intr_in_lookup_ring(ctrl, slot, dci);
    if (!ring)
        return -EINVAL;
    if (ring->max_packet_size == 0 || ring->max_packet_size > 1024)
        return -EINVAL;
    if (ring->intr_retired)
        return -EINVAL;
    if (ring->intr_bound)
        return -EBUSY;

    if (!ring->intr_buf_dma.bus) {
        int arc = xhci_dma_alloc(ctrl, 4096U, 4096U, 65536U, &ring->intr_buf_dma);
        if (arc != 0)
            return arc;
    }

    if (!xhci_dma_addr_ok(ctrl, ring->intr_buf_dma.bus, ring->max_packet_size, 1U, 4096U)) {
        return -EIO;
    }

    memset(ring->intr_buf_dma.cpu, 0, 4096U);
    xhci_dma_sync(ctrl, &ring->intr_buf_dma, 0, ring->max_packet_size,
                  XHCI_DMA_PREPARE_FROM_DEVICE);

    ring->intr_bound = true;
    ring->intr_retired = false;
    ring->intr_pending = false;
    ring->intr_pending_trb_bus = 0;
    ring->intr_result_valid = false;
    memset(&ring->intr_result, 0, sizeof(ring->intr_result));
    return 0;
}

int xhci_intr_in_submit_locked(struct xhci_controller *ctrl, uint8_t slot, uint8_t dci)
{
    if (!ctrl || !ctrl->db_regs)
        return -EINVAL;
    if (ctrl->poisoned || !ctrl->running)
        return -EIO;

    struct xhci_ep_ring *ring = xhci_intr_in_lookup_ring(ctrl, slot, dci);
    if (!ring || !ring->intr_bound || ring->intr_retired)
        return -EINVAL;
    if (ring->td_barred || ring->intr_pending || ring->intr_result_valid)
        return -EBUSY;
    if (ring->max_packet_size == 0 || ring->max_packet_size > 1024)
        return -EINVAL;
    if (!ring->intr_buf_dma.bus || !ring->intr_buf_dma.cpu)
        return -EINVAL;

    if (!xhci_dma_addr_ok(ctrl, ring->intr_buf_dma.bus, ring->max_packet_size, 1U, 4096U) ||
        !xhci_dma_addr_ok(ctrl, ring->ring_dma.bus, 4096U, 4096U, 65536U)) {
        return -EIO;
    }

    xhci_dma_sync(ctrl, &ring->intr_buf_dma, 0, ring->max_packet_size,
                  XHCI_DMA_PREPARE_FROM_DEVICE);

    struct xhci_trb trb;
    memset(&trb, 0, sizeof(trb));
    trb.parameter = ring->intr_buf_dma.bus;
    trb.status = (uint32_t)ring->max_packet_size & 0x1FFFFU; /* TD Size = 0 */
    trb.control = (XHCI_TRB_TYPE_NORMAL << 10) | XHCI_TRB_C_IOC; /* IOC=1, CH=0 */

    /* Record wrap-normalized pending TRB pointer before TRB cycle becomes visible. */
    uint32_t next_idx = (ring->enqueue >= XHCI_TRB_RING_SIZE - 1) ? 0U : ring->enqueue;
    ring->intr_pending_trb_bus = ring->ring_dma.bus + (uint64_t)next_idx * sizeof(struct xhci_trb);
    ring->intr_pending = true;
    xhci_dma_wmb();

    int rc = xhci_ring_enqueue_trb(ctrl, &ring->ring_dma,
                                   &ring->enqueue, &ring->cycle,
                                   &trb, NULL);
    if (rc != 0) {
        ring->intr_pending = false;
        ring->intr_pending_trb_bus = 0;
        return rc;
    }

    xhci_dma_wmb();
    xhci_write32(ctrl->db_regs + (uint32_t)slot * 4U, (uint32_t)dci);
    return 0;
}

int xhci_intr_in_take_locked(struct xhci_controller *ctrl, uint8_t slot, uint8_t dci,
                             uint8_t *dst, size_t cap, struct xhci_intr_in_result *out)
{
    if (!out)
        return -EINVAL;

    struct xhci_ep_ring *ring = xhci_intr_in_lookup_ring(ctrl, slot, dci);
    if (!ring || !ring->intr_bound || ring->intr_retired)
        return -EINVAL;

    if (!ring->intr_result_valid)
        return 0;

    bool ok_cc = (ring->intr_result.cc == XHCI_COMP_SUCCESS ||
                  ring->intr_result.cc == XHCI_COMP_SHORT_TX);
    bool copy_data = ok_cc && !ring->intr_result.bad_length;

    if (copy_data && ring->intr_result.actual > 0) {
        if (cap < ring->intr_result.actual)
            return -ENOSPC;
        if (!dst)
            return -EINVAL;
        xhci_dma_sync(ctrl, &ring->intr_buf_dma, 0, ring->intr_result.actual,
                      XHCI_DMA_COMPLETE_FROM_DEVICE);
        memcpy(dst, ring->intr_buf_dma.cpu, ring->intr_result.actual);
    }

    *out = ring->intr_result;
    ring->intr_result_valid = false;
    return 1;
}

void xhci_intr_in_retire_locked(struct xhci_controller *ctrl, uint8_t slot, uint8_t dci)
{
    if (!ctrl || slot < 1 || slot > XHCI_MAX_MANAGED_SLOTS ||
        dci < XHCI_MIN_ENDPOINT_DCI || dci > XHCI_MAX_ENDPOINT_DCI)
        return;

    struct xhci_slot *s = ctrl->slots[slot];
    if (!s || !s->ep_rings || dci > s->max_dci)
        return;

    struct xhci_ep_ring *ring = s->ep_rings[dci];
    if (!ring)
        return;

    ring->intr_retired = true;
    ring->intr_bound = false;
    ring->intr_pending = false;
    ring->intr_pending_trb_bus = 0;
    ring->intr_result_valid = false;
    memset(&ring->intr_result, 0, sizeof(ring->intr_result));
}

unsigned xhci_intr_in_pump_locked(struct xhci_controller *ctrl, unsigned budget)
{
    if (!ctrl || !ctrl->event_ring_dma.cpu || !ctrl->rt_regs || budget == 0)
        return 0;

    unsigned processed = 0;
    struct xhci_trb evt;
    while (processed < budget && xhci_event_pop_locked(ctrl, &evt)) {
        processed++;
        if (xhci_intr_in_dispatch_locked(ctrl, &evt))
            continue;

        uint32_t evt_type = (evt.control >> 10) & 0x3F;
        if (evt_type == XHCI_TRB_TYPE_PORT_STATUS_EVT) {
            uint8_t port_id = xhci_extract_psc_port_id(&evt);
            log_debug("[xhci] queued asynchronous Port Status Change Event (port %u)\n",
                      (unsigned)port_id);
            xhci_psc_enqueue(ctrl, port_id, arch_clocksource_read_ns());
            continue;
        }
        log_warn("[xhci] worker dropping unexpected event type %u\n", evt_type);
    }
    return processed;
}

/* Driver declaration lives in kernel/driver/xhci_pci.c */
