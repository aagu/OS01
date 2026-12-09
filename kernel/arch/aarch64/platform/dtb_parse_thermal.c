/* kernel/arch/aarch64/platform/dtb_parse_thermal.c — Bounded two-pass FDT v17
 * parser for BCM2712 AVS Monitor (brcm,bcm2711-thermal) and thermal-zones. */

#include <arch/aarch64/thermal_dtb.h>
#include <arch/aarch64/fdt_address.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define FDT_MAGIC       UINT32_C(0xd00dfeed)
#define FDT_BEGIN_NODE  1U
#define FDT_END_NODE    2U
#define FDT_PROP        3U
#define FDT_NOP         4U
#define FDT_END         9U
#define MAX_DEPTH       12U

#ifndef AARCH64_PT_PA_LIMIT
#define AARCH64_PT_PA_LIMIT UINT64_C(0x10000000000)
#endif

struct fdt_view {
    const uint8_t *b;
    uint32_t off_struct;
    uint32_t sz_struct;
    uint32_t off_strings;
    uint32_t sz_strings;
};

struct p1_frame {
    uint32_t ranges_off;
    uint32_t ranges_len;
    uint32_t reg_off;
    uint32_t reg_len;
    uint32_t phandle;
    uint8_t  addr_cells;
    uint8_t  size_cells;
    uint8_t  flags;
    uint8_t  flags2;
};

#define P1F_HAS_RANGES     (1U << 0)
#define P1F_HAS_REG        (1U << 1)
#define P1F_STATUS_SEEN    (1U << 2)
#define P1F_STATUS_OK      (1U << 3)
#define P1F_IS_AVS         (1U << 4)
#define P1F_IS_THERMAL     (1U << 5)
#define P1F_ANCESTOR_OK    (1U << 6)
#define P1F_HAS_PHANDLE    (1U << 7)

#define P1F2_CELLS_ZERO_OK  (1U << 0)
#define P1F2_CELLS_BAD      (1U << 1)

struct p1_result {
    bool     found;
    uint64_t mmio_pa;
    uint64_t mmio_size;
    uint32_t sensor_phandle;
};

struct p2_frame {
    uint32_t sensor_phandle;
    int32_t  slope;
    int32_t  offset;
    uint8_t  flags;
    uint8_t  pad[3];
};

#define P2F_IS_TZ_ROOT     (1U << 0)
#define P2F_STATUS_SEEN    (1U << 1)
#define P2F_STATUS_OK      (1U << 2)
#define P2F_ANCESTOR_OK    (1U << 3)
#define P2F_SENSOR_OK      (1U << 4)
#define P2F_SENSOR_BAD     (1U << 5)
#define P2F_COEFF_OK       (1U << 6)
#define P2F_COEFF_BAD      (1U << 7)

struct p2_result {
    bool    found;
    int32_t slope;
    int32_t offset;
};

static bool str_eq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) {
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool status_is_okay(const uint8_t *pval, uint32_t plen)
{
    if (!pval || plen == 0U)
        return false;
    uint32_t n = 0U;
    while (n < plen && pval[n] != 0U)
        n++;
    if (n >= plen)
        return false;
    if (n == 4U && pval[0] == 'o' && pval[1] == 'k' &&
        pval[2] == 'a' && pval[3] == 'y')
        return true;
    if (n == 2U && pval[0] == 'o' && pval[1] == 'k')
        return true;
    return false;
}

static bool compat_has(const uint8_t *prop, uint32_t len, const char *needle)
{
    uint32_t i = 0U;
    while (i < len) {
        const char *s = (const char *)(prop + i);
        uint32_t slen = 0U;
        while (i + slen < len && s[slen] != '\0')
            slen++;
        if (i + slen >= len)
            break;
        if (str_eq(s, needle))
            return true;
        i += slen + 1U;
    }
    return false;
}

static bool fdt_init_view(const void *blob, uint32_t size, struct fdt_view *v)
{
    if (!blob || size < 40U)
        return false;
    const uint8_t *b = (const uint8_t *)blob;
    if (aarch64_fdt_be32(b + 0U) != FDT_MAGIC)
        return false;
    uint32_t totalsize = aarch64_fdt_be32(b + 4U);
    uint32_t off_struct = aarch64_fdt_be32(b + 8U);
    uint32_t off_strings = aarch64_fdt_be32(b + 12U);
    uint32_t sz_strings = aarch64_fdt_be32(b + 32U);
    uint32_t sz_struct = aarch64_fdt_be32(b + 36U);
    if (totalsize < 40U || totalsize > size)
        return false;
    if ((off_struct & 3U) != 0U ||
        off_struct > totalsize || sz_struct > totalsize - off_struct ||
        off_strings > totalsize || sz_strings > totalsize - off_strings)
        return false;
    v->b = b;
    v->off_struct = off_struct;
    v->sz_struct = sz_struct;
    v->off_strings = off_strings;
    v->sz_strings = sz_strings;
    return true;
}

static bool fdt_read_node_name(const uint8_t *b, uint32_t *pos, uint32_t end,
                               const char **name_out)
{
    uint32_t p = *pos;
    uint32_t nlen = 0U;
    while (p + nlen < end && b[p + nlen] != 0U)
        nlen++;
    if (p + nlen >= end)
        return false;
    uint32_t raw = nlen + 1U;
    uint32_t aligned = (raw + 3U) & ~3U;
    if (aligned < raw || aligned > end - p)
        return false;
    if (name_out)
        *name_out = (const char *)(b + p);
    *pos = p + aligned;
    return true;
}

static bool fdt_read_prop(const struct fdt_view *v, uint32_t *pos, uint32_t end,
                          const char **pname_out, const uint8_t **pval_out,
                          uint32_t *plen_out)
{
    uint32_t p = *pos;
    if (end - p < 8U)
        return false;
    uint32_t plen = aarch64_fdt_be32(v->b + p);
    uint32_t soff = aarch64_fdt_be32(v->b + p + 4U);
    p += 8U;
    if (soff >= v->sz_strings)
        return false;
    /* Verify property name is NUL-terminated within strings block. */
    uint32_t str_rem = v->sz_strings - soff;
    const char *pname = (const char *)(v->b + v->off_strings + soff);
    uint32_t slen = 0U;
    while (slen < str_rem && pname[slen] != '\0')
        slen++;
    if (slen >= str_rem)
        return false;
    if (plen > end - p)
        return false;
    uint32_t aligned = (plen + 3U) & ~3U;
    if (aligned < plen || aligned > end - p)
        return false;
    if (pname_out)
        *pname_out = pname;
    if (pval_out)
        *pval_out = v->b + p;
    if (plen_out)
        *plen_out = plen;
    *pos = p + aligned;
    return true;
}

static bool node_enabled_p1(const struct p1_frame *f)
{
    return ((f->flags & P1F_STATUS_SEEN) == 0U) ||
           ((f->flags & P1F_STATUS_OK) != 0U);
}

static bool node_enabled_p2(const struct p2_frame *f)
{
    return ((f->flags & P2F_STATUS_SEEN) == 0U) ||
           ((f->flags & P2F_STATUS_OK) != 0U);
}

static __attribute__((noinline)) int
pass1_find_avs_sensor(const struct fdt_view *v, struct p1_result *res)
{
    struct p1_frame stack[MAX_DEPTH];
    memset(stack, 0, sizeof(stack));
    memset(res, 0, sizeof(*res));

    int depth = -1;
    uint32_t skip_depth = 0U;
    uint32_t pos = v->off_struct;
    uint32_t end = v->off_struct + v->sz_struct;

    while (end - pos >= 4U) {
        uint32_t tok = aarch64_fdt_be32(v->b + pos);
        pos += 4U;

        if (tok == FDT_NOP)
            continue;
        if (tok == FDT_END) {
            if (depth != -1 || skip_depth != 0U)
                return -EINVAL;
            return res->found ? 0 : -ENODEV;
        }
        if (tok == FDT_BEGIN_NODE) {
            if (!fdt_read_node_name(v->b, &pos, end, NULL))
                return -EINVAL;
            if (skip_depth > 0U) {
                skip_depth++;
                continue;
            }
            if (depth + 1 >= (int)MAX_DEPTH) {
                skip_depth = 1U;
                continue;
            }
            depth++;
            memset(&stack[depth], 0, sizeof(stack[depth]));
            stack[depth].addr_cells = 2U;
            stack[depth].size_cells = 1U;
            if (depth == 0 ||
                ((stack[depth - 1].flags & P1F_ANCESTOR_OK) != 0U &&
                 node_enabled_p1(&stack[depth - 1]))) {
                stack[depth].flags |= P1F_ANCESTOR_OK;
            }
            continue;
        }
        if (tok == FDT_END_NODE) {
            if (skip_depth > 0U) {
                skip_depth--;
                continue;
            }
            if (depth < 0)
                return -EINVAL;

            struct p1_frame *cur = &stack[depth];
            if (!res->found &&
                (cur->flags & P1F_IS_THERMAL) != 0U &&
                depth >= 2 &&
                (stack[depth - 1].flags & P1F_IS_AVS) != 0U &&
                (cur->flags & P1F_ANCESTOR_OK) != 0U &&
                node_enabled_p1(cur) &&
                (cur->flags2 & P1F2_CELLS_ZERO_OK) != 0U &&
                (cur->flags2 & P1F2_CELLS_BAD) == 0U &&
                cur->phandle != 0U) {
                int avs_d = depth - 1;
                const struct p1_frame *avs = &stack[avs_d];
                uint32_t pac = stack[avs_d - 1].addr_cells;
                uint32_t psc = stack[avs_d - 1].size_cells;
                if ((avs->flags & P1F_HAS_REG) != 0U &&
                    (pac == 1U || pac == 2U) &&
                    (psc == 1U || psc == 2U) &&
                    avs->reg_len >= (pac + psc) * 4U) {
                    uint64_t pa = aarch64_fdt_decode_cells(
                        v->b + avs->reg_off, pac);
                    uint64_t sz = aarch64_fdt_decode_cells(
                        v->b + avs->reg_off + pac * 4U, psc);
                    bool ok = (sz >= BCM2712_AVS_MIN_MMIO_SIZE);
                    for (int d = avs_d - 1; ok && d >= 1; d--) {
                        struct aarch64_fdt_bus bus = {
                            .ranges = (stack[d].flags & P1F_HAS_RANGES)
                                ? (v->b + stack[d].ranges_off) : NULL,
                            .ranges_len = stack[d].ranges_len,
                            .child_cells = stack[d].addr_cells,
                            .parent_cells = stack[d - 1].addr_cells,
                            .size_cells = stack[d].size_cells,
                            .has_ranges = (stack[d].flags & P1F_HAS_RANGES) != 0U,
                        };
                        ok = aarch64_fdt_translate_reg_step(&bus, sz, &pa);
                    }
                    if (ok &&
                        (pa & 3ULL) == 0ULL &&
                        pa <= UINT64_MAX - sz &&
                        pa + sz <= AARCH64_PT_PA_LIMIT) {
                        res->found = true;
                        res->mmio_pa = pa;
                        res->mmio_size = sz;
                        res->sensor_phandle = cur->phandle;
                    }
                }
            }
            depth--;
            continue;
        }
        if (tok == FDT_PROP) {
            const char *pname = NULL;
            const uint8_t *pval = NULL;
            uint32_t plen = 0U;
            if (!fdt_read_prop(v, &pos, end, &pname, &pval, &plen))
                return -EINVAL;
            if (skip_depth > 0U)
                continue;
            if (depth < 0)
                return -EINVAL;

            struct p1_frame *cur = &stack[depth];
            if (str_eq(pname, "#address-cells") && plen == 4U) {
                cur->addr_cells = (uint8_t)aarch64_fdt_be32(pval);
            } else if (str_eq(pname, "#size-cells") && plen == 4U) {
                cur->size_cells = (uint8_t)aarch64_fdt_be32(pval);
            } else if (str_eq(pname, "ranges")) {
                cur->flags |= P1F_HAS_RANGES;
                cur->ranges_off = (uint32_t)(pval - v->b);
                cur->ranges_len = plen;
            } else if (str_eq(pname, "reg")) {
                cur->flags |= P1F_HAS_REG;
                cur->reg_off = (uint32_t)(pval - v->b);
                cur->reg_len = plen;
            } else if (str_eq(pname, "status")) {
                cur->flags |= P1F_STATUS_SEEN;
                if (status_is_okay(pval, plen))
                    cur->flags |= P1F_STATUS_OK;
                else
                    cur->flags &= (uint8_t)~P1F_STATUS_OK;
            } else if (str_eq(pname, "compatible")) {
                if (compat_has(pval, plen, "brcm,bcm2711-avs-monitor"))
                    cur->flags |= P1F_IS_AVS;
                if (compat_has(pval, plen, "brcm,bcm2711-thermal"))
                    cur->flags |= P1F_IS_THERMAL;
            } else if (str_eq(pname, "#thermal-sensor-cells")) {
                if (plen == 4U && aarch64_fdt_be32(pval) == 0U)
                    cur->flags2 |= P1F2_CELLS_ZERO_OK;
                else
                    cur->flags2 |= P1F2_CELLS_BAD;
            } else if (str_eq(pname, "phandle") && plen == 4U) {
                cur->phandle = aarch64_fdt_be32(pval);
                cur->flags |= P1F_HAS_PHANDLE;
            } else if (str_eq(pname, "linux,phandle") && plen == 4U) {
                if ((cur->flags & P1F_HAS_PHANDLE) == 0U)
                    cur->phandle = aarch64_fdt_be32(pval);
            }
            continue;
        }
        return -EINVAL;
    }

    return -EINVAL;
}

static __attribute__((noinline)) int
pass2_find_thermal_zone(const struct fdt_view *v, uint32_t target_phandle,
                        struct p2_result *res)
{
    struct p2_frame stack[MAX_DEPTH];
    memset(stack, 0, sizeof(stack));
    memset(res, 0, sizeof(*res));

    int depth = -1;
    uint32_t skip_depth = 0U;
    uint32_t pos = v->off_struct;
    uint32_t end = v->off_struct + v->sz_struct;

    while (end - pos >= 4U) {
        uint32_t tok = aarch64_fdt_be32(v->b + pos);
        pos += 4U;

        if (tok == FDT_NOP)
            continue;
        if (tok == FDT_END) {
            if (depth != -1 || skip_depth != 0U)
                return -EINVAL;
            return res->found ? 0 : -ENODEV;
        }
        if (tok == FDT_BEGIN_NODE) {
            const char *name = NULL;
            if (!fdt_read_node_name(v->b, &pos, end, &name))
                return -EINVAL;
            if (skip_depth > 0U) {
                skip_depth++;
                continue;
            }
            if (depth + 1 >= (int)MAX_DEPTH) {
                skip_depth = 1U;
                continue;
            }
            depth++;
            memset(&stack[depth], 0, sizeof(stack[depth]));
            if (depth == 0 ||
                ((stack[depth - 1].flags & P2F_ANCESTOR_OK) != 0U &&
                 node_enabled_p2(&stack[depth - 1]))) {
                stack[depth].flags |= P2F_ANCESTOR_OK;
            }
            if (depth == 1 && str_eq(name, "thermal-zones"))
                stack[depth].flags |= P2F_IS_TZ_ROOT;
            continue;
        }
        if (tok == FDT_END_NODE) {
            if (skip_depth > 0U) {
                skip_depth--;
                continue;
            }
            if (depth < 0)
                return -EINVAL;

            struct p2_frame *cur = &stack[depth];
            if (!res->found &&
                depth == 2 &&
                (stack[1].flags & P2F_IS_TZ_ROOT) != 0U &&
                (cur->flags & P2F_ANCESTOR_OK) != 0U &&
                node_enabled_p2(cur) &&
                (cur->flags & P2F_SENSOR_OK) != 0U &&
                (cur->flags & P2F_SENSOR_BAD) == 0U &&
                cur->sensor_phandle == target_phandle &&
                (cur->flags & P2F_COEFF_OK) != 0U &&
                (cur->flags & P2F_COEFF_BAD) == 0U &&
                cur->slope != 0) {
                res->found = true;
                res->slope = cur->slope;
                res->offset = cur->offset;
            }
            depth--;
            continue;
        }
        if (tok == FDT_PROP) {
            const char *pname = NULL;
            const uint8_t *pval = NULL;
            uint32_t plen = 0U;
            if (!fdt_read_prop(v, &pos, end, &pname, &pval, &plen))
                return -EINVAL;
            if (skip_depth > 0U)
                continue;
            if (depth < 0)
                return -EINVAL;

            struct p2_frame *cur = &stack[depth];
            if (str_eq(pname, "status")) {
                cur->flags |= P2F_STATUS_SEEN;
                if (status_is_okay(pval, plen))
                    cur->flags |= P2F_STATUS_OK;
                else
                    cur->flags &= (uint8_t)~P2F_STATUS_OK;
            } else if (depth == 2 && (stack[1].flags & P2F_IS_TZ_ROOT) != 0U) {
                if (str_eq(pname, "thermal-sensors")) {
                    if (plen == 4U) {
                        cur->sensor_phandle = aarch64_fdt_be32(pval);
                        cur->flags |= P2F_SENSOR_OK;
                    } else {
                        cur->flags |= P2F_SENSOR_BAD;
                    }
                } else if (str_eq(pname, "coefficients")) {
                    if (plen == 8U) {
                        cur->slope = (int32_t)aarch64_fdt_be32(pval);
                        cur->offset = (int32_t)aarch64_fdt_be32(pval + 4U);
                        cur->flags |= P2F_COEFF_OK;
                    } else {
                        cur->flags |= P2F_COEFF_BAD;
                    }
                }
            }
            continue;
        }
        return -EINVAL;
    }

    return -EINVAL;
}

int aarch64_dtb_parse_bcm2712_thermal(const void *blob, uint32_t size,
                                      struct aarch64_bcm2712_thermal_desc *out)
{
    if (!out)
        return -EINVAL;
    memset(out, 0, sizeof(*out));

    struct fdt_view v;
    if (!fdt_init_view(blob, size, &v))
        return -EINVAL;

    struct p1_result p1;
    int rc = pass1_find_avs_sensor(&v, &p1);
    if (rc != 0)
        return rc;

    struct p2_result p2;
    rc = pass2_find_thermal_zone(&v, p1.sensor_phandle, &p2);
    if (rc != 0)
        return rc;

    out->valid = true;
    out->mmio_pa = p1.mmio_pa;
    out->mmio_size = p1.mmio_size;
    out->status_offset = BCM2712_AVS_RO_TEMP_STATUS;
    out->slope = p2.slope;
    out->offset = p2.offset;
    return 0;
}
