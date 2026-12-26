/* hosttests/mock/crash_disk.c
 *
 * Dual-state crash-consistency RAM block device, M1/M2/M3 crash image
 * generator, live -EIO injector, and 1G/2G ext2 formatters.
 */
#include "crash_disk.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fs/ext2.h>

static uint64_t splitmix64_next(uint64_t *state)
{
    uint64_t z = (*state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static int crash_disk_append_entry(crash_disk_t *cd,
                                   crash_op_kind_t kind,
                                   uint64_t lba,
                                   uint32_t count,
                                   const void *buf)
{
    if (cd->entry_count == cd->entry_cap) {
        if (cd->entry_cap > UINT32_MAX / 2u)
            return -EOVERFLOW;
        uint32_t new_cap = cd->entry_cap ? cd->entry_cap * 2u : 256u;
        if ((size_t)new_cap > SIZE_MAX / sizeof(crash_log_entry_t))
            return -ENOMEM;
        crash_log_entry_t *ne = (crash_log_entry_t *)realloc(
            cd->entries, (size_t)new_cap * sizeof(crash_log_entry_t));
        if (!ne)
            return -ENOMEM;
        cd->entries = ne;
        cd->entry_cap = new_cap;
    }

    uint32_t data_off = 0;
    if (kind == CRASH_OP_WRITE && count > 0) {
        if ((size_t)count > SIZE_MAX / CRASH_DISK_SECTOR_SIZE)
            return -EOVERFLOW;
        size_t bytes = (size_t)count * CRASH_DISK_SECTOR_SIZE;
        if (bytes > SIZE_MAX - cd->arena_used)
            return -EOVERFLOW;
        size_t needed = cd->arena_used + bytes;
        if (needed > UINT32_MAX)
            return -EOVERFLOW;
        if (needed > cd->arena_cap) {
            size_t new_cap = cd->arena_cap ? cd->arena_cap : (256u * 1024u);
            while (new_cap < needed) {
                if (new_cap > SIZE_MAX / 2u) {
                    new_cap = needed;
                    break;
                }
                new_cap *= 2u;
            }
            uint8_t *na = (uint8_t *)realloc(cd->data_arena, new_cap);
            if (!na)
                return -ENOMEM;
            cd->data_arena = na;
            cd->arena_cap = new_cap;
        }
        data_off = (uint32_t)cd->arena_used;
        memcpy(cd->data_arena + cd->arena_used, buf, bytes);
        cd->arena_used = needed;
    }

    crash_log_entry_t *e = &cd->entries[cd->entry_count];
    e->seq = cd->entry_count;
    e->epoch = cd->epoch;
    e->kind = kind;
    e->lba = lba;
    e->count = count;
    e->data_off = data_off;
    cd->entry_count++;
    return 0;
}

static int crash_disk_read_op(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    crash_disk_t *cd = dev ? (crash_disk_t *)dev->private_data : NULL;
    if (!cd || !buf)
        return -EINVAL;
    if (lba > cd->sector_count || count > cd->sector_count - lba)
        return -EIO;
    memcpy(buf, cd->live_img + lba * CRASH_DISK_SECTOR_SIZE,
           (size_t)count * CRASH_DISK_SECTOR_SIZE);
    return 0;
}

static int crash_disk_write_op(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    crash_disk_t *cd = dev ? (crash_disk_t *)dev->private_data : NULL;
    if (!cd || !buf)
        return -EINVAL;
    cd->write_calls++;
    if (lba > cd->sector_count || count > cd->sector_count - lba)
        return -EIO;

    if (cd->eio_armed) {
        if (cd->eio_countdown == 0) {
            cd->eio_hits++;
            return -EIO;
        }
        cd->eio_countdown--;
    }

    if (cd->recording) {
        int rc = crash_disk_append_entry(cd, CRASH_OP_WRITE, lba, count, buf);
        if (rc != 0)
            return rc;
    }

    memcpy(cd->live_img + lba * CRASH_DISK_SECTOR_SIZE, buf,
           (size_t)count * CRASH_DISK_SECTOR_SIZE);
    return 0;
}

static int crash_disk_flush_op(block_device_t *dev)
{
    crash_disk_t *cd = dev ? (crash_disk_t *)dev->private_data : NULL;
    if (!cd)
        return -EINVAL;
    cd->flush_calls++;
    if (cd->flush_eio_armed) {
        cd->flush_eio_hits++;
        return -EIO;
    }
    if (cd->recording) {
        int rc = crash_disk_append_entry(cd, CRASH_OP_FLUSH, 0, 0, NULL);
        if (rc != 0)
            return rc;
        cd->epoch++;
    }
    return 0;
}

static const struct block_device_ops s_crash_disk_ops = {
    .read  = crash_disk_read_op,
    .write = crash_disk_write_op,
    .flush = crash_disk_flush_op,
};

const struct block_device_ops *crash_disk_ops(void)
{
    return &s_crash_disk_ops;
}

int crash_disk_init(crash_disk_t *cd, uint64_t sector_count)
{
    if (!cd || sector_count == 0)
        return -EINVAL;
    memset(cd, 0, sizeof(*cd));
    cd->sector_count = sector_count;
    cd->img_bytes = (size_t)sector_count * CRASH_DISK_SECTOR_SIZE;
    cd->base_img = (uint8_t *)calloc(1, cd->img_bytes);
    cd->live_img = (uint8_t *)calloc(1, cd->img_bytes);
    if (!cd->base_img || !cd->live_img) {
        crash_disk_destroy(cd);
        return -ENOMEM;
    }
    cd->m3_samples_per_epoch = 16u;
    return 0;
}

void crash_disk_destroy(crash_disk_t *cd)
{
    if (!cd)
        return;
    free(cd->base_img);
    free(cd->live_img);
    free(cd->entries);
    free(cd->data_arena);
    memset(cd, 0, sizeof(*cd));
}

void crash_disk_begin_record(crash_disk_t *cd)
{
    if (!cd)
        return;
    memcpy(cd->base_img, cd->live_img, cd->img_bytes);
    cd->entry_count = 0;
    cd->arena_used = 0;
    cd->epoch = 0;
    cd->recording = true;
}

void crash_disk_stop_record(crash_disk_t *cd)
{
    if (!cd)
        return;
    cd->recording = false;
}

void crash_disk_arm_eio(crash_disk_t *cd, uint32_t after_writes)
{
    if (!cd)
        return;
    cd->eio_armed = true;
    cd->eio_countdown = after_writes;
    cd->eio_hits = 0;
}

void crash_disk_disarm_eio(crash_disk_t *cd)
{
    if (!cd)
        return;
    cd->eio_armed = false;
    cd->eio_countdown = 0;
}

void crash_disk_arm_flush_eio(crash_disk_t *cd, bool armed)
{
    if (!cd)
        return;
    cd->flush_eio_armed = armed;
}

int crash_disk_register(crash_disk_t *cd, const char *name, block_device_t **out_dev)
{
    if (!cd || !name || !out_dev)
        return -EINVAL;
    struct block_device_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.name = name;
    desc.sector_count = cd->sector_count;
    desc.sector_size = CRASH_DISK_SECTOR_SIZE;
    desc.ops = &s_crash_disk_ops;
    desc.private_data = cd;
    desc.kind = BLOCK_DISK;
    return block_device_register(&desc, out_dev);
}

uint32_t crash_disk_write_count(const crash_disk_t *cd)
{
    if (!cd)
        return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < cd->entry_count; i++) {
        if (cd->entries[i].kind == CRASH_OP_WRITE)
            n++;
    }
    return n;
}

uint32_t crash_disk_flush_count(const crash_disk_t *cd)
{
    if (!cd)
        return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < cd->entry_count; i++) {
        if (cd->entries[i].kind == CRASH_OP_FLUSH)
            n++;
    }
    return n;
}

static void apply_write_range(uint8_t *img,
                              const crash_disk_t *cd,
                              const crash_log_entry_t *e,
                              uint32_t sec_start,
                              uint32_t sec_count)
{
    if (sec_count == 0 || sec_start >= e->count)
        return;
    if (sec_count > e->count - sec_start)
        sec_count = e->count - sec_start;
    size_t dst_off = (size_t)(e->lba + sec_start) * CRASH_DISK_SECTOR_SIZE;
    size_t src_off = (size_t)e->data_off + (size_t)sec_start * CRASH_DISK_SECTOR_SIZE;
    size_t bytes = (size_t)sec_count * CRASH_DISK_SECTOR_SIZE;
    memcpy(img + dst_off, cd->data_arena + src_off, bytes);
}

int crash_disk_replay(const crash_disk_t *cd, uint32_t cut,
                      const crash_span_t *spans, size_t n,
                      uint8_t *out, size_t out_bytes)
{
    if (!cd || !out || !cd->base_img || out_bytes != cd->img_bytes)
        return -EINVAL;
    if (cut > cd->entry_count)
        return -EINVAL;
    if (n > 0 && !spans)
        return -EINVAL;
    if (cut > 0 && !cd->entries)
        return -EINVAL;

    uint32_t committed_end = 0;
    for (uint32_t i = 0; i < cut; i++) {
        const crash_log_entry_t *e = &cd->entries[i];
        if (e->kind == CRASH_OP_WRITE) {
            if (e->lba > cd->sector_count || e->count > cd->sector_count - e->lba)
                return -EINVAL;
            if (e->count > 0) {
                if (!cd->data_arena)
                    return -EINVAL;
                if ((size_t)e->count > SIZE_MAX / CRASH_DISK_SECTOR_SIZE)
                    return -EINVAL;
                size_t bytes = (size_t)e->count * CRASH_DISK_SECTOR_SIZE;
                if ((size_t)e->data_off > cd->arena_used ||
                    bytes > cd->arena_used - (size_t)e->data_off)
                    return -EINVAL;
            }
        } else if (e->kind == CRASH_OP_FLUSH) {
            committed_end = i + 1u;
        } else {
            return -EINVAL;
        }
    }

    uint32_t tail_count = cut - committed_end;
    uint8_t **seen = NULL;
    int rc = 0;
    if (n > 0) {
        if (tail_count == 0)
            return -EINVAL;
        seen = (uint8_t **)calloc(tail_count, sizeof(uint8_t *));
        if (!seen)
            return -ENOMEM;

        for (size_t i = 0; i < n; i++) {
            const crash_span_t *sp = &spans[i];
            if (sp->seq < committed_end || sp->seq >= cut) {
                rc = -EINVAL;
                goto cleanup;
            }
            const crash_log_entry_t *e = &cd->entries[sp->seq];
            if (e->kind != CRASH_OP_WRITE) {
                rc = -EINVAL;
                goto cleanup;
            }
            if (sp->count == 0 || sp->first >= e->count ||
                sp->count > e->count - sp->first) {
                rc = -EINVAL;
                goto cleanup;
            }
            uint32_t idx = sp->seq - committed_end;
            if (!seen[idx]) {
                size_t bbytes = ((size_t)e->count + 7u) / 8u;
                seen[idx] = (uint8_t *)calloc(1, bbytes);
                if (!seen[idx]) {
                    rc = -ENOMEM;
                    goto cleanup;
                }
            }
            for (uint32_t s = 0; s < sp->count; s++) {
                uint32_t sec = sp->first + s;
                uint8_t mask = (uint8_t)(1u << (sec & 7u));
                if (seen[idx][sec >> 3] & mask) {
                    rc = -EINVAL;
                    goto cleanup;
                }
                seen[idx][sec >> 3] |= mask;
            }
        }
    }

    memcpy(out, cd->base_img, cd->img_bytes);
    for (uint32_t i = 0; i < committed_end; i++) {
        const crash_log_entry_t *e = &cd->entries[i];
        if (e->kind == CRASH_OP_WRITE)
            apply_write_range(out, cd, e, 0, e->count);
    }
    for (size_t i = 0; i < n; i++) {
        const crash_span_t *sp = &spans[i];
        apply_write_range(out, cd, &cd->entries[sp->seq], sp->first, sp->count);
    }

cleanup:
    if (seen) {
        for (uint32_t i = 0; i < tail_count; i++)
            free(seen[i]);
        free(seen);
    }
    return rc;
}

typedef struct {
    uint64_t lba;
    size_t   arena_off;
} sector_unit_t;

int crash_disk_foreach_crash_image(const crash_disk_t *cd,
                                   uint32_t model_flags,
                                   uint64_t seed,
                                   crash_image_cb_t cb,
                                   void *ctx)
{
    if (!cd || !cb)
        return -EINVAL;

    uint8_t *work = (uint8_t *)malloc(cd->img_bytes);
    uint8_t *scratch = (uint8_t *)malloc(cd->img_bytes);
    if (!work || !scratch) {
        free(work);
        free(scratch);
        return -ENOMEM;
    }

    int visited = 0;
    int rc = 0;

    if (model_flags & (CRASH_MODEL_M1_PREFIX | CRASH_MODEL_M2_TORN)) {
        memcpy(work, cd->base_img, cd->img_bytes);

        if (model_flags & CRASH_MODEL_M1_PREFIX) {
            crash_point_info_t info = {
                .model = CRASH_MODEL_M1_PREFIX,
                .write_index = 0,
                .label = "M1-base",
            };
            rc = cb(work, cd->img_bytes, &info, ctx);
            if (rc != 0)
                goto done;
            visited++;
        }

        uint32_t widx = 0;
        for (uint32_t i = 0; i < cd->entry_count; i++) {
            const crash_log_entry_t *e = &cd->entries[i];
            if (e->kind != CRASH_OP_WRITE)
                continue;
            widx++;

            if ((model_flags & CRASH_MODEL_M2_TORN) && e->count > 1u) {
                if (e->count <= 16u) {
                    for (uint32_t s = 1u; s < e->count; s++) {
                        memcpy(scratch, work, cd->img_bytes);
                        apply_write_range(scratch, cd, e, 0, s);
                        crash_point_info_t info = {
                            .model = CRASH_MODEL_M2_TORN,
                            .write_index = widx,
                            .split_sec = s,
                            .label = "M2-prefix-torn",
                        };
                        rc = cb(scratch, cd->img_bytes, &info, ctx);
                        if (rc != 0)
                            goto done;
                        visited++;
                    }
                } else {
                    uint32_t splits[6] = {
                        1u, 7u, 8u, e->count / 2u, e->count - 8u, e->count - 1u
                    };
                    for (uint32_t si = 0; si < 6u; si++) {
                        uint32_t s = splits[si];
                        if (s == 0 || s >= e->count)
                            continue;
                        bool dup = false;
                        for (uint32_t sj = 0; sj < si; sj++) {
                            if (splits[sj] == s) {
                                dup = true;
                                break;
                            }
                        }
                        if (dup)
                            continue;
                        memcpy(scratch, work, cd->img_bytes);
                        apply_write_range(scratch, cd, e, 0, s);
                        crash_point_info_t info = {
                            .model = CRASH_MODEL_M2_TORN,
                            .write_index = widx,
                            .split_sec = s,
                            .label = "M2-prefix-torn",
                        };
                        rc = cb(scratch, cd->img_bytes, &info, ctx);
                        if (rc != 0)
                            goto done;
                        visited++;
                    }
                }

                uint32_t half = e->count / 2u;
                memcpy(scratch, work, cd->img_bytes);
                apply_write_range(scratch, cd, e, half, e->count - half);
                crash_point_info_t info = {
                    .model = CRASH_MODEL_M2_TORN,
                    .write_index = widx,
                    .split_sec = half,
                    .label = "M2-tail-first",
                };
                rc = cb(scratch, cd->img_bytes, &info, ctx);
                if (rc != 0)
                    goto done;
                visited++;
            }

            apply_write_range(work, cd, e, 0, e->count);

            if (model_flags & CRASH_MODEL_M1_PREFIX) {
                crash_point_info_t info = {
                    .model = CRASH_MODEL_M1_PREFIX,
                    .write_index = widx,
                    .label = "M1-prefix",
                };
                rc = cb(work, cd->img_bytes, &info, ctx);
                if (rc != 0)
                    goto done;
                visited++;
            }
        }
    }

    if (model_flags & CRASH_MODEL_M3_REORDER) {
        uint32_t max_epoch = cd->epoch;
        uint32_t k_samples = cd->m3_samples_per_epoch ? cd->m3_samples_per_epoch : 16u;
        uint64_t rng = seed ? seed : 0x20261218ULL;

        memcpy(work, cd->base_img, cd->img_bytes);

        for (uint32_t ep = 0; ep <= max_epoch; ep++) {
            uint32_t ep_writes = 0;
            uint32_t unit_count = 0;
            for (uint32_t i = 0; i < cd->entry_count; i++) {
                const crash_log_entry_t *e = &cd->entries[i];
                if (e->epoch == ep && e->kind == CRASH_OP_WRITE) {
                    ep_writes++;
                    unit_count += e->count;
                }
            }

            if (ep_writes >= 2u && unit_count >= 2u) {
                sector_unit_t *units = (sector_unit_t *)malloc(
                    (size_t)unit_count * sizeof(sector_unit_t));
                if (!units) {
                    rc = -ENOMEM;
                    goto done;
                }
                uint32_t u = 0;
                for (uint32_t i = 0; i < cd->entry_count; i++) {
                    const crash_log_entry_t *e = &cd->entries[i];
                    if (e->epoch == ep && e->kind == CRASH_OP_WRITE) {
                        for (uint32_t s = 0; s < e->count; s++) {
                            units[u].lba = e->lba + s;
                            units[u].arena_off = (size_t)e->data_off +
                                                 (size_t)s * CRASH_DISK_SECTOR_SIZE;
                            u++;
                        }
                    }
                }

                /* Adversarial 1: reverse half */
                {
                    memcpy(scratch, work, cd->img_bytes);
                    uint32_t start = unit_count / 2u;
                    for (uint32_t j = start; j < unit_count; j++) {
                        memcpy(scratch + units[j].lba * CRASH_DISK_SECTOR_SIZE,
                               cd->data_arena + units[j].arena_off,
                               CRASH_DISK_SECTOR_SIZE);
                    }
                    crash_point_info_t info = {
                        .model = CRASH_MODEL_M3_REORDER,
                        .epoch = ep,
                        .sample_id = 0,
                        .label = "M3-adv-reverse-half",
                    };
                    rc = cb(scratch, cd->img_bytes, &info, ctx);
                    if (rc != 0) {
                        free(units);
                        goto done;
                    }
                    visited++;
                }

                /* Adversarial 2: last unit only */
                {
                    memcpy(scratch, work, cd->img_bytes);
                    uint32_t j = unit_count - 1u;
                    memcpy(scratch + units[j].lba * CRASH_DISK_SECTOR_SIZE,
                           cd->data_arena + units[j].arena_off,
                           CRASH_DISK_SECTOR_SIZE);
                    crash_point_info_t info = {
                        .model = CRASH_MODEL_M3_REORDER,
                        .epoch = ep,
                        .sample_id = 1,
                        .label = "M3-adv-last-only",
                    };
                    rc = cb(scratch, cd->img_bytes, &info, ctx);
                    if (rc != 0) {
                        free(units);
                        goto done;
                    }
                    visited++;
                }

                /* Adversarial 3: drop first unit */
                {
                    memcpy(scratch, work, cd->img_bytes);
                    for (uint32_t j = 1u; j < unit_count; j++) {
                        memcpy(scratch + units[j].lba * CRASH_DISK_SECTOR_SIZE,
                               cd->data_arena + units[j].arena_off,
                               CRASH_DISK_SECTOR_SIZE);
                    }
                    crash_point_info_t info = {
                        .model = CRASH_MODEL_M3_REORDER,
                        .epoch = ep,
                        .sample_id = 2,
                        .label = "M3-adv-drop-first",
                    };
                    rc = cb(scratch, cd->img_bytes, &info, ctx);
                    if (rc != 0) {
                        free(units);
                        goto done;
                    }
                    visited++;
                }

                /* K deterministic pseudo-random subsets */
                for (uint32_t k = 0; k < k_samples; k++) {
                    memcpy(scratch, work, cd->img_bytes);
                    uint32_t thresh = (k % 3u == 0u) ? 64u : ((k % 3u == 1u) ? 128u : 192u);
                    for (uint32_t j = 0; j < unit_count; j++) {
                        uint64_t r = splitmix64_next(&rng);
                        if ((uint32_t)(r & 0xFFu) < thresh) {
                            memcpy(scratch + units[j].lba * CRASH_DISK_SECTOR_SIZE,
                                   cd->data_arena + units[j].arena_off,
                                   CRASH_DISK_SECTOR_SIZE);
                        }
                    }
                    crash_point_info_t info = {
                        .model = CRASH_MODEL_M3_REORDER,
                        .epoch = ep,
                        .sample_id = 3u + k,
                        .label = "M3-rand-subset",
                    };
                    rc = cb(scratch, cd->img_bytes, &info, ctx);
                    if (rc != 0) {
                        free(units);
                        goto done;
                    }
                    visited++;
                }

                free(units);
            }

            for (uint32_t i = 0; i < cd->entry_count; i++) {
                const crash_log_entry_t *e = &cd->entries[i];
                if (e->epoch == ep && e->kind == CRASH_OP_WRITE)
                    apply_write_range(work, cd, e, 0, e->count);
            }
        }
    }

done:
    free(work);
    free(scratch);
    return rc != 0 ? rc : visited;
}

static int format_ext2_groups(crash_disk_t *cd, uint32_t num_groups)
{
    const uint32_t block_size = 4096u;
    const uint32_t blocks_per_group = 64u;
    const uint32_t inodes_per_group = 32u;
    const uint32_t total_blocks = num_groups * blocks_per_group;
    const uint32_t total_inodes = num_groups * inodes_per_group;
    const size_t   needed_bytes = (size_t)total_blocks * block_size;

    if (!cd || cd->img_bytes < needed_bytes || num_groups == 0 || num_groups > 2u)
        return -EINVAL;

    memset(cd->live_img, 0, cd->img_bytes);

    const uint32_t g0_used_blocks = 6u; /* blocks 0..5 */
    const uint32_t g0_free_blocks = blocks_per_group - g0_used_blocks; /* 58 */
    const uint32_t g0_used_inodes = 10u; /* reserved 1..10 (incl root=2) */
    const uint32_t g0_free_inodes = inodes_per_group - g0_used_inodes; /* 22 */

    const uint32_t g1_used_blocks = 3u; /* blocks 64..66 */
    const uint32_t g1_free_blocks = blocks_per_group - g1_used_blocks; /* 61 */
    const uint32_t g1_free_inodes = inodes_per_group; /* 32 */

    ext2_superblock_t *sb = (ext2_superblock_t *)(cd->live_img + 1024);
    sb->s_inodes_count = total_inodes;
    sb->s_blocks_count = total_blocks;
    sb->s_r_blocks_count = 0;
    sb->s_free_blocks_count = g0_free_blocks + (num_groups == 2u ? g1_free_blocks : 0u);
    sb->s_free_inodes_count = g0_free_inodes + (num_groups == 2u ? g1_free_inodes : 0u);
    sb->s_first_data_block = 0;
    sb->s_log_block_size = 2;
    sb->s_log_frag_size = 2;
    sb->s_blocks_per_group = blocks_per_group;
    sb->s_frags_per_group = blocks_per_group;
    sb->s_inodes_per_group = inodes_per_group;
    sb->s_magic = EXT2_MAGIC;
    sb->s_state = 1;
    sb->s_errors = 1;
    sb->s_rev_level = 1;
    sb->s_first_ino = 11;
    sb->s_inode_size = 128;

    ext2_bgdesc_t *bgs = (ext2_bgdesc_t *)(cd->live_img + 1u * block_size);
    bgs[0].bg_block_bitmap = 2u;
    bgs[0].bg_inode_bitmap = 3u;
    bgs[0].bg_inode_table = 4u;
    bgs[0].bg_free_blocks_count = (uint16_t)g0_free_blocks;
    bgs[0].bg_free_inodes_count = (uint16_t)g0_free_inodes;
    bgs[0].bg_used_dirs_count = 1u;

    uint8_t *g0_bb = cd->live_img + 2u * block_size;
    g0_bb[0] = 0x3Fu; /* bits 0..5 */

    uint8_t *g0_ib = cd->live_img + 3u * block_size;
    g0_ib[0] = 0xFFu; /* inodes 1..8 */
    g0_ib[1] = 0x03u; /* inodes 9..10 */

    ext2_inode_t *root_ino = (ext2_inode_t *)(cd->live_img + 4u * block_size + 128u);
    root_ino->i_mode = EXT2_S_IFDIR | 0755u;
    root_ino->i_size = block_size;
    root_ino->i_links_count = 2u;
    root_ino->i_blocks = 8u;
    root_ino->i_block[0] = 5u;

    uint8_t *root_dir = cd->live_img + 5u * block_size;
    ext2_dirent_t *dot = (ext2_dirent_t *)root_dir;
    dot->inode = EXT2_ROOT_INO;
    dot->rec_len = 12u;
    dot->name_len = 1u;
    dot->file_type = EXT2_FT_DIR;
    memcpy(dot->name, ".", 1u);

    ext2_dirent_t *dotdot = (ext2_dirent_t *)(root_dir + 12u);
    dotdot->inode = EXT2_ROOT_INO;
    dotdot->rec_len = (uint16_t)(block_size - 12u);
    dotdot->name_len = 2u;
    dotdot->file_type = EXT2_FT_DIR;
    memcpy(dotdot->name, "..", 2u);

    if (num_groups == 2u) {
        bgs[1].bg_block_bitmap = 64u;
        bgs[1].bg_inode_bitmap = 65u;
        bgs[1].bg_inode_table = 66u;
        bgs[1].bg_free_blocks_count = (uint16_t)g1_free_blocks;
        bgs[1].bg_free_inodes_count = (uint16_t)g1_free_inodes;
        bgs[1].bg_used_dirs_count = 0u;

        uint8_t *g1_bb = cd->live_img + 64u * block_size;
        g1_bb[0] = 0x07u; /* bits 0..2 -> blocks 64..66 */
    }

    return 0;
}

int crash_disk_format_ext2_1g(crash_disk_t *cd)
{
    return format_ext2_groups(cd, 1u);
}

int crash_disk_format_ext2_2g(crash_disk_t *cd)
{
    return format_ext2_groups(cd, 2u);
}
