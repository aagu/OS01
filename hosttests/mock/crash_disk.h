/* hosttests/mock/crash_disk.h
 *
 * Dual-state crash-consistency RAM block device for VER-2.
 *
 * Records every block_device_ops::write and block_device_ops::flush issued
 * below production bcache + blockdev, and deterministically reconstructs
 * crash images under three power-loss models:
 *   - M1 (CRASH_MODEL_M1_PREFIX):  exhaustive write-boundary prefix cuts
 *   - M2 (CRASH_MODEL_M2_TORN):    intra-write 512B torn-sector cuts
 *   - M3 (CRASH_MODEL_M3_REORDER): epoch-internal out-of-order / subset cuts
 *
 * Also supports live -EIO write fault injection and standard 1-group / 2-group
 * 4 KiB ext2 image formatters.
 */
#ifndef OS01_HOSTTEST_CRASH_DISK_H
#define OS01_HOSTTEST_CRASH_DISK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <block/blockdev.h>

#define CRASH_DISK_SECTOR_SIZE 512u

/* Model selection bitmask for crash_disk_foreach_crash_image() */
#define CRASH_MODEL_M1_PREFIX  (1u << 0)
#define CRASH_MODEL_M2_TORN    (1u << 1)
#define CRASH_MODEL_M3_REORDER (1u << 2)
#define CRASH_MODEL_ALL        (CRASH_MODEL_M1_PREFIX | CRASH_MODEL_M2_TORN | CRASH_MODEL_M3_REORDER)

typedef enum {
    CRASH_OP_WRITE = 1,
    CRASH_OP_FLUSH = 2,
} crash_op_kind_t;

typedef struct {
    uint32_t        seq;
    uint32_t        epoch;
    crash_op_kind_t kind;
    uint64_t        lba;
    uint32_t        count;     /* in 512B sectors (CRASH_OP_WRITE only) */
    uint32_t        data_off;  /* byte offset into data_arena */
} crash_log_entry_t;

typedef struct {
    uint8_t           *base_img;
    uint8_t           *live_img;
    size_t             img_bytes;
    uint64_t           sector_count;

    crash_log_entry_t *entries;
    uint32_t           entry_count;
    uint32_t           entry_cap;

    uint8_t           *data_arena;
    size_t             arena_used;
    size_t             arena_cap;

    uint32_t           epoch;
    bool               recording;

    /* Live -EIO injection on write */
    bool               eio_armed;
    uint32_t           eio_countdown;
    uint32_t           eio_hits;

    /* Live -EIO injection on flush + actual backend callback counters */
    bool               flush_eio_armed;
    uint32_t           write_calls;
    uint32_t           flush_calls;
    uint32_t           flush_eio_hits;

    /* M3 sampling count per epoch (default 16 if 0). */
    uint32_t           m3_samples_per_epoch;
} crash_disk_t;

typedef struct {
    uint32_t seq;
    uint32_t first;
    uint32_t count;
} crash_span_t;

typedef struct {
    uint32_t    model;       /* CRASH_MODEL_M1_PREFIX / M2 / M3 */
    uint32_t    write_index; /* M1/M2: 1-based write index (0 = base_img) */
    uint32_t    split_sec;   /* M2: sector split point */
    uint32_t    epoch;       /* M3: target epoch */
    uint32_t    sample_id;   /* M3: adversarial/random sample id */
    const char *label;       /* short human-readable tag */
} crash_point_info_t;

typedef int (*crash_image_cb_t)(const uint8_t *img,
                                size_t img_bytes,
                                const crash_point_info_t *info,
                                void *ctx);

int  crash_disk_init(crash_disk_t *cd, uint64_t sector_count);
void crash_disk_destroy(crash_disk_t *cd);

void crash_disk_begin_record(crash_disk_t *cd);
void crash_disk_stop_record(crash_disk_t *cd);

void crash_disk_arm_eio(crash_disk_t *cd, uint32_t after_writes);
void crash_disk_disarm_eio(crash_disk_t *cd);
void crash_disk_arm_flush_eio(crash_disk_t *cd, bool armed);

int crash_disk_replay(const crash_disk_t *cd, uint32_t cut,
                      const crash_span_t *spans, size_t n,
                      uint8_t *out, size_t out_bytes);

const struct block_device_ops *crash_disk_ops(void);
int crash_disk_register(crash_disk_t *cd, const char *name, block_device_t **out_dev);

uint32_t crash_disk_write_count(const crash_disk_t *cd);
uint32_t crash_disk_flush_count(const crash_disk_t *cd);

int crash_disk_foreach_crash_image(const crash_disk_t *cd,
                                   uint32_t model_flags,
                                   uint64_t seed,
                                   crash_image_cb_t cb,
                                   void *ctx);

int crash_disk_format_ext2_1g(crash_disk_t *cd);
int crash_disk_format_ext2_2g(crash_disk_t *cd);

#endif /* OS01_HOSTTEST_CRASH_DISK_H */
