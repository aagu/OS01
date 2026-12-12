/* kernel/driver/sd_card.c — Architecture-neutral SD memory card protocol & block_device driver */
#include <driver/sd_card.h>
#include <block/blockdev.h>
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sync/mutex.h>

#ifndef OS01_HOST_TEST
#include <fs/vfs.h>
#include <memory/slab.h>
#endif

/* SD Physical Layer Simplified Specification commands */
#define SD_CMD_GO_IDLE_STATE      0u
#define SD_CMD_ALL_SEND_CID       2u
#define SD_CMD_SEND_RELATIVE_ADDR 3u
#define SD_CMD_SWITCH_FUNC        6u
#define SD_CMD_SELECT_CARD        7u
#define SD_CMD_SEND_IF_COND       8u
#define SD_CMD_SEND_CSD           9u
#define SD_CMD_STOP_TRANSMISSION  12u
#define SD_CMD_SEND_STATUS        13u
#define SD_CMD_SET_BLOCKLEN       16u
#define SD_CMD_READ_SINGLE_BLOCK  17u
#define SD_CMD_READ_MULTIPLE_BLK  18u
#define SD_CMD_WRITE_BLOCK        24u
#define SD_CMD_WRITE_MULTIPLE_BLK 25u
#define SD_CMD_APP_CMD            55u

/* Application-specific commands (preceded by CMD55) */
#define SD_ACMD_SET_BUS_WIDTH     6u
#define SD_ACMD_SD_SEND_OP_COND   41u
#define SD_ACMD_SEND_SCR          51u

/* OCR bits */
#define SD_OCR_BUSY               (1u << 31)
#define SD_OCR_CCS                (1u << 30)
#define SD_OCR_S18A               (1u << 24)
#define SD_OCR_3V2_3V3            (1u << 20)
#define SD_OCR_3V3_3V4            (1u << 21)

/* R1 Card Status bits */
#define SD_R1_READY_FOR_DATA      (1u << 8)
#define SD_R1_STATE_SHIFT         9u
#define SD_R1_STATE_MASK          0x0Fu
#define SD_R1_STATE_TRAN          4u
#define SD_R1_ERROR_MASK          0xFDF98008u

#define SD_ACMD41_RETRIES         200u
#define SD_STATUS_TIMEOUT_MS      2500u
#define SD_STATUS_MAX_ITERS       50000u
#define SD_STATUS_POLL_STEP_US    50u

struct sd_card_dev {
    struct sdhci_host *host;
    block_device_t *bdev;
    mutex_t io_lock;
    uint64_t sector_count;
    uint32_t ocr;
    uint32_t cid[4];
    uint32_t csd[4];
    uint16_t rca;
    bool high_capacity;
    bool bus_4bit;
    bool high_speed;
    bool retired;
    char name[BLOCKDEV_NAME_MAX];
    uint8_t scr_buf[8];
    uint8_t switch_status[64];
};

static uint32_t s_sd_disk_counter = 0u;

#ifdef OS01_HOST_TEST
void sd_card_reset_naming_for_test(void)
{
    s_sd_disk_counter = 0u;
}
#endif

static int sd_send_app_cmd(struct sdhci_host *host, uint16_t rca,
                           struct sdhci_cmd *acmd, struct sdhci_data *data)
{
    struct sdhci_cmd cmd55;
    memset(&cmd55, 0, sizeof(cmd55));
    cmd55.opcode = SD_CMD_APP_CMD;
    cmd55.arg = ((uint32_t)rca) << 16;
    cmd55.flags = SDHCI_CMD_FLAG_RESP_R1;

    int rc = sdhci_send_cmd(host, &cmd55, NULL);
    if (rc != 0)
        return rc;

    return sdhci_send_cmd(host, acmd, data);
}

static int sd_wait_card_ready(struct sd_card_dev *dev)
{
    struct sdhci_cmd cmd;
    uint64_t start_ms = dev->host->ops->now_ms
                            ? dev->host->ops->now_ms(dev->host->io_ctx)
                            : 0u;
    for (uint32_t i = 0; i < SD_STATUS_MAX_ITERS; i++) {
        memset(&cmd, 0, sizeof(cmd));
        cmd.opcode = SD_CMD_SEND_STATUS;
        cmd.arg = ((uint32_t)dev->rca) << 16;
        cmd.flags = SDHCI_CMD_FLAG_RESP_R1;

        int rc = sdhci_send_cmd(dev->host, &cmd, NULL);
        if (rc != 0)
            return rc;

        uint32_t st = cmd.resp[0];
        uint32_t state = (st >> SD_R1_STATE_SHIFT) & SD_R1_STATE_MASK;
        if ((st & SD_R1_READY_FOR_DATA) != 0u && state == SD_R1_STATE_TRAN)
            return 0;

        if (dev->host->ops->now_ms) {
            uint64_t now = dev->host->ops->now_ms(dev->host->io_ctx);
            if (now >= start_ms && (now - start_ms) >= (uint64_t)SD_STATUS_TIMEOUT_MS)
                return -ETIMEDOUT;
        }

        if (dev->host->ops->yield)
            dev->host->ops->yield(dev->host->io_ctx);
        if (dev->host->ops->udelay)
            dev->host->ops->udelay(dev->host->io_ctx, SD_STATUS_POLL_STEP_US);
    }
    return -ETIMEDOUT;
}

static int sd_send_stop_transmission(struct sd_card_dev *dev)
{
    struct sdhci_cmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.opcode = SD_CMD_STOP_TRANSMISSION;
    cmd.arg = 0u;
    cmd.flags = SDHCI_CMD_FLAG_RESP_R1B;
    return sdhci_send_cmd(dev->host, &cmd, NULL);
}

static int sd_decode_csd_sectors(const uint32_t resp[4], uint64_t *sectors_out)
{
    /* SDHCI strips CRC7 and right-shifts the 128-bit R2 response by 8 bits.
     * CSD[127:126] -> resp[3] bits [23:22]. */
    uint32_t csd_structure = (resp[3] >> 22) & 0x3u;

    if (csd_structure == 1u) {
        /* CSD Version 2.0 (SDHC / SDXC):
         * C_SIZE is CSD[69:48] -> resp[1] bits [29:8] (22 bits).
         * Capacity = (C_SIZE + 1) * 512 KiB = (C_SIZE + 1) * 1024 sectors. */
        uint32_t c_size = (resp[1] >> 8) & 0x3FFFFFu;
        *sectors_out = ((uint64_t)c_size + 1ULL) * 1024ULL;
        return 0;
    }

    if (csd_structure == 0u) {
        /* CSD Version 1.0 (SDSC):
         * READ_BL_LEN is CSD[83:80] -> resp[2] bits [11:8]
         * C_SIZE is CSD[73:62] -> (resp[2][1:0] << 10) | resp[1][31:22]
         * C_SIZE_MULT is CSD[49:47] -> resp[1] bits [9:7] */
        uint32_t read_bl_len = (resp[2] >> 8) & 0xFu;
        uint32_t c_size = ((resp[2] & 0x3u) << 10) | ((resp[1] >> 22) & 0x3FFu);
        uint32_t c_size_mult = (resp[1] >> 7) & 0x7u;

        if (read_bl_len < 9u || read_bl_len > 11u)
            return -EINVAL;

        uint64_t mult = 1ULL << (c_size_mult + 2u);
        uint64_t blocknr = ((uint64_t)c_size + 1ULL) * mult;
        uint64_t bytes = blocknr << read_bl_len;
        *sectors_out = bytes / SD_CARD_SECTOR_SIZE;
        return (*sectors_out > 0u) ? 0 : -EINVAL;
    }

    return -ENOTSUP;
}

static int sd_check_io_bounds(const struct sd_card_dev *dev, uint64_t lba,
                              uint32_t count)
{
    if (lba >= dev->sector_count || (uint64_t)count > dev->sector_count - lba)
        return -EINVAL;
    if (dev->high_capacity) {
        if (lba > (uint64_t)UINT32_MAX ||
            (uint64_t)count > (uint64_t)UINT32_MAX - lba + 1ULL)
            return -EINVAL;
    } else {
        uint64_t max_lba = (uint64_t)UINT32_MAX / SD_CARD_SECTOR_SIZE;
        if (lba > max_lba || (uint64_t)count > max_lba - lba + 1ULL)
            return -EINVAL;
    }
    return 0;
}

static int sd_card_read(block_device_t *bdev, uint64_t lba, uint32_t count,
                        void *buffer)
{
    if (!bdev || !bdev->private_data)
        return -EINVAL;
    if (count == 0u)
        return 0;
    if (!buffer)
        return -EINVAL;

    struct sd_card_dev *dev = bdev->private_data;
    int rc = sd_check_io_bounds(dev, lba, count);
    if (rc != 0)
        return rc;

#ifndef OS01_HOST_TEST
    bool locked = vfs_sched_ready();
    if (locked)
        mutex_lock(&dev->io_lock);
#else
    mutex_lock(&dev->io_lock);
#endif

    if (dev->retired) {
        rc = -ENODEV;
        goto out;
    }

    uint8_t *dst = (uint8_t *)buffer;
    uint64_t cur_lba = lba;
    uint32_t rem = count;

    while (rem > 0u) {
        uint32_t chunk = (rem > SDHCI_MAX_BLOCKS_PER_XFER)
                             ? SDHCI_MAX_BLOCKS_PER_XFER
                             : rem;
        struct sdhci_cmd cmd;
        struct sdhci_data data;
        memset(&cmd, 0, sizeof(cmd));
        memset(&data, 0, sizeof(data));

        cmd.opcode = (chunk == 1u) ? SD_CMD_READ_SINGLE_BLOCK
                                   : SD_CMD_READ_MULTIPLE_BLK;
        cmd.arg = dev->high_capacity
                      ? (uint32_t)cur_lba
                      : (uint32_t)(cur_lba * SD_CARD_SECTOR_SIZE);
        cmd.flags = SDHCI_CMD_FLAG_RESP_R1;

        data.buf = dst;
        data.block_size = SD_CARD_SECTOR_SIZE;
        data.block_count = chunk;
        data.flags = SDHCI_DATA_READ;

        rc = sdhci_send_cmd(dev->host, &cmd, &data);
        if (chunk > 1u) {
            int stop_rc = sd_send_stop_transmission(dev);
            if (rc == 0 && stop_rc != 0)
                rc = stop_rc;
        }
        if (rc != 0)
            goto out;

        dst += (size_t)chunk * SD_CARD_SECTOR_SIZE;
        cur_lba += chunk;
        rem -= chunk;
    }

out:
#ifndef OS01_HOST_TEST
    if (locked)
        mutex_unlock(&dev->io_lock);
#else
    mutex_unlock(&dev->io_lock);
#endif
    return rc;
}

static int sd_card_write(block_device_t *bdev, uint64_t lba, uint32_t count,
                         const void *buffer)
{
    if (!bdev || !bdev->private_data)
        return -EINVAL;
    if (count == 0u)
        return 0;
    if (!buffer)
        return -EINVAL;

    struct sd_card_dev *dev = bdev->private_data;
    int rc = sd_check_io_bounds(dev, lba, count);
    if (rc != 0)
        return rc;

#ifndef OS01_HOST_TEST
    bool locked = vfs_sched_ready();
    if (locked)
        mutex_lock(&dev->io_lock);
#else
    mutex_lock(&dev->io_lock);
#endif

    if (dev->retired) {
        rc = -ENODEV;
        goto out;
    }

    const uint8_t *src = (const uint8_t *)buffer;
    uint64_t cur_lba = lba;
    uint32_t rem = count;

    while (rem > 0u) {
        uint32_t chunk = (rem > SDHCI_MAX_BLOCKS_PER_XFER)
                             ? SDHCI_MAX_BLOCKS_PER_XFER
                             : rem;
        struct sdhci_cmd cmd;
        struct sdhci_data data;
        memset(&cmd, 0, sizeof(cmd));
        memset(&data, 0, sizeof(data));

        cmd.opcode = (chunk == 1u) ? SD_CMD_WRITE_BLOCK
                                   : SD_CMD_WRITE_MULTIPLE_BLK;
        cmd.arg = dev->high_capacity
                      ? (uint32_t)cur_lba
                      : (uint32_t)(cur_lba * SD_CARD_SECTOR_SIZE);
        cmd.flags = SDHCI_CMD_FLAG_RESP_R1;

        data.buf = (uint8_t *)(uintptr_t)src;
        data.block_size = SD_CARD_SECTOR_SIZE;
        data.block_count = chunk;
        data.flags = SDHCI_DATA_WRITE;

        rc = sdhci_send_cmd(dev->host, &cmd, &data);
        if (chunk > 1u) {
            int stop_rc = sd_send_stop_transmission(dev);
            if (rc == 0 && stop_rc != 0)
                rc = stop_rc;
        }
        if (rc != 0)
            goto out;

        rc = sd_wait_card_ready(dev);
        if (rc != 0)
            goto out;

        src += (size_t)chunk * SD_CARD_SECTOR_SIZE;
        cur_lba += chunk;
        rem -= chunk;
    }

out:
#ifndef OS01_HOST_TEST
    if (locked)
        mutex_unlock(&dev->io_lock);
#else
    mutex_unlock(&dev->io_lock);
#endif
    return rc;
}

static int sd_card_flush(block_device_t *bdev)
{
    if (!bdev || !bdev->private_data)
        return -EINVAL;

    struct sd_card_dev *dev = bdev->private_data;

#ifndef OS01_HOST_TEST
    bool locked = vfs_sched_ready();
    if (locked)
        mutex_lock(&dev->io_lock);
#else
    mutex_lock(&dev->io_lock);
#endif

    int rc = dev->retired ? -ENODEV : sd_wait_card_ready(dev);

#ifndef OS01_HOST_TEST
    if (locked)
        mutex_unlock(&dev->io_lock);
#else
    mutex_unlock(&dev->io_lock);
#endif
    return rc;
}

static const struct block_device_ops sd_card_ops = {
    .read = sd_card_read,
    .write = sd_card_write,
    .flush = sd_card_flush,
};

static int sd_identify_card(struct sd_card_dev *dev,
                            const struct sd_card_config *cfg)
{
    struct sdhci_host *host = dev->host;
    struct sdhci_cmd cmd;

    /* 1. Identification clock (400 kHz) */
    int rc = sdhci_set_clock(host, SD_CARD_INIT_CLOCK_HZ);
    if (rc != 0)
        return rc;

    /* 2. CMD0: GO_IDLE_STATE */
    memset(&cmd, 0, sizeof(cmd));
    cmd.opcode = SD_CMD_GO_IDLE_STATE;
    cmd.arg = 0u;
    cmd.flags = SDHCI_CMD_FLAG_RESP_NONE;
    rc = sdhci_send_cmd(host, &cmd, NULL);
    if (rc != 0)
        return rc;

    /* 3. CMD8: SEND_IF_COND (VHS=0x1 2.7-3.6V, check pattern=0xAA) */
    bool v2_card = false;
    memset(&cmd, 0, sizeof(cmd));
    cmd.opcode = SD_CMD_SEND_IF_COND;
    cmd.arg = 0x000001AAu;
    cmd.flags = SDHCI_CMD_FLAG_RESP_R7;
    rc = sdhci_send_cmd(host, &cmd, NULL);
    if (rc == 0) {
        if ((cmd.resp[0] & 0xFFFu) != 0x1AAu)
            return -EIO;
        v2_card = true;
    } else if (rc != -ETIMEDOUT) {
        return rc;
    }

    /* 4. ACMD41: SD_SEND_OP_COND
     * In 1.8V gentle takeover mode (SD Spec §4.2.4), pass S18R=1 and skip CMD11. */
    uint32_t acmd41_arg = SD_OCR_3V2_3V3 | SD_OCR_3V3_3V4;
    if (v2_card)
        acmd41_arg |= SD_OCR_CCS;
    if (cfg->takeover_1v8)
        acmd41_arg |= SD_OCR_S18A;

    bool ready = false;
    for (uint32_t i = 0; i < SD_ACMD41_RETRIES; i++) {
        memset(&cmd, 0, sizeof(cmd));
        cmd.opcode = SD_ACMD_SD_SEND_OP_COND;
        cmd.arg = acmd41_arg;
        cmd.flags = SDHCI_CMD_FLAG_RESP_R3;

        rc = sd_send_app_cmd(host, 0u, &cmd, NULL);
        if (rc != 0)
            return rc;

        if ((cmd.resp[0] & SD_OCR_BUSY) != 0u) {
            dev->ocr = cmd.resp[0];
            dev->high_capacity = (dev->ocr & SD_OCR_CCS) != 0u;
            ready = true;
            break;
        }
        if (host->ops->udelay)
            host->ops->udelay(host->io_ctx, 5000u);
    }
    if (!ready)
        return -ETIMEDOUT;

    /* 5. CMD2: ALL_SEND_CID */
    memset(&cmd, 0, sizeof(cmd));
    cmd.opcode = SD_CMD_ALL_SEND_CID;
    cmd.arg = 0u;
    cmd.flags = SDHCI_CMD_FLAG_RESP_R2;
    rc = sdhci_send_cmd(host, &cmd, NULL);
    if (rc != 0)
        return rc;
    memcpy(dev->cid, cmd.resp, sizeof(dev->cid));

    /* 6. CMD3: SEND_RELATIVE_ADDR */
    memset(&cmd, 0, sizeof(cmd));
    cmd.opcode = SD_CMD_SEND_RELATIVE_ADDR;
    cmd.arg = 0u;
    cmd.flags = SDHCI_CMD_FLAG_RESP_R6;
    rc = sdhci_send_cmd(host, &cmd, NULL);
    if (rc != 0)
        return rc;
    dev->rca = (uint16_t)(cmd.resp[0] >> 16);
    if (dev->rca == 0u)
        return -EIO;

    /* 7. CMD9: SEND_CSD */
    memset(&cmd, 0, sizeof(cmd));
    cmd.opcode = SD_CMD_SEND_CSD;
    cmd.arg = ((uint32_t)dev->rca) << 16;
    cmd.flags = SDHCI_CMD_FLAG_RESP_R2;
    rc = sdhci_send_cmd(host, &cmd, NULL);
    if (rc != 0)
        return rc;
    memcpy(dev->csd, cmd.resp, sizeof(dev->csd));

    rc = sd_decode_csd_sectors(dev->csd, &dev->sector_count);
    if (rc != 0)
        return rc;

    /* 8. CMD7: SELECT_CARD (R1b) */
    memset(&cmd, 0, sizeof(cmd));
    cmd.opcode = SD_CMD_SELECT_CARD;
    cmd.arg = ((uint32_t)dev->rca) << 16;
    cmd.flags = SDHCI_CMD_FLAG_RESP_R1B;
    rc = sdhci_send_cmd(host, &cmd, NULL);
    if (rc != 0)
        return rc;

    /* 9. CMD16: SET_BLOCKLEN(512) for SDSC */
    if (!dev->high_capacity) {
        memset(&cmd, 0, sizeof(cmd));
        cmd.opcode = SD_CMD_SET_BLOCKLEN;
        cmd.arg = SD_CARD_SECTOR_SIZE;
        cmd.flags = SDHCI_CMD_FLAG_RESP_R1;
        rc = sdhci_send_cmd(host, &cmd, NULL);
        if (rc != 0)
            return rc;
    }

    /* 10. ACMD51: SEND_SCR (8 bytes) -> check 4-bit bus support */
    memset(&cmd, 0, sizeof(cmd));
    cmd.opcode = SD_ACMD_SEND_SCR;
    cmd.arg = 0u;
    cmd.flags = SDHCI_CMD_FLAG_RESP_R1;

    struct sdhci_data scr_data;
    memset(&scr_data, 0, sizeof(scr_data));
    scr_data.buf = dev->scr_buf;
    scr_data.block_size = 8u;
    scr_data.block_count = 1u;
    scr_data.flags = SDHCI_DATA_READ;

    bool scr_valid = false;
    if (sd_send_app_cmd(host, dev->rca, &cmd, &scr_data) == 0) {
        scr_valid = true;
        /* SCR[51:48] is SD_BUS_WIDTHS -> byte 1 low nibble; bit 2 = 4-bit */
        if ((dev->scr_buf[1] & 0x04u) != 0u) {
            memset(&cmd, 0, sizeof(cmd));
            cmd.opcode = SD_ACMD_SET_BUS_WIDTH;
            cmd.arg = 2u; /* 4-bit */
            cmd.flags = SDHCI_CMD_FLAG_RESP_R1;
            if (sd_send_app_cmd(host, dev->rca, &cmd, NULL) == 0 &&
                sdhci_set_bus_width(host, 4u) == 0) {
                dev->bus_4bit = true;
            }
        }
    }

    /* 11. Raise to Default Speed clock (up to 25 MHz) before CMD6 negotiation */
    uint32_t target_hz = cfg->work_clock_hz ? cfg->work_clock_hz : SD_CARD_DEFAULT_WORK_HZ;
    uint32_t ds_hz = (target_hz > SD_CARD_DEFAULT_WORK_HZ)
                         ? SD_CARD_DEFAULT_WORK_HZ
                         : target_hz;
    rc = sdhci_set_clock(host, ds_hz);
    if (rc != 0)
        return rc;

    /* 12. Optional CMD6 SWITCH_FUNC probe + switch to High Speed (50 MHz) */
    if (target_hz > SD_CARD_DEFAULT_WORK_HZ &&
        scr_valid &&
        (dev->scr_buf[0] & 0x0Fu) >= 1u &&
        (host->caps_lo & SDHCI_CAP_HIGHSPEED) != 0u) {
        struct sdhci_data sw_data;
        memset(&cmd, 0, sizeof(cmd));
        memset(&sw_data, 0, sizeof(sw_data));
        cmd.opcode = SD_CMD_SWITCH_FUNC;
        cmd.arg = 0x00FFFFF1u; /* Mode 0 (Check), Group 1 = High Speed */
        cmd.flags = SDHCI_CMD_FLAG_RESP_R1;
        sw_data.buf = dev->switch_status;
        sw_data.block_size = 64u;
        sw_data.block_count = 1u;
        sw_data.flags = SDHCI_DATA_READ;

        if (sdhci_send_cmd(host, &cmd, &sw_data) == 0 &&
            (dev->switch_status[13] & (1u << 1)) != 0u &&
            (dev->switch_status[16] & 0x0Fu) == 1u) {
            memset(&cmd, 0, sizeof(cmd));
            memset(&sw_data, 0, sizeof(sw_data));
            cmd.opcode = SD_CMD_SWITCH_FUNC;
            cmd.arg = 0x80FFFFF1u; /* Mode 1 (Switch), Group 1 = High Speed */
            cmd.flags = SDHCI_CMD_FLAG_RESP_R1;
            sw_data.buf = dev->switch_status;
            sw_data.block_size = 64u;
            sw_data.block_count = 1u;
            sw_data.flags = SDHCI_DATA_READ;

            if (sdhci_send_cmd(host, &cmd, &sw_data) == 0 &&
                (dev->switch_status[16] & 0x0Fu) == 1u) {
                if (sdhci_set_high_speed(host, true) == 0 &&
                    sdhci_set_clock(host, target_hz) == 0) {
                    dev->high_speed = true;
                } else {
                    (void)sdhci_set_high_speed(host, false);
                    (void)sdhci_set_clock(host, ds_hz);
                }
            }
        }
    }

    return 0;
}

int sd_card_attach(struct sdhci_host *host, const struct sd_card_config *cfg,
                   struct sd_card_dev **dev_out, block_device_t **bdev_out)
{
    if (dev_out)
        *dev_out = NULL;
    if (bdev_out)
        *bdev_out = NULL;

    if (!host || !cfg)
        return -EINVAL;
    if (!sdhci_card_present(host))
        return -ENODEV;
    if (s_sd_disk_counter >= SD_CARD_MAX_DISKS)
        return -ENOSPC;

    struct sd_card_dev *dev = kmalloc(sizeof(*dev));
    if (!dev)
        return -ENOMEM;
    memset(dev, 0, sizeof(*dev));

    dev->host = host;
    mutex_init(&dev->io_lock);

    host->takeover_1v8 = cfg->takeover_1v8;
    int rc = sdhci_init(host);
    if (rc != 0) {
        kfree(dev);
        return rc;
    }

    rc = sd_identify_card(dev, cfg);
    if (rc != 0) {
        kfree(dev);
        return rc;
    }

    uint32_t idx = s_sd_disk_counter;
    dev->name[0] = 'm';
    dev->name[1] = 'm';
    dev->name[2] = 'c';
    dev->name[3] = (char)('a' + idx);
    dev->name[4] = '\0';

    struct block_device_desc desc = {
        .name = dev->name,
        .sector_count = dev->sector_count,
        .sector_size = SD_CARD_SECTOR_SIZE,
        .ops = &sd_card_ops,
        .private_data = dev,
        .parent = NULL,
        .kind = BLOCK_DISK,
        .boot_source_id = cfg->boot_source_id,
    };

    block_device_t *bdev = NULL;
    rc = block_device_register(&desc, &bdev);
    if (rc != 0) {
        kfree(dev);
        return rc;
    }

    s_sd_disk_counter++;
    dev->bdev = bdev;
    if (dev_out)
        *dev_out = dev;
    if (bdev_out)
        *bdev_out = bdev;

    log_info("sd_card: %s: %lu sectors, 512-byte blocks (%s, %s, %s %u Hz, rca=0x%04x)\n",
             dev->name, (unsigned long)dev->sector_count,
             dev->high_capacity ? "SDHC/SDXC" : "SDSC",
             dev->bus_4bit ? "4-bit" : "1-bit",
             dev->high_speed ? "HS" : "DS",
             (unsigned)host->clock_hz,
             (unsigned)dev->rca);
    return 0;
}

void sd_card_shutdown(struct sd_card_dev *dev)
{
    if (!dev)
        return;

#ifndef OS01_HOST_TEST
    bool locked = vfs_sched_ready();
    if (locked)
        mutex_lock(&dev->io_lock);
#else
    mutex_lock(&dev->io_lock);
#endif

    if (!dev->retired) {
        dev->retired = true;
        (void)sd_wait_card_ready(dev);
        sdhci_disable_irqs(dev->host);
    }

#ifndef OS01_HOST_TEST
    if (locked)
        mutex_unlock(&dev->io_lock);
#else
    mutex_unlock(&dev->io_lock);
#endif
}

uint64_t sd_card_sector_count(const struct sd_card_dev *dev)
{
    return dev ? dev->sector_count : 0u;
}

uint16_t sd_card_rca(const struct sd_card_dev *dev)
{
    return dev ? dev->rca : 0u;
}

bool sd_card_is_high_capacity(const struct sd_card_dev *dev)
{
    return dev ? dev->high_capacity : false;
}

bool sd_card_is_4bit(const struct sd_card_dev *dev)
{
    return dev ? dev->bus_4bit : false;
}

bool sd_card_is_high_speed(const struct sd_card_dev *dev)
{
    return dev ? dev->high_speed : false;
}

bool sd_card_is_retired(const struct sd_card_dev *dev)
{
    return dev ? dev->retired : true;
}
