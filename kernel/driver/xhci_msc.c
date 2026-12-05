/* kernel/driver/xhci_msc.c — xHCI USB Mass Storage adapter */
#include <device/boot.h>
#include <device/device.h>
#include <driver/usb_msc.h>
#include <driver/xhci.h>
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <subsys/subsys.h>

#define XHCI_MSC_MAX_DISKS 26

struct xhci_msc_ctx {
    struct xhci_controller *ctrl;
    uint8_t slot_id;
    uint8_t in_addr;
    uint8_t out_addr;
    uint8_t in_dci;
    uint8_t out_dci;
};

static struct xhci_msc_ctx s_msc_ctxs[XHCI_MSC_MAX_DISKS];

static int xhci_msc_control_no_data(void *ctx, uint8_t request_type, uint8_t request,
                                    uint16_t value, uint16_t index)
{
    struct xhci_msc_ctx *c = ctx;
    if (!c || !c->ctrl)
        return -EINVAL;
    return xhci_control_no_data(c->ctrl, c->slot_id, request_type, request, value, index);
}

static int xhci_msc_bulk(void *ctx, uint8_t ep_addr, void *buf, size_t len, size_t *actual)
{
    struct xhci_msc_ctx *c = ctx;
    if (!c || !c->ctrl)
        return -EINVAL;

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
    if (ep_addr != c->in_addr && ep_addr != c->out_addr)
        return -EINVAL;
    return xhci_clear_halt(c->ctrl, c->slot_id, ep_addr);
}

static int xhci_msc_recover_timeout(void *ctx, uint8_t ep_addr)
{
    struct xhci_msc_ctx *c = ctx;
    if (!c || !c->ctrl)
        return -EINVAL;

    uint8_t dci;
    if (ep_addr == c->in_addr)
        dci = c->in_dci;
    else if (ep_addr == c->out_addr)
        dci = c->out_dci;
    else
        return -EINVAL;

    return xhci_recover_bulk_timeout(c->ctrl, c->slot_id, dci);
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
        if (!slot->msc_iface.active) {
            if (slot->iface.active && slot->iface.class_code == 0x08) {
                log_warn("[xhci-msc] no-bot-interface %s slot=%u iface=%02x:%02x:%02x\n",
                         xhci_ctrl_loc(ctrl),
                         (unsigned)slot->slot_id,
                         (unsigned)slot->iface.class_code,
                         (unsigned)slot->iface.subclass_code,
                         (unsigned)slot->iface.protocol);
            }
            continue;
        }
        if (!xhci_slot_transport_usable(ctrl, slot->slot_id))
            continue;

        if (*next_disk >= XHCI_MSC_MAX_DISKS) {
            log_warn("xhci_msc: disk name limit (usba..usbz) reached\n");
            return 0;
        }

        struct xhci_msc_ctx *ctx = &s_msc_ctxs[*next_disk];
        ctx->ctrl = ctrl;
        ctx->slot_id = slot->slot_id;
        ctx->in_addr = slot->msc_iface.in_addr;
        ctx->out_addr = slot->msc_iface.out_addr;
        ctx->in_dci = slot->msc_iface.in_dci;
        ctx->out_dci = slot->msc_iface.out_dci;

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
            .boot_source_id = boot_source_id,
        };

        char name[5] = { 'u', 's', 'b', (char)('a' + *next_disk), '\0' };
        log_info("[xhci-msc] probing disk=%s %s slot=%u\n",
                 name, xhci_ctrl_loc(ctrl), (unsigned)slot->slot_id);
        int rc = usb_msc_probe(&transport,
                               slot->msc_iface.interface_num,
                               slot->msc_iface.in_addr,
                               slot->msc_iface.out_addr,
                               name,
                               NULL);
        if (rc == 0) {
            log_info("[xhci-msc] disk=%s %s slot=%u\n",
                     name, xhci_ctrl_loc(ctrl), (unsigned)slot->slot_id);
            (*next_disk)++;
        } else {
            log_warn("[xhci-msc] probe failed disk=%s %s slot=%u rc=%d\n",
                     name, xhci_ctrl_loc(ctrl), (unsigned)slot->slot_id, rc);
        }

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

static const char *const xhci_msc_requires_aarch64[] = {
    "q8b-xhci", "rp1-xhci", "virtio-blk", "device-boot"
};
static const char *const xhci_msc_requires_x86[] = {
    "device-boot"
};

static int xhci_msc_register_for_arch(bool use_aarch64_deps)
{
    const char *const *deps = use_aarch64_deps ? xhci_msc_requires_aarch64
                                               : xhci_msc_requires_x86;
    unsigned count = use_aarch64_deps
        ? (unsigned)(sizeof(xhci_msc_requires_aarch64) / sizeof(xhci_msc_requires_aarch64[0]))
        : (unsigned)(sizeof(xhci_msc_requires_x86) / sizeof(xhci_msc_requires_x86[0]));
    return register_subsys_deps("usb-msc", xhci_msc_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                deps, count);
}

#ifdef OS01_HOST_TEST
int xhci_msc__test_register(bool use_aarch64_deps)
{
    return xhci_msc_register_for_arch(use_aarch64_deps);
}
#else
static int xhci_msc_register(void)
{
#ifdef __aarch64__
    return xhci_msc_register_for_arch(true);
#else
    return xhci_msc_register_for_arch(false);
#endif
}
SUBSYS_INITCALL(xhci_msc_register);
#endif
