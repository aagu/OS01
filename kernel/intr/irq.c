#include <intr/interrupt.h>
#include <arch/irq.h>
#include <core/debug.h>
#include <stddef.h>
#include <intr/softirq.h>
#include <string.h>
#include <errno.h>
#include <memory/slab.h>

// kernel/intr/irq.c — arch-neutral IRQ registration API & sparse registry.
//
// All public functions (register_irq, register_irq_action, unregister_irq,
// unregister_irq_action, irq_mask, irq_unmask) take a GSI number. The
// GSI→vector/hwirq translation and the controller-selection logic live in
// arch-specific hooks declared in kernel/include/arch/irq.h.

/* Legacy/intermediate compatibility array retained until all direct
 * references in test suites / drivers are fully migrated. */
irq_desc_t irq_table[NR_IQRS] = {0};

/* Early static 16-entry storage for PIC before slab/percpu is available. */
static irq_desc_t s_pic_descs[16];
static bool s_pic_mode = false;

/* Dynamic range bucket for sparse GSI ranges */
struct irq_range_bucket {
    uint32_t base;
    uint32_t count;
    irq_desc_t *descs;
};

static struct irq_range_bucket *s_ranges = NULL;
static size_t s_range_count = 0;

static bool irq_desc_has_active(const irq_desc_t *desc)
{
    return desc != NULL && (desc->handler != NULL || desc->actions != NULL);
}

static void irq_desc_sync_head(irq_desc_t *desc)
{
    irq_action_t *head = desc->actions;
    if (head != NULL) {
        desc->handler = head->handler;
        desc->parameter = head->parameter;
        desc->flags = head->flags;
        strncpy(desc->irq_name, head->name, sizeof(desc->irq_name) - 1);
        desc->irq_name[sizeof(desc->irq_name) - 1] = '\0';
    } else {
        desc->handler = NULL;
        desc->parameter = 0;
        desc->flags = 0;
        desc->irq_name[0] = '\0';
    }
}

static bool irq_trigger_compatible(uint64_t existing_flags, uint32_t new_flags)
{
    uint32_t old_trig = (uint32_t)(existing_flags & (IRQF_TRIGGER_EDGE | IRQF_TRIGGER_LEVEL));
    uint32_t new_trig = new_flags & (IRQF_TRIGGER_EDGE | IRQF_TRIGGER_LEVEL);
    if (old_trig != 0 && new_trig != 0 && old_trig != new_trig)
        return false;
    return true;
}

static void irq_action_release_node(irq_action_t *act)
{
    if (!act)
        return;
    if (act->heap_alloc) {
        kfree(act);
    } else {
        memset(act, 0, sizeof(*act));
    }
}

void irq_registry_init_pic(void)
{
    /* If an active handler exists in PIC storage or dynamic ranges, refuse reset */
    if (s_ranges != NULL) {
        for (size_t i = 0; i < s_range_count; i++) {
            for (uint32_t j = 0; j < s_ranges[i].count; j++) {
                if (irq_desc_has_active(&s_ranges[i].descs[j]))
                    return;
            }
        }
    } else if (s_pic_mode) {
        for (size_t j = 0; j < 16; j++) {
            if (irq_desc_has_active(&s_pic_descs[j]))
                return;
        }
    }

    arch_irq_state_t flags = arch_local_irq_save();
    struct irq_range_bucket *old_buckets = s_ranges;
    size_t old_count = s_range_count;

    __atomic_store_n(&s_ranges, NULL, __ATOMIC_RELEASE);
    s_range_count = 0;
    memset(s_pic_descs, 0, sizeof(s_pic_descs));
    s_pic_mode = true;
    arch_local_irq_restore(flags);

    if (old_buckets != NULL) {
        for (size_t i = 0; i < old_count; i++) {
            kfree(old_buckets[i].descs);
        }
        kfree(old_buckets);
    }
}

irq_desc_t *irq_desc_for_gsi(uint32_t gsi)
{
    struct irq_range_bucket *ranges = __atomic_load_n(&s_ranges, __ATOMIC_ACQUIRE);
    if (ranges != NULL) {
        size_t range_count = s_range_count;
        for (size_t i = 0; i < range_count; i++) {
            uint32_t base = ranges[i].base;
            uint32_t count = ranges[i].count;
            if (gsi >= base && (uint64_t)gsi < (uint64_t)base + count) {
                return &ranges[i].descs[gsi - base];
            }
        }
        return NULL;
    }

    if (s_pic_mode) {
        if (gsi < 16) {
            return &s_pic_descs[gsi];
        }
        return NULL;
    }

    if (gsi < MAX_GSI) {
        return &irq_table[gsi];
    }

    return NULL;
}

int irq_registry_init_ranges(const struct irq_gsi_range *ranges, size_t count)
{
    if (ranges == NULL || count == 0) {
        return -EINVAL;
    }

    /* Refuse reset if any active handler exists */
    if (s_ranges != NULL) {
        for (size_t i = 0; i < s_range_count; i++) {
            for (uint32_t j = 0; j < s_ranges[i].count; j++) {
                if (irq_desc_has_active(&s_ranges[i].descs[j]))
                    return -EBUSY;
            }
        }
    } else if (s_pic_mode) {
        for (size_t j = 0; j < 16; j++) {
            if (irq_desc_has_active(&s_pic_descs[j]))
                return -EBUSY;
        }
    } else {
        for (size_t j = 0; j < MAX_GSI; j++) {
            if (irq_desc_has_active(&irq_table[j]))
                return -EBUSY;
        }
    }

    /* Validate endpoints and overlaps */
    for (size_t i = 0; i < count; i++) {
        if (ranges[i].count == 0)
            return -EINVAL;

        uint64_t end = (uint64_t)ranges[i].base + ranges[i].count;
        if (end > (uint64_t)UINT32_MAX + 1)
            return -EINVAL;

        for (size_t j = 0; j < i; j++) {
            uint64_t end_j = (uint64_t)ranges[j].base + ranges[j].count;
            if (!((uint64_t)ranges[i].base >= end_j || end <= (uint64_t)ranges[j].base)) {
                return -EINVAL; /* Overlapping */
            }
        }
    }

    /* Allocate new range buckets */
    struct irq_range_bucket *new_buckets = kmalloc(count * sizeof(struct irq_range_bucket));
    if (new_buckets == NULL) {
        return -ENOMEM;
    }
    memset(new_buckets, 0, count * sizeof(struct irq_range_bucket));

    for (size_t i = 0; i < count; i++) {
        new_buckets[i].base = ranges[i].base;
        new_buckets[i].count = ranges[i].count;

        size_t bytes = (size_t)ranges[i].count * sizeof(irq_desc_t);
        new_buckets[i].descs = kmalloc(bytes);
        if (new_buckets[i].descs == NULL) {
            for (size_t k = 0; k < i; k++) {
                kfree(new_buckets[k].descs);
            }
            kfree(new_buckets);
            return -ENOMEM;
        }
        memset(new_buckets[i].descs, 0, bytes);
    }

    /* Transactional publish under short irqsave lock */
    arch_irq_state_t flags = arch_local_irq_save();
    struct irq_range_bucket *old_buckets = s_ranges;
    size_t old_count = s_range_count;

    s_range_count = count;
    __atomic_store_n(&s_ranges, new_buckets, __ATOMIC_RELEASE);
    s_pic_mode = false;
    arch_local_irq_restore(flags);

    /* Free old buckets outside lock */
    if (old_buckets != NULL) {
        for (size_t i = 0; i < old_count; i++) {
            kfree(old_buckets[i].descs);
        }
        kfree(old_buckets);
    }

    return 0;
}

int32_t register_irq_action(uint32_t gsi, void *arg,
        irq_handler_fn handler, uint64_t parameter, uint32_t flags,
        const char *irq_name, irq_action_t **out_handle)
{
    if (out_handle != NULL)
        *out_handle = NULL;

    if (handler == NULL || irq_name == NULL) {
        debug_irq("IRQ: invalid handler or name for GSI %u\n", gsi);
        return 0;
    }

    size_t name_len = strlen(irq_name);
    if (name_len == 0 || name_len >= sizeof(((irq_desc_t *)0)->irq_name)) {
        debug_irq("IRQ: invalid name length for GSI %u\n", gsi);
        return 0;
    }

    irq_desc_t *p = irq_desc_for_gsi(gsi);
    if (p == NULL) {
        debug_irq("IRQ: GSI %u not found in registry\n", gsi);
        return 0;
    }

    hw_int_controller_t *controller = arch_irq_select_controller(gsi);
    if (controller == NULL) {
        debug_irq("IRQ: no controller available for GSI %u\n", gsi);
        return 0;
    }

    uint64_t vector = 0;
    int prep_rc = arch_irq_route_prepare(gsi, &vector);
    if (prep_rc < 0) {
        debug_irq("IRQ: arch route prepare failed for GSI %u: %d\n", gsi, prep_rc);
        return 0;
    }

    /* Check if this GSI is already occupied and needs a heap-allocated shared node. */
    arch_irq_state_t irq_flags = arch_local_irq_save();
    bool occupied = (p->handler != NULL || p->controller != NULL);
    bool need_heap = occupied && p->primary_action.in_use;
    if (occupied) {
        if (!(p->flags & IRQF_SHARED) || !(flags & IRQF_SHARED) ||
            !irq_trigger_compatible(p->flags, flags)) {
            arch_local_irq_restore(irq_flags);
            debug_irq("IRQ: GSI %u already occupied (shared=%d/%d)\n",
                      gsi, (int)!!(p->flags & IRQF_SHARED),
                      (int)!!(flags & IRQF_SHARED));
            return 0;
        }
    }
    arch_local_irq_restore(irq_flags);

    irq_action_t *heap_node = NULL;
    if (need_heap) {
        heap_node = (irq_action_t *)kmalloc(sizeof(irq_action_t));
        if (heap_node == NULL) {
            debug_irq("IRQ: OOM allocating shared action for GSI %u\n", gsi);
            return 0;
        }
        memset(heap_node, 0, sizeof(*heap_node));
    }

    irq_flags = arch_local_irq_save();
    occupied = (p->handler != NULL || p->controller != NULL);
    bool is_first = !occupied;
    if (!occupied) {
        p->actions = NULL;
        p->primary_action.in_use = false;
    }

    if (occupied) {
        if (!(p->flags & IRQF_SHARED) || !(flags & IRQF_SHARED) ||
            !irq_trigger_compatible(p->flags, flags)) {
            arch_local_irq_restore(irq_flags);
            if (heap_node != NULL)
                kfree(heap_node);
            debug_irq("IRQ: GSI %u occupation conflict on recheck\n", gsi);
            return 0;
        }
    }

    irq_action_t *act = NULL;
    if (!p->primary_action.in_use) {
        act = &p->primary_action;
        memset(act, 0, sizeof(*act));
        act->heap_alloc = false;
        if (heap_node != NULL) {
            kfree(heap_node);
            heap_node = NULL;
        }
    } else if (heap_node != NULL) {
        act = heap_node;
        act->heap_alloc = true;
        heap_node = NULL;
    } else {
        arch_local_irq_restore(irq_flags);
        heap_node = (irq_action_t *)kmalloc(sizeof(irq_action_t));
        if (heap_node == NULL)
            return 0;
        memset(heap_node, 0, sizeof(*heap_node));
        irq_flags = arch_local_irq_save();
        if (p->handler != NULL || p->controller != NULL) {
            if (!(p->flags & IRQF_SHARED) || !(flags & IRQF_SHARED) ||
                !irq_trigger_compatible(p->flags, flags)) {
                arch_local_irq_restore(irq_flags);
                kfree(heap_node);
                return 0;
            }
            is_first = false;
        } else {
            p->actions = NULL;
            p->primary_action.in_use = false;
            is_first = true;
        }
        act = heap_node;
        act->heap_alloc = true;
        heap_node = NULL;
    }

    act->handler = handler;
    act->parameter = parameter;
    act->flags = flags;
    strncpy(act->name, irq_name, sizeof(act->name) - 1);
    act->name[sizeof(act->name) - 1] = '\0';
    act->next = NULL;
    act->in_use = true;

    if (p->actions == NULL) {
        p->actions = act;
    } else {
        irq_action_t *tail = p->actions;
        while (tail->next != NULL)
            tail = tail->next;
        tail->next = act;
    }

    if (is_first) {
        p->controller = controller;
        irq_desc_sync_head(p);
    } else if ((flags & IRQF_TRIGGER_LEVEL) && !(p->flags & IRQF_TRIGGER_LEVEL)) {
        p->flags |= IRQF_TRIGGER_LEVEL;
    }
    arch_local_irq_restore(irq_flags);

    if (is_first) {
        /* Invoke controller outside the registry lock */
        if (controller->install != NULL) {
            uint64_t install_rc = controller->install(vector, arg);
            if (install_rc != 0) {
                arch_irq_state_t rollback_flags = arch_local_irq_save();
                p->actions = NULL;
                p->controller = NULL;
                irq_desc_sync_head(p);
                arch_local_irq_restore(rollback_flags);
                irq_action_release_node(act);
                debug_irq("IRQ: controller install failed for GSI %u: %lu\n",
                          gsi, install_rc);
                return 0;
            }
        }
        /* BOOT-2: IRQF_NO_AUTOEN installs masked — the owner unmasks
         * explicitly when its window opens.  The controller init already
         * masks every input, so masked registration is the ABSENCE of an
         * enable, never an enable-then-disable (which would latch a real
         * edge into the IRR even with IF=0). */
        if (controller->enable != NULL && !(flags & IRQF_NO_AUTOEN)) {
            controller->enable(vector);
        }
    }

    if (out_handle != NULL)
        *out_handle = act;

    return 1;
}

int32_t register_irq(uint32_t gsi, void *arg,
        irq_handler_fn handler,
        uint64_t parameter, uint32_t flags, const char *irq_name)
{
    return register_irq_action(gsi, arg, handler, parameter, flags, irq_name, NULL);
}

int unregister_irq_action(uint32_t gsi, irq_action_t *handle)
{
    if (handle == NULL)
        return -EINVAL;

    irq_desc_t *p = irq_desc_for_gsi(gsi);
    if (p == NULL) {
        debug_irq("unregister_irq_action: GSI %u not found in registry\n", gsi);
        return -ENOENT;
    }

    arch_irq_state_t irq_flags = arch_local_irq_save();
    irq_action_t **pp = &p->actions;
    while (*pp != NULL && *pp != handle) {
        pp = &(*pp)->next;
    }
    if (*pp == NULL) {
        arch_local_irq_restore(irq_flags);
        return -ENOENT;
    }

    *pp = handle->next;
    handle->next = NULL;

    if (p->actions != NULL) {
        /* Sibling shared handlers still active; keep controller enabled. */
        irq_desc_sync_head(p);
        arch_local_irq_restore(irq_flags);
        irq_action_release_node(handle);
        return 0;
    }

    /* Last action removed: tear down controller outside lock. */
    hw_int_controller_t *ctrl = p->controller;
    p->handler = NULL;
    arch_local_irq_restore(irq_flags);

    uint64_t vector = arch_irq_gsi_to_vector(gsi);
    if (ctrl != NULL) {
        if (ctrl->disable != NULL)
            ctrl->disable(vector);
        if (ctrl->uninstall != NULL)
            ctrl->uninstall(vector);
    }

    irq_flags = arch_local_irq_save();
    if (p->actions == NULL) {
        p->controller = NULL;
        irq_desc_sync_head(p);
    }
    arch_local_irq_restore(irq_flags);

    irq_action_release_node(handle);
    return 0;
}

void irq_desc_dispatch(irq_desc_t *desc, uint64_t nr, pt_regs_t *regs)
{
    if (desc == NULL)
        return;

    irq_action_t *act = desc->actions;
    if (act != NULL) {
        for (; act != NULL; act = act->next) {
            if (act->handler != NULL)
                act->handler(nr, act->parameter, regs);
        }
        return;
    }

    /* Fallback for legacy tests that populate desc->handler directly. */
    if (desc->handler != NULL) {
        desc->handler(nr, desc->parameter, regs);
    }
}

uint32_t unregister_irq(uint32_t gsi)
{
    irq_desc_t *p = irq_desc_for_gsi(gsi);
    if (p == NULL) {
        debug_irq("unregister_irq: GSI %u not found in registry\n", gsi);
        return 0;
    }

    arch_irq_state_t irq_flags = arch_local_irq_save();
    if (p->handler == NULL && p->controller == NULL && p->actions == NULL) {
        arch_local_irq_restore(irq_flags);
        return 0;
    }

    hw_int_controller_t *ctrl = p->controller;
    irq_action_t *detached = p->actions;
    p->actions = NULL;
    /* Clear handler under lock so no new invocations begin, while keeping
     * p->controller intact so in-flight interrupts can still ACK. */
    p->handler = NULL;
    arch_local_irq_restore(irq_flags);

    uint64_t vector = arch_irq_gsi_to_vector(gsi);
    if (ctrl != NULL) {
        if (ctrl->disable != NULL)
            ctrl->disable(vector);
        if (ctrl->uninstall != NULL)
            ctrl->uninstall(vector);
    }

    /* Clear controller and metadata under lock once controller disable/uninstall finishes */
    irq_flags = arch_local_irq_save();
    p->controller = NULL;
    p->irq_name[0] = '\0';
    p->parameter = 0;
    p->flags = 0;
    arch_local_irq_restore(irq_flags);

    while (detached != NULL) {
        irq_action_t *next = detached->next;
        detached->next = NULL;
        irq_action_release_node(detached);
        detached = next;
    }

    return 1;
}

void irq_install(void)
{
    irq_registry_init_pic();
    arch_irq_install();
    softirq_init();
}

void irq_mask(uint32_t gsi)
{
    irq_desc_t *p = irq_desc_for_gsi(gsi);
    if (p != NULL && p->controller != NULL && p->controller->disable != NULL) {
        p->controller->disable(arch_irq_gsi_to_vector(gsi));
    }
}

void irq_unmask(uint32_t gsi)
{
    irq_desc_t *p = irq_desc_for_gsi(gsi);
    if (p != NULL && p->controller != NULL && p->controller->enable != NULL) {
        p->controller->enable(arch_irq_gsi_to_vector(gsi));
    }
}
