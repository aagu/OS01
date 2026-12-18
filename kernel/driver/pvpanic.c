/* kernel/driver/pvpanic.c — QEMU pvpanic-pci / MMIO notification driver
 *
 * Uses "[pvpanic] " log prefix (never "pvpanic: ") to avoid false-positive
 * "panic:" substring matches in legacy console log scanners.
 */
#include <driver/pvpanic.h>
#include <stddef.h>
#include <stdint.h>

#ifndef OS01_HOST_TEST
#include <core/printk.h>
#include <bus/pci/pci.h>
#include <arch/mmio.h>
#else
#define serial_printk(...) ((void)0)
#endif

static volatile uint8_t *g_pvpanic_mmio = NULL;
static uint8_t g_pvpanic_events = 0u;
static int g_pvpanic_ready = 0;

int pvpanic_present(void)
{
    return g_pvpanic_ready;
}

void pvpanic_notify(uint8_t events)
{
    if (!g_pvpanic_ready || !g_pvpanic_mmio)
        return;
    uint8_t masked = (uint8_t)(events & g_pvpanic_events);
    if (masked == 0u)
        masked = PVPANIC_PANICKED;
    *g_pvpanic_mmio = masked;
}

#ifndef OS01_HOST_TEST
void pvpanic_init(void)
{
    /* PCI scan hook can attach BAR0 MMIO here when pvpanic-pci is present. */
    if (g_pvpanic_ready)
        return;
    serial_printk("[pvpanic] probe skipped (no BAR attached)\n");
}
#else
void pvpanic_init(void) {}

void pvpanic_set_mmio_for_test(volatile uint8_t *reg)
{
    g_pvpanic_mmio = reg;
    g_pvpanic_events = reg ? *reg : 0u;
    g_pvpanic_ready = (reg != NULL && g_pvpanic_events != 0u) ? 1 : 0;
}

void pvpanic_reset_for_test(void)
{
    g_pvpanic_mmio = NULL;
    g_pvpanic_events = 0u;
    g_pvpanic_ready = 0;
}
#endif
