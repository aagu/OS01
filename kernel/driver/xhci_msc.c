/* kernel/driver/xhci_msc.c — xHCI USB Mass Storage adapter with dynamic hotplug */
#include <arch/spinlock.h>
#include <block/blockdev.h>
#include <device/boot.h>
#include <device/device.h>
#include <driver/usb_msc.h>
#include <driver/xhci.h>
#include <driver/xhci_msc.h>
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <subsys/subsys.h>

#ifndef OS01_HOST_TEST
#include <memory/slab.h>
#else
extern size_t kfree(void *ptr) __attribute__((weak));
#endif

#define XHCI_MSC_MAX_DISKS 26

struct gpt_info;

/* Optional runtime hooks: resolved in full kernel builds, NULL in standalone
 * xHCI hosttests that stub usb_msc_probe() without linking blockdev/devfs/gpt. */
extern int block_alloc_disk_name(const char *prefix, char *out_name,
                                 size_t max_len) __attribute__((weak));
extern int devfs_register_blkdev(const char *name,
                                 block_device_t *dev) __attribute__((weak));
extern void usb_msc_disconnect(block_device_t *bdev) __attribute__((weak));
extern struct gpt_info *gpt_scan(block_device_t *disk) __attribute__((weak));

struct xhci_msc_ctx {
    bool in_use;
    bool detached;
    struct xhci_controller *ctrl;
    uint8_t slot_id;
    uint8_t in_addr;
    uint8_t out_addr;
    uint8_t in_dci;
    uint8_t out_dci;
    block_device_t *bdev;
    char name[BLOCKDEV_NAME_MAX];
};

static struct xhci_msc_ctx s_msc_ctxs[XHCI_MSC_MAX_DISKS];
static spinlock_T s_msc_lock = SPINLOCK_INIT;

static int xhci_msc_control_no_data(void *ctx, uint8_t request_type, uint8_t request,
                                    uint16_t value, uint16_t index)
{
    struct xhci_msc_ctx *c = ctx;
    if (!c || !c->ctrl)
        return -EINVAL;
    if (__atomic_load_n(&c->detached, __ATOMIC_ACQUIRE))
        return -EIO;
    return xhci_control_no_data(c->ctrl, c->slot_id, request_type, request, value, index);
}

static int xhci_msc_bulk(void *ctx, uint8_t ep_addr, void *buf, size_t len, size_t *actual)
{
    struct xhci_msc_ctx *c = ctx;
    if (!c || !c->ctrl)
        return -EINVAL;
    if (__atomic_load_n(&c->detached, __ATOMIC_ACQUIRE))
        return -EIO;

    uint8_t dci;
    if (ep_addr == c->in_addr)
        dci = c->in_dci;
    else if (ep_addr == c->out_addr)
        dci = c->out_dci;
    else
        return -EINVAL;

    return xhci_bulk_transfer(c->ctrl, c->slot_id, dci, buf, len, actual);
}

static int xhci_msc_clear_halt(void *ctx, uint8_t ep_addr)
{
    struct xhci_msc_ctx *c = ctx;
    if (!c || !c->ctrl)
        return -EINVAL;
    if (__atomic_load_n(&c->detached, __ATOMIC_ACQUIRE))
        return -EIO;
    if (ep_addr != c->in_addr && ep_addr != c->out_addr)
        return -EINVAL;
    return xhci_clear_halt(c->ctrl, c->slot_id, ep_addr);
}

static int xhci_msc_recover_timeout(void *ctx, uint8_t ep_addr)
{
    struct xhci_msc_ctx *c = ctx;
    if (!c || !c->ctrl)
        return -EINVAL;
    if (__atomic_load_n(&c->detached, __ATOMIC_ACQUIRE))
        return -EIO;

    uint8_t dci;
    if (ep_addr == c->in_addr)
        dci = c->in_dci;
    else if (ep_addr == c->out_addr)
        dci = c->out_dci;
    else
        return -EINVAL;

    return xhci_recover_bulk_timeout(c->ctrl, c->slot_id, dci);
}

static void xhci_msc_ctx_release(void *ctx)
{
    struct xhci_msc_ctx *c = ctx;
    if (!c)
        return;
    uint64_t flags = spin_lock_irqsave(&s_msc_lock);
    c->in_use = false;
    c->detached = false;
    c->ctrl = NULL;
    c->slot_id = 0;
    c->in_addr = 0;
    c->out_addr = 0;
    c->in_dci = 0;
    c->out_dci = 0;
    c->bdev = NULL;
    c->name[0] = '\0';
    spin_unlock_irqrestore(&s_msc_lock, flags);
}

static struct xhci_msc_ctx *xhci_msc_alloc_ctx(struct xhci_controller *ctrl,
                                               uint8_t slot_id,
                                               uint8_t *out_idx,
                                               bool *already_bound)
{
    *already_bound = false;
    uint64_t flags = spin_lock_irqsave(&s_msc_lock);
    for (uint8_t i = 0; i < XHCI_MSC_MAX_DISKS; i++) {
        if (s_msc_ctxs[i].in_use && !s_msc_ctxs[i].detached &&
            s_msc_ctxs[i].ctrl == ctrl && s_msc_ctxs[i].slot_id == slot_id) {
            *already_bound = true;
            spin_unlock_irqrestore(&s_msc_lock, flags);
            return NULL;
        }
    }
    for (uint8_t i = 0; i < XHCI_MSC_MAX_DISKS; i++) {
        if (!s_msc_ctxs[i].in_use) {
            struct xhci_msc_ctx *c = &s_msc_ctxs[i];
            memset(c, 0, sizeof(*c));
            c->in_use = true;
            c->detached = false;
            c->ctrl = ctrl;
            c->slot_id = slot_id;
            *out_idx = i;
            spin_unlock_irqrestore(&s_msc_lock, flags);
            return c;
        }
    }
    spin_unlock_irqrestore(&s_msc_lock, flags);
    return NULL;
}

int xhci_msc_attach_slot(struct xhci_controller *ctrl, uint8_t slot_id,
                         bool publish_runtime)
{
    if (!ctrl || !ctrl->running || ctrl->poisoned ||
        slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS)
        return -EINVAL;

    struct xhci_slot *slot = ctrl->slots[slot_id];
    if (!slot || !slot->active || !slot->configured ||
        slot->disabled || slot->poisoned)
        return -ENODEV;

    if (!slot->msc_iface.active) {
        if (slot->iface.active && slot->iface.class_code == 0x08) {
            log_warn("[xhci-msc] no-bot-interface %s slot=%u iface=%02x:%02x:%02x\n",
                     xhci_ctrl_loc(ctrl),
                     (unsigned)slot->slot_id,
                     (unsigned)slot->iface.class_code,
                     (unsigned)slot->iface.subclass_code,
                     (unsigned)slot->iface.protocol);
        }
        return -ENOENT;
    }
    if (!xhci_slot_transport_usable(ctrl, slot->slot_id))
        return -ENODEV;

    uint8_t ctx_idx = 0;
    bool already_bound = false;
    struct xhci_msc_ctx *ctx = xhci_msc_alloc_ctx(ctrl, slot->slot_id,
                                                  &ctx_idx, &already_bound);
    if (already_bound)
        return 0;
    if (!ctx) {
        log_warn("xhci_msc: disk slot limit (usba..usbz) reached\n");
        return -ENOSPC;
    }

    ctx->in_addr = slot->msc_iface.in_addr;
    ctx->out_addr = slot->msc_iface.out_addr;
    ctx->in_dci = slot->msc_iface.in_dci;
    ctx->out_dci = slot->msc_iface.out_dci;

    char name[BLOCKDEV_NAME_MAX];
    memset(name, 0, sizeof(name));
    if (block_alloc_disk_name) {
        if (block_alloc_disk_name("usb", name, sizeof(name)) != 0) {
            xhci_msc_ctx_release(ctx);
            log_warn("xhci_msc: disk name limit (usba..usbz) reached\n");
            return -ENOSPC;
        }
    } else {
        name[0] = 'u';
        name[1] = 's';
        name[2] = 'b';
        name[3] = (char)('a' + ctx_idx);
        name[4] = '\0';
    }
    strncpy(ctx->name, name, sizeof(ctx->name) - 1);

    uint32_t boot_source_id = 0u;
    if (ctrl->boot_route.profile_id != 0u &&
        slot->loc.root_port == ctrl->boot_route.root_port &&
        slot->loc.depth == ctrl->boot_route.depth &&
        slot->loc.route == ctrl->boot_route.route &&
        (slot->loc.speed_class == XHCI_PORT_SPEED_HIGH ||
         xhci_speed_class(ctrl, slot->loc.root_port, slot->loc.speed_id) == XHCI_PORT_SPEED_HIGH)) {
        boot_source_id = ctrl->boot_route.profile_id;
    }

    struct usb_msc_transport transport = {
        .ctx = ctx,
        .control_no_data = xhci_msc_control_no_data,
        .bulk = xhci_msc_bulk,
        .clear_halt = xhci_msc_clear_halt,
        .recover_timeout = xhci_msc_recover_timeout,
        .release = xhci_msc_ctx_release,
        .boot_source_id = boot_source_id,
    };

    log_info("[xhci-msc] probing disk=%s %s slot=%u\n",
             name, xhci_ctrl_loc(ctrl), (unsigned)slot->slot_id);
    block_device_t *bdev = NULL;
    int rc = usb_msc_probe(&transport,
                           slot->msc_iface.interface_num,
                           slot->msc_iface.in_addr,
                           slot->msc_iface.out_addr,
                           name,
                           &bdev);
    if (rc != 0) {
        log_warn("[xhci-msc] probe failed disk=%s %s slot=%u rc=%d\n",
                 name, xhci_ctrl_loc(ctrl), (unsigned)slot->slot_id, rc);
        xhci_msc_ctx_release(ctx);
        return rc;
    }

    /* Record bdev under s_msc_lock; if a concurrent detach raced with probe,
     * immediately tear down the freshly registered bdev. */
    bool raced_detach = false;
    uint64_t flags = spin_lock_irqsave(&s_msc_lock);
    if (ctx->detached) {
        raced_detach = true;
    } else {
        ctx->bdev = bdev;
    }
    spin_unlock_irqrestore(&s_msc_lock, flags);

    if (raced_detach) {
        if (bdev && usb_msc_disconnect)
            usb_msc_disconnect(bdev);
        else
            xhci_msc_ctx_release(ctx);
        return -ENODEV;
    }

    if (publish_runtime && bdev) {
        if (devfs_register_blkdev) {
            int drc = devfs_register_blkdev(bdev->name, bdev);
            if (drc != 0 && drc != -EEXIST) {
                log_warn("[xhci-msc] devfs_register_blkdev(%s) failed rc=%d\n",
                         bdev->name, drc);
            }
        }
        if (gpt_scan) {
            struct gpt_info *gpt = gpt_scan(bdev);
            if (gpt) {
#ifndef OS01_HOST_TEST
                kfree(gpt);
#else
                if (kfree)
                    kfree(gpt);
#endif
            }
        }
    }

    log_info("[xhci-msc] disk=%s %s slot=%u\n",
             name, xhci_ctrl_loc(ctrl), (unsigned)slot->slot_id);
    return 0;
}

void xhci_msc_detach_slot(struct xhci_controller *ctrl, uint8_t slot_id)
{
    if (!ctrl || slot_id < 1 || slot_id > XHCI_MAX_MANAGED_SLOTS)
        return;

    struct xhci_msc_ctx *victim = NULL;
    block_device_t *bdev = NULL;
    char name[BLOCKDEV_NAME_MAX];
    name[0] = '\0';

    uint64_t flags = spin_lock_irqsave(&s_msc_lock);
    for (uint8_t i = 0; i < XHCI_MSC_MAX_DISKS; i++) {
        if (s_msc_ctxs[i].in_use && !s_msc_ctxs[i].detached &&
            s_msc_ctxs[i].ctrl == ctrl && s_msc_ctxs[i].slot_id == slot_id) {
            victim = &s_msc_ctxs[i];
            __atomic_store_n(&victim->detached, true, __ATOMIC_RELEASE);
            bdev = victim->bdev;
            victim->bdev = NULL;
            strncpy(name, victim->name, sizeof(name) - 1);
            name[sizeof(name) - 1] = '\0';
            break;
        }
    }
    spin_unlock_irqrestore(&s_msc_lock, flags);

    if (!victim)
        return;

    log_info("[xhci-msc] detaching disk=%s %s slot=%u\n",
             name[0] ? name : "usb?", xhci_ctrl_loc(ctrl), (unsigned)slot_id);

    if (bdev && usb_msc_disconnect) {
        usb_msc_disconnect(bdev);
    } else if (!bdev) {
        /* Hosttests that stub usb_msc_probe() without producing a bdev. */
        xhci_msc_ctx_release(victim);
    }
}

int xhci_msc_probe_controller(struct xhci_controller *ctrl, uint8_t *next_disk)
{
    if (!ctrl || !ctrl->running || ctrl->poisoned || !next_disk)
        return 0;

    for (uint8_t si = 1; si <= XHCI_MAX_MANAGED_SLOTS; si++) {
        struct xhci_slot *slot = ctrl->slots[si];
        if (!slot || !slot->active || !slot->configured ||
            slot->disabled || slot->poisoned)
            continue;
        if (*next_disk >= XHCI_MSC_MAX_DISKS) {
            log_warn("xhci_msc: disk name limit (usba..usbz) reached\n");
            return 0;
        }

        int rc = xhci_msc_attach_slot(ctrl, si, false);
        if (rc == 0)
            (*next_disk)++;

        if (ctrl->poisoned) {
            if (!ctrl->halted_confirmed) {
                (void)xhci_stop(ctrl);
                if (!ctrl->halted_confirmed)
                    ctrl->dma_retained = true;
            }
            return DEVICE_UNSAFE;
        }
    }
    return 0;
}

static int xhci_msc_init(void)
{
    uint8_t next_disk = 0;
    uint8_t nctrl = xhci_controller_count();

    for (uint8_t ci = 0; ci < nctrl; ci++) {
        if (xhci_msc_probe_controller(xhci_controller_get(ci), &next_disk) == DEVICE_UNSAFE) {
            device_fail_unsafe(NULL, "xhci-msc: controller poisoned during MSC probe");
            return DEVICE_UNSAFE;
        }
        if (next_disk >= XHCI_MSC_MAX_DISKS)
            break;
    }

    return 0;
}

static const char *const xhci_msc_requires[] = {
    "usb-host"
};

static int xhci_msc_register(void)
{
    return register_subsys_deps("usb-msc", xhci_msc_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                xhci_msc_requires,
                                (unsigned)(sizeof(xhci_msc_requires) /
                                           sizeof(xhci_msc_requires[0])));
}

#ifdef OS01_HOST_TEST
int xhci_msc__test_register(bool use_aarch64_deps)
{
    (void)use_aarch64_deps;
    return xhci_msc_register();
}
#else
SUBSYS_INITCALL(xhci_msc_register);
#endif
