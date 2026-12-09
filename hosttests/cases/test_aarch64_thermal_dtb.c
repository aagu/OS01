/* @os01-test
 * id: test_aarch64_thermal_dtb
 * layer: host
 * subsystem: monitor
 * timing: strict
 * tier: pr
 * scenarios: [monitor.thermal.aarch64_dtb]
 */

#include "test_framework.h"
#include <arch/aarch64/thermal_dtb.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define FDT_MAGIC       UINT32_C(0xd00dfeed)
#define FDT_BEGIN_NODE  1U
#define FDT_END_NODE    2U
#define FDT_PROP        3U
#define FDT_NOP         4U
#define FDT_END         9U

struct fdt_builder {
    uint8_t  dt_struct[4096];
    uint32_t s_len;
    uint8_t  dt_strings[1024];
    uint32_t str_len;
};

static void fb_init(struct fdt_builder *fb)
{
    memset(fb, 0, sizeof(*fb));
}

static void fb_u32(struct fdt_builder *fb, uint32_t v)
{
    assert_true(fb->s_len + 4U <= sizeof(fb->dt_struct));
    fb->dt_struct[fb->s_len++] = (uint8_t)(v >> 24);
    fb->dt_struct[fb->s_len++] = (uint8_t)(v >> 16);
    fb->dt_struct[fb->s_len++] = (uint8_t)(v >> 8);
    fb->dt_struct[fb->s_len++] = (uint8_t)(v);
}

static uint32_t fb_add_str(struct fdt_builder *fb, const char *s)
{
    uint32_t off = fb->str_len;
    size_t n = strlen(s) + 1U;
    assert_true(fb->str_len + n <= sizeof(fb->dt_strings));
    memcpy(fb->dt_strings + off, s, n);
    fb->str_len += (uint32_t)n;
    return off;
}

static void fb_begin(struct fdt_builder *fb, const char *name)
{
    fb_u32(fb, FDT_BEGIN_NODE);
    size_t n = strlen(name) + 1U;
    assert_true(fb->s_len + ((n + 3U) & ~3U) <= sizeof(fb->dt_struct));
    memcpy(fb->dt_struct + fb->s_len, name, n);
    fb->s_len += (uint32_t)n;
    while (fb->s_len & 3U)
        fb->dt_struct[fb->s_len++] = 0U;
}

static void fb_end(struct fdt_builder *fb)
{
    fb_u32(fb, FDT_END_NODE);
}

static void fb_prop_bytes(struct fdt_builder *fb, const char *name,
                          const void *data, uint32_t len)
{
    uint32_t soff = fb_add_str(fb, name);
    fb_u32(fb, FDT_PROP);
    fb_u32(fb, len);
    fb_u32(fb, soff);
    assert_true(fb->s_len + ((len + 3U) & ~3U) <= sizeof(fb->dt_struct));
    if (len > 0U)
        memcpy(fb->dt_struct + fb->s_len, data, len);
    fb->s_len += len;
    while (fb->s_len & 3U)
        fb->dt_struct[fb->s_len++] = 0U;
}

static void fb_prop_str(struct fdt_builder *fb, const char *name, const char *val)
{
    fb_prop_bytes(fb, name, val, (uint32_t)(strlen(val) + 1U));
}

static void fb_prop_u32(struct fdt_builder *fb, const char *name, uint32_t v)
{
    uint8_t b[4] = {
        (uint8_t)(v >> 24), (uint8_t)(v >> 16),
        (uint8_t)(v >> 8), (uint8_t)v
    };
    fb_prop_bytes(fb, name, b, 4U);
}

static void fb_prop_u32s(struct fdt_builder *fb, const char *name,
                         const uint32_t *vals, uint32_t count)
{
    uint8_t b[64];
    assert_true(count * 4U <= sizeof(b));
    for (uint32_t i = 0; i < count; i++) {
        b[i * 4U + 0U] = (uint8_t)(vals[i] >> 24);
        b[i * 4U + 1U] = (uint8_t)(vals[i] >> 16);
        b[i * 4U + 2U] = (uint8_t)(vals[i] >> 8);
        b[i * 4U + 3U] = (uint8_t)(vals[i]);
    }
    fb_prop_bytes(fb, name, b, count * 4U);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static uint32_t fb_finish(struct fdt_builder *fb, uint8_t *out, uint32_t cap)
{
    fb_u32(fb, FDT_END);
    uint32_t off_struct = 40U;
    uint32_t off_strings = off_struct + fb->s_len;
    uint32_t totalsize = off_strings + fb->str_len;
    assert_true(totalsize <= cap);
    memset(out, 0, totalsize);
    put_be32(out + 0U, FDT_MAGIC);
    put_be32(out + 4U, totalsize);
    put_be32(out + 8U, off_struct);
    put_be32(out + 12U, off_strings);
    put_be32(out + 16U, 40U); /* off_mem_rsvmap */
    put_be32(out + 20U, 17U); /* version */
    put_be32(out + 24U, 16U); /* last_comp_version */
    put_be32(out + 28U, 0U);  /* boot_cpuid_phys */
    put_be32(out + 32U, fb->str_len);
    put_be32(out + 36U, fb->s_len);
    memcpy(out + off_struct, fb->dt_struct, fb->s_len);
    memcpy(out + off_strings, fb->dt_strings, fb->str_len);
    return totalsize;
}

struct rpi5_dtb_opts {
    bool     add_deep_unrelated;
    bool     use_linux_phandle;
    const char *soc_status;
    const char *avs_status;
    const char *thermal_status;
    const char *tz_root_status;
    const char *cpu_tz_status;
    int      sensor_cells_mode;   /* 0=normal(0), 1=missing, 2=value 1 */
    bool     sensor_ref_8bytes;
    int      coeff_mode;          /* 0=normal(-550,450000), 1=missing, 2=4bytes, 3=12bytes, 4=slope0 */
    uint32_t reg_addr;
    uint32_t reg_size;
    uint32_t range_parent_hi;
};

static void default_opts(struct rpi5_dtb_opts *o)
{
    memset(o, 0, sizeof(*o));
    o->reg_addr = 0x7d542000U;
    o->reg_size = 0xf00U;
    o->range_parent_hi = 0x10U;
}

static uint32_t build_rpi5_dtb(const struct rpi5_dtb_opts *o, uint8_t *buf, uint32_t cap)
{
    struct fdt_builder fb;
    fb_init(&fb);

    fb_begin(&fb, "");
    fb_prop_u32(&fb, "#address-cells", 2U);
    fb_prop_u32(&fb, "#size-cells", 1U);

    if (o->add_deep_unrelated) {
        for (int i = 0; i < 15; i++)
            fb_begin(&fb, "deep-node");
        fb_prop_str(&fb, "compatible", "vendor,deep-leaf");
        for (int i = 0; i < 15; i++)
            fb_end(&fb);
    }

    fb_begin(&fb, "soc@107c000000");
    fb_prop_u32(&fb, "#address-cells", 1U);
    fb_prop_u32(&fb, "#size-cells", 1U);
    if (o->soc_status)
        fb_prop_str(&fb, "status", o->soc_status);
    /* ranges: child=0x7c000000 -> parent=(range_parent_hi<<32)|0x7c000000, size=0x04000000 */
    uint32_t ranges[4] = { 0x7c000000U, o->range_parent_hi, 0x7c000000U, 0x04000000U };
    fb_prop_u32s(&fb, "ranges", ranges, 4U);

    fb_begin(&fb, "avs-monitor@7d542000");
    static const char avs_compat[] = "brcm,bcm2711-avs-monitor\0syscon\0simple-mfd";
    fb_prop_bytes(&fb, "compatible", avs_compat, sizeof(avs_compat));
    if (o->avs_status)
        fb_prop_str(&fb, "status", o->avs_status);
    uint32_t reg[2] = { o->reg_addr, o->reg_size };
    fb_prop_u32s(&fb, "reg", reg, 2U);

    fb_begin(&fb, "thermal");
    fb_prop_str(&fb, "compatible", "brcm,bcm2711-thermal");
    if (o->thermal_status)
        fb_prop_str(&fb, "status", o->thermal_status);
    if (o->sensor_cells_mode == 0)
        fb_prop_u32(&fb, "#thermal-sensor-cells", 0U);
    else if (o->sensor_cells_mode == 2)
        fb_prop_u32(&fb, "#thermal-sensor-cells", 1U);
    if (o->use_linux_phandle)
        fb_prop_u32(&fb, "linux,phandle", 0x42U);
    else
        fb_prop_u32(&fb, "phandle", 0x42U);
    fb_end(&fb); /* thermal */

    fb_end(&fb); /* avs-monitor */
    fb_end(&fb); /* soc */

    fb_begin(&fb, "thermal-zones");
    if (o->tz_root_status)
        fb_prop_str(&fb, "status", o->tz_root_status);

    fb_begin(&fb, "cpu-thermal");
    if (o->cpu_tz_status)
        fb_prop_str(&fb, "status", o->cpu_tz_status);
    if (o->sensor_ref_8bytes) {
        uint32_t sref[2] = { 0x42U, 0U };
        fb_prop_u32s(&fb, "thermal-sensors", sref, 2U);
    } else {
        fb_prop_u32(&fb, "thermal-sensors", 0x42U);
    }
    if (o->coeff_mode == 0) {
        uint32_t coeff[2] = { (uint32_t)(int32_t)-550, 450000U };
        fb_prop_u32s(&fb, "coefficients", coeff, 2U);
    } else if (o->coeff_mode == 2) {
        fb_prop_u32(&fb, "coefficients", (uint32_t)(int32_t)-550);
    } else if (o->coeff_mode == 3) {
        uint32_t coeff[3] = { (uint32_t)(int32_t)-550, 450000U, 0U };
        fb_prop_u32s(&fb, "coefficients", coeff, 3U);
    } else if (o->coeff_mode == 4) {
        uint32_t coeff[2] = { 0U, 450000U };
        fb_prop_u32s(&fb, "coefficients", coeff, 2U);
    }
    fb_end(&fb); /* cpu-thermal */

    fb_end(&fb); /* thermal-zones */
    fb_end(&fb); /* root */

    return fb_finish(&fb, buf, cap);
}

static TEST_FUNC(test_valid_rpi5_dtb)
{
    uint8_t blob[4096];
    struct rpi5_dtb_opts o;
    default_opts(&o);
    uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));

    struct aarch64_bcm2712_thermal_desc d;
    assert_eq(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d), 0);
    assert_true(d.valid);
    assert_eq(d.mmio_pa, UINT64_C(0x107d542000));
    assert_eq(d.mmio_size, UINT64_C(0xf00));
    assert_eq(d.status_offset, BCM2712_AVS_RO_TEMP_STATUS);
    assert_eq(d.slope, -550);
    assert_eq(d.offset, 450000);
}

static TEST_FUNC(test_deep_unrelated_subtree_and_linux_phandle)
{
    uint8_t blob[4096];
    struct rpi5_dtb_opts o;
    default_opts(&o);
    o.add_deep_unrelated = true;
    o.use_linux_phandle = true;
    uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));

    struct aarch64_bcm2712_thermal_desc d;
    assert_eq(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d), 0);
    assert_true(d.valid);
    assert_eq(d.mmio_pa, UINT64_C(0x107d542000));
    assert_eq(d.slope, -550);
    assert_eq(d.offset, 450000);
}

static TEST_FUNC(test_disabled_any_level_rejected)
{
    uint8_t blob[4096];
    struct aarch64_bcm2712_thermal_desc d;
    for (int which = 0; which < 5; which++) {
        struct rpi5_dtb_opts o;
        default_opts(&o);
        if (which == 0) o.soc_status = "disabled";
        if (which == 1) o.avs_status = "disabled";
        if (which == 2) o.thermal_status = "disabled";
        if (which == 3) o.tz_root_status = "disabled";
        if (which == 4) o.cpu_tz_status = "disabled";
        uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));
        assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
        assert_false(d.valid);
    }
}

static TEST_FUNC(test_sensor_cells_and_ref_validation)
{
    uint8_t blob[4096];
    struct aarch64_bcm2712_thermal_desc d;

    struct rpi5_dtb_opts o;
    default_opts(&o);
    o.sensor_cells_mode = 1; /* missing */
    uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);

    default_opts(&o);
    o.sensor_cells_mode = 2; /* <1> */
    sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);

    default_opts(&o);
    o.sensor_ref_8bytes = true;
    sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);
}

static TEST_FUNC(test_coefficients_validation)
{
    uint8_t blob[4096];
    struct aarch64_bcm2712_thermal_desc d;
    for (int mode = 1; mode <= 4; mode++) {
        struct rpi5_dtb_opts o;
        default_opts(&o);
        o.coeff_mode = mode;
        uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));
        assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
        assert_false(d.valid);
    }
}

static TEST_FUNC(test_reg_bounds_alignment_and_pa_limit)
{
    uint8_t blob[4096];
    struct aarch64_bcm2712_thermal_desc d;

    /* size < 0x204 */
    struct rpi5_dtb_opts o;
    default_opts(&o);
    o.reg_size = 0x200U;
    uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);

    /* unaligned PA */
    default_opts(&o);
    o.reg_addr = 0x7d542002U;
    sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);

    /* PA above 1 TiB AARCH64_PT_PA_LIMIT */
    default_opts(&o);
    o.range_parent_hi = 0x100U; /* 0x100_7d542000 > 0x100_00000000 */
    sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d) < 0);
    assert_false(d.valid);
}

static TEST_FUNC(test_malformed_and_qemu_virt_dtb)
{
    struct aarch64_bcm2712_thermal_desc d;
    uint8_t blob[4096];

    /* NULL / tiny / truncated */
    assert_eq(aarch64_dtb_parse_bcm2712_thermal(NULL, 100U, &d), -EINVAL);
    assert_false(d.valid);

    struct rpi5_dtb_opts o;
    default_opts(&o);
    uint32_t sz = build_rpi5_dtb(&o, blob, sizeof(blob));
    assert_true(aarch64_dtb_parse_bcm2712_thermal(blob, sz / 2U, &d) < 0);
    assert_false(d.valid);

    /* QEMU virt style DTB (no AVS monitor) */
    struct fdt_builder fb;
    fb_init(&fb);
    fb_begin(&fb, "");
    fb_prop_str(&fb, "compatible", "linux,dummy-virt");
    fb_begin(&fb, "pl011@9000000");
    fb_prop_str(&fb, "compatible", "arm,pl011");
    fb_end(&fb);
    fb_end(&fb);
    sz = fb_finish(&fb, blob, sizeof(blob));
    assert_eq(aarch64_dtb_parse_bcm2712_thermal(blob, sz, &d), -ENODEV);
    assert_false(d.valid);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_valid_rpi5_dtb),
    TEST_ENTRY(test_deep_unrelated_subtree_and_linux_phandle),
    TEST_ENTRY(test_disabled_any_level_rejected),
    TEST_ENTRY(test_sensor_cells_and_ref_validation),
    TEST_ENTRY(test_coefficients_validation),
    TEST_ENTRY(test_reg_bounds_alignment_and_pa_limit),
    TEST_ENTRY(test_malformed_and_qemu_virt_dtb),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
