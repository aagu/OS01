/* kernel/device/devres.c — UDM managed device resources (OSREF-4)
 *
 * Minimal LIFO managed-resource list anchored on struct device.
 * Locking rule: dev->devres_lock is a strict leaf spinlock. It is NEVER held
 * while calling kmalloc(), kfree(), arch_irq_*(), or any release callback.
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
/* Fallback weak stubs for non-IRQ hosttests that link device_core + devres
 * without an IRQ controller backend or udm_sandbox.c. */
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
#endif

typedef enum devres_kind {
    DEVRES_KIND_MEM    = 1,
    DEVRES_KIND_ACTION = 2,
    DEVRES_KIND_IRQ    = 3,
} devres_kind_t;

typedef void (*devres_release_fn_t)(struct device *dev, void *payload);

struct devres_node {
    struct devres_node  *next;
    devres_release_fn_t  release;
    devres_kind_t        kind;
    uint32_t             reserved;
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
    node->reserved = 0;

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
    node->reserved = 0;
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
    node->reserved = 0;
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
    if (!dev->devres_lock_init && !dev->devres_head) {
        return 0;
    }
    devres_ensure_lock(dev);
    size_t count = 0;
    uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
    for (struct devres_node *cur = dev->devres_head; cur; cur = cur->next) {
        count++;
    }
    spin_unlock_irqrestore(&dev->devres_lock, flags);
    return count;
}
