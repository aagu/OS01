#include <arch/aarch64/acpi.h>
#include <stddef.h>

#define ACPI_PTR(addr) ((const uint8_t *)(__UINTPTR_TYPE__)(addr))

static uint16_t acpi_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t acpi_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t acpi_rd64(const uint8_t *p)
{
    return (uint64_t)acpi_rd32(p) | ((uint64_t)acpi_rd32(p + 4) << 32);
}

static bool acpi_sig_eq(const uint8_t *p, const char *sig)
{
    return p[0] == (uint8_t)sig[0] && p[1] == (uint8_t)sig[1] &&
           p[2] == (uint8_t)sig[2] && p[3] == (uint8_t)sig[3];
}

static bool acpi_range_ok(uint64_t addr, uint64_t len, uint64_t max_phys)
{
    if (addr == 0u || len == 0u)
        return false;
    if (max_phys != 0u) {
        if (addr >= max_phys || len > max_phys - addr)
            return false;
    } else if (addr > UINT64_MAX - len) {
        return false;
    }
    return true;
}

static void parse_spcr(const uint8_t *t, uint32_t len,
                       struct aarch64_acpi_info *out)
{
    if (len < 64u)
        return;
    out->spcr_iface = t[36];
    out->spcr_base = acpi_rd64(t + 44);
    out->spcr_gsiv = acpi_rd32(t + 56);
}

static void add_gicr_region(struct aarch64_acpi_info *out, uint64_t base,
                            uint64_t size)
{
    if (base == 0u)
        return;
    for (uint32_t i = 0; i < out->gicr_region_count; i++) {
        if (out->gicr_region[i].base == base) {
            if (out->gicr_region[i].size == 0u)
                out->gicr_region[i].size = size;
            return;
        }
    }
    if (out->gicr_region_count >= AARCH64_ACPI_GIC_MAX_REDIST_REGIONS)
        return;
    out->gicr_region[out->gicr_region_count].base = base;
    out->gicr_region[out->gicr_region_count].size = size;
    out->gicr_region_count++;
}

static int parse_madt(const uint8_t *t, uint32_t len,
                      struct aarch64_acpi_info *out)
{
    uint32_t off = 44u;

    if (len < 44u)
        return -1;
    while (off + 2u <= len) {
        uint8_t type = t[off];
        uint8_t rlen = t[off + 1u];
        if (rlen < 2u || off + rlen > len)
            break;
        if (type == 0x0Bu && rlen >= 76u) {
            uint32_t flags = acpi_rd32(t + off + 12u);
            uint64_t gicc = acpi_rd64(t + off + 36u);
            uint64_t gicr = acpi_rd64(t + off + 60u);
            uint64_t mpidr = acpi_rd64(t + off + 68u) & UINT64_C(0x000000ff00ffffff);
            if (flags & 1u) {
                if (out->cpu_mpidr != NULL) {
                    if (out->cpu_count >= out->cpu_mpidr_capacity)
                        return -1;
                    for (uint32_t i = 0; i < out->cpu_count; i++) {
                        if (out->cpu_mpidr[i] == mpidr)
                            return -1;
                    }
                    out->cpu_mpidr[out->cpu_count] = mpidr;
                }
                out->cpu_count++;
            }
            if (out->gicc_base == 0u && gicc != 0u)
                out->gicc_base = gicc;
            if (gicr != 0u) {
                if (out->gicr_base == 0u) {
                    out->gicr_base = gicr;
                    /* Unknown span: the platform layer derives it from
                     * the admitted CPU count and the GICR stride. */
                    add_gicr_region(out, gicr, 0u);
                }
            }
        } else if (type == 0x0Cu && rlen >= 24u) {
            out->gicd_base = acpi_rd64(t + off + 8u);
            out->gic_version = t[off + 20u];
        } else if (type == 0x0Eu && rlen >= 16u) {
            uint64_t base = acpi_rd64(t + off + 4u);
            uint32_t rlen_out = acpi_rd32(t + off + 12u);
            if (out->gicr_base == 0u)
                out->gicr_base = base;
            if (out->gicr_len == 0u)
                out->gicr_len = rlen_out;
            add_gicr_region(out, base, rlen_out);
        }
        off += rlen;
    }
    return 0;
}

static void parse_gtdt(const uint8_t *t, uint32_t len,
                       struct aarch64_acpi_info *out)
{
    if (len < 80u)
        return;
    out->cntp_ppi = acpi_rd32(t + 56u);
    out->cntv_ppi = acpi_rd32(t + 64u);
}

static void parse_mcfg(const uint8_t *t, uint32_t len,
                       struct aarch64_acpi_info *out)
{
    if (len < 44u)
        return;

    for (uint32_t off = 44u; off + 16u <= len; off += 16u) {
        if (out->mcfg_count >= AARCH64_ACPI_MAX_MCFG_ALLOCS)
            break;

        uint64_t base_addr = acpi_rd64(t + off + 0u);
        uint16_t segment   = acpi_rd16(t + off + 8u);
        uint8_t  bus_start = t[off + 10u];
        uint8_t  bus_end   = t[off + 11u];

        if (base_addr == 0u || (base_addr & UINT64_C(0xFFF)) != 0u)
            continue;
        if (bus_start > bus_end)
            continue;

        uint64_t bus_start_off = (uint64_t)bus_start << 20;
        if (base_addr > UINT64_MAX - bus_start_off)
            continue;

        uint64_t eff_base = base_addr + bus_start_off;
        uint64_t active_size = ((uint64_t)(bus_end - bus_start) + UINT64_C(1)) << 20;
        if (eff_base > UINT64_MAX - active_size)
            continue;

        bool dup = false;
        for (uint32_t i = 0; i < out->mcfg_count; i++) {
            if (out->mcfg[i].segment == segment) {
                dup = true;
                break;
            }
        }
        if (dup)
            continue;

        out->mcfg[out->mcfg_count].base_addr = base_addr;
        out->mcfg[out->mcfg_count].segment   = segment;
        out->mcfg[out->mcfg_count].bus_start = bus_start;
        out->mcfg[out->mcfg_count].bus_end   = bus_end;
        out->mcfg_count++;
    }
}

int aarch64_acpi_parse(uint64_t rsdp_phys, uint64_t max_phys,
                       struct aarch64_acpi_info *out,
                       uint64_t *cpu_mpidr, uint32_t cpu_mpidr_capacity)
{
    const uint8_t *rsdp;
    const uint8_t *xsdt;
    uint64_t xsdt_phys;
    uint32_t xsdt_len;

    if (!out)
        return -1;
    /* Zero the whole result; the MPIDR table is supplied explicitly so a
     * caller can never hand us an uninitialized pointer through *out. */
    for (size_t i = 0; i < sizeof(*out); i++)
        ((uint8_t *)out)[i] = 0;
    out->cpu_mpidr = cpu_mpidr;
    out->cpu_mpidr_capacity = cpu_mpidr ? cpu_mpidr_capacity : 0u;

    if (!acpi_range_ok(rsdp_phys, 36u, max_phys))
        return -1;
    rsdp = ACPI_PTR(rsdp_phys);
    if (!acpi_sig_eq(rsdp, "RSD ") || !acpi_sig_eq(rsdp + 4, "PTR ") ||
        rsdp[15] < 2u)
        return -1;

    xsdt_phys = acpi_rd64(rsdp + 24);
    if (!acpi_range_ok(xsdt_phys, 36u, max_phys))
        return -1;
    xsdt = ACPI_PTR(xsdt_phys);
    if (!acpi_sig_eq(xsdt, "XSDT"))
        return -1;
    xsdt_len = acpi_rd32(xsdt + 4);
    if (xsdt_len < 36u || !acpi_range_ok(xsdt_phys, xsdt_len, max_phys))
        return -1;

    bool seen_mcfg = false;
    for (uint32_t off = 36u; off + 8u <= xsdt_len; off += 8u) {
        uint64_t tp = acpi_rd64(xsdt + off);
        if (!acpi_range_ok(tp, 36u, max_phys))
            continue;
        const uint8_t *t = ACPI_PTR(tp);
        uint32_t tl = acpi_rd32(t + 4);
        if (tl < 36u || !acpi_range_ok(tp, tl, max_phys))
            continue;
        if (acpi_sig_eq(t, "SPCR"))
            parse_spcr(t, tl, out);
        else if (acpi_sig_eq(t, "APIC")) {
            if (parse_madt(t, tl, out) != 0)
                return -1;
        } else if (acpi_sig_eq(t, "GTDT"))
            parse_gtdt(t, tl, out);
        else if (!seen_mcfg && acpi_sig_eq(t, "MCFG") && tl >= 44u) {
            parse_mcfg(t, tl, out);
            seen_mcfg = true;
        }
    }

    return 0;
}
