/* kernel/device/inspect.c — Read-only device tree & root-device Inspect snapshot (UDM-3)
 *
 * Produces a deterministic, human-readable, bounded text snapshot of all
 * registered buses, hierarchical device tree nodes, resources, published
 * devfs paths, and root-device boot diagnostic state.  Shared between
 * /proc/devices and early-serial failure dumps.
 */
#include <device/inspect.h>
#include <device/device.h>
#include <device/class.h>
#include <stdio.h>
#include <string.h>

static struct root_device_diag s_root_diag;

static void copy_str(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0)
        return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    for (; i + 1 < dst_sz && src[i] != '\0'; i++)
        dst[i] = src[i];
    dst[i] = '\0';
}

void device_inspect_set_root_diag(enum root_diag_stage stage,
                                  const char *source,
                                  unsigned int candidates,
                                  const char *selected_disk,
                                  const char *selected_part,
                                  int last_error)
{
    s_root_diag.stage = stage;
    copy_str(s_root_diag.source, sizeof(s_root_diag.source), source);
    s_root_diag.candidates = candidates;
    copy_str(s_root_diag.selected_disk, sizeof(s_root_diag.selected_disk), selected_disk);
    copy_str(s_root_diag.selected_part, sizeof(s_root_diag.selected_part), selected_part);
    s_root_diag.last_error = last_error;
}

const struct root_device_diag *device_inspect_get_root_diag(void)
{
    return &s_root_diag;
}

#ifdef OS01_HOST_TEST
void device_inspect_reset_for_test(void)
{
    memset(&s_root_diag, 0, sizeof(s_root_diag));
}
#endif

static const char *pm_state_name(enum device_power_state st)
{
    switch (st) {
    case DEV_PM_ACTIVE:     return "active";
    case DEV_PM_SUSPENDING: return "suspending";
    case DEV_PM_SUSPENDED:  return "suspended";
    case DEV_PM_RESUMING:   return "resuming";
    default:                return "unknown";
    }
}

static const char *state_name(enum device_state st)
{
    switch (st) {
    case DEV_DISCOVERED: return "discovered";
    case DEV_PROBING:    return "probing";
    case DEV_BOUND:      return "bound";
    case DEV_UNBOUND:    return "unbound";
    case DEV_FAILED:     return "failed";
    default:             return "unknown";
    }
}

static const char *res_type_name(enum resource_type t)
{
    switch (t) {
    case RESOURCE_MMIO: return "mmio";
    case RESOURCE_PIO:  return "pio";
    case RESOURCE_IRQ:  return "irq";
    case RESOURCE_DMA:  return "dma";
    default:            return "none";
    }
}

static const char *root_stage_name(enum root_diag_stage st)
{
    switch (st) {
    case ROOT_DIAG_NONE:           return "none";
    case ROOT_DIAG_BUS_ENUM:       return "bus_enum";
    case ROOT_DIAG_BLOCK_REGISTER: return "block_register";
    case ROOT_DIAG_ROOT_MATCH:     return "root_match";
    case ROOT_DIAG_MOUNTED:        return "mounted";
    default:                       return "unknown";
    }
}

struct fmt_buf {
    char  *buf;
    size_t cap;
    size_t pos;
};

static void fb_append(struct fmt_buf *fb, const char *s)
{
    if (!s || fb->pos + 1 >= fb->cap)
        return;
    while (*s && fb->pos + 1 < fb->cap)
        fb->buf[fb->pos++] = *s++;
    fb->buf[fb->pos] = '\0';
}

static void fb_indent(struct fmt_buf *fb, unsigned int depth)
{
    for (unsigned int i = 0; i < depth; i++)
        fb_append(fb, "  ");
}

static void fb_line(struct fmt_buf *fb, const char *line)
{
    fb_append(fb, line);
    fb_append(fb, "\n");
}

struct summary_counts {
    unsigned int bound;
    unsigned int failed;
    unsigned int unbound;
    unsigned int quarantined;
};

static int tally_dev_cb(struct device *dev, void *ctx)
{
    struct summary_counts *sc = (struct summary_counts *)ctx;
    if (!dev)
        return 0;
    if (dev->state == DEV_BOUND) sc->bound++;
    else if (dev->state == DEV_FAILED) sc->failed++;
    else if (dev->state == DEV_UNBOUND) sc->unbound++;
    if (dev->quarantined) sc->quarantined++;
    return 0;
}

static void format_device_subtree(struct fmt_buf *fb, struct device *dev,
                                  unsigned int depth)
{
    if (!dev || depth > 16u || fb->pos + 1 >= fb->cap)
        return;

    char line[256];
    const struct device_class_node *cnode = device_class_get_node(dev);

    fb_indent(fb, depth);
    snprintf(line, sizeof(line),
             "dev id=%lu name=%s bus=%s class=%s driver=%s state=%s pm=%s err=%d refs=%u opens=%u%s%s%s%s",
             (unsigned long)dev->id,
             dev->name[0] ? dev->name : "(unnamed)",
             (dev->bus && dev->bus->name) ? dev->bus->name : "none",
             (dev->dev_class && dev->dev_class->name) ? dev->dev_class->name : "none",
             (dev->driver && dev->driver->name) ? dev->driver->name : "none",
             state_name(dev->state),
             pm_state_name(dev->pm_state),
             dev->last_error,
             device_refcount(dev),
             __atomic_load_n(&dev->active_users, __ATOMIC_ACQUIRE),
             dev->removing ? " removing" : "",
             dev->quarantined ? " quarantined" : "",
             (cnode && cnode->published) ? " devfs=/dev/" : "",
             (cnode && cnode->published) ? cnode->devfs_path : "");
    fb_line(fb, line);

    for (unsigned int i = 0; i < dev->num_resources; i++) {
        const struct resource *r = &dev->resources[i];
        if (!resource_valid(r))
            continue;
        fb_indent(fb, depth + 1u);
        if (r->type == RESOURCE_IRQ) {
            snprintf(line, sizeof(line), "res irq %lu flags=0x%x name=%s",
                     (unsigned long)r->start, r->flags,
                     r->name ? r->name : "-");
        } else {
            snprintf(line, sizeof(line),
                     "res %s 0x%lx..0x%lx size=0x%lx flags=0x%x name=%s",
                     res_type_name(r->type),
                     (unsigned long)r->start,
                     (unsigned long)r->end,
                     (unsigned long)resource_size(r),
                     r->flags,
                     r->name ? r->name : "-");
        }
        fb_line(fb, line);
    }

    for (struct device *child = dev->children_head; child != NULL; child = child->sibling_next) {
        format_device_subtree(fb, child, depth + 1u);
    }
}

static int format_roots_cb(struct device *dev, void *ctx)
{
    struct fmt_buf *fb = (struct fmt_buf *)ctx;
    if (dev && dev->parent == NULL) {
        format_device_subtree(fb, dev, 0u);
    }
    return 0;
}

size_t device_inspect_format(char *buf, size_t bufsz)
{
    if (!buf || bufsz == 0)
        return 0;
    buf[0] = '\0';

    struct fmt_buf fb = { .buf = buf, .cap = bufsz, .pos = 0 };
    struct summary_counts sc;
    memset(&sc, 0, sizeof(sc));
    (void)device_for_each(tally_dev_cb, &sc);

    char line[256];
    fb_line(&fb, "Version: 1");
    snprintf(line, sizeof(line),
             "summary buses=%u devices=%u bound=%u failed=%u unbound=%u quarantined=%u",
             bus_count(), device_count(), sc.bound, sc.failed, sc.unbound, sc.quarantined);
    fb_line(&fb, line);

    snprintf(line, sizeof(line),
             "root_diag stage=%s source=%s candidates=%u disk=%s part=%s err=%d",
             root_stage_name(s_root_diag.stage),
             s_root_diag.source[0] ? s_root_diag.source : "none",
             s_root_diag.candidates,
             s_root_diag.selected_disk[0] ? s_root_diag.selected_disk : "none",
             s_root_diag.selected_part[0] ? s_root_diag.selected_part : "none",
             s_root_diag.last_error);
    fb_line(&fb, line);

    (void)device_for_each(format_roots_cb, &fb);
    return fb.pos;
}
