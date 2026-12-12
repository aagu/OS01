/* @os01-test
 * id: test_q8b_sdhci
 * layer: host
 * subsystem: aarch64
 * timing: strict
 * tier: pr
 * link: q8b-sdhci
 * scenarios: [driver.aarch64.q8b_sdhci]
 */
#include "test_framework.h"
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/q8b_sdhci.h>
#include <arch/aarch64/q8b_sdhci_profile.h>
#include <block/blockdev.h>
#include <driver/sd_card.h>
#include <driver/sdhci.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

void *kmalloc(size_t size) { return calloc(1, size); }
size_t kfree(void *ptr) { free(ptr); return 0; }
const struct q8b_sdhci_profile *aarch64_q8b_sdhci_prepared_profile(void) { return NULL; }
bool aarch64_q8b_sdhci_smmu_mapped(void) { return false; }
int aarch64_boot_mmio_map(const struct aarch64_boot_mmio_ctx *ctx, uint64_t phys, uint64_t size) { (void)ctx; (void)phys; (void)size; return 0; }
int register_subsys_deps(const char *name, int (*fn)(void), int phase,
                         uint32_t flags, const char *const *deps, size_t dep_count)
{
    (void)name; (void)fn; (void)phase; (void)flags; (void)deps; (void)dep_count;
    return 0;
}

#define Q8B_FAKE_SECTORS 64u

struct fake_q8b_sdhci {
    uint32_t regs[0x400 / 4];
    uint8_t storage[Q8B_FAKE_SECTORS * 512u];
    bool app_cmd_next;
    bool reset_all_pending_pwrctl;
    uint32_t reset_all_count;
    uint32_t reset_cmd_data_count;
    uint32_t pwrctl_clear_writes;
    uint32_t pwrctl_ctl_writes;
    uint32_t last_pwrctl_ctl;
    uint32_t acmd41_last_arg;
    uint32_t cmd11_count;
    uint32_t csd_resp[4];
    uint8_t scr[8];
    /* PIO state */
    bool pio_is_read;
    bool pio_is_scr;
    uint32_t pio_byte_off;
    uint32_t pio_total_bytes;
    uint64_t pio_storage_off;
    uint64_t now;
};

static uint32_t q8b_r32(void *ctx, uint32_t off)
{
    struct fake_q8b_sdhci *e = ctx;
    if (off == SDHCI_BUFFER_DATA_PORT) {
        uint32_t word = 0u;
        if (e->pio_is_read && e->pio_byte_off < e->pio_total_bytes) {
            if (e->pio_is_scr)
                memcpy(&word, e->scr + e->pio_byte_off, 4u);
            else
                memcpy(&word, e->storage + e->pio_storage_off + e->pio_byte_off, 4u);
            e->pio_byte_off += 4u;
            if (e->pio_byte_off >= e->pio_total_bytes)
                e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_END;
        }
        return word;
    }
    if (off == SDHCI_INT_STATUS) {
        uint32_t st = e->regs[off / 4u];
        if (e->pio_is_read && e->pio_byte_off < e->pio_total_bytes)
            st |= SDHCI_INT_DATA_AVAIL;
        else if (!e->pio_is_read && e->pio_byte_off < e->pio_total_bytes)
            st |= SDHCI_INT_SPACE_AVAIL;
        return st;
    }
    if (off == SDHCI_PRESENT_STATE) {
        uint32_t ps = e->regs[off / 4u];
        if (e->pio_is_read && e->pio_byte_off < e->pio_total_bytes)
            ps |= SDHCI_DATA_AVAILABLE;
        else if (!e->pio_is_read && e->pio_byte_off < e->pio_total_bytes)
            ps |= SDHCI_SPACE_AVAILABLE;
        return ps;
    }
    if (off < sizeof(e->regs))
        return e->regs[off / 4u];
    return 0u;
}

static uint16_t q8b_r16(void *ctx, uint32_t off)
{
    uint32_t v = q8b_r32(ctx, off & ~3u);
    return (uint16_t)((v >> ((off & 2u) * 8u)) & 0xFFFFu);
}

static uint8_t q8b_r8(void *ctx, uint32_t off)
{
    uint32_t v = q8b_r32(ctx, off & ~3u);
    return (uint8_t)((v >> ((off & 3u) * 8u)) & 0xFFu);
}

static void q8b_handle_cmd(struct fake_q8b_sdhci *e, uint16_t cmd_reg)
{
    uint8_t opcode = (uint8_t)((cmd_reg >> 8) & 0x3Fu);
    uint32_t arg = e->regs[SDHCI_ARGUMENT / 4u];
    uint32_t blk_sz = e->regs[SDHCI_BLOCK_SIZE / 4u] & 0x0FFFu;
    uint32_t blk_cnt = (e->regs[SDHCI_BLOCK_SIZE / 4u] >> 16) & 0xFFFFu;

    e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_RESPONSE;
    e->regs[SDHCI_RESPONSE_0 / 4u] = 0u;
    e->regs[SDHCI_RESPONSE_1 / 4u] = 0u;
    e->regs[SDHCI_RESPONSE_2 / 4u] = 0u;
    e->regs[SDHCI_RESPONSE_3 / 4u] = 0u;

    if (e->app_cmd_next) {
        e->app_cmd_next = false;
        if (opcode == 41u) {
            e->acmd41_last_arg = arg;
            /* Busy=1 (ready), CCS=1 (SDHC), S18A=0 (already 1.8V or 3.3V) */
            e->regs[SDHCI_RESPONSE_0 / 4u] = (1u << 31) | (1u << 30) | 0x00300000u;
            return;
        }
        if (opcode == 51u) {
            e->regs[SDHCI_RESPONSE_0 / 4u] = (4u << 9) | (1u << 8);
            e->pio_is_read = true;
            e->pio_is_scr = true;
            e->pio_byte_off = 0u;
            e->pio_total_bytes = 8u;
            return;
        }
        if (opcode == 6u) {
            e->regs[SDHCI_RESPONSE_0 / 4u] = (4u << 9) | (1u << 8);
            return;
        }
    }

    switch (opcode) {
    case 0u:
        break;
    case 8u:
        e->regs[SDHCI_RESPONSE_0 / 4u] = arg & 0xFFFu;
        break;
    case 11u:
        e->cmd11_count++;
        break;
    case 2u:
        e->regs[SDHCI_RESPONSE_0 / 4u] = 0x11223344u;
        break;
    case 3u:
        e->regs[SDHCI_RESPONSE_0 / 4u] = (0x5678u << 16);
        break;
    case 9u:
        memcpy(&e->regs[SDHCI_RESPONSE_0 / 4u], e->csd_resp, sizeof(e->csd_resp));
        break;
    case 7u:
    case 12u:
        e->regs[SDHCI_RESPONSE_0 / 4u] = (4u << 9) | (1u << 8);
        e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_END;
        break;
    case 13u:
    case 16u:
        e->regs[SDHCI_RESPONSE_0 / 4u] = (4u << 9) | (1u << 8);
        break;
    case 55u:
        e->app_cmd_next = true;
        e->regs[SDHCI_RESPONSE_0 / 4u] = (4u << 9) | (1u << 8) | (1u << 5);
        break;
    case 17u:
    case 18u:
        e->regs[SDHCI_RESPONSE_0 / 4u] = (4u << 9) | (1u << 8);
        e->pio_is_read = true;
        e->pio_is_scr = false;
        e->pio_byte_off = 0u;
        e->pio_total_bytes = blk_sz * (blk_cnt ? blk_cnt : 1u);
        e->pio_storage_off = (uint64_t)arg * 512u;
        break;
    case 24u:
    case 25u:
        e->regs[SDHCI_RESPONSE_0 / 4u] = (4u << 9) | (1u << 8);
        e->pio_is_read = false;
        e->pio_is_scr = false;
        e->pio_byte_off = 0u;
        e->pio_total_bytes = blk_sz * (blk_cnt ? blk_cnt : 1u);
        e->pio_storage_off = (uint64_t)arg * 512u;
        break;
    default:
        break;
    }
}

static void q8b_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct fake_q8b_sdhci *e = ctx;
    if (off == SDHCI_BUFFER_DATA_PORT) {
        if (!e->pio_is_read && e->pio_byte_off < e->pio_total_bytes) {
            memcpy(e->storage + e->pio_storage_off + e->pio_byte_off, &val, 4u);
            e->pio_byte_off += 4u;
            if (e->pio_byte_off >= e->pio_total_bytes)
                e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_END;
        }
        return;
    }
    if (off == SDHCI_INT_STATUS) {
        e->regs[off / 4u] &= ~val;
        return;
    }
    if (off == Q8B_SDHCI_CORE_PWRCTL_CLEAR) {
        e->pwrctl_clear_writes++;
        e->regs[Q8B_SDHCI_CORE_PWRCTL_STATUS / 4u] &= ~val;
        return;
    }
    if (off == Q8B_SDHCI_CORE_PWRCTL_CTL) {
        e->pwrctl_ctl_writes++;
        e->last_pwrctl_ctl = val;
        if (e->reset_all_pending_pwrctl && (val & Q8B_SDHCI_PWRCTL_BUS_SUCCESS) != 0u) {
            /* Hardware releases SOFTWARE_RESET.RESET_ALL once PWRCTL BUS_SUCCESS is ACKed */
            e->reset_all_pending_pwrctl = false;
            e->regs[SDHCI_CLOCK_CONTROL / 4u] &= ~(0xFFu << 24);
        }
        return;
    }
    if (off < sizeof(e->regs))
        e->regs[off / 4u] = val;
}

static void q8b_w16(void *ctx, uint32_t off, uint16_t val)
{
    struct fake_q8b_sdhci *e = ctx;
    if (off == SDHCI_CLOCK_CONTROL) {
        if ((val & SDHCI_CLOCK_INT_EN) != 0u)
            val |= SDHCI_CLOCK_INT_STABLE;
    }
    uint32_t idx = off / 4u;
    uint32_t shift = (off & 2u) * 8u;
    e->regs[idx] = (e->regs[idx] & ~(0xFFFFu << shift)) | ((uint32_t)val << shift);
    if (off == SDHCI_COMMAND)
        q8b_handle_cmd(e, val);
}

static void q8b_w8(void *ctx, uint32_t off, uint8_t val)
{
    struct fake_q8b_sdhci *e = ctx;
    if (off == SDHCI_SOFTWARE_RESET) {
        if ((val & SDHCI_RESET_ALL) != 0u) {
            e->reset_all_count++;
            /* Simulate Qualcomm SDCC5 behavior: RESET_ALL stalls until PWRCTL ACKed */
            e->reset_all_pending_pwrctl = true;
            e->regs[Q8B_SDHCI_CORE_PWRCTL_STATUS / 4u] = Q8B_SDHCI_PWRCTL_REQ_BUS_OFF;
            /* Keep RESET_ALL bit latched in SOFTWARE_RESET (byte 3 of 0x2C) */
            e->regs[SDHCI_CLOCK_CONTROL / 4u] =
                (e->regs[SDHCI_CLOCK_CONTROL / 4u] & ~(0xFFu << 24)) | ((uint32_t)val << 24);
            /* RESET_ALL drops HOST_CONTROL2.1_8V on real hardware */
            e->regs[SDHCI_ACMD12_ERR / 4u] &= ~((uint32_t)SDHCI_CTRL2_1V8_SIG << 16);
            return;
        }
        if ((val & (SDHCI_RESET_CMD | SDHCI_RESET_DATA)) != 0u)
            e->reset_cmd_data_count++;
        /* Non-ALL resets self-clear immediately */
        e->regs[SDHCI_CLOCK_CONTROL / 4u] &= ~(0xFFu << 24);
        return;
    }
    if (off == SDHCI_POWER_CONTROL) {
        uint8_t prev = q8b_r8(ctx, SDHCI_POWER_CONTROL);
        uint32_t idx = off / 4u;
        uint32_t shift = (off & 3u) * 8u;
        e->regs[idx] = (e->regs[idx] & ~(0xFFu << shift)) | ((uint32_t)val << shift);
        if ((val & SDHCI_POWER_ON) != 0u && (prev & SDHCI_POWER_ON) == 0u) {
            e->regs[Q8B_SDHCI_CORE_PWRCTL_STATUS / 4u] =
                Q8B_SDHCI_PWRCTL_REQ_BUS_ON | Q8B_SDHCI_PWRCTL_REQ_IO_HIGH;
        }
        return;
    }
    uint32_t idx = off / 4u;
    uint32_t shift = (off & 3u) * 8u;
    e->regs[idx] = (e->regs[idx] & ~(0xFFu << shift)) | ((uint32_t)val << shift);
}

static void q8b_udelay(void *ctx, uint32_t us)
{
    struct fake_q8b_sdhci *e = ctx;
    e->now += (us >= 1000u) ? (us / 1000u) : 1u;
}

static uint64_t q8b_now_ms(void *ctx)
{
    struct fake_q8b_sdhci *e = ctx;
    return e->now;
}

static const struct sdhci_host_ops fake_q8b_ops = {
    .read8   = q8b_r8,
    .read16  = q8b_r16,
    .read32  = q8b_r32,
    .write8  = q8b_w8,
    .write16 = q8b_w16,
    .write32 = q8b_w32,
    .udelay  = q8b_udelay,
    .now_ms  = q8b_now_ms,
};

static void init_fake_q8b_env(struct fake_q8b_sdhci *e, uint32_t base_clk_mhz)
{
    memset(e, 0, sizeof(*e));
    e->regs[SDHCI_HOST_VERSION / 4u] = 0x00020000u; /* v3.0 */
    e->regs[SDHCI_CAPABILITIES / 4u] = (base_clk_mhz << SDHCI_CAP_BASE_CLK_SHIFT);
    /* PRESENT_STATE has CARD_PRESENT=0 to verify BROKEN_CARD_DETECTION quirk */
    e->regs[SDHCI_PRESENT_STATE / 4u] = SDHCI_DAT0_LINE_LEVEL;
    /* CSD v2.0: C_SIZE = 0 -> (0+1)*1024 = 1024 sectors */
    e->csd_resp[3] = (1u << 22);
    e->csd_resp[1] = 0u;
    /* SCR: 4-bit bus width supported */
    e->scr[0] = 0x02u;
    e->scr[1] = 0x05u;
    for (uint32_t i = 0; i < sizeof(e->storage); i++)
        e->storage[i] = (uint8_t)((i * 7u + 3u) & 0xFFu);
}

static void test_pwrctl_idempotent_and_combined_ack(void)
{
    struct fake_q8b_sdhci env;
    init_fake_q8b_env(&env, 200u);

    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &fake_q8b_ops;
    host.vendor_ops = q8b_sdhci_vendor_ops();
    host.io_ctx = &env;

    /* status == 0 must be a clean no-op */
    assert_eq(q8b_sdhci_service_pwrctl(&host), 0);
    assert_eq(env.pwrctl_clear_writes, 0u);
    assert_eq(env.pwrctl_ctl_writes, 0u);

    /* Combined BUS_ON | IO_HIGH must CLEAR then single combined BUS|IO ACK */
    env.regs[Q8B_SDHCI_CORE_PWRCTL_STATUS / 4u] =
        Q8B_SDHCI_PWRCTL_REQ_BUS_ON | Q8B_SDHCI_PWRCTL_REQ_IO_HIGH;
    assert_eq(q8b_sdhci_service_pwrctl(&host), 0);
    assert_eq(env.regs[Q8B_SDHCI_CORE_PWRCTL_STATUS / 4u], 0u);
    assert_eq(env.pwrctl_clear_writes, 1u);
    assert_eq(env.pwrctl_ctl_writes, 1u);
    assert_eq(env.last_pwrctl_ctl,
                   Q8B_SDHCI_PWRCTL_BUS_SUCCESS | Q8B_SDHCI_PWRCTL_IO_SUCCESS);
}

static void test_reset_all_interleaves_pwrctl_and_gcc_zero_base_clock(void)
{
    struct fake_q8b_sdhci env;
    init_fake_q8b_env(&env, 0u); /* base_clk_mhz == 0 (GCC-driven) */

    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &fake_q8b_ops;
    host.vendor_ops = q8b_sdhci_vendor_ops();
    host.io_ctx = &env;

    /* sdhci_init executes RESET_ALL; must not deadlock because vendor_reset ACKs PWRCTL */
    assert_eq(sdhci_init(&host), 0);
    assert_eq(env.reset_all_count, 1u);
    assert_true(!env.reset_all_pending_pwrctl);
    assert_true(env.pwrctl_ctl_writes >= 2u); /* RESET_ALL + set_power(3.3V) */

    /* GCC-driven clock (caps base_clk == 0) must succeed via vendor_ops->set_clock */
    assert_eq(sdhci_set_clock(&host, 25000000u), 0);
    uint16_t clk = q8b_r16(&env, SDHCI_CLOCK_CONTROL);
    assert_true((clk & SDHCI_CLOCK_INT_EN) != 0u);
    assert_true((clk & SDHCI_CLOCK_CARD_EN) != 0u);
}

static void test_attach_3v3_cold_pio_and_shutdown(void)
{
    block_device_reset_for_test();
    sd_card_reset_naming_for_test();
    q8b_sdhci__test_reset_state();

    struct fake_q8b_sdhci env;
    init_fake_q8b_env(&env, 200u);

    const struct q8b_sdhci_profile *prof = q8b_sdhci_profile_lookup(1u);
    assert_true(NULL != prof);

    struct sd_card_dev *dev = NULL;
    block_device_t *bdev = NULL;
    assert_eq(q8b_sdhci__test_attach_with_ops(prof, &fake_q8b_ops, &env, &dev, &bdev), 0);
    assert_true(NULL != dev);
    assert_true(NULL != bdev);
    if (!dev || !bdev) return;
    assert_eq(strcmp(bdev->name, "mmca"), 0);
    assert_eq(bdev->boot_source_id, BOOT_Q8B_SDHCI_SOURCE_BASE + 1u);
    assert_eq(env.reset_all_count, 1u);
    assert_eq(env.acmd41_last_arg & (1u << 24), 0u); /* S18R=0 in 3.3V cold init */
    assert_eq(env.cmd11_count, 0u);
    assert_true(sd_card_is_4bit(dev));

    /* Verify PIO read/write through block_device */
    uint8_t buf[512];
    assert_eq(bdev->ops->read(bdev, 2u, 1u, buf), 0);
    assert_eq(memcmp(buf, env.storage + 2u * 512u, 512u), 0);

    uint8_t wbuf[512];
    memset(wbuf, 0xA5, sizeof(wbuf));
    assert_eq(bdev->ops->write(bdev, 3u, 1u, wbuf), 0);
    assert_eq(memcmp(env.storage + 3u * 512u, wbuf, 512u), 0);

    /* Shutdown retires card cleanly without unregistering boot device */
    sd_card_shutdown(dev);
    assert_true(sd_card_is_retired(dev));
    assert_eq(bdev->ops->read(bdev, 0u, 1u, buf), -ENODEV);
}

static void test_attach_1v8_uhs_takeover_preserves_voltage_and_disables_dll(void)
{
    block_device_reset_for_test();
    sd_card_reset_naming_for_test();
    q8b_sdhci__test_reset_state();

    struct fake_q8b_sdhci env;
    init_fake_q8b_env(&env, 200u);

    /* Simulate UEFI leaving SDCC2 in 1.8V SDR104 with DLL/CDR & HC_SELECT_IN_EN active */
    q8b_w16(&env, SDHCI_HOST_CONTROL2,
            (uint16_t)(SDHCI_CTRL2_1V8_SIG | SDHCI_CTRL2_UHS_SDR104));
    q8b_w32(&env, Q8B_SDHCI_CORE_VENDOR_SPEC,
            Q8B_SDHCI_HC_SELECT_IN_EN | Q8B_SDHCI_CORE_CLK_PWRSAVE);
    q8b_w32(&env, Q8B_SDHCI_CORE_DLL_CONFIG,
            Q8B_SDHCI_CORE_DLL_EN | Q8B_SDHCI_CORE_CDR_EN);

    const struct q8b_sdhci_profile *prof = q8b_sdhci_profile_lookup(1u);
    assert_true(NULL != prof);

    struct sd_card_dev *dev = NULL;
    block_device_t *bdev = NULL;
    assert_eq(q8b_sdhci__test_attach_with_ops(prof, &fake_q8b_ops, &env, &dev, &bdev), 0);
    assert_true(NULL != dev);
    assert_true(NULL != bdev);
    if (!dev || !bdev) return;
    assert_eq(bdev->boot_source_id, BOOT_Q8B_SDHCI_SOURCE_BASE + 1u);

    /* Must NOT issue RESET_ALL; must issue CMD|DATA reset only */
    assert_eq(env.reset_all_count, 0u);
    assert_true(env.reset_cmd_data_count >= 1u);

    /* 1.8V signaling and IO pad switch preserved; UHS mode downgraded to SDR12 */
    uint16_t hc2 = q8b_r16(&env, SDHCI_HOST_CONTROL2);
    assert_true((hc2 & SDHCI_CTRL2_1V8_SIG) != 0u);
    assert_eq(hc2 & SDHCI_CTRL2_UHS_MASK, SDHCI_CTRL2_UHS_SDR12);

    uint32_t vspec = q8b_r32(&env, Q8B_SDHCI_CORE_VENDOR_SPEC);
    assert_true((vspec & Q8B_SDHCI_IO_PAD_PWR_SWITCH_EN) != 0u);
    assert_true((vspec & Q8B_SDHCI_IO_PAD_PWR_SWITCH) != 0u);
    assert_eq(vspec & Q8B_SDHCI_HC_SELECT_IN_EN, 0u);

    uint32_t dll = q8b_r32(&env, Q8B_SDHCI_CORE_DLL_CONFIG);
    assert_eq(dll & (Q8B_SDHCI_CORE_DLL_EN | Q8B_SDHCI_CORE_CDR_EN), 0u);

    /* SD Spec §4.2.4: ACMD41 must set S18R=1 and skip CMD11 */
    assert_true((env.acmd41_last_arg & (1u << 24)) != 0u);
    assert_eq(env.cmd11_count, 0u);

    sd_card_shutdown(dev);
}


struct fake_smmu {
    uint32_t s2cr_type;
    uint16_t sid;
};

static int fake_smmu_read32(void *ctx, uint32_t off, uint32_t *out)
{
    struct fake_smmu *s = ctx;
    if (off == Q8B_SMMU_SCR0) {
        *out = Q8B_SMMU_SCR0_USFCFG; /* SMMU enabled, stream match active */
    } else if (off == Q8B_SMMU_IDR0) {
        *out = 16u; /* 16 SMRGs */
    } else if (off == Q8B_SMMU_IDR1) {
        *out = 4u; /* 4 CBs */
    } else if (off == Q8B_SMMU_SMR_BASE) {
        *out = Q8B_SMMU_SMR_VALID | (uint32_t)s->sid;
    } else if (off == Q8B_SMMU_S2CR_BASE) {
        *out = (s->s2cr_type << Q8B_SMMU_S2CR_TYPE_SHIFT);
    } else {
        *out = 0u;
    }
    return 0;
}

static uint8_t s_smmu_test_pages[17][SDHCI_ADMA2_PAGE_SIZE];
static uint32_t s_smmu_alloc_idx;
static uint32_t s_smmu_free_cnt;

static int smmu_test_alloc_page(void *ctx, void **virt_out, uint64_t *phys_out)
{
    (void)ctx;
    if (s_smmu_alloc_idx >= 17u)
        return -ENOMEM;
    uint32_t i = s_smmu_alloc_idx++;
    *virt_out = s_smmu_test_pages[i];
    *phys_out = 0x90000000ULL + (uint64_t)i * 0x1000ULL;
    return 0;
}

static void smmu_test_free_page(void *ctx, void *virt, uint64_t phys)
{
    (void)ctx; (void)virt; (void)phys;
    s_smmu_free_cnt++;
}

static void test_adma2_smmu_gating(void)
{
    struct fake_q8b_sdhci env;
    init_fake_q8b_env(&env, 200u);
    env.regs[SDHCI_CAPABILITIES / 4u] |= SDHCI_CAP_ADMA2 | SDHCI_CAP_64BIT_BUS;

    struct sdhci_host_ops ops = fake_q8b_ops;
    ops.alloc_dma_page = smmu_test_alloc_page;
    ops.free_dma_page = smmu_test_free_page;

    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &ops;
    host.vendor_ops = q8b_sdhci_vendor_ops();
    host.io_ctx = &env;
    assert_eq(sdhci_init(&host), 0);

    const struct q8b_sdhci_profile *base = q8b_sdhci_profile_lookup(1u);
    assert_true(NULL != base);
    struct q8b_sdhci_profile prof = *base;

    struct fake_smmu smmu = {
        .s2cr_type = Q8B_SMMU_S2CR_TYPE_BYPASS,
        .sid = prof.smmu_sid,
    };
    struct q8b_smmu_io smmu_io = { .ctx = &smmu, .read32 = fake_smmu_read32 };

    /* 1. dma_qualified == false -> stays in PIO (-ENOTSUP) */
    prof.dma_qualified = false;
    assert_eq(q8b_sdhci_try_enable_adma2(&prof, &host, true, &smmu_io), -ENOTSUP);
    assert_true(!host.use_adma2);

    /* 2. dma_qualified == true but SMMU not mapped -> stays in PIO (-ENODEV) */
    prof.dma_qualified = true;
    assert_eq(q8b_sdhci_try_enable_adma2(&prof, &host, false, &smmu_io), -ENODEV);
    assert_true(!host.use_adma2);

    /* 3. SMMU S2CR == FAULT -> rejected, stays in PIO */
    smmu.s2cr_type = Q8B_SMMU_S2CR_TYPE_FAULT;
    assert_true(q8b_sdhci_try_enable_adma2(&prof, &host, true, &smmu_io) != 0);
    assert_true(!host.use_adma2);

    /* 4. SMMU S2CR == BYPASS -> ADMA2 enabled cleanly */
    s_smmu_alloc_idx = 0u;
    s_smmu_free_cnt = 0u;
    smmu.s2cr_type = Q8B_SMMU_S2CR_TYPE_BYPASS;
    assert_eq(q8b_sdhci_try_enable_adma2(&prof, &host, true, &smmu_io), 0);
    assert_true(host.use_adma2);
    assert_eq(host.adma_page_count, 16u);

    sdhci_adma2_fini(&host);
    assert_true(!host.use_adma2);
    assert_eq(s_smmu_free_cnt, 17u);
}

int main(void)
{
    test_pwrctl_idempotent_and_combined_ack();
    test_reset_all_interleaves_pwrctl_and_gcc_zero_base_clock();
    test_attach_3v3_cold_pio_and_shutdown();
    test_attach_1v8_uhs_takeover_preserves_voltage_and_disables_dll();
    test_adma2_smmu_gating();
    printf("passed=%d failed=%d\n", __test_stats.passed, __test_stats.failed);
    return __test_stats.failed ? 1 : 0;
}
