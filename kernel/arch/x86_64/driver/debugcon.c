/* kernel/arch/x86_64/driver/debugcon.c — QEMU isa-debugcon (port 0xE9) backend
 *
 * Probes hypervisor presence via CPUID.1:ECX[31] and verifies port 0xE9 reads
 * back 0xE9 (QEMU isa-debugcon contract). Registers as the testchan backend.
 */
#include <driver/testchan.h>
#include <arch/x86_64/port_io.h>
#include <stddef.h>
#include <stdint.h>

#define DEBUGCON_PORT 0xE9u
#define DEBUGCON_ID   0xE9u

static int debugcon_present(void)
{
    uint32_t eax = 1u, ebx = 0u, ecx = 0u, edx = 0u;
    __asm__ __volatile__("cpuid"
                         : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if ((ecx & (1u << 31)) == 0u)
        return 0;
    return (inb(DEBUGCON_PORT) == DEBUGCON_ID);
}

static int debugcon_write_bytes(const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    for (size_t i = 0u; i < len; i++) {
        outb(DEBUGCON_PORT, p[i]);
    }
    return 0;
}

/* Optional QEMU COM2 (0x2F8) host->guest control channel for interactive testd */
#define COM2_BASE 0x2F8u
static int g_com2_present = 0;

static void com2_probe_init(void)
{
    outb(COM2_BASE + 7u, 0x5Au);
    if (inb(COM2_BASE + 7u) != 0x5Au)
        return;
    outb(COM2_BASE + 1u, 0x00u);
    outb(COM2_BASE + 3u, 0x80u);
    outb(COM2_BASE + 0u, 0x01u);
    outb(COM2_BASE + 1u, 0x00u);
    outb(COM2_BASE + 3u, 0x03u);
    outb(COM2_BASE + 2u, 0xC7u);
    outb(COM2_BASE + 4u, 0x0Bu);
    g_com2_present = 1;
}

static int debugcon_read_bytes(void *buf, size_t max_len)
{
    if (!g_com2_present || !buf || max_len == 0u)
        return 0;
    uint8_t *p = (uint8_t *)buf;
    size_t n = 0u;
    while (n < max_len && (inb(COM2_BASE + 5u) & 0x01u) != 0u) {
        p[n++] = inb(COM2_BASE);
    }
    return (int)n;
}

static const struct testchan_backend g_debugcon_backend = {
    .name        = "debugcon",
    .write_bytes = debugcon_write_bytes,
    .write_panic = debugcon_write_bytes,
    .read_bytes  = debugcon_read_bytes,
};

void debugcon_init(void)
{
    if (!debugcon_present())
        return;
    com2_probe_init();
    (void)testchan_register_backend(&g_debugcon_backend);
}

/* QEMU x86_64 ISA pvpanic device on I/O port 0x505 */
#define PVPANIC_ISA_PORT 0x505u

uint8_t arch_pvpanic_isa_probe(void)
{
    return arch_inb(PVPANIC_ISA_PORT);
}

void arch_pvpanic_isa_notify(uint8_t events)
{
    arch_outb(PVPANIC_ISA_PORT, events);
}
