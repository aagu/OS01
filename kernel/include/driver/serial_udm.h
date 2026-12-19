/* kernel/include/driver/serial_udm.h — Architecture-neutral UDM bridge for UART ports (VER-4) */
#ifndef _DRIVER_SERIAL_UDM_H
#define _DRIVER_SERIAL_UDM_H

#include <bus/platform/platform.h>
#include <driver/uart.h>
#include <stdbool.h>
#include <stdint.h>

enum serial_udm_res_kind {
    SERIAL_UDM_RES_NONE = 0,
    SERIAL_UDM_RES_PIO,
    SERIAL_UDM_RES_MMIO,
};

struct serial_udm_config {
    const char              *device_name;    /* UDM device name, e.g. "uart-com1", "uart-pl011-0" */
    const char              *compatible;     /* DTB compatible, e.g. "ns16550a", "arm,pl011" */
    const char              *acpi_hid;       /* ACPI _HID, e.g. "PNP0501", "ARMH0011", "QCOM0600" */
    const char              *devfs_name;     /* Relative /dev name, e.g. "ttyS0", "ttyAMA0", "ttyMSM0" */
    struct uart_port        *port;           /* Backing serial_core uart_port (static lifetime) */
    enum serial_udm_res_kind io_kind;        /* PIO or MMIO register window */
    uint64_t                 io_base;        /* Physical MMIO base or PIO port base */
    uint64_t                 io_size;        /* Register window size in bytes */
    const char              *io_res_name;    /* Resource label, e.g. "com1-pio", "pl011-mmio" */
    bool                     has_irq;        /* True when a concrete IRQ/INTID is known */
    uint64_t                 irq_num;        /* GSI or GIC INTID */
    uint32_t                 irq_flags;      /* RESOURCE_F_IRQ_LEVEL / EDGE / SHARED */
    const char              *irq_res_name;   /* Resource label, e.g. "com1-irq", "pl011-irq" */
    uint32_t                 clock_hz;       /* Optional UART clock in Hz */
    uint32_t                 platform_flags; /* e.g. PLATFORM_DEV_F_FW_CONFIGURED */
};

struct serial_udm_device {
    struct platform_device pdev;
    struct uart_port      *port;
    char                   devfs_name[32];
    bool                   registered;
};

int serial_udm_register_drivers(void);
int serial_udm_register_port(struct serial_udm_device *sdev,
                             const struct serial_udm_config *cfg);

#ifdef OS01_HOST_TEST
void serial_udm_test_reset(void);
#endif

#endif /* _DRIVER_SERIAL_UDM_H */
