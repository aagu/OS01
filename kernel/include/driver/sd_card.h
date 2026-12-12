#ifndef _DRIVER_SD_CARD_H
#define _DRIVER_SD_CARD_H

#include <block/blockdev.h>
#include <driver/sdhci.h>
#include <stdbool.h>
#include <stdint.h>

#define SD_CARD_SECTOR_SIZE     512u
#define SD_CARD_INIT_CLOCK_HZ   400000u
#define SD_CARD_DEFAULT_WORK_HZ 25000000u
#define SD_CARD_HIGH_SPEED_HZ   50000000u
#define SD_CARD_MAX_DISKS       26u

struct sd_card_dev;

struct sd_card_config {
    uint32_t boot_source_id;
    uint32_t work_clock_hz;
    bool takeover_1v8;
};

int sd_card_attach(struct sdhci_host *host, const struct sd_card_config *cfg,
                   struct sd_card_dev **dev_out, block_device_t **bdev_out);

void sd_card_shutdown(struct sd_card_dev *dev);

uint64_t sd_card_sector_count(const struct sd_card_dev *dev);
uint16_t sd_card_rca(const struct sd_card_dev *dev);
bool sd_card_is_high_capacity(const struct sd_card_dev *dev);
bool sd_card_is_4bit(const struct sd_card_dev *dev);
bool sd_card_is_high_speed(const struct sd_card_dev *dev);
bool sd_card_is_retired(const struct sd_card_dev *dev);

#ifdef OS01_HOST_TEST
void sd_card_reset_naming_for_test(void);
#endif

#endif /* _DRIVER_SD_CARD_H */
