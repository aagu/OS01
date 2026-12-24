#ifndef _KERNEL_ACPI_WQ_H
#define _KERNEL_ACPI_WQ_H

#include <stdbool.h>
#include <stdint.h>
#include <list.h>

typedef void (*acpi_work_fn_t)(void *ctx);

typedef struct acpi_work_item {
    list_t         node;
    acpi_work_fn_t fn;
    void          *ctx;
    bool           queued;
} acpi_work_item_t;

typedef enum acpi_wq_channel {
    ACPI_WQ_GPE = 0,     /* CPU0-pinned worker (avoids BSP-only SMI bugs) */
    ACPI_WQ_NOTIFY = 1,  /* Unpinned worker for Notify() execution */
} acpi_wq_channel_t;

/* Initialize queues and spawn CPU0-pinned GPE worker + Notify worker. */
int  acpi_wq_init(void);

/* Pre-allocate / free a work item (NULL free is a no-op). */
acpi_work_item_t *acpi_wq_create_item(void);
void              acpi_wq_free_item(acpi_work_item_t *item);

/*
 * Zero-allocation IRQ-safe work submission.
 * Increments work_outstanding under queue lock BEFORE enqueuing.
 */
void acpi_wq_schedule(acpi_wq_channel_t ch, acpi_work_item_t *item,
                      acpi_work_fn_t fn, void *ctx);

/*
 * In-flight ISR accounting paired with uacpi_kernel_install_interrupt_handler.
 * acpi_wq_wait_for_completion() drains irq_inflight==0 first, then
 * work_outstanding==0 (including any chained work scheduled by workers).
 */
void acpi_wq_irq_enter(void);
void acpi_wq_irq_exit(void);
int  acpi_wq_wait_for_completion(void);

uint64_t acpi_wq_irq_inflight_count(void);
uint64_t acpi_wq_work_outstanding_count(void);

#ifdef OS01_HOST_TEST
/* Single-threaded hosttest helpers to step queued work and reset state. */
void acpi_wq_init_host_only(void);
bool acpi_wq_run_one(acpi_wq_channel_t ch);
void acpi_wq_wait_and_run_one(acpi_wq_channel_t ch);
void acpi_wq_reset_for_test(void);
#endif

#endif /* _KERNEL_ACPI_WQ_H */
