/* kernel/driver/serial_udm.c — Architecture-neutral UDM platform bridge for UART ports (VER-4) */
#include <driver/serial_udm.h>
#include <driver/uart_ns16550.h>
#include <driver/uart_pl011.h>
#include <driver/uart_geni.h>
#include <device/class.h>
#include <device/devres.h>
#include <device/resource.h>
#include <fs/devfs.h>
#include <fs/poll.h>
#include <errno.h>
#include <stddef.h>
#include <string.h>

static void serial_udm_copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0)
        return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    while (i + 1 < cap && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static inline struct serial_udm_device *to_serial_udm_device(struct platform_device *pdev)
{
    if (!pdev)
        return NULL;
    return (struct serial_udm_device *)((char *)pdev - offsetof(struct serial_udm_device, pdev));
}

/* ── Per-port devfs_ops for /dev/ttyS0, /dev/ttyAMA0, /dev/ttyMSM0 ───── */

static int serial_udm_devfs_read(struct vfs_node *node, uint64_t offset,
                                 uint64_t size, void *buffer)
{
    (void)offset;
    struct uart_port *port = (struct uart_port *)devfs_get_private(node);
    if (!port)
        return -ENODEV;
    if (!buffer || size == 0)
        return 0;

    int ch = serial_core_read_byte(port, true);
    if (ch < 0)
        return ch;
    ((uint8_t *)buffer)[0] = (uint8_t)ch;
    return 1;
}

static int serial_udm_devfs_write(struct vfs_node *node, uint64_t offset,
                                  uint64_t size, void *buffer)
{
    (void)offset;
    struct uart_port *port = (struct uart_port *)devfs_get_private(node);
    if (!port)
        return -ENODEV;
    if (!buffer || size == 0)
        return 0;

    /* Intentional parity with /dev/serial (write_serial_unlocked):
     * CRLF expansion follows the port's UART_F_CRLF_ON_LF flag. */
    size_t written = serial_core_write(port, (const char *)buffer, (size_t)size);
    return (int)written;
}

static uint32_t serial_udm_devfs_poll(void *priv, uint32_t requested,
                                      struct poll_table *pt)
{
    (void)pt;
    struct uart_port *port = (struct uart_port *)priv;
    if (!port)
        return POLLNVAL;

    uint32_t revents = requested & POLLOUT;
    if (serial_core_rx_available(port))
        revents |= (requested & POLLIN);
    return revents;
}

static const struct devfs_ops s_serial_udm_devfs_ops = {
    .read  = serial_udm_devfs_read,
    .write = serial_udm_devfs_write,
    .poll  = serial_udm_devfs_poll,
};

/* ── Shared platform_driver probe / remove / shutdown ────────────────── */

static void serial_udm_devres_clear_drvdata(void *data)
{
    struct device *dev = (struct device *)data;
    if (dev)
        dev->driver_data = NULL;
}

static int serial_udm_probe_common(struct platform_device *pdev,
                                   const struct uart_ops *expected_ops)
{
    struct serial_udm_device *sdev = to_serial_udm_device(pdev);
    if (!sdev || !sdev->port || sdev->port->ops != expected_ops)
        return -ENODEV;

    int rc = serial_core_register_port(sdev->port);
    if (rc != 0)
        return rc;

    struct device_class_node cnode;
    memset(&cnode, 0, sizeof(cnode));
    if (sdev->devfs_name[0] != '\0') {
        cnode.kind = DEV_NODE_CHRDEV;
        serial_udm_copy_str(cnode.devfs_path, sizeof(cnode.devfs_path),
                            sdev->devfs_name);
        cnode.chr_ops = &s_serial_udm_devfs_ops;
        cnode.priv = sdev->port;
    } else {
        cnode.kind = DEV_NODE_NONE;
    }

    rc = device_class_bind_node(&pdev->dev, DEVICE_CLASS_TTY, &cnode);
    if (rc != 0)
        return rc;

    pdev->dev.driver_data = sdev->port;
    rc = devm_add_action_or_reset(&pdev->dev, serial_udm_devres_clear_drvdata,
                                  &pdev->dev);
    if (rc != 0)
        return rc;
    return 0;
}

static void serial_udm_remove(struct platform_device *pdev)
{
    /* Do not tear down the static uart_port so emergency/panic logging remains safe.
     * pdev->dev.driver_data is cleared automatically by devres_release_all(). */
    (void)pdev;
}

static void serial_udm_shutdown(struct platform_device *pdev)
{
    /* Keep serial TX active across device_shutdown_all() for reboot/panic diagnostics. */
    (void)pdev;
}

/* ── Chip-specific platform_drivers ──────────────────────────────────── */

static int uart_ns16550_probe(struct platform_device *pdev)
{
    return serial_udm_probe_common(pdev, &uart_ns16550_ops);
}

static int uart_pl011_probe(struct platform_device *pdev)
{
    return serial_udm_probe_common(pdev, &uart_pl011_ops);
}

static int uart_geni_probe(struct platform_device *pdev)
{
    return serial_udm_probe_common(pdev, &uart_geni_ops);
}

static const char *const s_ns16550_compat[] = {
    "ns16550a", "ns16550", "os01,x86-com1", NULL
};
static const char *const s_ns16550_acpi[] = {
    "PNP0501", NULL
};

static struct platform_driver s_uart_ns16550_pdrv = {
    .driver         = { .name = "uart-ns16550" },
    .compat_table   = s_ns16550_compat,
    .acpi_hid_table = s_ns16550_acpi,
    .probe          = uart_ns16550_probe,
    .remove         = serial_udm_remove,
    .shutdown       = serial_udm_shutdown,
};

static const char *const s_pl011_compat[] = {
    "arm,pl011", "arm,primecell", NULL
};
static const char *const s_pl011_acpi[] = {
    "ARMH0011", NULL
};

static struct platform_driver s_uart_pl011_pdrv = {
    .driver         = { .name = "uart-pl011" },
    .compat_table   = s_pl011_compat,
    .acpi_hid_table = s_pl011_acpi,
    .probe          = uart_pl011_probe,
    .remove         = serial_udm_remove,
    .shutdown       = serial_udm_shutdown,
};

static const char *const s_geni_compat[] = {
    "qcom,geni-debug-uart", "qcom,geni-uart", NULL
};
static const char *const s_geni_acpi[] = {
    "QCOM0600", NULL
};

static struct platform_driver s_uart_geni_pdrv = {
    .driver         = { .name = "uart-geni" },
    .compat_table   = s_geni_compat,
    .acpi_hid_table = s_geni_acpi,
    .probe          = uart_geni_probe,
    .remove         = serial_udm_remove,
    .shutdown       = serial_udm_shutdown,
};

static bool s_drivers_registered = false;

static int register_one_driver(struct platform_driver *pdrv)
{
    int rc = platform_driver_register(pdrv);
    if (rc == -EEXIST)
        return 0;
    return rc;
}

int serial_udm_register_drivers(void)
{
    if (s_drivers_registered)
        return 0;

    int rc = register_one_driver(&s_uart_ns16550_pdrv);
    if (rc != 0)
        return rc;
    rc = register_one_driver(&s_uart_pl011_pdrv);
    if (rc != 0)
        return rc;
    rc = register_one_driver(&s_uart_geni_pdrv);
    if (rc != 0)
        return rc;

    s_drivers_registered = true;
    return 0;
}

int serial_udm_register_port(struct serial_udm_device *sdev,
                             const struct serial_udm_config *cfg)
{
    if (!sdev || !cfg || !cfg->device_name || cfg->device_name[0] == '\0' || !cfg->port)
        return -EINVAL;
    bool has_compat = cfg->compatible && cfg->compatible[0] != '\0';
    bool has_acpi   = cfg->acpi_hid && cfg->acpi_hid[0] != '\0';
    if (!has_compat && !has_acpi)
        return -EINVAL;

    if (sdev->registered)
        return 0;

    int rc = serial_udm_register_drivers();
    if (rc != 0)
        return rc;

    memset(sdev, 0, sizeof(*sdev));
    device_init(&sdev->pdev.dev, cfg->device_name, NULL);
    serial_udm_copy_str(sdev->pdev.compatible, sizeof(sdev->pdev.compatible),
                        cfg->compatible);
    serial_udm_copy_str(sdev->pdev.acpi_hid, sizeof(sdev->pdev.acpi_hid),
                        cfg->acpi_hid);
    serial_udm_copy_str(sdev->devfs_name, sizeof(sdev->devfs_name),
                        cfg->devfs_name);
    sdev->pdev.clock_hz       = cfg->clock_hz;
    sdev->pdev.platform_flags = cfg->platform_flags;
    sdev->port                = cfg->port;

    if (cfg->io_kind == SERIAL_UDM_RES_PIO && cfg->io_size > 0) {
        struct resource res = resource_pio(cfg->io_base, cfg->io_size, 0, cfg->io_res_name);
        rc = device_add_resource(&sdev->pdev.dev, &res);
        if (rc != 0)
            return rc;
    } else if (cfg->io_kind == SERIAL_UDM_RES_MMIO && cfg->io_size > 0) {
        struct resource res = resource_mmio(cfg->io_base, cfg->io_size, 0, cfg->io_res_name);
        rc = device_add_resource(&sdev->pdev.dev, &res);
        if (rc != 0)
            return rc;
    }

    if (cfg->has_irq) {
        struct resource res = resource_irq(cfg->irq_num, cfg->irq_flags, cfg->irq_res_name);
        rc = device_add_resource(&sdev->pdev.dev, &res);
        if (rc != 0)
            return rc;
    }

    rc = platform_device_register(&sdev->pdev);
    if (rc != 0)
        return rc;

    sdev->registered = true;
    /* If binding fails (e.g. ops mismatch -> -ENODEV), intentionally leave sdev->pdev
     * registered in DEV_FAILED state so /proc/devices exposes the diagnostic error. */
    return bus_bind_device(&sdev->pdev.dev);
}

#ifdef OS01_HOST_TEST
void serial_udm_test_reset(void)
{
    s_drivers_registered = false;
}
#endif
