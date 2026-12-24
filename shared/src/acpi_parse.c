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

static bool acpi_checksum_ok(const uint8_t *p, uint32_t len)
{
    uint8_t sum = 0u;
    for (uint32_t i = 0u; i < len; ++i)
        sum = (uint8_t)(sum + p[i]);
    return sum == 0u;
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
                            uint64_t size, bool from_gicc)
{
    if (base == 0u)
        return;
    for (uint32_t i = 0; i < out->gicr_region_count; i++) {
        if (out->gicr_region[i].base == base) {
            if (out->gicr_region[i].size == 0u) {
                out->gicr_region[i].size = size;
                out->gicr_region[i].from_gicc = from_gicc;
            }
            return;
        }
    }
    if (out->gicr_region_count >= AARCH64_ACPI_GIC_MAX_REDIST_REGIONS)
        return;
    out->gicr_region[out->gicr_region_count].base = base;
    out->gicr_region[out->gicr_region_count].size = size;
    out->gicr_region[out->gicr_region_count].from_gicc = from_gicc;
    out->gicr_region_count++;
}

static __attribute__((noinline)) void
commit_gicc_gicr_regions(struct aarch64_acpi_info *out,
                         uint64_t *addrs, uint32_t count)
{
    if (count == 0u || out->gicr_region_count != 0u)
        return;

    /* Insertion sort ascending */
    for (uint32_t i = 1u; i < count; ++i) {
        uint64_t key = addrs[i];
        uint32_t j = i;
        while (j > 0u && addrs[j - 1u] > key) {
            addrs[j] = addrs[j - 1u];
            --j;
        }
        addrs[j] = key;
    }

    /* Deduplicate in-place */
    uint32_t uniq = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        if (addrs[i] == 0u)
            continue;
        if (uniq == 0u || addrs[i] != addrs[uniq - 1u])
            addrs[uniq++] = addrs[i];
    }

    /* Merge contiguous 128 KiB (0x20000) or 256 KiB (0x40000) frames;
     * keep isolated frames as single-frame from_gicc = true entries. */
    uint32_t i = 0u;
    while (i < uniq) {
        if (i + 1u < uniq) {
            uint64_t diff = addrs[i + 1u] - addrs[i];
            if (diff == UINT64_C(0x20000) || diff == UINT64_C(0x40000)) {
                uint32_t j = i + 1u;
                while (j + 1u < uniq && addrs[j + 1u] - addrs[j] == diff)
                    ++j;
                uint64_t span = (addrs[j] - addrs[i]) + diff;
                add_gicr_region(out, addrs[i], span, false);
                i = j + 1u;
                continue;
            }
        }
        add_gicr_region(out, addrs[i], UINT64_C(0x20000), true);
        ++i;
    }

    if (out->gicr_region_count > 0u && out->gicr_base == 0u) {
        out->gicr_base = out->gicr_region[0].base;
        if (out->gicr_region[0].size <= UINT32_MAX)
            out->gicr_len = (uint32_t)out->gicr_region[0].size;
    }
}

static __attribute__((noinline)) int
parse_madt(const uint8_t *t, uint32_t len, struct aarch64_acpi_info *out)
{
    uint32_t off = 44u;
    uint64_t gicc_gicr[32];
    uint32_t gicc_gicr_count = 0u;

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
            if (gicr != 0u && gicc_gicr_count < 32u)
                gicc_gicr[gicc_gicr_count++] = gicr;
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
            add_gicr_region(out, base, rlen_out, false);
        } else if (type == 0x0Fu && rlen >= 20u) {
            uint32_t its_id = acpi_rd32(t + off + 4u);
            uint64_t base = acpi_rd64(t + off + 8u);
            if (base != 0u && out->its_count < AARCH64_ACPI_MAX_ITS) {
                bool dup = false;
                for (uint32_t i = 0u; i < out->its_count; ++i) {
                    if (out->its[i].its_id == its_id ||
                        out->its[i].base_addr == base) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    out->its[out->its_count].its_id = its_id;
                    out->its[out->its_count].base_addr = base;
                    out->its[out->its_count].size = UINT64_C(0x20000);
                    out->its_count++;
                }
            }
        }
        off += rlen;
    }

    if (out->gicr_region_count == 0u && gicc_gicr_count > 0u)
        commit_gicc_gicr_regions(out, gicc_gicr, gicc_gicr_count);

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

struct iort_its_group {
    uint32_t node_off;
    uint32_t its_id;
};

static __attribute__((noinline)) void
parse_iort(const uint8_t *t, uint32_t len, struct aarch64_acpi_info *out)
{
    if (len < 48u || !acpi_checksum_ok(t, len))
        return;

    uint32_t node_count = acpi_rd32(t + 36u);
    uint32_t node_offset = acpi_rd32(t + 40u);
    if (node_count == 0u || node_offset < 48u || node_offset >= len)
        return;

    struct iort_its_group its_groups[16];
    uint32_t its_group_count = 0u;

    /* Pass 1: collect Type 0 (ITS Group) nodes. */
    uint32_t off = node_offset;
    for (uint32_t idx = 0u; idx < node_count; ++idx) {
        if (off > len || len - off < 16u)
            break;
        uint8_t ntype = t[off];
        uint16_t nlen = acpi_rd16(t + off + 1u);
        if (nlen < 16u || (uint32_t)nlen > len - off)
            break;
        if (ntype == 0u && nlen >= 24u) {
            uint32_t its_cnt = acpi_rd32(t + off + 16u);
            if (its_cnt >= 1u && its_cnt <= ((uint32_t)nlen - 20u) / 4u &&
                its_group_count < 16u) {
                its_groups[its_group_count].node_off = off;
                its_groups[its_group_count].its_id = acpi_rd32(t + off + 20u);
                its_group_count++;
            }
        }
        off += (uint32_t)nlen;
    }

    if (its_group_count == 0u)
        return;

    /* Pass 2: collect Type 2 (PCI Root Complex) -> Type 0 (ITS Group) ID maps. */
    off = node_offset;
    for (uint32_t idx = 0u; idx < node_count; ++idx) {
        if (off > len || len - off < 16u)
            break;
        uint8_t ntype = t[off];
        uint16_t nlen = acpi_rd16(t + off + 1u);
        if (nlen < 16u || (uint32_t)nlen > len - off)
            break;
        if (ntype == 2u && nlen >= 32u) {
            uint32_t id_map_count = acpi_rd32(t + off + 8u);
            uint32_t id_map_off = acpi_rd32(t + off + 12u);
            uint32_t segment = acpi_rd32(t + off + 28u);
            if (id_map_count > 0u &&
                id_map_off <= (uint32_t)nlen &&
                id_map_count <= ((uint32_t)nlen - id_map_off) / 20u) {
                for (uint32_t m = 0u; m < id_map_count; ++m) {
                    if (out->iort_map_count >= AARCH64_ACPI_MAX_IORT_MAPS)
                        break;
                    const uint8_t *mp = t + off + id_map_off + m * 20u;
                    uint32_t input_base  = acpi_rd32(mp + 0u);
                    uint32_t id_count    = acpi_rd32(mp + 4u);
                    uint32_t output_base = acpi_rd32(mp + 8u);
                    uint32_t output_ref  = acpi_rd32(mp + 12u);
                    uint32_t flags       = acpi_rd32(mp + 16u);
                    bool found_its = false;
                    uint32_t its_id = 0u;
                    for (uint32_t g = 0u; g < its_group_count; ++g) {
                        if (its_groups[g].node_off == output_ref) {
                            its_id = its_groups[g].its_id;
                            found_its = true;
                            break;
                        }
                    }
                    if (!found_its)
                        continue;
                    struct aarch64_acpi_iort_map *dst =
                        &out->iort_maps[out->iort_map_count++];
                    dst->segment     = segment;
                    dst->input_base  = input_base;
                    dst->id_count    = id_count;
                    dst->output_base = output_base;
                    dst->its_id      = its_id;
                    dst->single_map  = (flags & 1u) != 0u;
                }
            }
        }
        off += (uint32_t)nlen;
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
    bool seen_iort = false;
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
        } else if (!seen_iort && acpi_sig_eq(t, "IORT") && tl >= 48u) {
            parse_iort(t, tl, out);
            seen_iort = true;
        } else if (acpi_sig_eq(t, "FACP") && tl >= 131u &&
                   acpi_checksum_ok(t, tl)) {
            /* ACPI 6.5 FADT ARM_BOOT_ARCH (offset 129, 2 bytes):
             * bit 1 = PSCI_USE_HVC. */
            out->psci_use_hvc = (acpi_rd16(t + 129u) & 0x0002u) != 0u;
        }
    }

    return 0;
}
