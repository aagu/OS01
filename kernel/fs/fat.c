#include <fs/fat.h>
#include <block/blockdev.h>
#include <fs/vfs.h>
#include <fs/file.h>
#include <core/debug.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <memory/slab.h>
#include <selftest/boot_services_fixture.h>

// ── Per-mount big lock (ARCH-6) ──────────────────────────
// Scheduler-backed mutex in process context; no-op while vfs_sched_ready()
// is false (boot, or host tests that did not opt in), same exemption as
// vfs_ns_lock.
static inline void fat_lock(fat32_fs_t *fs)
{
    if (vfs_sched_ready()) {
        mutex_lock(&fs->lock);
        boot5_test_fs_locked();
    }
}

static inline void fat_unlock(fat32_fs_t *fs)
{
    if (vfs_sched_ready())
        mutex_unlock(&fs->lock);
}

static inline uint8_t *fat_alloc_sector(void) {
    return (uint8_t *)kmalloc(512);
}

static inline void fat_free_sector(uint8_t *s) {
    if (s) kfree(s);
}

// ── Read a FAT entry ────────────────────────────────────
// Returns the next cluster in the chain, or >= FAT32_EOC_MIN if end.

uint32_t fat32_next_cluster(fat32_fs_t *fs, uint32_t current)
{
    if (current >= FAT32_EOC_MIN)
        return FAT32_EOC_MIN;

    // Each FAT entry is 4 bytes
    uint64_t fat_offset = (uint64_t)current * 4;
    uint64_t sector_lba = fs->fat_start_sector + (fat_offset / fs->bytes_per_sector);
    uint32_t entry_off  = fat_offset % fs->bytes_per_sector;

    // Read the FAT sector containing this entry
    uint8_t *sector = fat_alloc_sector();
    if (!sector) return FAT32_EOC_MIN;
    if (block_device_read(fs->dev, sector_lba, 1, sector) != 0) {
        debug_fs("FAT: error reading FAT sector %lu\n", sector_lba);
        fat_free_sector(sector);
        return FAT32_EOC_MIN;
    }

    uint32_t next = *(uint32_t *)(sector + entry_off) & FAT32_CLUSTER_MASK;
    fat_free_sector(sector);
    return next;
}

// ── Cluster → LBA conversion ─────────────────────────────
// Cluster numbers start at 2.

uint64_t fat32_cluster_to_sector(fat32_fs_t *fs, uint32_t cluster)
{
    if (cluster < 2) {
        debug_fs("FAT: invalid cluster %u\n", cluster);
        return fs->first_data_sector;
    }
    return fs->first_data_sector
           + ((uint64_t)(cluster - 2) * fs->sectors_per_cluster);
}

// ── Read a directory entry by index ──────────────────────
// Walks the cluster chain starting at dir_cluster.
// Returns 0 on success, -1 if index exceeds directory size.

int fat32_read_entry(fat32_fs_t *fs, uint32_t dir_cluster,
                     uint64_t index, vfs_dirent_t *entry)
{
    if (!entry) return -1;

    // Calculate total entries per cluster
    uint32_t entries_per_cluster = (fs->sectors_per_cluster * fs->bytes_per_sector) / 32;

    // Determine which cluster in the chain and which entry within
    // Walk the cluster chain to find the right cluster
    // For root directory: just use root_cluster directly (may be multiple clusters)
    // For subdirectories: walk the chain
    // Since directories can span multiple clusters, we need to traverse the FAT chain

    uint64_t cluster_index = 0;
    uint32_t current_cluster = dir_cluster;

    while (current_cluster < FAT32_EOC_MIN) {
        uint64_t entries_in_this_cluster = entries_per_cluster;

        if (index < cluster_index + entries_in_this_cluster) {
            // Entry is in this cluster
            uint64_t local_idx = index - cluster_index;
            uint64_t offset_in_cluster = local_idx * 32;

            // Calculate which sector within the cluster
            uint32_t sector_in_cluster = (uint32_t)(offset_in_cluster / fs->bytes_per_sector);
            uint32_t offset_in_sector  = offset_in_cluster % fs->bytes_per_sector;

            uint64_t sector_lba = fat32_cluster_to_sector(fs, current_cluster) + sector_in_cluster;

            // Read the sector
            uint8_t *sector = fat_alloc_sector();
            if (!sector) return -1;
            if (block_device_read(fs->dev, sector_lba, 1, sector) != 0) {
                fat_free_sector(sector);
                return -1;
            }

            FAT32_DIRENT *dirent = (FAT32_DIRENT *)(sector + offset_in_sector);

            // Check for end of directory
            if (dirent->name[0] == 0x00) {
                entry->name[0] = '\0';
                fat_free_sector(sector);
                return 0;
            }

            // Skip deleted entries
            if (dirent->name[0] == 0xE5) {
                fat_free_sector(sector);
                return -1;
            }

            // Check for LFN — skip LFN entries (we use short names only for now)
            if (dirent->attr == FAT_ATTR_LFN || (dirent->attr & FAT_ATTR_VOLUME_ID)) {
                fat_free_sector(sector);
                return -1;
            }

            // ── Parse the short (8.3) name ──────────
            uint8_t *name8 = dirent->name;
            int name_len = 0;

            // Copy name (8 chars max, trim trailing spaces)
            int i;
            for (i = 0; i < 8 && name8[i] != ' '; i++)
                entry->name[name_len++] = name8[i];

            // If there's an extension, add '.'
            for (i = 0; i < 3 && name8[8 + i] != ' '; i++) {
                if (i == 0) entry->name[name_len++] = '.';
                entry->name[name_len++] = name8[8 + i];
            }
            entry->name[name_len] = '\0';

            // Convert to lowercase if the filename case bits indicate
            // (FAT32 has NT_RES flags for lowercase name/ext)
            // For now, leave as-is.

            // ── Fill the entry ──────────────────────
            uint32_t cluster = (uint32_t)dirent->first_cluster_lo
                             | ((uint32_t)dirent->first_cluster_hi << 16);
            entry->ino  = cluster;
            entry->size = dirent->file_size;

            if (dirent->attr & FAT_ATTR_DIRECTORY)
                entry->type = VFS_DIR;
            else
                entry->type = VFS_FILE;

            fat_free_sector(sector);
            return 0;
        }

        cluster_index += entries_in_this_cluster;
        current_cluster = fat32_next_cluster(fs, current_cluster);
    }

    // Past end of directory
    entry->name[0] = '\0';
    return 0;
}

// ── Read data from a cluster chain ───────────────────────
// Reads `size` bytes starting at `offset` from the file whose
// first cluster is `first_cluster`.

int fat32_read_data(fat32_fs_t *fs, uint32_t first_cluster,
                    uint64_t offset, uint64_t size, void *buffer)
{
    if (size == 0) return 0;
    if (first_cluster < 2) return -1;

    uint8_t *temp = fat_alloc_sector();
    if (!temp) return -1;

    uint32_t cluster_size = fs->sectors_per_cluster * fs->bytes_per_sector;
    uint8_t *buf = (uint8_t *)buffer;
    uint64_t bytes_remaining = size;
    uint64_t file_offset = offset;

    // Walk the cluster chain
    uint32_t cluster = first_cluster;

    while (cluster < FAT32_EOC_MIN && bytes_remaining > 0) {
        uint64_t cluster_lba = fat32_cluster_to_sector(fs, cluster);

        // If offset is within this cluster
        if (file_offset < cluster_size) {
            uint64_t cluster_offset = file_offset;
            uint64_t to_read = cluster_size - cluster_offset;
            if (to_read > bytes_remaining)
                to_read = bytes_remaining;

            // Read the sectors for this part of the cluster
            uint32_t start_sector = (uint32_t)(cluster_offset / fs->bytes_per_sector);
            uint32_t sector_count = (uint32_t)((to_read + fs->bytes_per_sector - 1)
                                               / fs->bytes_per_sector);

            for (uint32_t s = 0; s < sector_count; s++) {
                if (block_device_read(fs->dev, cluster_lba + start_sector + s, 1, temp) != 0) {
                    fat_free_sector(temp);
                    return -1;
                }

                uint32_t copy_start = (s == 0) ? (cluster_offset % fs->bytes_per_sector) : 0;
                uint32_t copy_size = fs->bytes_per_sector - copy_start;
                if (copy_size > bytes_remaining)
                    copy_size = (uint32_t)bytes_remaining;

                memcpy(buf, temp + copy_start, copy_size);
                buf += copy_size;
                bytes_remaining -= copy_size;
                if (bytes_remaining == 0) break;
            }

            file_offset += to_read;
            if (bytes_remaining == 0) break;

            // Reset file_offset — after the first partial cluster,
            // subsequent clusters are read from offset 0.
            file_offset = 0;
        } else {
            // Skip this cluster
            file_offset -= cluster_size;
        }

        cluster = fat32_next_cluster(fs, cluster);
    }

    fat_free_sector(temp);
    return (bytes_remaining == 0) ? (int)(size) : -1;
}

// ── Write/read a single FAT entry ─────────────────────────
// Reads the FAT sector, modifies one 4-byte entry, writes it
// to both FAT copies.
static int fat32_write_fat_entry(fat32_fs_t *fs, uint32_t cluster, uint32_t value)
{
    if (cluster < 2 || cluster >= FAT32_EOC_MIN) return -1;

    uint64_t fat_offset = (uint64_t)cluster * 4;
    uint64_t sector_lba = fs->fat_start_sector + (fat_offset / fs->bytes_per_sector);
    uint32_t entry_off  = fat_offset % fs->bytes_per_sector;

    uint8_t *sector = fat_alloc_sector();
    if (!sector) return -1;

    int ret = -1;
    // Write FAT1
    if (block_device_read(fs->dev, sector_lba, 1, sector) != 0)
        goto out;
    *(uint32_t *)(sector + entry_off) = value & FAT32_CLUSTER_MASK;
    if (block_device_write(fs->dev, sector_lba, 1, sector) != 0)
        goto out;

    // Write FAT2 (second copy for redundancy)
    uint64_t fat2_lba = sector_lba + (uint64_t)fs->bpb.sectors_per_fat_32;
    if (block_device_write(fs->dev, fat2_lba, 1, sector) != 0)
        goto out;

    ret = 0;
out:
    fat_free_sector(sector);
    return ret;
}

// ── Read a single FAT entry ───────────────────────────────
static uint32_t fat32_read_fat_entry(fat32_fs_t *fs, uint32_t cluster)
{
    if (cluster < 2 || cluster >= FAT32_EOC_MIN)
        return FAT32_EOC_MIN;

    uint64_t fat_offset = (uint64_t)cluster * 4;
    uint64_t sector_lba = fs->fat_start_sector + (fat_offset / fs->bytes_per_sector);
    uint32_t entry_off  = fat_offset % fs->bytes_per_sector;

    uint8_t *sector = fat_alloc_sector();
    if (!sector) return FAT32_EOC_MIN;

    uint32_t val = FAT32_EOC_MIN;
    if (block_device_read(fs->dev, sector_lba, 1, sector) == 0)
        val = *(uint32_t *)(sector + entry_off) & FAT32_CLUSTER_MASK;

    fat_free_sector(sector);
    return val;
}

// ── Free a cluster chain ─────────────────────────────────────
// Walks the cluster chain starting at `first_cluster` and marks
// every cluster as free in the FAT.
static int fat32_free_cluster_chain(fat32_fs_t *fs, uint32_t first_cluster)
{
    uint32_t cluster = first_cluster;
    int safety = 0;

    while (cluster >= 2 && cluster < FAT32_EOC_MIN && safety++ < 0x100000) {
        uint32_t next = fat32_read_fat_entry(fs, cluster);
        if (fat32_write_fat_entry(fs, cluster, FAT32_CLUSTER_FREE) != 0)
            return -1;
        if (next >= FAT32_EOC_MIN)
            break;
        cluster = next;
    }
    return 0;
}

// ── Zero-fill a cluster ──────────────────────────────────────
// Writes zeroes to every sector in the cluster.
static int fat32_zero_cluster(fat32_fs_t *fs, uint32_t cluster)
{
    uint8_t *zero = fat_alloc_sector();
    if (!zero) return -1;
    memset(zero, 0, 512);

    uint64_t lba = fat32_cluster_to_sector(fs, cluster);
    int ret = 0;
    for (uint32_t s = 0; s < fs->sectors_per_cluster; s++) {
        if (block_device_write(fs->dev, lba + s, 1, zero) != 0) {
            ret = -1;
            break;
        }
    }
    fat_free_sector(zero);
    return ret;
}

// ── Find a free cluster ───────────────────────────────────
// Scans the FAT starting from cluster 2.
static uint32_t fat32_find_free_cluster(fat32_fs_t *fs)
{
    uint8_t *sector = fat_alloc_sector();
    if (!sector) return 0;

    uint32_t found_cl = 0;
    for (uint32_t cl = 2; cl < 0x0FFFFFF0; cl++) {
        uint32_t val = fat32_read_fat_entry(fs, cl);
        if (val == FAT32_CLUSTER_FREE) {
            found_cl = cl;
            break;
        }
        // Avoid reading every entry individually — batch by sectors
        if ((cl & 0x7F) == 0x7F) {
            // Check next sector's range
            uint64_t fat_offset = (uint64_t)(cl + 1) * 4;
            uint64_t sector_lba = fs->fat_start_sector + (fat_offset / fs->bytes_per_sector);
            // Read this sector and scan it
            if (block_device_read(fs->dev, sector_lba, 1, sector) != 0)
                break;
            for (int j = 0; j < 128; j++) {
                uint32_t check_cl = cl + 1 + (uint32_t)j;
                if (check_cl >= 0x0FFFFFF0) break;
                uint32_t v = *(uint32_t *)(sector + j * 4) & FAT32_CLUSTER_MASK;
                if (v == FAT32_CLUSTER_FREE) {
                    found_cl = check_cl;
                    goto out;
                }
            }
            cl += 127; // skip past scanned range
        }
    }

out:
    fat_free_sector(sector);
    return found_cl;
}

// ── Allocate a new cluster at end of chain ────────────────
// If prev_cluster != 0, links the previous cluster to the new one.
// Returns the newly allocated cluster, or 0 on failure.
static uint32_t fat32_alloc_cluster(fat32_fs_t *fs, uint32_t prev_cluster)
{
    uint32_t new_cl = fat32_find_free_cluster(fs);
    if (new_cl == 0) {
        debug_fs("FAT: no free clusters\n");
        return 0;
    }

    // Mark as end-of-chain
    if (fat32_write_fat_entry(fs, new_cl, FAT32_EOC_MIN) != 0)
        return 0;

    // Link from previous cluster
    if (prev_cluster != 0) {
        if (fat32_write_fat_entry(fs, prev_cluster, new_cl) != 0) {
            fat32_write_fat_entry(fs, new_cl, FAT32_CLUSTER_FREE);
            return 0;
        }
    }

    return new_cl;
}

// ── Write data to a cluster chain ─────────────────────────
// Writes `size` bytes starting at `offset`.  If the write extends
// past the current end of chain, additional clusters are allocated.
// Returns bytes written, or -1 on error.
static int fat32_write_data(fat32_fs_t *fs, uint32_t first_cluster,
                            uint64_t offset, uint64_t size, const void *buffer)
{
    if (size == 0) return 0;
    if (first_cluster < 2) return -1;

    uint8_t *temp = (uint8_t *)fat_alloc_sector();
    if (!temp) return -1;

    uint32_t cluster_size = fs->sectors_per_cluster * fs->bytes_per_sector;
    const uint8_t *src = (const uint8_t *)buffer;
    uint64_t bytes_remaining = size;
    uint64_t file_offset = offset;
    uint32_t prev_cluster = 0;
    uint32_t cluster = first_cluster;

    // Walk to the cluster containing `offset`
    while (cluster < FAT32_EOC_MIN && file_offset >= cluster_size) {
        prev_cluster = cluster;
        file_offset -= cluster_size;
        cluster = fat32_read_fat_entry(fs, cluster);
    }

    while (bytes_remaining > 0) {
        // If past end of chain, extend
        if (cluster >= FAT32_EOC_MIN) {
            uint32_t new_cl = fat32_alloc_cluster(fs, prev_cluster);
            if (new_cl == 0) break;
            cluster = new_cl;
        }

        uint64_t cluster_lba = fat32_cluster_to_sector(fs, cluster);
        uint64_t cluster_offset = file_offset;
        uint64_t to_write = cluster_size - cluster_offset;
        if (to_write > bytes_remaining)
            to_write = bytes_remaining;

        // Write sector by sector (read-modify-write for partial sectors)
        uint32_t start_sector = (uint32_t)(cluster_offset / fs->bytes_per_sector);
        uint32_t end_sector   = (uint32_t)((cluster_offset + to_write + fs->bytes_per_sector - 1)
                                           / fs->bytes_per_sector);
        uint64_t written_in_cluster = 0;

        for (uint32_t s = start_sector; s < end_sector; s++) {
            uint64_t sector_lba = cluster_lba + s;

            // Read-modify-write
            if (block_device_read(fs->dev, sector_lba, 1, temp) != 0) {
                fat_free_sector(temp);
                return -1;
            }

            uint32_t copy_start = (s == start_sector) ? (uint32_t)(cluster_offset % fs->bytes_per_sector) : 0;
            uint32_t copy_size = fs->bytes_per_sector - copy_start;
            if (copy_size > to_write - written_in_cluster)
                copy_size = (uint32_t)(to_write - written_in_cluster);

            memcpy(temp + copy_start, src, copy_size);
            if (block_device_write(fs->dev, sector_lba, 1, temp) != 0) {
                fat_free_sector(temp);
                return -1;
            }

            src += copy_size;
            written_in_cluster += copy_size;
            bytes_remaining -= copy_size;
            if (bytes_remaining == 0) break;
        }

        file_offset = 0;  // subsequent clusters start at offset 0
        prev_cluster = cluster;
        cluster = fat32_read_fat_entry(fs, cluster);
    }

    fat_free_sector(temp);
    return (int)(size - bytes_remaining);
}

// ── Locate a directory entry by index and return its disk position ──
// On success, sets *sector_lba and *entry_off so the caller can
// write to that location.  Returns 0 on success, -1 on error.
// If the entry at `index` is past the end of the directory,
// *sector_lba and *entry_off point to the first free slot (0x00 marker).
static int fat32_locate_entry(fat32_fs_t *fs, uint32_t dir_cluster,
                              uint64_t index, uint64_t *out_lba,
                              uint32_t *out_off)
{
    uint32_t entries_per_cluster = (fs->sectors_per_cluster * fs->bytes_per_sector) / 32;
    uint64_t remaining = index;
    uint32_t cluster = dir_cluster;

    while (cluster < FAT32_EOC_MIN) {
        if (remaining < entries_per_cluster) {
            uint64_t offset_in_cluster = remaining * 32;
            uint32_t sector_in_cluster = (uint32_t)(offset_in_cluster / fs->bytes_per_sector);
            uint32_t offset_in_sector  = offset_in_cluster % fs->bytes_per_sector;

            *out_lba = fat32_cluster_to_sector(fs, cluster) + sector_in_cluster;
            *out_off = offset_in_sector;
            return 0;
        }
        remaining -= entries_per_cluster;
        cluster = fat32_read_fat_entry(fs, cluster);
    }
    return -1; // index beyond directory
}

// ── Find a free directory slot ────────────────────────────
// Scans the directory cluster chain for the first free entry
// (0x00 = never used, or 0xE5 = deleted).
// Returns the index, or -1 if directory is full.
static int64_t fat32_find_free_slot(fat32_fs_t *fs, uint32_t dir_cluster)
{
    uint32_t entries_per_cluster = (fs->sectors_per_cluster * fs->bytes_per_sector) / 32;
    uint64_t index = 0;
    uint32_t cluster = dir_cluster;
    uint8_t *sector = (uint8_t *)fat_alloc_sector();
    if (!sector) return -1;
    int64_t res = -1;

    while (cluster < FAT32_EOC_MIN) {
        for (uint64_t local = 0; local < entries_per_cluster; local++) {
            uint64_t offset_in_cluster = local * 32;
            uint32_t sector_in_cluster = (uint32_t)(offset_in_cluster / fs->bytes_per_sector);
            uint32_t offset_in_sector  = offset_in_cluster % fs->bytes_per_sector;

            uint64_t sector_lba = fat32_cluster_to_sector(fs, cluster) + sector_in_cluster;
            if (block_device_read(fs->dev, sector_lba, 1, sector) != 0)
                goto out;

            uint8_t first_byte = sector[offset_in_sector];
            if (first_byte == 0x00 || first_byte == 0xE5) {
                res = (int64_t)index;
                goto out;
            }

            index++;
        }
        cluster = fat32_read_fat_entry(fs, cluster);
    }
out:
    fat_free_sector(sector);
    return res;
}

// ── Generate an 8.3 name from a user-supplied filename ────
static void fat32_make_83_name(const char *name, uint8_t out[11])
{
    // Fill with spaces
    for (int i = 0; i < 11; i++) out[i] = ' ';

    // Find extension separator
    const char *dot = NULL;
    int name_len = 0;
    while (name[name_len] != '\0' && name[name_len] != '.')
        name_len++;

    if (name[name_len] == '.') {
        dot = &name[name_len];
        name_len = (int)(dot - name);
    }

    // Copy name (up to 8 chars, uppercase)
    int n = name_len;
    if (n > 8) n = 8;
    for (int i = 0; i < n; i++) {
        char c = name[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        out[i] = (uint8_t)c;
    }

    // Copy extension (up to 3 chars, uppercase)
    if (dot && dot[1] != '\0') {
        const char *ext = dot + 1;
        n = 0;
        while (ext[n] != '\0' && n < 3) n++;
        if (n > 3) n = 3;
        for (int i = 0; i < n; i++) {
            char c = ext[i];
            if (c >= 'a' && c <= 'z') c -= 32;
            out[8 + i] = (uint8_t)c;
        }
    }
}

// ── Write a directory entry at a specific location ────────
static int fat32_write_entry_at(fat32_fs_t *fs, uint64_t lba, uint32_t off,
                                const FAT32_DIRENT *dirent)
{
    uint8_t *sector = (uint8_t *)fat_alloc_sector();
    if (!sector) return -1;
    if (block_device_read(fs->dev, lba, 1, sector) != 0) {
        fat_free_sector(sector);
        return -1;
    }
    memcpy(sector + off, dirent, sizeof(FAT32_DIRENT));
    int ret = block_device_write(fs->dev, lba, 1, sector);
    fat_free_sector(sector);
    return ret;
}

// ── Mark a directory entry as deleted (0xE5) ───────────────
static int fat32_mark_entry_deleted(fat32_fs_t *fs, uint64_t lba, uint32_t off)
{
    uint8_t *sector = (uint8_t *)fat_alloc_sector();
    if (!sector) return -ENOMEM;
    if (block_device_read(fs->dev, lba, 1, sector) != 0) {
        fat_free_sector(sector);
        return -EIO;
    }
    sector[off] = 0xE5;
    int ret = block_device_write(fs->dev, lba, 1, sector);
    fat_free_sector(sector);
    return (ret != 0) ? -EIO : 0;
}

// ── Read a directory entry at a specific location ─────────
static int fat32_read_entry_at(fat32_fs_t *fs, uint64_t lba, uint32_t off,
                               FAT32_DIRENT *dirent)
{
    uint8_t *sector = (uint8_t *)fat_alloc_sector();
    if (!sector) return -1;
    if (block_device_read(fs->dev, lba, 1, sector) != 0) {
        fat_free_sector(sector);
        return -1;
    }
    memcpy(dirent, sector + off, sizeof(FAT32_DIRENT));
    fat_free_sector(sector);
    return 0;
}

// ── Find a directory entry by name ────────────────────────
// Returns the index if found, or -1 if not found.
// If found, optionally fills out_lba/out_off for later modification.
static int64_t fat32_find_by_name(fat32_fs_t *fs, uint32_t dir_cluster,
                                  const char *name,
                                  uint64_t *out_lba, uint32_t *out_off)
{
    uint8_t target[11];
    fat32_make_83_name(name, target);

    uint32_t entries_per_cluster = (fs->sectors_per_cluster * fs->bytes_per_sector) / 32;
    uint64_t index = 0;
    uint32_t cluster = dir_cluster;
    uint8_t *sector = (uint8_t *)fat_alloc_sector();
    if (!sector) return -1;
    int64_t result = -1;

    while (cluster < FAT32_EOC_MIN) {
        for (uint64_t local = 0; local < entries_per_cluster; local++) {
            uint64_t offset_in_cluster = local * 32;
            uint32_t sector_in_cluster = (uint32_t)(offset_in_cluster / fs->bytes_per_sector);
            uint32_t offset_in_sector  = offset_in_cluster % fs->bytes_per_sector;

            uint64_t sector_lba = fat32_cluster_to_sector(fs, cluster) + sector_in_cluster;
            if (block_device_read(fs->dev, sector_lba, 1, sector) != 0)
                goto out;

            uint8_t first_byte = sector[offset_in_sector];
            if (first_byte == 0x00) goto out; // end of directory
            if (first_byte == 0xE5) { index++; continue; } // deleted

            if (sector[offset_in_sector + 0x0B] == FAT_ATTR_LFN) {
                index++;
                continue; // skip LFN
            }

            // Compare 11-byte name
            if (memcmp(sector + offset_in_sector, target, 11) == 0) {
                if (out_lba) *out_lba = sector_lba;
                if (out_off) *out_off = offset_in_sector;
                result = (int64_t)index;
                goto out;
            }
            index++;
        }
        cluster = fat32_read_fat_entry(fs, cluster);
    }
out:
    fat_free_sector(sector);
    return result;
}

// ── Create a new directory entry ──────────────────────────
// Returns the first cluster of the new file (0 if just a directory entry
// with no allocated space), or 0 on error (file already exists).
static uint32_t fat32_create_entry(fat32_fs_t *fs, uint32_t dir_cluster,
                                    const char *name, uint8_t attr)
{
    // Check if name already exists
    if (fat32_find_by_name(fs, dir_cluster, name, NULL, NULL) >= 0)
        return 0; // already exists

    // Find a free slot
    int64_t free_idx = fat32_find_free_slot(fs, dir_cluster);
    if (free_idx < 0) return 0;

    // Get the disk location of that slot
    uint64_t lba;
    uint32_t off;
    if (fat32_locate_entry(fs, dir_cluster, (uint64_t)free_idx, &lba, &off) != 0)
        return 0;

    // Build the directory entry
    FAT32_DIRENT dirent;
    memset(&dirent, 0, sizeof(dirent));
    fat32_make_83_name(name, dirent.name);
    dirent.attr = attr;
    dirent.first_cluster_lo = 0;
    dirent.first_cluster_hi = 0;
    dirent.file_size = 0;

    // Write it
    if (fat32_write_entry_at(fs, lba, off, &dirent) != 0)
        return 0;

    debug_fs("FAT: created '%s' at index %ld\n", name, (long)free_idx);

    // Return a non-zero "ino" — for new files we use the entry index
    // as a temporary identifier. The first data cluster will be allocated
    // on first write.  For the VFS node we store the dir_entry LBA + offset
    // so fat_write/update can find it.
    // Actually, for simplicity, return 1 to indicate success.
    return 1;
}

// ── Helpers for shared FAT file object lifecycle ─────────
static inline uint32_t fat_dir_cluster(fat32_fs_t *fs, vfs_node_t *dir)
{
    if (!dir || dir->type != VFS_DIR) return fs->root_cluster;
    return dir->fs_data ? (uint32_t)(uintptr_t)dir->fs_data : fs->root_cluster;
}

static inline fat_file_object_t *fat_file_obj(vfs_node_t *node)
{
    if (!node || node->type != VFS_FILE) return NULL;
    return (fat_file_object_t *)node->fs_data;
}

static fat_file_object_t *fat_find_linked_obj_locked(fat32_fs_t *fs,
                                                     uint64_t lba,
                                                     uint32_t off)
{
    for (fat_file_object_t *cur = fs->file_objects; cur; cur = cur->next) {
        if (cur->linked && !cur->orphaned &&
            cur->dirent_lba == lba && cur->dirent_offset == off) {
            return cur;
        }
    }
    return NULL;
}

static void fat_unlink_obj_from_list_locked(fat32_fs_t *fs, fat_file_object_t *obj)
{
    fat_file_object_t **pp = &fs->file_objects;
    while (*pp) {
        if (*pp == obj) {
            *pp = obj->next;
            obj->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

// Syncs first_cluster and size back to the on-disk dirent ONLY if obj is still linked & not orphaned
static int fat32_sync_obj_dirent_locked(fat32_fs_t *fs, fat_file_object_t *obj)
{
    if (!fs || !obj || !obj->linked || obj->orphaned) return 0;
    FAT32_DIRENT dirent;
    if (fat32_read_entry_at(fs, obj->dirent_lba, obj->dirent_offset, &dirent) != 0)
        return -1;
    dirent.first_cluster_lo = (uint16_t)(obj->first_cluster & 0xFFFF);
    dirent.first_cluster_hi = (uint16_t)((obj->first_cluster >> 16) & 0xFFFF);
    dirent.file_size        = obj->size;
    return fat32_write_entry_at(fs, obj->dirent_lba, obj->dirent_offset, &dirent);
}

static void fat_orphan_or_reclaim_file_slot_locked(fat32_fs_t *fs,
                                                   vfs_mount_t *mp,
                                                   uint64_t lba,
                                                   uint32_t off,
                                                   uint32_t disk_first_cl,
                                                   fat_file_object_t **out_free_obj)
{
    fat_file_object_t *obj = fat_find_linked_obj_locked(fs, lba, off);
    if (obj) {
        obj->linked = false;
        obj->orphaned = true;
        bool has_active = false;
        if (mp) {
            spin_lock(&mp->active_lock);
            vfs_active_nodes_mark_orphaned_locked(mp, obj->object_id);
            has_active = vfs_active_nodes_has_ino_locked(mp, obj->object_id, NULL) ||
                         (obj->handle_count > 0);
            if (!has_active && !obj->reclaiming) {
                obj->reclaiming = true;
            }
            spin_unlock(&mp->active_lock);
        }
        if (!has_active) {
            if (obj->first_cluster >= 2 && obj->first_cluster < FAT32_EOC_MIN) {
                fat32_free_cluster_chain(fs, obj->first_cluster);
                obj->first_cluster = 0;
            }
#ifdef OS01_HOST_TEST
            fs->test_reclaim_count++;
#endif
            fat_unlink_obj_from_list_locked(fs, obj);
            *out_free_obj = obj;
        }
    } else {
        if (disk_first_cl >= 2 && disk_first_cl < FAT32_EOC_MIN) {
            fat32_free_cluster_chain(fs, disk_first_cl);
        }
#ifdef OS01_HOST_TEST
        fs->test_reclaim_count++;
#endif
    }
}

// ── VFS operations for FAT32 ──────────────────────────────

static int fat_read(struct vfs_node *node, uint64_t offset,
                    uint64_t size, void *buffer)
{
    if (!node || !node->mount || !buffer) return -1;
    if (size == 0) return 0;
    fat32_fs_t *fs = (fat32_fs_t *)node->mount->fs_data;

    fat_lock(fs);
    fat_file_object_t *obj = fat_file_obj(node);
    if (!obj) {
        fat_unlock(fs);
        return -1;
    }
    if (offset >= obj->size) {
        fat_unlock(fs);
        return 0;
    }
    if (size > obj->size - offset) {
        size = obj->size - offset;
    }
    if (obj->first_cluster < 2) {
        fat_unlock(fs);
        return 0;
    }
    int rc = fat32_read_data(fs, obj->first_cluster, offset, size, buffer);
    fat_unlock(fs);
    return rc;
}

/* The write body with the filesystem lock ALREADY held.  The append
 * hook reuses it, so a plain write and an append share the SAME
 * serialization boundary. */
static int fat_write_locked(fat32_fs_t *fs, struct vfs_node *node,
                            fat_file_object_t *obj, uint64_t offset,
                            uint64_t size, void *buffer)
{
    if (obj->first_cluster < 2) {
        uint32_t cl = fat32_alloc_cluster(fs, 0);
        if (cl == 0) return -1;
        obj->first_cluster = cl;
    }

    int written = fat32_write_data(fs, obj->first_cluster, offset, size, buffer);
    if (written > 0 && offset + (uint64_t)written > obj->size) {
        obj->size = (uint32_t)(offset + (uint64_t)written);
    }
    fat32_sync_obj_dirent_locked(fs, obj);
    node->size = obj->size;
    if (node->mount) {
        /* Lock order: the filesystem lock is held, the active lock is
         * taken inside it. */
        spin_lock(&node->mount->active_lock);
        vfs_active_nodes_sync_size_locked(node->mount, obj->object_id, obj->size, 0);
        spin_unlock(&node->mount->active_lock);
    }
    return written;
}

static int fat_write(struct vfs_node *node, uint64_t offset,
                     uint64_t size, void *buffer)
{
    if (!node || !node->mount || !buffer) return -1;
    if (size == 0) return 0;
    fat32_fs_t *fs = (fat32_fs_t *)node->mount->fs_data;

    fat_lock(fs);
    fat_file_object_t *obj = fat_file_obj(node);
    if (!obj) {
        fat_unlock(fs);
        return -1;
    }

    int written = fat_write_locked(fs, node, obj, offset, size, buffer);
    fat_unlock(fs);
    return written;
}

/* Atomic append.  The real EOF is chosen INSIDE the filesystem lock, so
 * two appenders that opened the same file independently cannot pick the
 * same offset and overwrite each other.  The file's offset is advanced
 * to the end of the COMMITTED range before the lock is released. */
static int fat_vfs_append(struct file *f, uint64_t size, const void *buffer)
{
    if (!f || !f->node || !f->node->mount || !buffer || size == 0)
        return -EINVAL;
    struct vfs_node *node = f->node;
    fat32_fs_t *fs = (fat32_fs_t *)node->mount->fs_data;

    fat_lock(fs);
    fat_file_object_t *obj = fat_file_obj(node);
    if (!obj) {
        fat_unlock(fs);
        return -EINVAL;
    }

    uint64_t offset = obj->size;             /* the real end of the file */
    int written = fat_write_locked(fs, node, obj, offset, size, (void *)buffer);
    /* A commit of zero bytes leaves the offset alone. */
    if (written > 0) f->offset = offset + (uint64_t)written;
    fat_unlock(fs);
    return written;
}

static int fat_readdir(struct vfs_node *node, uint64_t index,
                       vfs_dirent_t *entry)
{
    if (!node || !node->mount) return -1;
    fat32_fs_t *fs = (fat32_fs_t *)node->mount->fs_data;

    fat_lock(fs);
    uint32_t dir_cluster = fat_dir_cluster(fs, node);
    int rc = fat32_read_entry(fs, dir_cluster, index, entry);
    fat_unlock(fs);
    return rc;
}

// ── Unlink (delete) a regular file ─────────────────────────
// Marks the directory entry as deleted (0xE5) and frees or defers the cluster chain.
// Returns 0 on success, -ENOENT if not found, -EISDIR if directory.
int fat_unlink(vfs_node_t *dir, const char *name)
{
    if (!dir || !dir->mount || !name) return -EINVAL;
    fat32_fs_t *fs = (fat32_fs_t *)dir->mount->fs_data;
    fat_file_object_t *free_obj = NULL;

    fat_lock(fs);

    uint32_t dir_cluster = fat_dir_cluster(fs, dir);

    // Find the entry
    uint64_t lba;
    uint32_t off;
    int64_t idx = fat32_find_by_name(fs, dir_cluster, name, &lba, &off);
    if (idx < 0) {
        fat_unlock(fs);
        debug_fs("FAT: unlink '%s': not found\n", name);
        return -ENOENT;
    }

    // Read the entry to get the first cluster
    FAT32_DIRENT dirent;
    if (fat32_read_entry_at(fs, lba, off, &dirent) != 0) {
        fat_unlock(fs);
        return -EIO;
    }

    // Refuse to unlink directories via this path (use rmdir)
    if (dirent.attr & FAT_ATTR_DIRECTORY) {
        fat_unlock(fs);
        return -EISDIR;
    }

    uint32_t first_cl = (uint32_t)dirent.first_cluster_lo
                      | ((uint32_t)dirent.first_cluster_hi << 16);

    // Mark the entry as deleted
    int ret = fat32_mark_entry_deleted(fs, lba, off);
    if (ret != 0) {
        fat_unlock(fs);
        return ret;
    }

    fat_orphan_or_reclaim_file_slot_locked(fs, dir->mount, lba, off, first_cl, &free_obj);

    fat_unlock(fs);

    if (free_obj) {
        kfree(free_obj);
    }

    debug_fs("FAT: unlink '%s' ok\n", name);
    return 0;
}

// ── Create a new directory ───────────────────────────────────
// Allocates a cluster, creates "." and ".." entries, and adds
// a directory entry to the parent.
// Returns 0 and publishes the new node in *out, or a negative errno.
int fat_mkdir(vfs_node_t *dir, const char *name, vfs_node_t **out)
{
    if (out) *out = NULL;
    if (!out || !dir || !dir->mount || !name) return -EINVAL;
    fat32_fs_t *fs = (fat32_fs_t *)dir->mount->fs_data;

    // Pre-allocate vfs_node_t and name outside lifecycle lock
    vfs_node_t *node = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    if (!node) return -ENOMEM;

    size_t nlen = strlen(name);
    if (nlen >= VFS_NAME_MAX) nlen = VFS_NAME_MAX - 1;
    node->name = strndup(name, nlen);
    if (!node->name) {
        kfree(node);
        return -ENOMEM;
    }

    fat_lock(fs);

    uint32_t dir_cluster = fat_dir_cluster(fs, dir);

    // Check if name already exists
    if (fat32_find_by_name(fs, dir_cluster, name, NULL, NULL) >= 0) {
        debug_fs("FAT: mkdir '%s': already exists\n", name);
        fat_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EEXIST;
    }

    // Allocate a new cluster for the directory
    uint32_t new_cl = fat32_alloc_cluster(fs, 0);
    if (new_cl == 0) {
        fat_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -ENOSPC;
    }

    // Zero the new cluster
    if (fat32_zero_cluster(fs, new_cl) != 0) {
        fat32_write_fat_entry(fs, new_cl, FAT32_CLUSTER_FREE);
        fat_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    // Build "." entry (points to self)
    FAT32_DIRENT dot;
    memset(&dot, 0, sizeof(dot));
    memset(dot.name, ' ', 11);
    dot.name[0] = '.';
    dot.attr = FAT_ATTR_DIRECTORY;
    dot.first_cluster_lo = (uint16_t)(new_cl & 0xFFFF);
    dot.first_cluster_hi = (uint16_t)((new_cl >> 16) & 0xFFFF);

    uint64_t new_lba = fat32_cluster_to_sector(fs, new_cl);
    if (fat32_write_entry_at(fs, new_lba, 0, &dot) != 0) {
        fat32_free_cluster_chain(fs, new_cl);
        fat_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    // Build ".." entry (points to parent)
    FAT32_DIRENT dotdot;
    memset(&dotdot, 0, sizeof(dotdot));
    memset(dotdot.name, ' ', 11);
    dotdot.name[0] = '.'; dotdot.name[1] = '.';
    dotdot.attr = FAT_ATTR_DIRECTORY;
    uint32_t parent_cl = fat_dir_cluster(fs, dir);
    dotdot.first_cluster_lo = (uint16_t)(parent_cl & 0xFFFF);
    dotdot.first_cluster_hi = (uint16_t)((parent_cl >> 16) & 0xFFFF);

    if (fat32_write_entry_at(fs, new_lba, 32, &dotdot) != 0) {
        fat32_free_cluster_chain(fs, new_cl);
        fat_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    // Create the directory entry in the parent
    if (fat32_create_entry(fs, dir_cluster, name, FAT_ATTR_DIRECTORY) == 0) {
        fat32_free_cluster_chain(fs, new_cl);
        fat_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    // Find the newly created entry to set its first cluster
    uint64_t ent_lba;
    uint32_t ent_off;
    int64_t ent_idx = fat32_find_by_name(fs, dir_cluster, name, &ent_lba, &ent_off);
    if (ent_idx < 0) {
        fat32_free_cluster_chain(fs, new_cl);
        fat_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    FAT32_DIRENT ent;
    if (fat32_read_entry_at(fs, ent_lba, ent_off, &ent) != 0) {
        fat32_free_cluster_chain(fs, new_cl);
        fat_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    ent.first_cluster_lo = (uint16_t)(new_cl & 0xFFFF);
    ent.first_cluster_hi = (uint16_t)((new_cl >> 16) & 0xFFFF);
    if (fat32_write_entry_at(fs, ent_lba, ent_off, &ent) != 0) {
        fat32_free_cluster_chain(fs, new_cl);
        fat_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    node->type = VFS_DIR;
    node->mount = dir->mount;
    node->parent = vfs_node_get(dir);
    node->i_ops = dir->i_ops;
    node->f_ops = dir->f_ops;
    node->mode = S_IFDIR | 0755;
    node->ino = new_cl;
    node->nlink = 2;
    node->fs_data = (void *)(uintptr_t)new_cl;
    node->size = 0;
    node->refcount = 1;

    vfs_active_node_register(node);

    fat_unlock(fs);

    debug_fs("FAT: mkdir '%s' cl=%u ok\n", name, new_cl);
    *out = node;
    return 0;
}

static bool __attribute__((noinline)) fat32_dir_is_empty(fat32_fs_t *fs, uint32_t dir_cluster)
{
    if (dir_cluster < 2 || dir_cluster >= FAT32_EOC_MIN) return true;
    char name_buf[64];
    vfs_dirent_t check_e;
    check_e.name = name_buf;
    for (uint64_t i = 0; i < 512; i++) {
        int r = fat32_read_entry(fs, dir_cluster, i, &check_e);
        if (r == 0 && check_e.name[0] == '\0') break;
        if (r == 0 && strcmp(check_e.name, ".") != 0
            && strcmp(check_e.name, "..") != 0) {
            return false;
        }
    }
    return true;
}

// ── Remove an empty directory ────────────────────────────────
// Verifies the directory contains only "." and "..", then
// marks it deleted and frees its cluster chain.
int fat_rmdir(vfs_node_t *dir, const char *name)
{
    if (!dir || !dir->mount || !name) return -EINVAL;
    fat32_fs_t *fs = (fat32_fs_t *)dir->mount->fs_data;

    fat_lock(fs);

    uint32_t dir_cluster = fat_dir_cluster(fs, dir);

    // Find the entry
    uint64_t ent_lba;
    uint32_t ent_off;
    int64_t idx = fat32_find_by_name(fs, dir_cluster, name, &ent_lba, &ent_off);
    if (idx < 0) {
        fat_unlock(fs);
        debug_fs("FAT: rmdir '%s': not found\n", name);
        return -ENOENT;
    }

    // Read the entry
    FAT32_DIRENT ent;
    if (fat32_read_entry_at(fs, ent_lba, ent_off, &ent) != 0) {
        fat_unlock(fs);
        return -EIO;
    }

    if (!(ent.attr & FAT_ATTR_DIRECTORY)) {
        fat_unlock(fs);
        debug_fs("FAT: rmdir '%s': not a directory\n", name);
        return -ENOTDIR;
    }

    uint32_t target_cl = (uint32_t)ent.first_cluster_lo
                       | ((uint32_t)ent.first_cluster_hi << 16);

    // Verify the directory is empty (only "." and "..")
    if (target_cl >= 2 && target_cl < FAT32_EOC_MIN) {
        if (!fat32_dir_is_empty(fs, target_cl)) {
            fat_unlock(fs);
            debug_fs("FAT: rmdir '%s': not empty\n", name);
            return -ENOTEMPTY;
        }
    }

    // Mark the entry as deleted
    int ret = fat32_mark_entry_deleted(fs, ent_lba, ent_off);
    if (ret != 0) {
        fat_unlock(fs);
        return ret;
    }

    bool has_active = false;
    if (dir->mount) {
        spin_lock(&dir->mount->active_lock);
        vfs_active_nodes_mark_orphaned_locked(dir->mount, target_cl);
        has_active = vfs_active_nodes_has_ino_locked(dir->mount, target_cl, NULL);
        spin_unlock(&dir->mount->active_lock);
    }

    // Free the cluster chain if no active node holds it
    if (!has_active) {
        if (target_cl >= 2 && target_cl < FAT32_EOC_MIN) {
            fat32_free_cluster_chain(fs, target_cl);
        }
#ifdef OS01_HOST_TEST
        fs->test_reclaim_count++;
#endif
    }

    fat_unlock(fs);

    debug_fs("FAT: rmdir '%s' ok\n", name);
    return 0;
}

// ── Rename a file or directory ───────────────────────────────
// Returns 0 on success, -errno on error.
int fat_rename(vfs_node_t *olddir, const char *oldname,
               vfs_node_t *newdir, const char *newname)
{
    if (!olddir || !newdir || !oldname || !newname) return -EINVAL;
    if (!olddir->mount || !newdir->mount) return -EINVAL;

    fat32_fs_t *fs = (fat32_fs_t *)olddir->mount->fs_data;
    fat_file_object_t *free_obj = NULL;

    // Verify both directories are on the same filesystem
    if (olddir->mount != newdir->mount) return -EXDEV;

    fat_lock(fs);

    uint32_t src_dir_cl = fat_dir_cluster(fs, olddir);
    uint32_t dst_dir_cl = fat_dir_cluster(fs, newdir);

    // Find source entry
    uint64_t src_lba;
    uint32_t src_off;
    int64_t src_idx = fat32_find_by_name(fs, src_dir_cl, oldname, &src_lba, &src_off);
    if (src_idx < 0) {
        fat_unlock(fs);
        debug_fs("FAT: rename '%s': source not found\n", oldname);
        return -ENOENT;
    }

    // Read source entry
    FAT32_DIRENT src_ent;
    if (fat32_read_entry_at(fs, src_lba, src_off, &src_ent) != 0) {
        fat_unlock(fs);
        return -EIO;
    }

    // If target already exists, remove it first
    uint64_t dst_lba = 0;
    uint32_t dst_off = 0;
    int64_t dst_idx = fat32_find_by_name(fs, dst_dir_cl, newname, &dst_lba, &dst_off);
    if (dst_idx >= 0 && dst_lba == src_lba && dst_off == src_off) {
        // Same dirent slot (e.g. 8.3 case-alias rename resolves to the same
        // entry): no-op success — keeps the entry, link count and the linked
        // file object intact.
        fat_unlock(fs);
        return 0;
    }
    if (dst_idx >= 0) {
        FAT32_DIRENT dst_ent;
        if (fat32_read_entry_at(fs, dst_lba, dst_off, &dst_ent) != 0) {
            fat_unlock(fs);
            return -EIO;
        }

        uint32_t dst_cl = (uint32_t)dst_ent.first_cluster_lo
                        | ((uint32_t)dst_ent.first_cluster_hi << 16);

        if (src_ent.attr & FAT_ATTR_DIRECTORY) {
            if (!(dst_ent.attr & FAT_ATTR_DIRECTORY)) {
                fat_unlock(fs);
                return -ENOTDIR;
            }
            if (dst_cl >= 2 && dst_cl < FAT32_EOC_MIN) {
                if (!fat32_dir_is_empty(fs, dst_cl)) {
                    fat_unlock(fs);
                    debug_fs("FAT: rename: target dir '%s' not empty\n", newname);
                    return -ENOTEMPTY;
                }
            }
            fat32_mark_entry_deleted(fs, dst_lba, dst_off);

            bool has_active = false;
            if (olddir->mount) {
                spin_lock(&olddir->mount->active_lock);
                vfs_active_nodes_mark_orphaned_locked(olddir->mount, dst_cl);
                has_active = vfs_active_nodes_has_ino_locked(olddir->mount, dst_cl, NULL);
                spin_unlock(&olddir->mount->active_lock);
            }
            if (!has_active) {
                if (dst_cl >= 2 && dst_cl < FAT32_EOC_MIN) {
                    fat32_free_cluster_chain(fs, dst_cl);
                }
#ifdef OS01_HOST_TEST
                fs->test_reclaim_count++;
#endif
            }
        } else {
            if (dst_ent.attr & FAT_ATTR_DIRECTORY) {
                fat_unlock(fs);
                return -EISDIR;
            }
            /* Atomic file-over-file overwrite: update dst dirent in-place with
             * src's cluster/size/attr/timestamps first (single-sector write) so
             * dst never vanishes on power loss, then orphan/reclaim old dst_cl,
             * mark src deleted, and retarget any open src_obj. */
            fat_file_object_t *src_obj = fat_find_linked_obj_locked(fs, src_lba, src_off);
            FAT32_DIRENT new_ent = src_ent;
            uint8_t new_83[11];
            fat32_make_83_name(newname, new_83);
            memcpy(new_ent.name, new_83, 11);
            if (fat32_write_entry_at(fs, dst_lba, dst_off, &new_ent) != 0) {
                fat_unlock(fs);
                return -EIO;
            }
            fat_orphan_or_reclaim_file_slot_locked(fs, olddir->mount, dst_lba, dst_off, dst_cl, &free_obj);
            if (fat32_mark_entry_deleted(fs, src_lba, src_off) != 0) {
                fat_unlock(fs);
                if (free_obj) kfree(free_obj);
                return -EIO;
            }
            if (src_obj) {
                src_obj->parent_cluster = dst_dir_cl;
                src_obj->dirent_lba     = dst_lba;
                src_obj->dirent_offset  = dst_off;
            }
            fat_unlock(fs);
            if (free_obj) {
                kfree(free_obj);
            }
            debug_fs("FAT: rename '%s' → '%s' (in-place atomic replace) ok\n", oldname, newname);
            return 0;
        }
    }

    fat_file_object_t *src_obj = (!(src_ent.attr & FAT_ATTR_DIRECTORY))
        ? fat_find_linked_obj_locked(fs, src_lba, src_off) : NULL;

    uint64_t final_lba = src_lba;
    uint32_t final_off = src_off;

    if (src_dir_cl == dst_dir_cl) {
        // Same directory: update name in place
        uint8_t new_83[11];
        fat32_make_83_name(newname, new_83);
        memcpy(src_ent.name, new_83, 11);
        if (fat32_write_entry_at(fs, src_lba, src_off, &src_ent) != 0) {
            fat_unlock(fs);
            if (free_obj) kfree(free_obj);
            return -EIO;
        }
    } else {
        // Cross-directory: write entry to destination, mark source deleted
        uint8_t new_83[11];
        fat32_make_83_name(newname, new_83);
        memcpy(src_ent.name, new_83, 11);

        int64_t free_idx = fat32_find_free_slot(fs, dst_dir_cl);
        if (free_idx < 0) {
            fat_unlock(fs);
            if (free_obj) kfree(free_obj);
            return -ENOSPC;
        }

        if (fat32_locate_entry(fs, dst_dir_cl, (uint64_t)free_idx, &final_lba, &final_off) != 0) {
            fat_unlock(fs);
            if (free_obj) kfree(free_obj);
            return -EIO;
        }

        if (fat32_write_entry_at(fs, final_lba, final_off, &src_ent) != 0) {
            fat_unlock(fs);
            if (free_obj) kfree(free_obj);
            return -EIO;
        }

        if (fat32_mark_entry_deleted(fs, src_lba, src_off) != 0) {
            fat_unlock(fs);
            if (free_obj) kfree(free_obj);
            return -EIO;
        }
    }

    if (src_obj) {
        src_obj->parent_cluster = dst_dir_cl;
        src_obj->dirent_lba     = final_lba;
        src_obj->dirent_offset  = final_off;
    }

    fat_unlock(fs);

    if (free_obj) {
        kfree(free_obj);
    }

    debug_fs("FAT: rename '%s' → '%s' ok\n", oldname, newname);
    return 0;
}

// ── Truncate a file to a new size ────────────────────────────
int fat_truncate(vfs_node_t *node, uint64_t new_size)
{
    if (!node || !node->mount) return -EINVAL;
    if (node->type != VFS_FILE) return -EISDIR;
    fat32_fs_t *fs = (fat32_fs_t *)node->mount->fs_data;

    fat_lock(fs);
    fat_file_object_t *obj = fat_file_obj(node);
    if (!obj) {
        fat_unlock(fs);
        return -EINVAL;
    }

    if (new_size >= obj->size) {
        obj->size = (uint32_t)new_size;
    } else {
        if (obj->first_cluster < 2) {
            obj->size = (uint32_t)new_size;
        } else if (new_size == 0) {
            fat32_free_cluster_chain(fs, obj->first_cluster);
            obj->first_cluster = 0;
            obj->size = 0;
        } else {
            uint32_t cluster_size = fs->sectors_per_cluster * fs->bytes_per_sector;
            uint64_t clusters_needed = (new_size + cluster_size - 1) / cluster_size;

            uint32_t cluster = obj->first_cluster;
            uint32_t prev = 0;
            uint64_t count = 0;

            while (cluster >= 2 && cluster < FAT32_EOC_MIN && count < clusters_needed) {
                prev = cluster;
                cluster = fat32_read_fat_entry(fs, cluster);
                count++;
            }

            if (prev != 0 && count == clusters_needed) {
                uint32_t rest = fat32_read_fat_entry(fs, prev);
                if (fat32_write_fat_entry(fs, prev, FAT32_EOC_MIN) != 0) {
                    fat_unlock(fs);
                    return -EIO;
                }
                if (rest >= 2 && rest < FAT32_EOC_MIN)
                    fat32_free_cluster_chain(fs, rest);
            }
            obj->size = (uint32_t)new_size;
        }
    }

    fat32_sync_obj_dirent_locked(fs, obj);
    node->size = obj->size;

    if (node->mount) {
        spin_lock(&node->mount->active_lock);
        vfs_active_nodes_sync_size_locked(node->mount, obj->object_id, obj->size, 0);
        spin_unlock(&node->mount->active_lock);
    }

    fat_unlock(fs);
    debug_fs("FAT: truncate to %lu bytes ok\n", (unsigned long)new_size);
    return 0;
}

// ── Create a new regular file ─────────────────────────────
// Returns 0 and publishes the new node in *out, or a negative errno.
int fat_create(vfs_node_t *dir, const char *name, uint32_t mode,
               vfs_node_t **out)
{
    if (out) *out = NULL;
    if (!out || !dir || !dir->mount || !name) return -EINVAL;
    fat32_fs_t *fs = (fat32_fs_t *)dir->mount->fs_data;

    vfs_node_t *node = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    if (!node) return -ENOMEM;

    size_t nlen = strlen(name);
    if (nlen >= VFS_NAME_MAX) nlen = VFS_NAME_MAX - 1;
    node->name = strndup(name, nlen);
    if (!node->name) {
        kfree(node);
        return -ENOMEM;
    }

    fat_file_object_t *obj = (fat_file_object_t *)calloc(1, sizeof(fat_file_object_t));
    if (!obj) {
        kfree(node->name);
        kfree(node);
        return -ENOMEM;
    }

    fat_lock(fs);

    uint32_t dir_cluster = fat_dir_cluster(fs, dir);

    if (fat32_find_by_name(fs, dir_cluster, name, NULL, NULL) >= 0) {
        fat_unlock(fs);
        kfree(obj);
        kfree(node->name);
        kfree(node);
        return -EEXIST;
    }

    if (fat32_create_entry(fs, dir_cluster, name, FAT_ATTR_ARCHIVE) == 0) {
        fat_unlock(fs);
        kfree(obj);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    uint64_t lba = 0;
    uint32_t off = 0;
    if (fat32_find_by_name(fs, dir_cluster, name, &lba, &off) < 0) {
        fat_unlock(fs);
        kfree(obj);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    obj->object_id      = fs->next_object_id++;
    obj->first_cluster  = 0;
    obj->size           = 0;
    obj->parent_cluster = dir_cluster;
    obj->dirent_lba     = lba;
    obj->dirent_offset  = off;
    obj->attr           = FAT_ATTR_ARCHIVE;
    obj->linked         = true;
    obj->orphaned       = false;
    obj->reclaiming     = false;
    obj->handle_count   = 1;
    obj->next           = fs->file_objects;
    fs->file_objects    = obj;

    node->type     = VFS_FILE;
    node->ino      = obj->object_id;
    node->fs_data  = obj;
    node->size     = 0;
    node->mode     = S_IFREG | (mode & 07777u);
    node->nlink    = 1;
    node->mount    = dir->mount;
    node->parent   = vfs_node_get(dir);
    node->i_ops    = dir->i_ops;
    node->f_ops    = dir->f_ops;
    node->refcount = 1;

    vfs_active_node_register(node);

    fat_unlock(fs);
    *out = node;
    return 0;
}

extern const vfs_inode_ops_t fat_iops;
extern const vfs_file_ops_t fat_fops;

static int fat_iop_lookup(struct vfs_node *dir, const char *name,
                          struct vfs_node **out)
{
    if (!out) return -EINVAL;
    *out = NULL;
    if (!dir || !dir->mount || !name) return -EINVAL;
    if (dir->type != VFS_DIR) return -ENOTDIR;

    fat32_fs_t *fs = (fat32_fs_t *)dir->mount->fs_data;

    vfs_node_t *child = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    if (!child) return -ENOMEM;

    char *child_name = strndup(name, VFS_NAME_MAX - 1);
    if (!child_name) {
        kfree(child);
        return -ENOMEM;
    }

    fat_file_object_t *cand_obj = (fat_file_object_t *)calloc(1, sizeof(fat_file_object_t));
    if (!cand_obj) {
        kfree(child_name);
        kfree(child);
        return -ENOMEM;
    }

    fat_lock(fs);

    uint32_t dir_cluster = fat_dir_cluster(fs, dir);

    uint64_t lba = 0;
    uint32_t off = 0;
    int64_t idx = fat32_find_by_name(fs, dir_cluster, name, &lba, &off);
    if (idx < 0) {
        fat_unlock(fs);
        kfree(cand_obj);
        kfree(child_name);
        kfree(child);
        return -ENOENT;
    }

    FAT32_DIRENT dirent;
    if (fat32_read_entry_at(fs, lba, off, &dirent) != 0) {
        fat_unlock(fs);
        kfree(cand_obj);
        kfree(child_name);
        kfree(child);
        return -EIO;
    }

    uint32_t first_cl = (uint32_t)dirent.first_cluster_lo
                      | ((uint32_t)dirent.first_cluster_hi << 16);

    child->name   = child_name;
    child->mount  = dir->mount;
    child->parent = vfs_node_get(dir);
    child->i_ops  = &fat_iops;
    child->f_ops  = &fat_fops;
    child->refcount = 1;

    if (dirent.attr & FAT_ATTR_DIRECTORY) {
        child->type  = VFS_DIR;
        child->size  = 0;
        child->mode  = S_IFDIR | 0755;
        child->nlink = 2;
        child->ino   = first_cl;
        child->fs_data = (void *)(uintptr_t)first_cl;
        kfree(cand_obj);
        cand_obj = NULL;
    } else {
        fat_file_object_t *obj = fat_find_linked_obj_locked(fs, lba, off);
        if (obj) {
            obj->handle_count++;
            kfree(cand_obj);
            cand_obj = NULL;
        } else {
            cand_obj->object_id      = fs->next_object_id++;
            cand_obj->first_cluster  = first_cl;
            cand_obj->size           = dirent.file_size;
            cand_obj->parent_cluster = dir_cluster;
            cand_obj->dirent_lba     = lba;
            cand_obj->dirent_offset  = off;
            cand_obj->attr           = dirent.attr;
            cand_obj->linked         = true;
            cand_obj->orphaned       = false;
            cand_obj->reclaiming     = false;
            cand_obj->handle_count   = 1;
            cand_obj->next           = fs->file_objects;
            fs->file_objects         = cand_obj;
            obj                      = cand_obj;
            cand_obj                 = NULL;
        }
        child->type    = VFS_FILE;
        child->size    = obj->size;
        child->mode    = (obj->attr & FAT_ATTR_READ_ONLY) ? (S_IFREG | 0555) : (S_IFREG | 0755);
        child->nlink   = obj->orphaned ? 0 : 1;
        child->ino     = obj->object_id;
        child->fs_data = obj;
    }

    vfs_active_node_register(child);

    fat_unlock(fs);

    *out = child;
    return 0;
}

static int fat_iop_getattr(struct vfs_node *node, struct stat *buf)
{
    if (!node || !buf) return -1;
    if (node->mount && node->mount->fs_data && node->type == VFS_FILE) {
        fat32_fs_t *fs = (fat32_fs_t *)node->mount->fs_data;
        fat_lock(fs);
        fat_file_object_t *obj = fat_file_obj(node);
        if (obj) {
            node->size  = obj->size;
            node->ino   = obj->object_id;
            node->nlink = obj->orphaned ? 0 : 1;
        }
        fat_unlock(fs);
    }
    return vfs_generic_getattr(node, buf);
}

static void fat_iop_evict_node(struct vfs_node *node)
{
    if (!node || !node->mount || !node->mount->fs_data) return;
    if (node == node->mount->root || (node->node_flags & VFS_NODE_MOUNT_STUB)) {
        vfs_active_node_unregister(node);
        return;
    }

    fat32_fs_t *fs = (fat32_fs_t *)node->mount->fs_data;
    fat_file_object_t *free_obj = NULL;

    fat_lock(fs);
    spin_lock(&node->mount->active_lock);

    vfs_active_node_unregister_locked(node->mount, node);

    if (node->type == VFS_FILE && node->fs_data) {
        fat_file_object_t *obj = (fat_file_object_t *)node->fs_data;
        if (obj->handle_count > 0) {
            obj->handle_count--;
        }
        bool still_active = vfs_active_nodes_has_ino_locked(node->mount, obj->object_id, NULL) ||
                            (obj->handle_count > 0);
        bool should_reclaim = false;
        if (!still_active) {
            if (obj->orphaned && !obj->reclaiming) {
                obj->reclaiming = true;
                should_reclaim = true;
                free_obj = obj;
            } else if (obj->linked && !obj->orphaned) {
                free_obj = obj;
            }
        }
        spin_unlock(&node->mount->active_lock);

        if (should_reclaim) {
            if (obj->first_cluster >= 2 && obj->first_cluster < FAT32_EOC_MIN) {
                fat32_free_cluster_chain(fs, obj->first_cluster);
                obj->first_cluster = 0;
            }
#ifdef OS01_HOST_TEST
            fs->test_reclaim_count++;
#endif
        }
        if (free_obj) {
            fat_unlink_obj_from_list_locked(fs, free_obj);
        }
        fat_unlock(fs);

        if (free_obj) {
            kfree(free_obj);
        }
        return;
    }

    if (node->type == VFS_DIR && (node->node_flags & VFS_NODE_ORPHANED)) {
        bool still_active = vfs_active_nodes_has_ino_locked(node->mount, node->ino, NULL);
        spin_unlock(&node->mount->active_lock);
        if (!still_active) {
            if (node->ino >= 2 && node->ino < FAT32_EOC_MIN) {
                fat32_free_cluster_chain(fs, (uint32_t)node->ino);
            }
#ifdef OS01_HOST_TEST
            fs->test_reclaim_count++;
#endif
        }
        fat_unlock(fs);
        return;
    }

    spin_unlock(&node->mount->active_lock);
    fat_unlock(fs);
}

const vfs_inode_ops_t fat_iops = {
    .lookup     = fat_iop_lookup,
    .getattr    = fat_iop_getattr,
    .create     = fat_create,
    .unlink     = fat_unlink,
    .mkdir      = fat_mkdir,
    .rmdir      = fat_rmdir,
    .rename     = fat_rename,
    .truncate   = fat_truncate,
    .evict_node = fat_iop_evict_node,
};

const vfs_file_ops_t fat_fops = {
    .read     = fat_read,
    .write    = fat_write,
    .append   = fat_vfs_append,
    .readdir  = fat_readdir,
};

// ── Initialize a FAT32 volume (no vfs_mount) ───────────────

int fat32_init(block_device_t *dev, fat32_fs_t **out_fs)
{
    *out_fs = NULL;
    if (!dev) return -1;

    // Read sector 0 (BPB)
    uint8_t *sector = (uint8_t *)fat_alloc_sector();
    if (!sector) return -1;
    if (block_device_read(dev, 0, 1, sector) != 0) {
        debug_fs("FAT: failed to read boot sector\n");
        fat_free_sector(sector);
        return -1;
    }

    FAT32_BPB *bpb = (FAT32_BPB *)sector;

    // Validate BPB: check for 0x55 0xAA signature (bytes at offset 510-511)
    if (sector[510] != 0x55 || sector[511] != 0xAA) {
        debug_fs("FAT: boot sector signature missing (%02x %02x)\n",
                       sector[510], sector[511]);
        fat_free_sector(sector);
        return -1;
    }

    // For FAT32: sectors_per_fat_16 must be 0, and sectors_per_fat_32 > 0
    if (bpb->sectors_per_fat_16 != 0) {
        // Could be FAT12/16 — check total sectors
        debug_fs("FAT: not FAT32 (FAT16=%u, total=%u)\n",
                 bpb->sectors_per_fat_16,
                 (bpb->total_sectors_16 != 0)
                     ? bpb->total_sectors_16 : bpb->total_sectors_32);
        fat_free_sector(sector);
        return -1;
    }

    if (bpb->sectors_per_fat_32 == 0) {
        debug_fs("FAT: invalid FAT32: sectors_per_fat=0\n");
        fat_free_sector(sector);
        return -1;
    }

    // Allocate private data
    fat32_fs_t *fs = (fat32_fs_t *)calloc(1, sizeof(fat32_fs_t));
    if (!fs) {
        fat_free_sector(sector);
        return -1;
    }

    memcpy(&fs->bpb, bpb, sizeof(FAT32_BPB));
    fs->dev = dev;
    fs->bytes_per_sector = fs->bpb.bytes_per_sector;
    fs->sectors_per_cluster = fs->bpb.sectors_per_cluster;
    fs->root_cluster = fs->bpb.root_cluster;

    // Calculate sector offsets (absolute LBAs)
    uint32_t partition_start = 0;  // disk.img is raw FAT32, no partition table

    fs->fat_start_sector = partition_start + fs->bpb.reserved_sectors;
    fs->first_data_sector = partition_start
                          + fs->bpb.reserved_sectors
                          + ((uint32_t)fs->bpb.num_fats * fs->bpb.sectors_per_fat_32);

    debug_fs("FAT32: mounted (BpS=%u, SpC=%u, FATs=%u, FATsec=%u, rootClus=%u)\n",
                   fs->bytes_per_sector, fs->sectors_per_cluster,
                   fs->bpb.num_fats, fs->bpb.sectors_per_fat_32, fs->root_cluster);
    debug_fs("FAT32: FAT start=%u, data start=%u\n",
                   fs->fat_start_sector, fs->first_data_sector);

    fat_free_sector(sector);

    // Validate the root cluster
    debug_fs("FAT32: root directory at cluster %u (LBA %lu)\n",
                   fs->root_cluster,
                   fat32_cluster_to_sector(fs, fs->root_cluster));

    mutex_init(&fs->lock);
    fs->next_object_id = FAT_OBJECT_ID_BASE;
    fs->file_objects = NULL;

    *out_fs = fs;
    return 0;
}

static int fat_fs_mount(struct vfs_mount *mp, block_device_t *dev, void *data)
{
    (void)data;
    fat32_fs_t *fs = NULL;
    int rc = fat32_init(dev, &fs);
    if (rc != 0) {
        return rc < 0 ? rc : -EIO;
    }
    mp->i_ops = &fat_iops;
    mp->f_ops = &fat_fops;
    mp->fs_data = fs;
    mp->root->i_ops = &fat_iops;
    mp->root->f_ops = &fat_fops;
    mp->root->ino = fs->root_cluster;
    mp->root->mode = S_IFDIR | 0755;
    mp->root->nlink = 2;
    mp->root->fs_data = (void *)(uintptr_t)fs->root_cluster;
    return 0;
}

static void fat_fs_unmount(struct vfs_mount *mp)
{
    if (!mp || !mp->fs_data) return;
    fat32_fs_t *fs = (fat32_fs_t *)mp->fs_data;
    fat_file_object_t *cur = fs->file_objects;
    while (cur) {
        fat_file_object_t *next = cur->next;
        kfree(cur);
        cur = next;
    }
    fs->file_objects = NULL;
    kfree(fs);
    mp->fs_data = NULL;
}

static vfs_fs_type_t fat_fs_type = {
    .name     = "vfat",
    .fs_flags = VFS_FS_REQUIRES_DEV | VFS_FS_CASE_INSENSITIVE,
    .mount    = fat_fs_mount,
    .unmount  = fat_fs_unmount,
};

int fat_register_fs(void)
{
    return vfs_register_filesystem(&fat_fs_type);
}
