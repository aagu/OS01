/* kernel/driver/usb_devfs.c — USB devfs node registration and attributes */
#include <arch/features.h>
#include <driver/usb_devfs.h>
#include <driver/xhci.h>
#include <fs/devfs.h>
#include <subsys/subsys.h>
#include <memory/slab.h>
#include <log/log.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static const char *s_attr_names[USB_ATTR_COUNT] = {
    [USB_ATTR_BUS]         = "bus",
    [USB_ATTR_DEVNUM]      = "devnum",
    [USB_ATTR_PORT]        = "port",
    [USB_ATTR_VENDOR]      = "vendor",
    [USB_ATTR_PRODUCT]     = "product",
    [USB_ATTR_CLASS]       = "class",
    [USB_ATTR_SUBCLASS]    = "subclass",
    [USB_ATTR_PROTOCOL]    = "protocol",
    [USB_ATTR_SPEED]       = "speed",
    [USB_ATTR_DESCRIPTORS] = "descriptors",
};

static const char *usb_speed_to_str(uint8_t speed)
{
    switch (speed) {
    case XHCI_PORT_SPEED_FULL:  return "full";
    case XHCI_PORT_SPEED_LOW:   return "low";
    case XHCI_PORT_SPEED_HIGH:  return "high";
    case XHCI_PORT_SPEED_SUPER: return "super";
    default:                    return "unknown";
    }
}

usb_devfs_slot_t *usb_devfs_snapshot_create(uint8_t bus_id, const struct xhci_slot *slot)
{
    if (!slot) return NULL;

    usb_devfs_slot_t *snap = (usb_devfs_slot_t *)kmalloc(sizeof(usb_devfs_slot_t));
    if (!snap) return NULL;
    memset(snap, 0, sizeof(*snap));

    snap->refcount = 1;
    snap->bus_id   = bus_id;
    snap->slot_id  = slot->slot_id;
    snap->port_num = slot->loc.root_port ? slot->loc.root_port : slot->port_num;
    snap->depth    = slot->loc.depth;
    snap->route    = slot->loc.route;
    snap->speed    = slot->speed;
    snap->desc     = slot->desc;

    if (slot->raw_descriptors && slot->raw_descriptors_len > 0) {
        snap->raw_descriptors = (uint8_t *)kmalloc(slot->raw_descriptors_len);
        if (!snap->raw_descriptors) {
            kfree(snap);
            return NULL;
        }
        memcpy(snap->raw_descriptors, slot->raw_descriptors, slot->raw_descriptors_len);
        snap->raw_descriptors_len = slot->raw_descriptors_len;
    }

    return snap;
}

void usb_devfs_slot_get(usb_devfs_slot_t *snap)
{
    if (!snap) return;
    __atomic_add_fetch(&snap->refcount, 1, __ATOMIC_RELAXED);
}

void usb_devfs_slot_put(usb_devfs_slot_t *snap)
{
    if (!snap) return;
    if (__atomic_sub_fetch(&snap->refcount, 1, __ATOMIC_ACQ_REL) == 0) {
        if (snap->raw_descriptors) {
            kfree(snap->raw_descriptors);
            snap->raw_descriptors = NULL;
        }
        kfree(snap);
    }
}

int usb_devfs_format_snapshot_attr(const usb_devfs_slot_t *snap,
                                    usb_attr_id_t attr, char *buf, size_t size)
{
    if (!snap || attr >= USB_ATTR_COUNT) return -EINVAL;

    switch (attr) {
    case USB_ATTR_BUS:
        return snprintf(buf, size, "%u\n", (unsigned int)snap->bus_id);
    case USB_ATTR_DEVNUM:
        return snprintf(buf, size, "%u\n", (unsigned int)snap->slot_id);
    case USB_ATTR_PORT:
        return snprintf(buf, size, "%u\n", (unsigned int)snap->port_num);
    case USB_ATTR_VENDOR:
        return snprintf(buf, size, "0x%04x\n", (unsigned int)snap->desc.idVendor);
    case USB_ATTR_PRODUCT:
        return snprintf(buf, size, "0x%04x\n", (unsigned int)snap->desc.idProduct);
    case USB_ATTR_CLASS:
        return snprintf(buf, size, "0x%02x\n", (unsigned int)snap->desc.bDeviceClass);
    case USB_ATTR_SUBCLASS:
        return snprintf(buf, size, "0x%02x\n", (unsigned int)snap->desc.bDeviceSubClass);
    case USB_ATTR_PROTOCOL:
        return snprintf(buf, size, "0x%02x\n", (unsigned int)snap->desc.bDeviceProtocol);
    case USB_ATTR_SPEED:
        return snprintf(buf, size, "%s\n", usb_speed_to_str(snap->speed));
    case USB_ATTR_DESCRIPTORS:
        if (!snap->raw_descriptors || snap->raw_descriptors_len == 0) return 0;
        if (buf && size > 0) {
            size_t n = (size < snap->raw_descriptors_len) ? size : snap->raw_descriptors_len;
            memcpy(buf, snap->raw_descriptors, n);
        }
        return (int)snap->raw_descriptors_len;
    default:
        return -EINVAL;
    }
}

int usb_devfs_format_attr(const struct xhci_slot *slot, uint8_t bus_id,
                           usb_attr_id_t attr, char *buf, size_t size)
{
    if (!slot || attr >= USB_ATTR_COUNT) return -EINVAL;

    usb_devfs_slot_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.bus_id              = bus_id;
    snap.slot_id             = slot->slot_id;
    snap.port_num            = slot->port_num;
    snap.speed               = slot->speed;
    snap.desc                = slot->desc;
    snap.raw_descriptors     = slot->raw_descriptors;
    snap.raw_descriptors_len = slot->raw_descriptors_len;
    return usb_devfs_format_snapshot_attr(&snap, attr, buf, size);
}

int usb_attr_read(struct vfs_node *node, uint64_t offset, uint64_t size, void *buffer)
{
    if (!node || !buffer) return -EINVAL;
    if (size == 0) return 0;

    usb_attr_ctx_t *ctx = (usb_attr_ctx_t *)devfs_get_private(node);
    if (!ctx || !ctx->slot) return -ENODEV;

    usb_devfs_slot_t *snap = ctx->slot;

    if (ctx->attr == USB_ATTR_DESCRIPTORS) {
        if (!snap->raw_descriptors || snap->raw_descriptors_len == 0) return 0;
        if (offset >= (uint64_t)snap->raw_descriptors_len) return 0;

        uint64_t avail = (uint64_t)snap->raw_descriptors_len - offset;
        uint64_t n = (size < avail) ? size : avail;
        memcpy(buffer, snap->raw_descriptors + offset, n);
        return (int)n;
    }

    char tmp[USB_DEVFS_FMT_MAX];
    int len = usb_devfs_format_snapshot_attr(snap, (usb_attr_id_t)ctx->attr, tmp, sizeof(tmp));
    if (len < 0) return len;
    if (offset >= (uint64_t)len) return 0;

    uint64_t avail = (uint64_t)len - offset;
    uint64_t n = (size < avail) ? size : avail;
    memcpy(buffer, tmp + offset, n);
    return (int)n;
}

static void usb_attr_release_node(void *private_data)
{
    usb_attr_ctx_t *ctx = (usb_attr_ctx_t *)private_data;
    if (!ctx) return;
    if (ctx->slot) {
        usb_devfs_slot_put(ctx->slot);
        ctx->slot = NULL;
    }
    kfree(ctx);
}

static const struct devfs_ops s_usb_attr_ops = {
    .read         = usb_attr_read,
    .release_node = usb_attr_release_node,
};

int usb_devfs_format_dev_name(uint8_t bus_id, uint8_t root_port,
                              uint8_t depth, uint32_t route,
                              char *buf, size_t size)
{
    if (!buf || size == 0 || bus_id == 0 || root_port == 0)
        return -EINVAL;
    int off = snprintf(buf, size, "%u-%u", (unsigned int)bus_id,
                       (unsigned int)root_port);
    if (off < 0 || (size_t)off >= size)
        return -ENOSPC;
    uint8_t d = (depth > 5U) ? 5U : depth;
    for (uint8_t i = 0; i < d; i++) {
        uint8_t p = (uint8_t)((route >> (i * 4U)) & 0xFU);
        if (p == 0)
            break;
        int n = snprintf(buf + off, size - (size_t)off, ".%u", (unsigned int)p);
        if (n < 0 || (size_t)(off + n) >= size)
            return -ENOSPC;
        off += n;
    }
    return off;
}

int usb_devfs_register_snapshot(usb_devfs_slot_t *snap)
{
    if (!snap) return -EINVAL;

    char dev_name[USB_DEVFS_ID_MAX];
    if (usb_devfs_format_dev_name(snap->bus_id, snap->port_num,
                                  snap->depth, snap->route,
                                  dev_name, sizeof(dev_name)) < 0) {
        return -EINVAL;
    }

    int published = 0;
    for (int a = 0; a < USB_ATTR_COUNT; a++) {
        char path[USB_DEVFS_PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s/%s",
                 USB_DEVFS_NAMESPACE,
                 dev_name,
                 s_attr_names[a]);

        usb_attr_ctx_t *ctx = (usb_attr_ctx_t *)kmalloc(sizeof(usb_attr_ctx_t));
        if (!ctx) continue;
        usb_devfs_slot_get(snap);
        ctx->slot   = snap;
        ctx->bus_id = snap->bus_id;
        ctx->attr   = (uint8_t)a;

        int rc = devfs_register_path(path, ctx, &s_usb_attr_ops);
        if (rc == 0) {
            published++;
        } else if (rc == -EEXIST) {
            usb_devfs_slot_put(snap);
            kfree(ctx);
            published++;
        } else {
            log_warn("[usb_devfs] failed to register %s: %d\n", path, rc);
            usb_devfs_slot_put(snap);
            kfree(ctx);
        }
    }
    return published;
}

int usb_devfs_register_slot(uint8_t bus_id, const struct xhci_slot *slot)
{
    if (!slot) return -EINVAL;

    usb_devfs_slot_t *snap = usb_devfs_snapshot_create(bus_id, slot);
    if (!snap) return -ENOMEM;

    int published = usb_devfs_register_snapshot(snap);
    usb_devfs_slot_put(snap);
    return published;
}

int usb_devfs_unregister_location(uint8_t bus_id, uint8_t root_port,
                                  uint8_t depth, uint32_t route)
{
    char dev_name[USB_DEVFS_ID_MAX];
    if (usb_devfs_format_dev_name(bus_id, root_port, depth, route,
                                  dev_name, sizeof(dev_name)) < 0) {
        return -EINVAL;
    }

    int removed = 0;
    for (int a = 0; a < USB_ATTR_COUNT; a++) {
        char path[USB_DEVFS_PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s/%s",
                 USB_DEVFS_NAMESPACE,
                 dev_name,
                 s_attr_names[a]);

        int rc = devfs_unregister_path(path);
        if (rc == 0) {
            removed++;
        }
    }
    return removed;
}

int usb_devfs_unregister_slot(uint8_t bus_id, uint8_t port_num)
{
    return usb_devfs_unregister_location(bus_id, port_num, 0, 0);
}

int usb_devfs_register_all(void)
{
    uint8_t count = xhci_controller_count();
    int registered = 0;

    for (uint8_t b = 0; b < count; b++) {
        struct xhci_controller *ctrl = xhci_controller_get(b);
        if (!ctrl) continue;

        uint8_t bus_id = b + 1;
        for (uint8_t s = 1; s <= XHCI_MAX_MANAGED_SLOTS; s++) {
            struct xhci_slot *slot = ctrl->slots[s];
            if (slot && slot->active && slot->configured) {
                if (usb_devfs_register_slot(bus_id, slot) > 0) {
                    registered++;
                }
            }
        }
    }

    log_info("[usb_devfs] registered %d USB device(s)\n", registered);
    return registered;
}

#if OS01_HAS_USB && !defined(OS01_HOST_TEST)
static int usb_devfs_publisher_init(void)
{
    return devfs_register_publisher("usb_devfs", usb_devfs_register_all);
}
SUBSYS_INITCALL(usb_devfs_publisher_init);
#endif
