/* @os01-test
 * id: test_q8b_fan
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: q8b-fan
 * scenarios: [driver.aarch64.q8b_fan]
 */
#include "test_framework.h"
#include <arch/aarch64/q8b_fan.h>
#include <arch/aarch64/q8b_spmi.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ── Log stubs for kernel driver production code under hosttest ──── */
int g_log_level = 0;
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_info_impl(const char *fmt, ...) { (void)fmt; }

/* ── Fake SPMI PMIC Arbiter v5 register file ─────────────────────── */
struct fake_spmi {
    uint32_t version;
    uint32_t features;
    uint32_t apid_map[PMIC_ARB_MAX_APIDS_V5];
    uint32_t owner_tbl[PMIC_ARB_MAX_APIDS_V5];

    uint8_t  lpg_regs[0x60];
    uint8_t  gpio8_regs[0x60];

    uint16_t lpg_apid;
    uint16_t gpio8_apid;

    uint32_t next_status;
    bool     force_timeout;
    uint64_t now_ns;

    uint32_t last_wdata0;
    uint32_t last_wdata1;
    uint32_t last_cmd;
    int      write_count;
    uint8_t  write_offs[16];
    uint8_t  write_lens[16];
};

static uint64_t fake_now_ns(void *ctx)
{
    struct fake_spmi *s = (struct fake_spmi *)ctx;
    s->now_ns += 50000ULL; /* +50 us per poll */
    return s->now_ns;
}

static uint32_t fake_read32(void *ctx, uint64_t pa)
{
    struct fake_spmi *s = (struct fake_spmi *)ctx;

    if (pa == Q8B_SPMI_CORE_BASE + PMIC_ARB_VERSION_OFF)
        return s->version;
    if (pa == Q8B_SPMI_CORE_BASE + PMIC_ARB_FEATURES_OFF)
        return s->features;

    if (pa >= Q8B_SPMI_CORE_BASE + PMIC_ARB_APID_MAP_BASE &&
        pa < Q8B_SPMI_CORE_BASE + PMIC_ARB_APID_MAP_BASE + PMIC_ARB_MAX_APIDS_V5 * 4ULL) {
        uint32_t idx = (uint32_t)((pa - (Q8B_SPMI_CORE_BASE + PMIC_ARB_APID_MAP_BASE)) / 4ULL);
        return s->apid_map[idx];
    }

    if (pa >= Q8B_SPMI_CNFG_BASE + PMIC_ARB_OWNER_TABLE_BASE &&
        pa < Q8B_SPMI_CNFG_BASE + PMIC_ARB_OWNER_TABLE_BASE + PMIC_ARB_MAX_APIDS_V5 * 4ULL) {
        uint32_t idx = (uint32_t)((pa - (Q8B_SPMI_CNFG_BASE + PMIC_ARB_OWNER_TABLE_BASE)) / 4ULL);
        return s->owner_tbl[idx];
    }

    /* Observer channel read */
    if (pa >= Q8B_SPMI_OBSRVR_BASE && pa < Q8B_SPMI_OBSRVR_BASE + Q8B_SPMI_OBSRVR_SIZE) {
        uint64_t rel = pa - Q8B_SPMI_OBSRVR_BASE;
        uint16_t apid = (uint16_t)(rel / PMIC_ARB_OBSRVR_STRIDE_V5);
        uint32_t reg = (uint32_t)(rel % PMIC_ARB_OBSRVR_STRIDE_V5);
        if (reg == PMIC_ARB_CHNL_STATUS)
            return s->force_timeout ? 0U : s->next_status;

        const uint8_t *regs = NULL;
        if (apid == s->lpg_apid)
            regs = s->lpg_regs;
        else if (apid == s->gpio8_apid)
            regs = s->gpio8_regs;

        uint8_t off = (uint8_t)((s->last_cmd >> 4) & 0xFFU);
        uint8_t len = (uint8_t)((s->last_cmd & 0x7U) + 1U);
        if (reg == PMIC_ARB_CHNL_RDATA0 && regs) {
            uint32_t v = 0U;
            for (uint8_t i = 0U; i < len && i < 4U; ++i) {
                if ((uint32_t)off + i < 0x60U)
                    v |= ((uint32_t)regs[off + i]) << (i * 8U);
            }
            return v;
        }
        if (reg == PMIC_ARB_CHNL_RDATA1 && regs) {
            uint32_t v = 0U;
            for (uint8_t i = 4U; i < len; ++i) {
                if ((uint32_t)off + i < 0x60U)
                    v |= ((uint32_t)regs[off + i]) << ((i - 4U) * 8U);
            }
            return v;
        }
    }

    /* RW channel status read */
    uint64_t lpg_slot = q8b_spmi_chnl_pa(s->lpg_apid);
    if (pa == lpg_slot + PMIC_ARB_CHNL_STATUS)
        return s->force_timeout ? 0U : s->next_status;

    return 0U;
}

static void fake_write32(void *ctx, uint64_t pa, uint32_t val)
{
    struct fake_spmi *s = (struct fake_spmi *)ctx;

    /* Observer CMD */
    if (pa >= Q8B_SPMI_OBSRVR_BASE && pa < Q8B_SPMI_OBSRVR_BASE + Q8B_SPMI_OBSRVR_SIZE) {
        uint32_t reg = (uint32_t)((pa - Q8B_SPMI_OBSRVR_BASE) % PMIC_ARB_OBSRVR_STRIDE_V5);
        if (reg == PMIC_ARB_CHNL_CMD)
            s->last_cmd = val;
        return;
    }

    /* RW channel write */
    uint64_t lpg_slot = q8b_spmi_chnl_pa(s->lpg_apid);
    if (pa >= lpg_slot && pa < lpg_slot + Q8B_SPMI_CHNL_SLOT_SIZE) {
        uint32_t reg = (uint32_t)(pa - lpg_slot);
        if (reg == PMIC_ARB_CHNL_WDATA0) {
            s->last_wdata0 = val;
        } else if (reg == PMIC_ARB_CHNL_WDATA1) {
            s->last_wdata1 = val;
        } else if (reg == PMIC_ARB_CHNL_CMD) {
            s->last_cmd = val;
            uint8_t opc = (uint8_t)((val >> 27) & 0x1FU);
            uint8_t off = (uint8_t)((val >> 4) & 0xFFU);
            uint8_t len = (uint8_t)((val & 0x7U) + 1U);
            if (opc == PMIC_ARB_OP_EXT_WRITEL) {
                if (s->write_count < 16) {
                    s->write_offs[s->write_count] = off;
                    s->write_lens[s->write_count] = len;
                }
                s->write_count++;
                if (!s->force_timeout && (s->next_status & PMIC_ARB_STATUS_ERR_MASK) == 0U) {
                    for (uint8_t i = 0U; i < len; ++i) {
                        uint8_t b = (i < 4U)
                                        ? (uint8_t)((s->last_wdata0 >> (i * 8U)) & 0xFFU)
                                        : (uint8_t)((s->last_wdata1 >> ((i - 4U) * 8U)) & 0xFFU);
                        if ((uint32_t)off + i < 0x60U)
                            s->lpg_regs[off + i] = b;
                    }
                }
            }
        }
    }
}

static void init_q8b_snapshot(struct fake_spmi *s)
{
    memset(s, 0, sizeof(*s));
    /* Matches real Dragon Q8B Phase 0.5 serial log verbatim */
    s->version = 0x50020000U;
    s->features = 0x80050200U; /* apid_count = 512 */
    s->lpg_apid = 437U;
    s->gpio8_apid = 433U;
    s->next_status = PMIC_ARB_STATUS_DONE;

    /* Shared multi-EE entries from physical Dragon Q8B */
    s->apid_map[330] = 0x0002eb00U; /* ppid=0x2eb, owner=3 (modem/other) */
    s->owner_tbl[330] = 3U;

    s->apid_map[433] = 0x01028f00U; /* ppid=0x28f (GPIO_08), irq_owner=1, owner=0 */
    s->owner_tbl[433] = 0U;

    s->apid_map[437] = 0x0102eb00U; /* ppid=0x2eb (LPG ch3), irq_owner=1, owner=0 */
    s->owner_tbl[437] = 0U;

    /* LPG ch3 UEFI snapshot */
    s->lpg_regs[0x04] = 0x13U;
    s->lpg_regs[0x05] = 0x0BU;
    s->lpg_regs[0x40] = 0x00U;
    s->lpg_regs[0x41] = 0x03U;
    s->lpg_regs[0x42] = 0x22U;
    s->lpg_regs[0x43] = 0x00U;
    s->lpg_regs[0x44] = 0x06U;
    s->lpg_regs[0x45] = 0x00U;
    s->lpg_regs[0x46] = 0x80U;
    s->lpg_regs[0x47] = 0x00U;

    /* GPIO_08 UEFI snapshot */
    s->gpio8_regs[0x04] = 0x10U;
    s->gpio8_regs[0x05] = 0x11U;
    s->gpio8_regs[0x40] = 0x01U;
    s->gpio8_regs[0x44] = 0x02U;
    s->gpio8_regs[0x46] = 0x80U;
}

/* ── Test cases ──────────────────────────────────────────────────── */

static void test_spmi_find_owned_apid_multi_ee(void)
{
    struct fake_spmi s;
    init_q8b_snapshot(&s);
    struct q8b_spmi_io io = { fake_read32, fake_write32, fake_now_ns, &s };

    uint16_t apid = 0U;
    assert_eq(0, q8b_spmi_find_owned_apid(&io, Q8B_PPID_LPG_CH3, PMIC_ARB_APPS_EE, &apid));
    assert_eq(437U, apid);

    assert_eq(0, q8b_spmi_find_owned_apid(&io, Q8B_PPID_GPIO_08, PMIC_ARB_APPS_EE, &apid));
    assert_eq(433U, apid);

    /* Non-existent PPID returns -ENODEV */
    assert_eq(-ENODEV, q8b_spmi_find_owned_apid(&io, 0x2FFU, PMIC_ARB_APPS_EE, &apid));

    /* Non-v5 arbiter returns -ENOTSUP */
    s.version = 0x70000000U;
    assert_eq(-ENOTSUP, q8b_spmi_find_owned_apid(&io, Q8B_PPID_LPG_CH3, PMIC_ARB_APPS_EE, &apid));
}

static void test_spmi_cmd_encoding_and_errors(void)
{
    struct fake_spmi s;
    init_q8b_snapshot(&s);
    struct q8b_spmi_io io = { fake_read32, fake_write32, fake_now_ns, &s };

    /* Command word format check */
    assert_eq(0x08000441U, q8b_spmi_fmt_cmd_v2(PMIC_ARB_OP_EXT_READL, 0x44U, 2U));
    assert_eq(0x00000470U, q8b_spmi_fmt_cmd_v2(PMIC_ARB_OP_EXT_WRITEL, 0x47U, 1U));

    /* Read 2 bytes of PWM value */
    uint8_t buf[2] = {0, 0};
    assert_eq(0, q8b_spmi_ext_readl(&io, 437U, 0x44U, buf, 2U));
    assert_eq(0x06U, buf[0]);
    assert_eq(0x00U, buf[1]);

    /* STATUS.DENIED returns -EIO */
    s.next_status = PMIC_ARB_STATUS_DONE | PMIC_ARB_STATUS_DENIED;
    assert_eq(-EIO, q8b_spmi_ext_writel(&io, q8b_spmi_chnl_pa(437U), 0x47U, buf, 1U));

    /* Timeout returns -ETIMEDOUT */
    s.next_status = PMIC_ARB_STATUS_DONE;
    s.force_timeout = true;
    assert_eq(-ETIMEDOUT, q8b_spmi_ext_readl(&io, 437U, 0x44U, buf, 2U));
}

static void test_q8b_lpg3_verify_and_write_sequence(void)
{
    struct fake_spmi s;
    init_q8b_snapshot(&s);
    struct q8b_spmi_io io = { fake_read32, fake_write32, fake_now_ns, &s };

    struct q8b_fan_hw_state hw = {
        .io = &io,
        .lpg_apid = 437U,
        .gpio8_apid = 433U,
        .has_gpio8 = true,
        .lpg_chnl_pa = q8b_spmi_chnl_pa(437U),
        .config_synced = false,
    };

    /* Verify succeeds with zero writes */
    assert_eq(0, q8b_fan_hw_verify(&hw));
    assert_eq(0, s.write_count);

    /* Initial raw read matches UEFI handoff (0x06) */
    uint32_t raw = 99U;
    assert_eq(0, q8b_fan_hw_get_raw(&hw, &raw));
    assert_eq(6U, raw);

    /* First write: syncs 0x40..0x43 (4 bytes), then 0x44..0x46 (3 bytes), then 0x47 (1 byte) */
    assert_eq(0, q8b_fan_hw_set_raw(&hw, 31U));
    assert_true(hw.config_synced);
    assert_eq(3, s.write_count);
    assert_eq(0x40U, s.write_offs[0]);
    assert_eq(4U,    s.write_lens[0]);
    assert_eq(0x44U, s.write_offs[1]);
    assert_eq(3U,    s.write_lens[1]);
    assert_eq(0x47U, s.write_offs[2]);
    assert_eq(1U,    s.write_lens[2]);
    assert_eq(31U,   s.lpg_regs[0x44]);
    assert_eq(0x80U, s.lpg_regs[0x46]);
    assert_eq(0x01U, s.lpg_regs[0x47]);

    /* Second write: skips 0x40..0x43, only writes 0x44..0x46 and latches 0x47 */
    s.write_count = 0;
    assert_eq(0, q8b_fan_hw_set_raw(&hw, 0U));
    assert_eq(2, s.write_count);
    assert_eq(0x44U, s.write_offs[0]);
    assert_eq(0x47U, s.write_offs[1]);
    assert_eq(0U,    s.lpg_regs[0x44]);
    assert_eq(0x01U, s.lpg_regs[0x47]);

    /* Out-of-range raw rejected with -EINVAL */
    assert_eq(-EINVAL, q8b_fan_hw_set_raw(&hw, 64U));
}

static void test_q8b_lpg3_rejects_bad_subtype(void)
{
    struct fake_spmi s;
    init_q8b_snapshot(&s);
    s.lpg_regs[0x05] = 0x02U; /* Wrong subtype */
    struct q8b_spmi_io io = { fake_read32, fake_write32, fake_now_ns, &s };

    struct q8b_fan_hw_state hw = {
        .io = &io,
        .lpg_apid = 437U,
        .gpio8_apid = 433U,
        .has_gpio8 = true,
        .lpg_chnl_pa = q8b_spmi_chnl_pa(437U),
        .config_synced = false,
    };

    assert_eq(-ENODEV, q8b_fan_hw_verify(&hw));
    assert_eq(0, s.write_count);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_spmi_find_owned_apid_multi_ee),
    TEST_ENTRY(test_spmi_cmd_encoding_and_errors),
    TEST_ENTRY(test_q8b_lpg3_verify_and_write_sequence),
    TEST_ENTRY(test_q8b_lpg3_rejects_bad_subtype),
TEST_LIST_END

TEST_MAIN()
