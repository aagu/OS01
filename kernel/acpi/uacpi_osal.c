#include <acpi/acpi_core.h>
#include <log/log.h>
#include <errno.h>

#include <uacpi/kernel_api.h>
#include <uacpi/status.h>
#include <uacpi/tables.h>
#include <uacpi/uacpi.h>

#ifndef UACPI_BAREBONES_MODE
#include <acpi/acpi_wq.h>
#include <arch/irq.h>
#include <arch/spinlock.h>
#include <bus/pci/pci_cfg_rw.h>
#include <memory/slab.h>
#include <sched/task.h>
#include <string.h>
#include <sync/semaphore.h>
#include <time/clocksource.h>
#include <time/delay.h>
#include <time/sleep.h>
#endif

/*
 * OS01 uACPI 7.0.0 OSL.
 *
 * The 4 barebones callbacks (get_rsdp, map, unmap, log) are always compiled.
 * The remaining 39 callbacks live inside #ifndef UACPI_BAREBONES_MODE.
 */

static uint8_t s_uacpi_early_buf[4096];
static bool    s_uacpi_early_ready;

uacpi_status uacpi_kernel_get_rsdp(uacpi_phys_addr *out_rsdp_address)
{
    if (!out_rsdp_address)
        return UACPI_STATUS_INVALID_ARGUMENT;

    uint64_t rsdp = arch_acpi_get_rsdp();
    if (rsdp == 0u)
        return UACPI_STATUS_NOT_FOUND;

    *out_rsdp_address = (uacpi_phys_addr)rsdp;
    return UACPI_STATUS_OK;
}

void *uacpi_kernel_map(uacpi_phys_addr addr, uacpi_size len)
{
    void *va = arch_acpi_map((uint64_t)addr, (size_t)len);
    return va ? va : UACPI_MAP_FAILED;
}

void uacpi_kernel_unmap(void *addr, uacpi_size len)
{
    if (!addr || addr == UACPI_MAP_FAILED || len == 0)
        return;
    arch_acpi_unmap(addr, (size_t)len);
}

void uacpi_kernel_log(uacpi_log_level level, const uacpi_char *msg)
{
    if (!msg)
        return;

    switch (level) {
    case UACPI_LOG_ERROR:
        log_err("uacpi: %s", msg);
        break;
    case UACPI_LOG_WARN:
        log_warn("uacpi: %s", msg);
        break;
    case UACPI_LOG_INFO:
        log_info("uacpi: %s", msg);
        break;
    default:
        log_debug("uacpi: %s", msg);
        break;
    }
}

int acpi_aml_init_early(void)
{
    if (s_uacpi_early_ready)
        return 0;

    if (arch_acpi_get_rsdp() == 0u)
        return -ENOENT;

    uacpi_status st = uacpi_setup_early_table_access(
        s_uacpi_early_buf, sizeof(s_uacpi_early_buf));
    if (uacpi_unlikely_error(st)) {
        log_warn("uacpi: early table access failed: %s",
                 uacpi_status_to_string(st));
        return -EIO;
    }

    s_uacpi_early_ready = true;
    log_info("uacpi: early table access ready (v%u.%u.%u)",
             UACPI_MAJOR, UACPI_MINOR, UACPI_PATCH);
    return 0;
}

bool acpi_aml_early_available(void)
{
    return s_uacpi_early_ready;
}

#ifndef UACPI_BAREBONES_MODE

/* ── Heap allocation ───────────────────────────────────────── */

void *uacpi_kernel_alloc(uacpi_size size)
{
    if (size == 0)
        size = 1;
    return kmalloc((size_t)size);
}

void *uacpi_kernel_alloc_zeroed(uacpi_size size)
{
    if (size == 0)
        size = 1;
    void *ptr = kmalloc((size_t)size);
    if (ptr)
        memset(ptr, 0, (size_t)size);
    return ptr;
}

void uacpi_kernel_free(void *mem)
{
    if (!mem)
        return;
    kfree(mem);
}

/* ── PCI configuration space ───────────────────────────────── */

typedef struct osal_pci_dev {
    uint16_t segment;
    uint8_t  bus;
    uint8_t  device;
    uint8_t  function;
} osal_pci_dev_t;

static uacpi_status errno_to_uacpi(int rc)
{
    if (rc == 0)
        return UACPI_STATUS_OK;
    if (rc == -ENOTSUP)
        return UACPI_STATUS_UNIMPLEMENTED;
    if (rc == -ENODEV || rc == -ENOENT)
        return UACPI_STATUS_NOT_FOUND;
    if (rc == -EINVAL)
        return UACPI_STATUS_INVALID_ARGUMENT;
    if (rc == -ENOMEM)
        return UACPI_STATUS_OUT_OF_MEMORY;
    if (rc == -ETIMEDOUT)
        return UACPI_STATUS_TIMEOUT;
    return UACPI_STATUS_INTERNAL_ERROR;
}

uacpi_status uacpi_kernel_pci_device_open(uacpi_pci_address address,
                                          uacpi_handle *out_handle)
{
    if (!out_handle)
        return UACPI_STATUS_INVALID_ARGUMENT;

    uint16_t vendor_id = 0xFFFFU;
    int rc = pci_raw_cfg_read16(address.segment, address.bus,
                                address.device, address.function,
                                0x00U, &vendor_id);
    if (rc != 0)
        return errno_to_uacpi(rc);
    if (vendor_id == 0xFFFFU)
        return UACPI_STATUS_NOT_FOUND;

    osal_pci_dev_t *dev =
        (osal_pci_dev_t *)kmalloc(sizeof(osal_pci_dev_t));
    if (!dev)
        return UACPI_STATUS_OUT_OF_MEMORY;

    dev->segment = address.segment;
    dev->bus = address.bus;
    dev->device = address.device;
    dev->function = address.function;
    *out_handle = (uacpi_handle)dev;
    return UACPI_STATUS_OK;
}

void uacpi_kernel_pci_device_close(uacpi_handle handle)
{
    if (!handle)
        return;
    kfree(handle);
}

uacpi_status uacpi_kernel_pci_read8(uacpi_handle device, uacpi_size offset,
                                    uacpi_u8 *value)
{
    if (!device || !value || offset > 0xFFFFU)
        return UACPI_STATUS_INVALID_ARGUMENT;
    osal_pci_dev_t *d = (osal_pci_dev_t *)device;
    return errno_to_uacpi(pci_raw_cfg_read8(d->segment, d->bus, d->device,
                                            d->function, (uint16_t)offset,
                                            value));
}

uacpi_status uacpi_kernel_pci_read16(uacpi_handle device, uacpi_size offset,
                                     uacpi_u16 *value)
{
    if (!device || !value || offset > 0xFFFFU)
        return UACPI_STATUS_INVALID_ARGUMENT;
    osal_pci_dev_t *d = (osal_pci_dev_t *)device;
    return errno_to_uacpi(pci_raw_cfg_read16(d->segment, d->bus, d->device,
                                             d->function, (uint16_t)offset,
                                             value));
}

uacpi_status uacpi_kernel_pci_read32(uacpi_handle device, uacpi_size offset,
                                     uacpi_u32 *value)
{
    if (!device || !value || offset > 0xFFFFU)
        return UACPI_STATUS_INVALID_ARGUMENT;
    osal_pci_dev_t *d = (osal_pci_dev_t *)device;
    return errno_to_uacpi(pci_raw_cfg_read32(d->segment, d->bus, d->device,
                                             d->function, (uint16_t)offset,
                                             value));
}

uacpi_status uacpi_kernel_pci_write8(uacpi_handle device, uacpi_size offset,
                                     uacpi_u8 value)
{
    if (!device || offset > 0xFFFFU)
        return UACPI_STATUS_INVALID_ARGUMENT;
    osal_pci_dev_t *d = (osal_pci_dev_t *)device;
    return errno_to_uacpi(pci_raw_cfg_write8(d->segment, d->bus, d->device,
                                             d->function, (uint16_t)offset,
                                             value));
}

uacpi_status uacpi_kernel_pci_write16(uacpi_handle device, uacpi_size offset,
                                      uacpi_u16 value)
{
    if (!device || offset > 0xFFFFU)
        return UACPI_STATUS_INVALID_ARGUMENT;
    osal_pci_dev_t *d = (osal_pci_dev_t *)device;
    return errno_to_uacpi(pci_raw_cfg_write16(d->segment, d->bus, d->device,
                                              d->function, (uint16_t)offset,
                                              value));
}

uacpi_status uacpi_kernel_pci_write32(uacpi_handle device, uacpi_size offset,
                                      uacpi_u32 value)
{
    if (!device || offset > 0xFFFFU)
        return UACPI_STATUS_INVALID_ARGUMENT;
    osal_pci_dev_t *d = (osal_pci_dev_t *)device;
    return errno_to_uacpi(pci_raw_cfg_write32(d->segment, d->bus, d->device,
                                              d->function, (uint16_t)offset,
                                              value));
}

/* ── SystemIO port space ───────────────────────────────────── */

typedef struct osal_io_region {
    uint64_t base;
    size_t   len;
} osal_io_region_t;

static bool osal_io_resolve_port(uacpi_handle handle, uacpi_size offset,
                                 size_t width, uint16_t *out_port)
{
    if (!handle || !out_port)
        return false;
    osal_io_region_t *reg = (osal_io_region_t *)handle;
    if (offset > reg->len || width > reg->len - offset)
        return false;
    uint64_t port = reg->base + (uint64_t)offset;
    if (port > 0xFFFFULL || port + width > 0x10000ULL)
        return false;
    *out_port = (uint16_t)port;
    return true;
}

/*
 * ABS-S19: legacy port I/O exists only on x86_64, so the OSL dispatches
 * through these two width-parameterized entry points instead of forcing
 * every architecture to export six per-width symbols. The weak defaults
 * return -ENOTSUP; x86_64/acpi/acpi_arch.c overrides them with strong
 * inb/out-based implementations, and aarch64 keeps the defaults.
 */
__attribute__((weak)) int arch_acpi_io_read(uint16_t port, uint32_t width,
                                            uint32_t *out)
{
    (void)port;
    (void)width;
    (void)out;
    return -ENOTSUP;
}

__attribute__((weak)) int arch_acpi_io_write(uint16_t port, uint32_t width,
                                             uint32_t value)
{
    (void)port;
    (void)width;
    (void)value;
    return -ENOTSUP;
}

static uacpi_status osal_io_read(uacpi_handle handle, uacpi_size offset,
                                 size_t width, uint32_t *out_value)
{
    uint16_t port = 0;
    if (!out_value || !osal_io_resolve_port(handle, offset, width, &port))
        return UACPI_STATUS_INVALID_ARGUMENT;
    return errno_to_uacpi(
        arch_acpi_io_read(port, (uint32_t)width, out_value));
}

static uacpi_status osal_io_write(uacpi_handle handle, uacpi_size offset,
                                  size_t width, uint32_t value)
{
    uint16_t port = 0;
    if (!osal_io_resolve_port(handle, offset, width, &port))
        return UACPI_STATUS_INVALID_ARGUMENT;
    return errno_to_uacpi(arch_acpi_io_write(port, (uint32_t)width, value));
}

uacpi_status uacpi_kernel_io_map(uacpi_io_addr base, uacpi_size len,
                                 uacpi_handle *out_handle)
{
    if (!out_handle || len == 0)
        return UACPI_STATUS_INVALID_ARGUMENT;
    if (base > 0xFFFFULL || len > 0x10000ULL || base + len > 0x10000ULL)
        return UACPI_STATUS_INVALID_ARGUMENT;

    osal_io_region_t *reg =
        (osal_io_region_t *)kmalloc(sizeof(osal_io_region_t));
    if (!reg)
        return UACPI_STATUS_OUT_OF_MEMORY;

    reg->base = (uint64_t)base;
    reg->len = (size_t)len;
    *out_handle = (uacpi_handle)reg;
    return UACPI_STATUS_OK;
}

void uacpi_kernel_io_unmap(uacpi_handle handle)
{
    if (!handle)
        return;
    kfree(handle);
}

uacpi_status uacpi_kernel_io_read8(uacpi_handle handle, uacpi_size offset,
                                   uacpi_u8 *out_value)
{
    uint32_t value = 0;
    uacpi_status st = osal_io_read(handle, offset, 1, &value);
    if (st == UACPI_STATUS_OK)
        *out_value = (uacpi_u8)value;
    return st;
}

uacpi_status uacpi_kernel_io_read16(uacpi_handle handle, uacpi_size offset,
                                    uacpi_u16 *out_value)
{
    uint32_t value = 0;
    uacpi_status st = osal_io_read(handle, offset, 2, &value);
    if (st == UACPI_STATUS_OK)
        *out_value = (uacpi_u16)value;
    return st;
}

uacpi_status uacpi_kernel_io_read32(uacpi_handle handle, uacpi_size offset,
                                    uacpi_u32 *out_value)
{
    return osal_io_read(handle, offset, 4, out_value);
}

uacpi_status uacpi_kernel_io_write8(uacpi_handle handle, uacpi_size offset,
                                    uacpi_u8 in_value)
{
    return osal_io_write(handle, offset, 1, in_value);
}

uacpi_status uacpi_kernel_io_write16(uacpi_handle handle, uacpi_size offset,
                                     uacpi_u16 in_value)
{
    return osal_io_write(handle, offset, 2, in_value);
}

uacpi_status uacpi_kernel_io_write32(uacpi_handle handle, uacpi_size offset,
                                     uacpi_u32 in_value)
{
    return osal_io_write(handle, offset, 4, in_value);
}

/* ── Time & delays ─────────────────────────────────────────── */

uacpi_u64 uacpi_kernel_get_nanoseconds_since_boot(void)
{
    return (uacpi_u64)clocksource_read_ns();
}

void uacpi_kernel_stall(uacpi_u8 usec)
{
    if (usec > 0)
        udelay((uint32_t)usec);
}

void uacpi_kernel_sleep(uacpi_u64 msec)
{
    ksleep_ms((uint64_t)msec);
}

/* ── Counting semaphore ────────────────────────────────────── */

uacpi_handle uacpi_kernel_create_semaphore(uacpi_u32 initial_units)
{
    ksem_t *sem = (ksem_t *)kmalloc(sizeof(ksem_t));
    if (!sem)
        return UACPI_NULL;
    ksem_init(sem, (uint64_t)initial_units);
    return (uacpi_handle)sem;
}

void uacpi_kernel_free_semaphore(uacpi_handle handle)
{
    if (!handle)
        return;
    kfree(handle);
}

uacpi_status uacpi_kernel_wait_for_semaphore(uacpi_handle handle,
                                             uacpi_u16 timeout)
{
    if (!handle)
        return UACPI_STATUS_INVALID_ARGUMENT;
    int rc = ksem_down_timeout((ksem_t *)handle, (uint16_t)timeout);
    return errno_to_uacpi(rc);
}

void uacpi_kernel_signal_semaphore(uacpi_handle handle)
{
    if (!handle)
        return;
    ksem_up((ksem_t *)handle);
}

/* ── Thread ID, spinlocks, and local interrupt masking ─────── */

uacpi_thread_id uacpi_kernel_get_thread_id(void)
{
    return (uacpi_thread_id)(uintptr_t)current;
}

uacpi_interrupt_state uacpi_kernel_disable_interrupts(void)
{
    return (uacpi_interrupt_state)arch_local_irq_save();
}

void uacpi_kernel_restore_interrupts(uacpi_interrupt_state state)
{
    arch_local_irq_restore((arch_irq_state_t)state);
}

#ifdef CONFIG_KERNEL_LOCKDEP
#define OSAL_SPINLOCK_KEYS 16

static struct {
    uintptr_t           site;
    lockdep_class_key_t key;
} g_osal_spin_keys[OSAL_SPINLOCK_KEYS];

static lockdep_class_key_t *osal_spin_key_for_site(uintptr_t site)
{
    static uint32_t s_count = 0;
    for (uint32_t i = 0; i < s_count; i++) {
        if (g_osal_spin_keys[i].site == site)
            return &g_osal_spin_keys[i].key;
    }
    if (s_count < OSAL_SPINLOCK_KEYS) {
        uint32_t idx = s_count++;
        g_osal_spin_keys[idx].site = site;
        g_osal_spin_keys[idx].key.name = "uacpi_spinlock";
        g_osal_spin_keys[idx].key.file = __FILE__;
        g_osal_spin_keys[idx].key.line = (uint32_t)__LINE__;
        g_osal_spin_keys[idx].key.class_id = 0;
        g_osal_spin_keys[idx].key.kind = LOCKDEP_KIND_SPIN;
        g_osal_spin_keys[idx].key.reserved = 0;
        return &g_osal_spin_keys[idx].key;
    }
    return &g_osal_spin_keys[0].key;
}
#endif

uacpi_handle uacpi_kernel_create_spinlock(void)
{
    spinlock_T *lock = (spinlock_T *)kmalloc(sizeof(spinlock_T));
    if (!lock)
        return UACPI_NULL;
#ifdef CONFIG_KERNEL_LOCKDEP
    __lockdep_spin_init(lock, osal_spin_key_for_site((uintptr_t)__builtin_return_address(0)));
#else
    spin_init(lock);
#endif
    return (uacpi_handle)lock;
}

void uacpi_kernel_free_spinlock(uacpi_handle handle)
{
    if (!handle)
        return;
    kfree(handle);
}

uacpi_cpu_flags uacpi_kernel_lock_spinlock(uacpi_handle handle)
{
    return (uacpi_cpu_flags)spin_lock_irqsave((spinlock_T *)handle);
}

void uacpi_kernel_unlock_spinlock(uacpi_handle handle, uacpi_cpu_flags flags)
{
    spin_unlock_irqrestore((spinlock_T *)handle, (uint64_t)flags);
}

/* ── Interrupt handlers (with irq_inflight drain wrapper) ──── */

typedef struct osal_irq_slot {
    uint32_t                gsi;
    uacpi_interrupt_handler handler;
    uacpi_handle            ctx;
    void                   *arch_handle;
    bool                    active;
} osal_irq_slot_t;

static void osal_irq_trampoline(void *arg)
{
    osal_irq_slot_t *slot = (osal_irq_slot_t *)arg;
    if (!slot)
        return;

    acpi_wq_irq_enter();
    uacpi_interrupt_handler fn =
        __atomic_load_n(&slot->handler, __ATOMIC_ACQUIRE);
    uacpi_handle ctx = __atomic_load_n(&slot->ctx, __ATOMIC_ACQUIRE);
    if (fn)
        (void)fn(ctx);
    acpi_wq_irq_exit();
}

uacpi_status uacpi_kernel_install_interrupt_handler(
    uacpi_u32 irq, uacpi_interrupt_handler handler, uacpi_handle ctx,
    uacpi_handle *out_irq_handle)
{
    if (!handler || !out_irq_handle)
        return UACPI_STATUS_INVALID_ARGUMENT;

    osal_irq_slot_t *slot =
        (osal_irq_slot_t *)kmalloc(sizeof(osal_irq_slot_t));
    if (!slot)
        return UACPI_STATUS_OUT_OF_MEMORY;

    slot->gsi = (uint32_t)irq;
    slot->handler = handler;
    slot->ctx = ctx;
    slot->arch_handle = NULL;
    slot->active = true;

    int rc = arch_acpi_irq_install((uint32_t)irq, osal_irq_trampoline, slot,
                                   &slot->arch_handle);
    if (rc != 0) {
        kfree(slot);
        return (rc == -EBUSY) ? UACPI_STATUS_ALREADY_EXISTS
                              : errno_to_uacpi(rc);
    }

    *out_irq_handle = (uacpi_handle)slot;
    return UACPI_STATUS_OK;
}

uacpi_status uacpi_kernel_uninstall_interrupt_handler(
    uacpi_interrupt_handler handler, uacpi_handle irq_handle)
{
    if (!irq_handle)
        return UACPI_STATUS_INVALID_ARGUMENT;

    osal_irq_slot_t *slot = (osal_irq_slot_t *)irq_handle;
    if (handler && slot->handler != handler)
        return UACPI_STATUS_INVALID_ARGUMENT;

    int rc = arch_acpi_irq_uninstall(slot->gsi, slot->arch_handle);
    __atomic_store_n(&slot->handler, NULL, __ATOMIC_RELEASE);
    slot->active = false;
    (void)acpi_wq_wait_for_completion();
    kfree(slot);
    return errno_to_uacpi(rc);
}

/* ── Deferred work queue ───────────────────────────────────── */

uacpi_handle uacpi_kernel_create_work_item(void)
{
    return (uacpi_handle)acpi_wq_create_item();
}

void uacpi_kernel_free_work_item(uacpi_handle work_item)
{
    acpi_wq_free_item((acpi_work_item_t *)work_item);
}

void uacpi_kernel_schedule_work(uacpi_work_type type, uacpi_handle work_item,
                                uacpi_work_handler handler, uacpi_handle ctx)
{
    acpi_wq_channel_t ch =
        (type == UACPI_WORK_GPE_EXECUTION) ? ACPI_WQ_GPE : ACPI_WQ_NOTIFY;
    acpi_wq_schedule(ch, (acpi_work_item_t *)work_item,
                     (acpi_work_fn_t)handler, (void *)ctx);
}

uacpi_status uacpi_kernel_wait_for_work_completion(void)
{
    return errno_to_uacpi(acpi_wq_wait_for_completion());
}

/* ── Firmware requests ─────────────────────────────────────── */

uacpi_status uacpi_kernel_handle_firmware_request(uacpi_firmware_request *req)
{
    if (!req)
        return UACPI_STATUS_INVALID_ARGUMENT;

    switch (req->type) {
    case UACPI_FIRMWARE_REQUEST_TYPE_BREAKPOINT:
        log_warn("uacpi: firmware Breakpoint request (ctx=%p)\n",
                 req->breakpoint.ctx);
        break;
    case UACPI_FIRMWARE_REQUEST_TYPE_FATAL:
        log_err("uacpi: firmware Fatal request (type=%u code=%#x arg=%#llx)\n",
                (unsigned)req->fatal.type, (unsigned)req->fatal.code,
                (unsigned long long)req->fatal.arg);
        break;
    default:
        log_warn("uacpi: unknown firmware request type=%u\n",
                 (unsigned)req->type);
        break;
    }

    return UACPI_STATUS_OK;
}

#endif /* !UACPI_BAREBONES_MODE */
