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
#include <arch/spinlock.h>
#include <stdio.h>
#include <string.h>

extern void *kmalloc(size_t size) __attribute__((weak));
extern size_t kfree(void *ptr) __attribute__((weak));

static struct root_device_diag s_root_diag;
static spinlock_T s_inspect_fallback_lock = { .lock = 1UL };
static struct device_snapshot s_inspect_fallback_snap;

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
    bool   truncated;
};

static bool fb_append_line_exact(struct fmt_buf *fb, unsigned int indent_depth,
                                 const char *text)
{
    static const char trunc_marker[] = "truncated=1\n";
    size_t reserve = sizeof(trunc_marker) - 1u; /* leave room for truncated=1\n */
    size_t indent_len = (size_t)indent_depth * 2u;
    size_t text_len = strlen(text);
    size_t need = indent_len + text_len + 1u; /* + '\n' */

    if (fb->pos + need + reserve + 1u > fb->cap) {
        fb->truncated = true;
        return false;
    }

    for (unsigned int i = 0; i < indent_depth; i++) {
        fb->buf[fb->pos++] = ' ';
        fb->buf[fb->pos++] = ' ';
    }
    memcpy(fb->buf + fb->pos, text, text_len);
    fb->pos += text_len;
    fb->buf[fb->pos++] = '\n';
    fb->buf[fb->pos] = '\0';
    return true;
}

static void fb_append_trunc_marker(struct fmt_buf *fb)
{
    static const char trunc_marker[] = "truncated=1\n";
    size_t mlen = sizeof(trunc_marker) - 1u;
    if (fb->pos + mlen + 1u <= fb->cap) {
        memcpy(fb->buf + fb->pos, trunc_marker, mlen);
        fb->pos += mlen;
        fb->buf[fb->pos] = '\0';
    }
}

size_t device_inspect_format_root_diag(char *buf, size_t cap, int64_t fatal_rc)
{
    if (!buf || cap == 0)
        return 0;
    int64_t err_val = (fatal_rc != 0) ? fatal_rc : (int64_t)s_root_diag.last_error;
    int n = snprintf(buf, cap,
                     "root_diag stage=%s source=%s candidates=%u disk=%s part=%s err=%lld",
                     root_stage_name(s_root_diag.stage),
                     s_root_diag.source[0] ? s_root_diag.source : "none",
                     s_root_diag.candidates,
                     s_root_diag.selected_disk[0] ? s_root_diag.selected_disk : "none",
                     s_root_diag.selected_part[0] ? s_root_diag.selected_part : "none",
                     (long long)err_val);
    if (n < 0) {
        buf[0] = '\0';
        return 0;
    }
    size_t len = (size_t)n;
    if (len >= cap)
        len = cap - 1u;
    buf[len] = '\0';
    return len;
}

static void format_snapshot_subtree(struct fmt_buf *fb,
                                    const struct device_snapshot *snap,
                                    unsigned int idx,
                                    unsigned int depth)
{
    if (!snap || idx >= snap->device_count || depth > 16u || fb->truncated)
        return;

    const struct device_snapshot_entry *e = &snap->entries[idx];
    char line[320];
    snprintf(line, sizeof(line),
             "dev id=%lu name=%s bus=%s class=%s driver=%s state=%s pm=%s err=%d refs=%u opens=%u%s%s%s%s",
             (unsigned long)e->id,
             e->name[0] ? e->name : "(unnamed)",
             e->bus_name[0] ? e->bus_name : "none",
             e->class_name[0] ? e->class_name : "none",
             e->driver_name[0] ? e->driver_name : "none",
             state_name(e->state),
             pm_state_name(e->pm_state),
             e->last_error,
             e->refcount,
             e->active_users,
             e->removing ? " removing" : "",
             e->quarantined ? " quarantined" : "",
             e->has_devfs ? " devfs=/dev/" : "",
             e->has_devfs ? e->devfs_path : "");
    if (!fb_append_line_exact(fb, depth, line))
        return;

    for (uint32_t r = 0; r < e->num_resources; r++) {
        const struct resource *res = &e->resources[r];
        if (!resource_valid(res))
            continue;
        if (res->type == RESOURCE_IRQ) {
            snprintf(line, sizeof(line), "res irq %lu flags=0x%x name=%s",
                     (unsigned long)res->start, res->flags,
                     res->name ? res->name : "-");
        } else {
            snprintf(line, sizeof(line),
                     "res %s 0x%lx..0x%lx size=0x%lx flags=0x%x name=%s",
                     res_type_name(res->type),
                     (unsigned long)res->start,
                     (unsigned long)res->end,
                     (unsigned long)resource_size(res),
                     res->flags,
                     res->name ? res->name : "-");
        }
        if (!fb_append_line_exact(fb, depth + 1u, line))
            return;
    }

    for (unsigned int c = 0; c < snap->device_count; c++) {
        if (snap->entries[c].parent_id == e->id) {
            format_snapshot_subtree(fb, snap, c, depth + 1u);
            if (fb->truncated)
                return;
        }
    }
}

size_t device_inspect_format(char *buf, size_t bufsz)
{
    if (!buf || bufsz == 0)
        return 0;
    buf[0] = '\0';

    size_t effective_cap = bufsz;
    if (effective_cap > DEVICE_INSPECT_MAX_TEXT)
        effective_cap = DEVICE_INSPECT_MAX_TEXT;

    struct device_snapshot *snap = NULL;
    bool heap_allocated = false;
    uint64_t fb_flags = 0;
    if (kmalloc) {
        snap = (struct device_snapshot *)kmalloc(sizeof(*snap));
        if (snap)
            heap_allocated = true;
    }
    if (!snap) {
        fb_flags = spin_lock_irqsave(&s_inspect_fallback_lock);
        snap = &s_inspect_fallback_snap;
    }

    (void)device_snapshot_copy(snap);

    unsigned int bound = 0, failed = 0, unbound = 0, quarantined = 0;
    for (unsigned int i = 0; i < snap->device_count; i++) {
        const struct device_snapshot_entry *e = &snap->entries[i];
        if (e->state == DEV_BOUND) bound++;
        else if (e->state == DEV_FAILED) failed++;
        else if (e->state == DEV_UNBOUND) unbound++;
        if (e->quarantined) quarantined++;
    }

    struct fmt_buf fb = { .buf = buf, .cap = effective_cap, .pos = 0, .truncated = false };

    char line[320];
    if (!fb_append_line_exact(&fb, 0u, "Version: 1"))
        goto finish;

    if (snap->pci_omitted > 0u) {
        snprintf(line, sizeof(line),
                 "summary buses=%u devices=%u bound=%u failed=%u unbound=%u quarantined=%u pci_omitted=%u",
                 snap->bus_count, snap->device_count, bound, failed, unbound, quarantined,
                 snap->pci_omitted);
    } else {
        snprintf(line, sizeof(line),
                 "summary buses=%u devices=%u bound=%u failed=%u unbound=%u quarantined=%u",
                 snap->bus_count, snap->device_count, bound, failed, unbound, quarantined);
    }
    if (!fb_append_line_exact(&fb, 0u, line))
        goto finish;

    (void)device_inspect_format_root_diag(line, sizeof(line), 0);
    if (!fb_append_line_exact(&fb, 0u, line))
        goto finish;

    for (unsigned int i = 0; i < snap->device_count; i++) {
        if (snap->entries[i].parent_id == 0ULL) {
            format_snapshot_subtree(&fb, snap, i, 0u);
            if (fb.truncated)
                break;
        }
    }

finish:
    if (fb.truncated)
        fb_append_trunc_marker(&fb);

    if (heap_allocated) {
        kfree(snap);
    } else {
        spin_unlock_irqrestore(&s_inspect_fallback_lock, fb_flags);
    }
    return fb.pos;
}
