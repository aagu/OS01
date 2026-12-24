/* kernel/device/devres.c — UDM managed device resources (OSREF-4)
 *
 * Minimal LIFO managed-resource list anchored on struct device.
 * Locking rule: dev->devres_lock is a strict leaf spinlock. It is NEVER held
 * while calling kmalloc(), kfree(), arch_irq_*(), arch_mmio_*(), or any
 * release callback.
 */
#include <device/device.h>
#include <device/devres.h>
#include <arch/spinlock.h>
#include <errno.h>
#include <log/log.h>
#include <memory/slab.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef OS01_HOST_TEST
/* Fallback weak stubs for non-IRQ / non-MMIO hosttests that link
 * device_core + devres without an IRQ/MMIO backend or udm_sandbox.c. */
__attribute__((weak))
int arch_irq_register_gsi(uint32_t gsi, arch_gsi_handler_fn fn,
                          void *ctx, const char *name)
{
    (void)gsi;
    (void)fn;
    (void)ctx;
    (void)name;
    return -ENOSYS;
}

__attribute__((weak))
int arch_irq_unregister_gsi(uint32_t gsi)
{
    (void)gsi;
    return -ENOSYS;
}

__attribute__((weak))
int arch_mmio_map(uint64_t phys, uint64_t length, void **out_virt)
{
    (void)phys;
    (void)length;
    if (out_virt) {
        *out_virt = NULL;
    }
    return -ENOSYS;
}

__attribute__((weak))
void arch_mmio_unmap(void *virt, uint64_t length)
{
    (void)virt;
    (void)length;
}
#endif

typedef enum devres_kind {
    DEVRES_KIND_MEM    = 1,
    DEVRES_KIND_ACTION = 2,
    DEVRES_KIND_IRQ    = 3,
    DEVRES_KIND_MMIO   = 4,
} devres_kind_t;

#define DEVRES_F_QUARANTINE_RETAIN  (1U << 0)

typedef void (*devres_release_fn_t)(struct device *dev, void *payload);

struct devres_node {
    struct devres_node  *next;
    devres_release_fn_t  release;
    devres_kind_t        kind;
    uint32_t             flags;
    __attribute__((aligned(16))) uint8_t data[];
};

struct devres_action_payload {
    devres_action_fn_t fn;
    void              *ctx;
};

struct devres_irq_payload {
    uint32_t gsi;
    void    *ctx;
};

struct devres_mmio_payload {
    uint64_t phys;
    uint64_t length;
    void    *virt;
};

static inline void devres_ensure_lock(struct device *dev)
{
    if (!dev->devres_lock_init) {
        spin_init(&dev->devres_lock);
        dev->devres_lock_init = true;
    }
}

static void devres_push(struct device *dev, struct devres_node *node)
{
    devres_ensure_lock(dev);
    uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
    node->next = dev->devres_head;
    dev->devres_head = node;
    spin_unlock_irqrestore(&dev->devres_lock, flags);
}

static void devres_action_release(struct device *dev, void *payload)
{
    (void)dev;
    struct devres_action_payload *p = (struct devres_action_payload *)payload;
    if (p && p->fn) {
        p->fn(p->ctx);
    }
}

static void devres_irq_release(struct device *dev, void *payload)
{
    (void)dev;
    struct devres_irq_payload *p = (struct devres_irq_payload *)payload;
    if (p) {
        (void)arch_irq_unregister_gsi(p->gsi);
    }
}

static void devres_mmio_release(struct device *dev, void *payload)
{
    (void)dev;
    struct devres_mmio_payload *p = (struct devres_mmio_payload *)payload;
    if (p && p->virt) {
        arch_mmio_unmap(p->virt, p->length);
    }
}

void *devm_kmalloc(struct device *dev, size_t size)
{
    if (!dev || size == 0) {
        return NULL;
    }
    if (size > SIZE_MAX - sizeof(struct devres_node)) {
        return NULL;
    }
    struct devres_node *node = (struct devres_node *)kmalloc(sizeof(struct devres_node) + size);
    if (!node) {
        return NULL;
    }
    node->next = NULL;
    node->release = NULL;
    node->kind = DEVRES_KIND_MEM;
    node->flags = 0U;

    devres_push(dev, node);
    return (void *)node->data;
}

void *devm_kzalloc(struct device *dev, size_t size)
{
    void *ptr = devm_kmalloc(dev, size);
    if (ptr) {
        memset(ptr, 0, size);
    }
    return ptr;
}

void devm_kfree(struct device *dev, void *ptr)
{
    if (!dev || !ptr) {
        return;
    }
    if (!dev->devres_lock_init && !dev->devres_head) {
        return;
    }
    devres_ensure_lock(dev);
    struct devres_node *found = NULL;
    uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
    struct devres_node **pp = &dev->devres_head;
    while (*pp) {
        struct devres_node *cur = *pp;
        if (cur->kind == DEVRES_KIND_MEM && (void *)cur->data == ptr) {
            *pp = cur->next;
            cur->next = NULL;
            found = cur;
            break;
        }
        pp = &cur->next;
    }
    spin_unlock_irqrestore(&dev->devres_lock, flags);

    if (found) {
        kfree(found);
    } else {
        log_warn("[devres] devm_kfree: pointer %p not managed by device %s\n",
                 ptr, dev->name[0] ? dev->name : "(unnamed)");
    }
}

int devm_add_action(struct device *dev, devres_action_fn_t action, void *data)
{
    if (!dev || !action) {
        return -EINVAL;
    }
    struct devres_node *node = (struct devres_node *)kmalloc(
        sizeof(struct devres_node) + sizeof(struct devres_action_payload));
    if (!node) {
        return -ENOMEM;
    }
    node->next = NULL;
    node->release = devres_action_release;
    node->kind = DEVRES_KIND_ACTION;
    node->flags = 0U;
    struct devres_action_payload *p = (struct devres_action_payload *)node->data;
    p->fn = action;
    p->ctx = data;

    devres_push(dev, node);
    return 0;
}

int devm_add_action_or_reset(struct device *dev, devres_action_fn_t action, void *data)
{
    int rc = devm_add_action(dev, action, data);
    if (rc != 0 && action) {
        action(data);
    }
    return rc;
}

int devm_remove_action(struct device *dev, devres_action_fn_t action, void *data)
{
    if (!dev || !action) {
        return -EINVAL;
    }
    if (!dev->devres_lock_init && !dev->devres_head) {
        return -ENOENT;
    }
    devres_ensure_lock(dev);
    struct devres_node *found = NULL;
    uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
    struct devres_node **pp = &dev->devres_head;
    while (*pp) {
        struct devres_node *cur = *pp;
        if (cur->kind == DEVRES_KIND_ACTION) {
            struct devres_action_payload *p = (struct devres_action_payload *)cur->data;
            if (p->fn == action && p->ctx == data) {
                *pp = cur->next;
                cur->next = NULL;
                found = cur;
                break;
            }
        }
        pp = &cur->next;
    }
    spin_unlock_irqrestore(&dev->devres_lock, flags);

    if (!found) {
        return -ENOENT;
    }
    kfree(found);
    return 0;
}

int devm_request_irq(struct device *dev, uint32_t gsi,
                     arch_gsi_handler_fn handler, void *ctx, const char *name)
{
    if (!dev || !handler) {
        return -EINVAL;
    }
    struct devres_node *node = (struct devres_node *)kmalloc(
        sizeof(struct devres_node) + sizeof(struct devres_irq_payload));
    if (!node) {
        return -ENOMEM;
    }
    int rc = arch_irq_register_gsi(gsi, handler, ctx, name);
    if (rc != 0) {
        kfree(node);
        return rc;
    }
    node->next = NULL;
    node->release = devres_irq_release;
    node->kind = DEVRES_KIND_IRQ;
    node->flags = 0U;
    struct devres_irq_payload *p = (struct devres_irq_payload *)node->data;
    p->gsi = gsi;
    p->ctx = ctx;

    devres_push(dev, node);
    return 0;
}

void devm_free_irq(struct device *dev, uint32_t gsi, void *ctx)
{
    if (!dev) {
        return;
    }
    if (!dev->devres_lock_init && !dev->devres_head) {
        return;
    }
    devres_ensure_lock(dev);
    struct devres_node *found = NULL;
    uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
    struct devres_node **pp = &dev->devres_head;
    while (*pp) {
        struct devres_node *cur = *pp;
        if (cur->kind == DEVRES_KIND_IRQ) {
            struct devres_irq_payload *p = (struct devres_irq_payload *)cur->data;
            if (p->gsi == gsi && p->ctx == ctx) {
                *pp = cur->next;
                cur->next = NULL;
                found = cur;
                break;
            }
        }
        pp = &cur->next;
    }
    spin_unlock_irqrestore(&dev->devres_lock, flags);

    if (found) {
        (void)arch_irq_unregister_gsi(gsi);
        kfree(found);
    }
}

int devm_mmio_map(struct device *dev, uint64_t phys, uint64_t length, void **out_virt)
{
    if (!out_virt) {
        return -EINVAL;
    }
    *out_virt = NULL;
    if (!dev || length == 0ULL || phys > UINT64_MAX - length) {
        return -EINVAL;
    }

    struct devres_node *node = (struct devres_node *)kmalloc(
        sizeof(struct devres_node) + sizeof(struct devres_mmio_payload));
    if (!node) {
        return -ENOMEM;
    }

    void *va = NULL;
    int rc = arch_mmio_map(phys, length, &va);
    if (rc != 0 || !va) {
        kfree(node);
        return rc != 0 ? rc : -EIO;
    }

    node->next = NULL;
    node->release = devres_mmio_release;
    node->kind = DEVRES_KIND_MMIO;
    node->flags = 0U;
    struct devres_mmio_payload *p = (struct devres_mmio_payload *)node->data;
    p->phys = phys;
    p->length = length;
    p->virt = va;

    devres_push(dev, node);
    *out_virt = va;
    return 0;
}

void devm_mmio_unmap(struct device *dev, void *virt)
{
    if (!dev || !virt) {
        return;
    }
    if (!dev->devres_lock_init && !dev->devres_head) {
        return;
    }
    devres_ensure_lock(dev);
    struct devres_node *found = NULL;
    uint64_t length = 0ULL;
    uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
    struct devres_node **pp = &dev->devres_head;
    while (*pp) {
        struct devres_node *cur = *pp;
        if (cur->kind == DEVRES_KIND_MMIO) {
            struct devres_mmio_payload *p = (struct devres_mmio_payload *)cur->data;
            if (p->virt == virt) {
                *pp = cur->next;
                cur->next = NULL;
                found = cur;
                length = p->length;
                break;
            }
        }
        pp = &cur->next;
    }
    spin_unlock_irqrestore(&dev->devres_lock, flags);

    if (found) {
        arch_mmio_unmap(virt, length);
        kfree(found);
    }
}

int devm_quarantine_retain_ptr(struct device *dev, void *ptr)
{
    if (!dev || !ptr) {
        return -EINVAL;
    }
    if (!dev->devres_lock_init && !dev->devres_head) {
        return -ENOENT;
    }
    devres_ensure_lock(dev);
    int rc = -ENOENT;
    uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
    for (struct devres_node *cur = dev->devres_head; cur; cur = cur->next) {
        if (cur->kind == DEVRES_KIND_MEM && (void *)cur->data == ptr) {
            cur->flags |= DEVRES_F_QUARANTINE_RETAIN;
            rc = 0;
            break;
        }
    }
    spin_unlock_irqrestore(&dev->devres_lock, flags);
    return rc;
}

int devm_quarantine_retain_action(struct device *dev,
                                  devres_action_fn_t action, void *data)
{
    if (!dev || !action) {
        return -EINVAL;
    }
    if (!dev->devres_lock_init && !dev->devres_head) {
        return -ENOENT;
    }
    devres_ensure_lock(dev);
    int rc = -ENOENT;
    uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
    for (struct devres_node *cur = dev->devres_head; cur; cur = cur->next) {
        if (cur->kind == DEVRES_KIND_ACTION) {
            struct devres_action_payload *p = (struct devres_action_payload *)cur->data;
            if (p->fn == action && p->ctx == data) {
                cur->flags |= DEVRES_F_QUARANTINE_RETAIN;
                rc = 0;
                break;
            }
        }
    }
    spin_unlock_irqrestore(&dev->devres_lock, flags);
    return rc;
}

void devres_release_all(struct device *dev)
{
    if (!dev) {
        return;
    }
    if (!dev->devres_lock_init && !dev->devres_head) {
        return;
    }
    devres_ensure_lock(dev);
    for (;;) {
        uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
        struct devres_node *node = dev->devres_head;
        if (node) {
            dev->devres_head = node->next;
            node->next = NULL;
        }
        spin_unlock_irqrestore(&dev->devres_lock, flags);

        if (!node) {
            break;
        }

        bool quarantined = __atomic_load_n(&dev->quarantined, __ATOMIC_ACQUIRE);
        if (quarantined && (node->flags & DEVRES_F_QUARANTINE_RETAIN) != 0U) {
            uint64_t qflags = spin_lock_irqsave(&dev->devres_lock);
            node->next = dev->devres_quarantined_head;
            dev->devres_quarantined_head = node;
            spin_unlock_irqrestore(&dev->devres_lock, qflags);
            continue;
        }

        if (node->release) {
            node->release(dev, node->data);
        }
        kfree(node);
    }
}

size_t devres_count(struct device *dev)
{
    if (!dev) {
        return 0;
    }
    if (!dev->devres_lock_init) {
        size_t count = 0;
        for (struct devres_node *cur = dev->devres_head; cur; cur = cur->next) {
            count++;
        }
        return count;
    }
    size_t count = 0;
    uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
    for (struct devres_node *cur = dev->devres_head; cur; cur = cur->next) {
        count++;
    }
    spin_unlock_irqrestore(&dev->devres_lock, flags);
    return count;
}

size_t devres_quarantined_count(struct device *dev)
{
    if (!dev) {
        return 0;
    }
    /* Do NOT call devres_ensure_lock() if the lock was destroyed by device_put()
     * under CONFIG_KERNEL_LOCKDEP=1. */
    if (!dev->devres_lock_init) {
        size_t count = 0;
        for (struct devres_node *cur = dev->devres_quarantined_head; cur; cur = cur->next) {
            count++;
        }
        return count;
    }
    size_t count = 0;
    uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
    for (struct devres_node *cur = dev->devres_quarantined_head; cur; cur = cur->next) {
        count++;
    }
    spin_unlock_irqrestore(&dev->devres_lock, flags);
    return count;
}

#ifdef OS01_HOST_TEST
void devres_reclaim_quarantined_for_test(struct device *dev)
{
    if (!dev) {
        return;
    }
    struct devres_node *head = NULL;
    if (dev->devres_lock_init) {
        uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
        head = dev->devres_quarantined_head;
        dev->devres_quarantined_head = NULL;
        spin_unlock_irqrestore(&dev->devres_lock, flags);
    } else {
        head = dev->devres_quarantined_head;
        dev->devres_quarantined_head = NULL;
    }
    while (head) {
        struct devres_node *next = head->next;
        head->next = NULL;
        kfree(head);
        head = next;
    }
}
#endif
