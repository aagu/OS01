/* @os01-test
 * id: test_sd_card
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: sd-card
 * scenarios: [driver.storage.sd_card]
 */
#include "test_framework.h"
#include <block/blockdev.h>
#include <driver/sd_card.h>
#include <driver/sdhci.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

void *kmalloc(size_t size) { return calloc(1, size); }
size_t kfree(void *ptr) { free(ptr); return 0; }

#define FAKE_DISK_SECTORS 300u

struct fake_sd_env {
    uint32_t regs[0x100 / 4];
    uint8_t storage[FAKE_DISK_SECTORS * 512u];
    bool is_sdhc;
    bool app_cmd_next;
    uint32_t acmd41_last_arg;
    uint32_t cmd11_count;
    uint32_t cmd12_count;
    uint32_t cmd13_count;
    uint32_t cmd16_count;
    uint32_t reset_all_count;
    uint32_t last_clock_hz;
    uint32_t csd_resp[4];
    uint8_t scr[8];
    uint8_t switch_status[64];
    uint32_t cmd6_count;
    /* Active PIO transfer state */
    bool pio_is_read;
    bool pio_is_scr;
    bool pio_is_switch;
    uint32_t pio_byte_off;
    uint32_t pio_total_bytes;
    uint64_t pio_storage_off;
    uint64_t now;
};

static uint32_t sd_r32(void *ctx, uint32_t off)
{
    struct fake_sd_env *e = ctx;
    if (off == SDHCI_BUFFER_DATA_PORT) {
        uint32_t word = 0u;
        if (e->pio_is_read && e->pio_byte_off < e->pio_total_bytes) {
            if (e->pio_is_scr) {
                memcpy(&word, e->scr + e->pio_byte_off, 4u);
            } else if (e->pio_is_switch) {
                memcpy(&word, e->switch_status + e->pio_byte_off, 4u);
            } else {
                memcpy(&word, e->storage + e->pio_storage_off + e->pio_byte_off, 4u);
            }
            e->pio_byte_off += 4u;
            if (e->pio_byte_off >= e->pio_total_bytes)
                e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_END;
        }
        return word;
    }
    if (off == SDHCI_PRESENT_STATE) {
        uint32_t ps = SDHCI_CARD_PRESENT | SDHCI_DAT0_LINE_LEVEL;
        if (e->pio_byte_off < e->pio_total_bytes)
            ps |= e->pio_is_read ? SDHCI_DATA_AVAILABLE : SDHCI_SPACE_AVAILABLE;
        return ps;
    }
    return e->regs[off / 4u];
}

static uint16_t sd_r16(void *ctx, uint32_t off)
{
    struct fake_sd_env *e = ctx;
    uint32_t v = e->regs[off / 4u];
    return (uint16_t)((v >> ((off & 2u) * 8u)) & 0xFFFFu);
}

static uint8_t sd_r8(void *ctx, uint32_t off)
{
    struct fake_sd_env *e = ctx;
    uint32_t v = e->regs[off / 4u];
    return (uint8_t)((v >> ((off & 3u) * 8u)) & 0xFFu);
}

static void sd_w32(void *ctx, uint32_t off, uint32_t val)
{
    struct fake_sd_env *e = ctx;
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
    e->regs[off / 4u] = val;
}

static void sd_handle_cmd(struct fake_sd_env *e, uint8_t opcode, uint16_t cmd_reg)
{
    uint32_t arg = e->regs[SDHCI_ARGUMENT / 4u];
    uint16_t blk_sz = sd_r16(e, SDHCI_BLOCK_SIZE) & 0x0FFFu;
    uint16_t blk_cnt = sd_r16(e, SDHCI_BLOCK_COUNT);

    e->regs[SDHCI_RESPONSE_0 / 4u] = 0u;
    e->regs[SDHCI_RESPONSE_1 / 4u] = 0u;
    e->regs[SDHCI_RESPONSE_2 / 4u] = 0u;
    e->regs[SDHCI_RESPONSE_3 / 4u] = 0u;
    e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_RESPONSE;

    if (e->app_cmd_next) {
        e->app_cmd_next = false;
        if (opcode == 41u) {
            e->acmd41_last_arg = arg;
            e->regs[SDHCI_RESPONSE_0 / 4u] = (1u << 31) | (e->is_sdhc ? (1u << 30) : 0u);
        } else if (opcode == 51u) {
            e->pio_is_read = true;
            e->pio_is_scr = true;
            e->pio_is_switch = false;
            e->pio_byte_off = 0u;
            e->pio_total_bytes = 8u;
            e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_AVAIL;
        } else if (opcode == 6u) {
            e->regs[SDHCI_RESPONSE_0 / 4u] = 0x00000900u;
        }
        return;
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
    case 55u:
        e->app_cmd_next = true;
        e->regs[SDHCI_RESPONSE_0 / 4u] = 0x00000120u;
        break;
    case 2u:
        e->regs[SDHCI_RESPONSE_0 / 4u] = 0x01020304u;
        break;
    case 3u:
        e->regs[SDHCI_RESPONSE_0 / 4u] = 0xABCD0000u;
        break;
    case 9u:
        e->regs[SDHCI_RESPONSE_0 / 4u] = e->csd_resp[0];
        e->regs[SDHCI_RESPONSE_1 / 4u] = e->csd_resp[1];
        e->regs[SDHCI_RESPONSE_2 / 4u] = e->csd_resp[2];
        e->regs[SDHCI_RESPONSE_3 / 4u] = e->csd_resp[3];
        break;
    case 6u:
        e->cmd6_count++;
        e->pio_is_read = true;
        e->pio_is_scr = false;
        e->pio_is_switch = true;
        e->pio_byte_off = 0u;
        e->pio_total_bytes = 64u;
        e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_AVAIL;
        break;
    case 7u:
        e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_END;
        break;
    case 12u:
        e->cmd12_count++;
        e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_END;
        break;
    case 13u:
        e->cmd13_count++;
        /* READY_FOR_DATA (bit 8) | TRAN state (4 << 9) */
        e->regs[SDHCI_RESPONSE_0 / 4u] = (1u << 8) | (4u << 9);
        break;
    case 16u:
        e->cmd16_count++;
        break;
    case 17u:
    case 18u:
        e->pio_is_read = true;
        e->pio_is_scr = false;
        e->pio_is_switch = false;
        e->pio_byte_off = 0u;
        e->pio_total_bytes = (uint32_t)blk_sz * (uint32_t)blk_cnt;
        e->pio_storage_off = e->is_sdhc ? ((uint64_t)arg * 512ULL) : (uint64_t)arg;
        e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_DATA_AVAIL;
        break;
    case 24u:
    case 25u:
        e->pio_is_read = false;
        e->pio_is_scr = false;
        e->pio_is_switch = false;
        e->pio_byte_off = 0u;
        e->pio_total_bytes = (uint32_t)blk_sz * (uint32_t)blk_cnt;
        e->pio_storage_off = e->is_sdhc ? ((uint64_t)arg * 512ULL) : (uint64_t)arg;
        e->regs[SDHCI_INT_STATUS / 4u] |= SDHCI_INT_SPACE_AVAIL;
        break;
    default:
        break;
    }
    (void)cmd_reg;
}

static void sd_w16(void *ctx, uint32_t off, uint16_t val)
{
    struct fake_sd_env *e = ctx;
    uint32_t shift = (off & 2u) * 8u;
    e->regs[off / 4u] = (e->regs[off / 4u] & ~(0xFFFFu << shift)) | ((uint32_t)val << shift);

    if (off == SDHCI_CLOCK_CONTROL && (val & SDHCI_CLOCK_INT_EN) != 0u) {
        uint16_t stable = (uint16_t)(val | SDHCI_CLOCK_INT_STABLE);
        e->regs[off / 4u] = (e->regs[off / 4u] & ~(0xFFFFu << shift)) | ((uint32_t)stable << shift);
    } else if (off == SDHCI_COMMAND) {
        uint8_t opcode = (uint8_t)((val >> 8) & 0x3Fu);
        sd_handle_cmd(e, opcode, val);
    }
}

static void sd_w8(void *ctx, uint32_t off, uint8_t val)
{
    struct fake_sd_env *e = ctx;
    if (off == SDHCI_SOFTWARE_RESET) {
        if ((val & SDHCI_RESET_ALL) != 0u)
            e->reset_all_count++;
        return;
    }
    uint32_t shift = (off & 3u) * 8u;
    e->regs[off / 4u] = (e->regs[off / 4u] & ~(0xFFu << shift)) | ((uint32_t)val << shift);
}

static void sd_udelay(void *ctx, uint32_t us)
{
    struct fake_sd_env *e = ctx;
    e->now += (us >= 1000u) ? (us / 1000u) : 1u;
}

static uint64_t sd_now_ms(void *ctx)
{
    struct fake_sd_env *e = ctx;
    return e->now;
}

static const struct sdhci_host_ops sd_fake_ops = {
    .read8 = sd_r8,
    .read16 = sd_r16,
    .read32 = sd_r32,
    .write8 = sd_w8,
    .write16 = sd_w16,
    .write32 = sd_w32,
    .udelay = sd_udelay,
    .now_ms = sd_now_ms,
};

static int sd_vendor_set_clock(struct sdhci_host *host, uint32_t freq_hz)
{
    struct fake_sd_env *e = host->io_ctx;
    e->last_clock_hz = freq_hz;
    return 0;
}

static const struct sdhci_vendor_ops sd_fake_vendor = {
    .set_clock = sd_vendor_set_clock,
};

static void init_env_sdhc(struct fake_sd_env *e, uint32_t c_size)
{
    memset(e, 0, sizeof(*e));
    e->is_sdhc = true;
    /* Shifted R2 CSD v2.0: csd_structure=1 at resp[3][23:22], c_size at resp[1][29:8] */
    e->csd_resp[3] = (1u << 22);
    e->csd_resp[1] = (c_size & 0x3FFFFFu) << 8;
    /* SCR byte 1 bit 2 = 4-bit bus supported */
    e->scr[1] = 0x05u;
    for (uint32_t i = 0; i < sizeof(e->storage); i++)
        e->storage[i] = (uint8_t)((i * 13u + 7u) & 0xFFu);
}

static void test_sdhc_attach_io_chunking_and_shutdown(void)
{
    block_device_reset_for_test();
    sd_card_reset_naming_for_test();

    struct fake_sd_env env;
    /* C_SIZE = 1023 -> (1023 + 1) * 1024 = 1,048,576 sectors (512 MiB) */
    init_env_sdhc(&env, 1023u);

    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &sd_fake_ops;
    host.vendor_ops = &sd_fake_vendor;
    host.io_ctx = &env;

    struct sd_card_config cfg = {
        .boot_source_id = 0x101u,
        .work_clock_hz = 25000000u,
        .takeover_1v8 = true,
    };
    struct sd_card_dev *dev = NULL;
    block_device_t *bdev = NULL;
    assert_eq(sd_card_attach(&host, &cfg, &dev, &bdev), 0);
    assert_true(dev != NULL && bdev != NULL);
    assert_true(strcmp(bdev->name, "mmca") == 0);
    assert_eq(bdev->boot_source_id, 0x101u);
    assert_eq(bdev->sector_size, 512u);
    assert_eq(bdev->sector_count, 1048576ULL);
    assert_eq(sd_card_rca(dev), 0xABCDu);
    assert_true(sd_card_is_high_capacity(dev));
    assert_true(sd_card_is_4bit(dev));
    assert_eq(env.reset_all_count, 0u);
    assert_eq(env.cmd11_count, 0u);
    assert_true((env.acmd41_last_arg & (1u << 24)) != 0u); /* S18R=1 */
    assert_eq(env.last_clock_hz, 25000000u);

    /* Multi-block read spanning >128 sectors (150 sectors = 128 + 22) into unaligned buf */
    static uint8_t read_raw[150u * 512u + 4u];
    uint8_t *rbuf = read_raw + 3;
    assert_eq(bdev->ops->read(bdev, 10u, 150u, rbuf), 0);
    assert_true(memcmp(rbuf, env.storage + 10u * 512u, 150u * 512u) == 0);
    assert_eq(env.cmd12_count, 2u); /* Two multi-block chunks -> 2 CMD12 */

    /* Multi-block write + CMD13 ready poll */
    static uint8_t write_buf[4u * 512u];
    for (uint32_t i = 0; i < sizeof(write_buf); i++)
        write_buf[i] = (uint8_t)(0xA5u ^ (i & 0xFFu));
    uint32_t prev_cmd13 = env.cmd13_count;
    assert_eq(bdev->ops->write(bdev, 20u, 4u, write_buf), 0);
    assert_true(env.cmd13_count > prev_cmd13);
    assert_true(memcmp(env.storage + 20u * 512u, write_buf, sizeof(write_buf)) == 0);

    /* Out-of-bounds checks */
    assert_eq(bdev->ops->read(bdev, bdev->sector_count, 1u, rbuf), -EINVAL);
    assert_eq(bdev->ops->read(bdev, bdev->sector_count - 2u, 3u, rbuf), -EINVAL);

    /* Shutdown retires device and rejects further I/O with -ENODEV */
    sd_card_shutdown(dev);
    assert_true(sd_card_is_retired(dev));
    assert_eq(bdev->ops->read(bdev, 0u, 1u, rbuf), -ENODEV);
    assert_eq(bdev->ops->write(bdev, 0u, 1u, write_buf), -ENODEV);
    assert_eq(bdev->ops->flush(bdev), -ENODEV);
}

static void test_sdsc_csd_v1_and_naming(void)
{
    struct fake_sd_env env;
    memset(&env, 0, sizeof(env));
    env.is_sdhc = false;
    /* CSD v1.0: csd_structure=0, READ_BL_LEN=9 (512B), C_SIZE=199, C_SIZE_MULT=2 (mult=16)
     * blocknr = (199 + 1) * 16 = 3200 sectors (1.6 MiB). */
    uint32_t c_size = 199u;
    env.csd_resp[3] = 0u;
    env.csd_resp[2] = (9u << 8) | ((c_size >> 10) & 0x3u);
    env.csd_resp[1] = ((c_size & 0x3FFu) << 22) | (2u << 7);

    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &sd_fake_ops;
    host.vendor_ops = &sd_fake_vendor;
    host.io_ctx = &env;

    struct sd_card_config cfg = {
        .boot_source_id = 0u,
        .work_clock_hz = 25000000u,
        .takeover_1v8 = false,
    };
    struct sd_card_dev *dev = NULL;
    block_device_t *bdev = NULL;
    assert_eq(sd_card_attach(&host, &cfg, &dev, &bdev), 0);
    assert_true(strcmp(bdev->name, "mmcb") == 0);
    assert_eq(bdev->sector_count, 3200ULL);
    assert_true(!sd_card_is_high_capacity(dev));
    assert_eq(env.cmd16_count, 1u);
    assert_eq(env.reset_all_count, 1u);
}

static void test_sdhc_high_speed_cmd6_switch_and_fallback(void)
{
    block_device_reset_for_test();
    sd_card_reset_naming_for_test();

    /* Case 1: Card & host support High Speed -> CMD6 Check + Switch -> 50 MHz + HISPD=1 */
    struct fake_sd_env env;
    init_env_sdhc(&env, 1023u);
    env.regs[SDHCI_CAPABILITIES / 4u] = SDHCI_CAP_HIGHSPEED;
    env.scr[0] = 0x02u; /* SD_SPEC = 2 (SD 2.00+) */
    env.switch_status[13] = (1u << 1); /* Group 1 supports Function 1 (HS) */
    env.switch_status[16] = 0x01u;     /* Function 1 selected/switched */

    struct sdhci_host host;
    memset(&host, 0, sizeof(host));
    host.ops = &sd_fake_ops;
    host.vendor_ops = &sd_fake_vendor;
    host.io_ctx = &env;

    struct sd_card_config cfg = {
        .boot_source_id = 0x101u,
        .work_clock_hz = SD_CARD_HIGH_SPEED_HZ,
        .takeover_1v8 = false,
    };
    struct sd_card_dev *dev = NULL;
    block_device_t *bdev = NULL;
    assert_eq(sd_card_attach(&host, &cfg, &dev, &bdev), 0);
    assert_eq(env.cmd6_count, 2u); /* Check + Switch */
    assert_true(sd_card_is_high_speed(dev));
    assert_true(host.high_speed);
    assert_true((sd_r8(&env, SDHCI_HOST_CONTROL) & SDHCI_CTRL_HISPD) != 0u);
    assert_eq(env.last_clock_hz, SD_CARD_HIGH_SPEED_HZ);

    /* Case 2: Card does not report HS in CMD6 Check -> stays cleanly at 25 MHz DS */
    struct fake_sd_env env2;
    init_env_sdhc(&env2, 1023u);
    env2.regs[SDHCI_CAPABILITIES / 4u] = SDHCI_CAP_HIGHSPEED;
    env2.scr[0] = 0x02u;
    env2.switch_status[13] = 0x01u; /* Only Function 0 (Default Speed) */
    env2.switch_status[16] = 0x00u;

    struct sdhci_host host2;
    memset(&host2, 0, sizeof(host2));
    host2.ops = &sd_fake_ops;
    host2.vendor_ops = &sd_fake_vendor;
    host2.io_ctx = &env2;

    struct sd_card_dev *dev2 = NULL;
    block_device_t *bdev2 = NULL;
    assert_eq(sd_card_attach(&host2, &cfg, &dev2, &bdev2), 0);
    assert_eq(env2.cmd6_count, 1u); /* Check only, no Switch */
    assert_true(!sd_card_is_high_speed(dev2));
    assert_true(!host2.high_speed);
    assert_true((sd_r8(&env2, SDHCI_HOST_CONTROL) & SDHCI_CTRL_HISPD) == 0u);
    assert_eq(env2.last_clock_hz, SD_CARD_DEFAULT_WORK_HZ);
}

int main(void)
{
    test_sdhc_attach_io_chunking_and_shutdown();
    test_sdsc_csd_v1_and_naming();
    test_sdhc_high_speed_cmd6_switch_and_fallback();
    printf("passed=%d failed=%d\n", __test_stats.passed, __test_stats.failed); return __test_stats.failed ? 1 : 0;
}
