/* kernel/include/device/devres.h — UDM managed device resources (OSREF-4) */
#ifndef _KERNEL_DEVICE_DEVRES_H
#define _KERNEL_DEVICE_DEVRES_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <arch/irq.h>

struct device;

typedef void (*devres_action_fn_t)(void *data);

/* Architecture-provided physical MMIO mapping hooks */
int   arch_mmio_map(uint64_t phys, uint64_t length, void **out_virt);
void  arch_mmio_unmap(void *virt, uint64_t length);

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

/* Managed physical MMIO mapping (wraps arch_mmio_map / arch_mmio_unmap) */
int   devm_mmio_map(struct device *dev, uint64_t phys, uint64_t length, void **out_virt);
void  devm_mmio_unmap(struct device *dev, void *virt);

/* DEVICE_UNSAFE quarantine-retain tagging:
 * Nodes tagged with these helpers are released and freed normally when
 * dev->quarantined == false, but retained (neither released nor freed) on
 * dev->devres_quarantined_head when dev->quarantined == true during
 * devres_release_all(). */
int   devm_quarantine_retain_ptr(struct device *dev, void *ptr);
int   devm_quarantine_retain_action(struct device *dev,
                                    devres_action_fn_t action, void *data);

/* Lifecycle release (called by UDM core; safe to call multiple times) */
void  devres_release_all(struct device *dev);

/* Diagnostic / test inspection */
size_t devres_count(struct device *dev);
size_t devres_quarantined_count(struct device *dev);

#ifdef OS01_HOST_TEST
/* Test-only teardown helper: frees retained devres_node wrappers WITHOUT
 * invoking release callbacks so LSan verifies zero unintended leaks after
 * quarantine assertions pass. Never compiled into production kernels. */
void  devres_reclaim_quarantined_for_test(struct device *dev);
#endif

#endif /* _KERNEL_DEVICE_DEVRES_H */
