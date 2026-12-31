#include <arch/aarch64/acpi.h>
#include <stddef.h>

#if defined(__aarch64__) && !defined(_WIN32) && !defined(OS01_HOST_TEST)
#define ACPI_PTR(addr) ((const uint8_t *)(__UINTPTR_TYPE__)(((uint64_t)(addr) < UINT64_C(0xffff000000000000)) ? ((uint64_t)(addr) + UINT64_C(0xffff000000000000)) : (uint64_t)(addr)))
#else
#define ACPI_PTR(addr) ((const uint8_t *)(__UINTPTR_TYPE__)(addr))
#endif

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

static bool dbg2_uart_subtype_supported(uint16_t subtype)
{
    return subtype == AARCH64_ACPI_SPCR_IFACE_PL011 ||
           subtype == AARCH64_ACPI_SPCR_IFACE_SBSA_32 ||
           subtype == AARCH64_ACPI_SPCR_IFACE_SBSA ||
           subtype == AARCH64_ACPI_SPCR_IFACE_QCOM_GENI;
}

static void parse_dbg2(const uint8_t *t, uint32_t len,
                       struct aarch64_acpi_info *out)
{
    if (len < 44u || !acpi_checksum_ok(t, len))
        return;

    uint32_t dev_off = acpi_rd32(t + 36u);
    uint32_t dev_cnt = acpi_rd32(t + 40u);
    if (dev_cnt == 0u || dev_off < 44u || dev_off >= len)
        return;

    uint32_t off = dev_off;
    for (uint32_t i = 0u; i < dev_cnt; ++i) {
        if (off > len || len - off < 22u)
            break;
        uint16_t dlen = acpi_rd16(t + off + 1u);
        if (dlen < 22u || (uint32_t)dlen > len - off)
            break;

        uint8_t  gas_cnt      = t[off + 3u];
        uint16_t port_type    = acpi_rd16(t + off + 12u);
        uint16_t port_subtype = acpi_rd16(t + off + 14u);
        uint16_t bar_off      = acpi_rd16(t + off + 18u);

        if (port_type == AARCH64_ACPI_DBG2_PORT_SERIAL &&
            dbg2_uart_subtype_supported(port_subtype) &&
            gas_cnt >= 1u &&
            (uint32_t)bar_off <= (uint32_t)dlen &&
            (uint32_t)dlen - (uint32_t)bar_off >= 12u) {
            const uint8_t *gas = t + off + bar_off;
            uint8_t  addr_space = gas[0];
            uint64_t addr       = acpi_rd64(gas + 4u);
            if (addr_space == 0u && addr != 0u) {
                out->dbg2_base  = addr;
                out->dbg2_iface = (uint8_t)port_subtype;
                return;
            }
        }
        off += (uint32_t)dlen;
    }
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

    if (len < 96u)
        return;
    uint32_t pt_count = acpi_rd32(t + 88u);
    uint32_t pt_off   = acpi_rd32(t + 92u);
    if (pt_count == 0u || pt_off < 96u || pt_off >= len)
        return;

    uint32_t off = pt_off;
    for (uint32_t i = 0u; i < pt_count; ++i) {
        if (off > len || len - off < 4u)
            break;
        uint8_t  ptype = t[off];
        uint16_t plen  = acpi_rd16(t + off + 1u);
        if (plen < 4u || (uint32_t)plen > len - off)
            break;
        /* GTDT Platform Timer Type 1: ARM SBSA Generic Watchdog (28 bytes). */
        if (ptype == 1u && plen >= 28u && out->wdt_control_base == 0u) {
            uint64_t refresh = acpi_rd64(t + off + 4u);
            uint64_t control = acpi_rd64(t + off + 12u);
            if (control != 0u && control != UINT64_MAX) {
                out->wdt_refresh_base = (refresh != UINT64_MAX) ? refresh : 0u;
                out->wdt_control_base = control;
            }
        }
        off += (uint32_t)plen;
    }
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

        bool overlap = false;
        for (uint32_t i = 0; i < out->mcfg_count; i++) {
            if (out->mcfg[i].segment == segment &&
                !(bus_end < out->mcfg[i].bus_start ||
                  bus_start > out->mcfg[i].bus_end)) {
                overlap = true;
                break;
            }
        }
        if (overlap)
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

struct iort_smmuv3_node {
    uint32_t node_off;
    uint32_t id_map_count;
    uint32_t id_map_off;
};

static bool iort_lookup_its(const struct iort_its_group *groups, uint32_t count,
                            uint32_t ref_off, uint32_t *its_id_out)
{
    for (uint32_t g = 0u; g < count; ++g) {
        if (groups[g].node_off == ref_off) {
            *its_id_out = groups[g].its_id;
            return true;
        }
    }
    return false;
}

static void iort_emit_map(struct aarch64_acpi_info *out, uint32_t segment,
                          uint32_t input_base, uint32_t id_count,
                          uint32_t output_base, uint32_t its_id,
                          bool single_map)
{
    if (out->iort_map_count >= AARCH64_ACPI_MAX_IORT_MAPS)
        return;
    struct aarch64_acpi_iort_map *dst = &out->iort_maps[out->iort_map_count++];
    dst->segment     = segment;
    dst->input_base  = input_base;
    dst->id_count    = id_count;
    dst->output_base = output_base;
    dst->its_id      = its_id;
    dst->single_map  = single_map;
}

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
    struct iort_smmuv3_node smmus[16];
    uint32_t smmu_count = 0u;

    /* Pass 1: collect Type 0 (ITS Group) and Type 4 (SMMUv3) nodes. */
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
        } else if (ntype == 4u && nlen >= 68u) {
            uint64_t smmu_base = acpi_rd64(t + off + 16u);
            if (smmu_base != 0u && (smmu_base & UINT64_C(0xFFF)) == 0u &&
                out->smmuv3_count < AARCH64_ACPI_MAX_SMMUV3) {
                struct aarch64_acpi_smmuv3_desc *sd =
                    &out->smmuv3[out->smmuv3_count++];
                sd->base_addr  = smmu_base;
                sd->flags      = acpi_rd32(t + off + 24u);
                sd->event_gsiv = acpi_rd32(t + off + 44u);
                sd->pri_gsiv   = acpi_rd32(t + off + 48u);
                sd->gerr_gsiv  = acpi_rd32(t + off + 52u);
                sd->sync_gsiv  = acpi_rd32(t + off + 56u);
            }
            if (smmu_count < 16u) {
                uint32_t map_cnt = acpi_rd32(t + off + 8u);
                uint32_t map_off = acpi_rd32(t + off + 12u);
                if (map_cnt > 0u &&
                    map_off <= (uint32_t)nlen &&
                    map_cnt <= ((uint32_t)nlen - map_off) / 20u) {
                    smmus[smmu_count].node_off     = off;
                    smmus[smmu_count].id_map_count = map_cnt;
                    smmus[smmu_count].id_map_off   = map_off;
                    smmu_count++;
                }
            }
        }
        off += (uint32_t)nlen;
    }

    if (its_group_count == 0u)
        return;

    /* Pass 2: collect Type 2 (PCI Root Complex) -> Type 0 (ITS Group) 1-hop
     * and Type 2 (RC) -> Type 4 (SMMUv3) -> Type 0 (ITS Group) 2-hop ID maps. */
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
                    bool     single1     = (flags & 1u) != 0u;
                    uint32_t its_id      = 0u;

                    if (iort_lookup_its(its_groups, its_group_count,
                                        output_ref, &its_id)) {
                        iort_emit_map(out, segment, input_base, id_count,
                                      output_base, its_id, single1);
                        continue;
                    }

                    /* Two-hop: RC -> SMMUv3 -> ITS Group. */
                    for (uint32_t s = 0u; s < smmu_count; ++s) {
                        if (smmus[s].node_off != output_ref)
                            continue;
                        for (uint32_t m2 = 0u; m2 < smmus[s].id_map_count; ++m2) {
                            if (out->iort_map_count >= AARCH64_ACPI_MAX_IORT_MAPS)
                                break;
                            const uint8_t *mp2 =
                                t + smmus[s].node_off + smmus[s].id_map_off + m2 * 20u;
                            uint32_t in2    = acpi_rd32(mp2 + 0u);
                            uint32_t cnt2   = acpi_rd32(mp2 + 4u);
                            uint32_t out2   = acpi_rd32(mp2 + 8u);
                            uint32_t ref2   = acpi_rd32(mp2 + 12u);
                            uint32_t flags2 = acpi_rd32(mp2 + 16u);

                            /* Skip SMMUv3 single-map entries (own Event/PRI/GERR MSIs). */
                            if ((flags2 & 1u) != 0u)
                                continue;
                            if (!iort_lookup_its(its_groups, its_group_count,
                                                 ref2, &its_id))
                                continue;

                            uint64_t m2_lo = (uint64_t)in2;
                            uint64_t m2_hi = m2_lo + (uint64_t)cnt2;

                            if (single1) {
                                uint64_t sid = (uint64_t)output_base;
                                if (sid >= m2_lo && sid <= m2_hi) {
                                    uint64_t dev_id = (uint64_t)out2 + (sid - m2_lo);
                                    if (dev_id <= UINT32_MAX) {
                                        iort_emit_map(out, segment, input_base, 0u,
                                                      (uint32_t)dev_id, its_id, true);
                                    }
                                }
                            } else {
                                uint64_t mid_lo = (uint64_t)output_base;
                                uint64_t mid_hi = mid_lo + (uint64_t)id_count;
                                uint64_t ov_lo  = (mid_lo > m2_lo) ? mid_lo : m2_lo;
                                uint64_t ov_hi  = (mid_hi < m2_hi) ? mid_hi : m2_hi;
                                if (ov_lo <= ov_hi) {
                                    uint64_t c_in  = (uint64_t)input_base + (ov_lo - mid_lo);
                                    uint64_t c_out = (uint64_t)out2 + (ov_lo - m2_lo);
                                    uint64_t c_cnt = ov_hi - ov_lo;
                                    if (c_in <= UINT32_MAX && c_out <= UINT32_MAX &&
                                        c_cnt <= UINT32_MAX) {
                                        iort_emit_map(out, segment,
                                                      (uint32_t)c_in,
                                                      (uint32_t)c_cnt,
                                                      (uint32_t)c_out,
                                                      its_id, false);
                                    }
                                }
                            }
                        }
                        break;
                    }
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
        else if (acpi_sig_eq(t, "DBG2"))
            parse_dbg2(t, tl, out);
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

    /* Fall back to DBG2 serial console when SPCR is absent or disabled. */
    if (out->spcr_base == 0u && out->dbg2_base != 0u) {
        out->spcr_base  = out->dbg2_base;
        out->spcr_iface = out->dbg2_iface;
    }

    return 0;
}
