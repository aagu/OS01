/* kernel/include/device/devres.h — UDM managed device resources (OSREF-4) */
#ifndef _KERNEL_DEVICE_DEVRES_H
#define _KERNEL_DEVICE_DEVRES_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <arch/irq.h>

struct device;

typedef void (*devres_action_fn_t)(void *data);

/* Managed memory */
void *devm_kmalloc(struct device *dev, size_t size);
void *devm_kzalloc(struct device *dev, size_t size);
void  devm_kfree(struct device *dev, void *ptr);

/* Managed custom rollback/cleanup actions */
int   devm_add_action(struct device *dev, devres_action_fn_t action, void *data);
int   devm_add_action_or_reset(struct device *dev, devres_action_fn_t action, void *data);
int   devm_remove_action(struct device *dev, devres_action_fn_t action, void *data);

/* Managed GSI IRQ registration (wraps arch_irq_register_gsi / arch_irq_unregister_gsi) */
int   devm_request_irq(struct device *dev, uint32_t gsi,
                       arch_gsi_handler_fn handler, void *ctx, const char *name);
void  devm_free_irq(struct device *dev, uint32_t gsi, void *ctx);

/* Lifecycle release (called by UDM core; safe to call multiple times) */
void  devres_release_all(struct device *dev);

/* Diagnostic / test inspection */
size_t devres_count(struct device *dev);

#endif /* _KERNEL_DEVICE_DEVRES_H */
