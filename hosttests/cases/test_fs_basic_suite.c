/* @os01-test
 * id: test_fs_basic_suite
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: nightly
 * link: fs-basic-suite
 * scenarios: [fs.canon.contract, fs.elf.validate, fs.fat32.basic, fs.vfs.basic]
 */
/* Aggregated VFS basic, FAT32 basic, and ELF validate host suite. */
#include "test_framework.h"

#include <string.h>
#include <stdint.h>
#include <stdlib.h>

/* ── Minimal VFS type definitions ───────────────── */
#define VFS_FILE   1
#define VFS_DIR    2
#define VFS_NAME_MAX 256

typedef struct vfs_node     vfs_node_t;
typedef struct vfs_dirent   vfs_dirent_t;
typedef struct vfs_mount    vfs_mount_t;

typedef struct vfs_inode_ops {
    vfs_node_t *(*create)(vfs_node_t *, const char *);
} vfs_inode_ops_t;

typedef struct vfs_file_ops {
    int (*read)(vfs_node_t *, uint64_t, uint64_t, void *);
    int (*write)(vfs_node_t *, uint64_t, uint64_t, void *);
    int (*readdir)(vfs_node_t *, uint64_t, vfs_dirent_t *);
} vfs_file_ops_t;

struct vfs_dirent {
    char     name[VFS_NAME_MAX];
    uint64_t size;
    uint8_t  type;
    uint64_t ino;
};

struct vfs_node {
    char                  name[VFS_NAME_MAX];
    uint64_t              size;
    uint8_t               type;
    vfs_mount_t          *mount;
    void                 *fs_data;
    vfs_node_t           *parent;
    const vfs_inode_ops_t *i_ops;
    const vfs_file_ops_t  *f_ops;
    uint32_t              refcount;
};

struct vfs_mount {
    void                  *dev;
    const char            *path;
    vfs_node_t            *root;
    const vfs_inode_ops_t *i_ops;
    const vfs_file_ops_t  *f_ops;
    void                  *fs_data;
};

/* ── Fake filesystem (in-memory) ────────────────── */
typedef struct {
    char     name[256];
    uint8_t  type;
    uint64_t size;
    void    *data;
} fake_file_t;

#define FAKE_FILES 16
static fake_file_t fake_fs[FAKE_FILES];
static int fake_fs_count = 0;

static void fake_build_tree(void) {
    fake_fs_count = 0;
    memcpy(fake_fs[0].name, ".", 2);     fake_fs[0].type = VFS_DIR;
    memcpy(fake_fs[1].name, "..", 3);    fake_fs[1].type = VFS_DIR;
    memcpy(fake_fs[2].name, "README.TXT", 11); fake_fs[2].type = VFS_FILE;
    fake_fs[2].size = 13;  fake_fs[2].data = strdup("Hello, World!");
    memcpy(fake_fs[3].name, "SUBDIR", 7); fake_fs[3].type = VFS_DIR;
    memcpy(fake_fs[4].name, "HELLO.TXT", 10); fake_fs[4].type = VFS_FILE;
    fake_fs[4].size = 5;   fake_fs[4].data = malloc(6); memcpy(fake_fs[4].data, "HELLO", 6);
    memcpy(fake_fs[5].name, "BIGFILE.BIN", 12); fake_fs[5].type = VFS_FILE;
    fake_fs[5].size = 100;
    char *big = malloc(101); memset(big, 'B', 100); big[100] = 0;
    fake_fs[5].data = big;
    fake_fs_count = 6;
}

/* ── Fake VFS operations ─────────────────────────── */
static int fake_readdir(vfs_node_t *node, uint64_t idx, vfs_dirent_t *entry) {
    (void)node;
    if (!entry) return -1;
    if (idx >= (uint64_t)fake_fs_count) { entry->name[0] = '\0'; return 0; }
    memset(entry->name, 0, VFS_NAME_MAX);
    memcpy(entry->name, fake_fs[idx].name, strlen(fake_fs[idx].name) + 1);
    entry->type = fake_fs[idx].type;
    entry->size = fake_fs[idx].size;
    entry->ino = (uint32_t)idx;
    return 0;
}

static int fake_read(vfs_node_t *node, uint64_t off, uint64_t sz, void *buf) {
    if (!node || !node->fs_data) return -1;
    fake_file_t *f = (fake_file_t *)node->fs_data;
    if (off >= f->size) return 0;
    uint64_t avail = f->size - off;
    if (sz > avail) sz = avail;
    if (sz > 0) memcpy(buf, (uint8_t*)f->data + off, sz);
    return (int)sz;
}

static vfs_node_t *fake_create(vfs_node_t *dir, const char *name) {
    (void)dir;
    if (fake_fs_count >= FAKE_FILES) return NULL;
    memcpy(fake_fs[fake_fs_count].name, name, strlen(name)+1);
    fake_fs[fake_fs_count].type = VFS_FILE;
    fake_fs[fake_fs_count].size = 0;
    fake_fs[fake_fs_count].data = malloc(1);
    fake_fs_count++;
    vfs_node_t *n = malloc(sizeof(vfs_node_t)); memset(n, 0, sizeof(vfs_node_t));
    if (!n) return NULL;
    size_t nnl = strlen(name); memcpy(n->name, name, nnl+1); n->type = VFS_FILE;
    n->fs_data = &fake_fs[fake_fs_count - 1];
    n->refcount = 1;
    return n;
}

static const vfs_inode_ops_t fake_iops = {
    .create  = fake_create,
};

static const vfs_file_ops_t fake_fops = {
    .read    = fake_read,
    .readdir = fake_readdir,
};

static vfs_mount_t fake_mount;

/* ── Case-insensitive name compare (like kernel's) ─ */
static int name_cmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'a' && ca <= 'z') ca -= 32;
        if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

/* ── Path tokenizer (same algorithm as kernel VFS) ─ */
static int tokenize(const char *path, char **components, int max) {
    char copy[VFS_NAME_MAX];
    strcpy(copy, path);
    char *p = copy;
    int count = 0;
    while (*p && count < max) {
        while (*p == '/') p++;
        if (*p == '\0') break;
        components[count++] = p;
        while (*p && *p != '/') p++;
        if (*p == '/') { *p = '\0'; p++; }
    }
    return count;
}

/* ── Tests ──────────────────────────────────────────── */

static void test_vfs_case_insensitive(void) {
    /* Verify that FAT32 case-insensitive name matching works */
    assert_eq(name_cmp("README.TXT", "readme.txt"), 0);
    assert_true(name_cmp("README.TXT", "readme.tx") > 0);
    assert_true(name_cmp("ABC", "ABD") < 0);
    assert_eq(name_cmp("ABC", "ABC"), 0);
}

static void test_vfs_readdir_root(void) {
    fake_build_tree();
    memset(&fake_mount, 0, sizeof(fake_mount));
    fake_mount.root = malloc(sizeof(vfs_node_t)); memset(fake_mount.root, 0, sizeof(vfs_node_t));
    strcpy(fake_mount.root->name, "/");
    fake_mount.root->type = VFS_DIR;
    fake_mount.root->i_ops = &fake_iops;
    fake_mount.root->f_ops = &fake_fops;
    fake_mount.path = "/";

    vfs_dirent_t entry;
    int r = fake_readdir(NULL, 0, &entry);
    assert_eq(r, 0);
    assert_str_eq(entry.name, ".");

    memset(&entry, 0, sizeof(entry));
    r = fake_readdir(NULL, 2, &entry);
    assert_eq(r, 0);
    assert_str_eq(entry.name, "README.TXT");
    assert_eq(entry.type, VFS_FILE);
    assert_eq(entry.size, 13);
}

static void test_vfs_read_file(void) {
    fake_build_tree();
    /* Simulate opening and reading README.TXT */
    vfs_node_t node;
    memset(&node, 0, sizeof(node));
    node.fs_data = &fake_fs[2];
    strcpy(node.name, "README.TXT");

    char buf[32];
    memset(buf, 0, sizeof(buf));
    memset(buf, 0, sizeof(buf));
    int n = fake_read(&node, 0, 32, buf);
    assert_eq(n, 13);
    assert_str_eq(buf, "Hello, World!");
}

static void test_vfs_path_tokenizer_simple(void) {
    char path[] = "/foo/bar/baz";
    char *p = path;
    char *comp[8];
    int n = 0;
    while (*p) {
        while (*p == '/') p++;
        if (*p == '\0') break;
        comp[n++] = p;
        while (*p && *p != '/') p++;
        if (*p == '/') { *p = '\0'; p++; }
    }
    assert_eq(n, 3);
    assert_str_eq(comp[0], "foo");
    assert_str_eq(comp[1], "bar");
    assert_str_eq(comp[2], "baz");
}

static void test_vfs_path_tokenizer_root(void) {
    char path[] = "/";
    char *p = path;
    char *comp[8];
    int n = 0;
    while (*p) {
        while (*p == '/') p++;
        if (*p == '\0') break;
        comp[n++] = p;
        while (*p && *p != '/') p++;
        if (*p == '/') { *p = '\0'; p++; }
    }
    assert_eq(n, 0);
}

static void test_vfs_path_tokenizer_relative(void) {
    char path[] = "a/b/c";
    char *p = path;
    char *comp[8];
    int n = 0;
    while (*p) {
        while (*p == '/') p++;
        if (*p == '\0') break;
        comp[n++] = p;
        while (*p && *p != '/') p++;
        if (*p == '/') { *p = '\0'; p++; }
    }
    assert_eq(n, 3);
    assert_str_eq(comp[0], "a");
    assert_str_eq(comp[1], "b");
    assert_str_eq(comp[2], "c");
}

static void test_vfs_path_tokenizer_trailing_slash(void) {
    char path[] = "/foo/bar/";
    char *p = path;
    char *comp[8];
    int n = 0;
    while (*p) {
        while (*p == '/') p++;
        if (*p == '\0') break;
        comp[n++] = p;
        while (*p && *p != '/') p++;
        if (*p == '/') { *p = '\0'; p++; }
    }
    assert_eq(n, 2);
    assert_str_eq(comp[0], "foo");
    assert_str_eq(comp[1], "bar");
}

static void test_vfs_readdir_all_entries(void) {
    fake_build_tree();
    int count = 0;
    vfs_dirent_t entry;
    for (uint64_t i = 0; i < 20; i++) {
        if (fake_readdir(NULL, i, &entry) != 0) break;
        if (entry.name[0] == '\0') break;
        count++;
    }
    assert_eq(count, 6);
}


/* ── fat32_basic cases ── */

#include <block/blockdev.h>


/* ── FAT32 constants (from kernel headers) ───────── */
#define FAT32_EOC_MIN       0x0FFFFFF8
#define FAT32_CLUSTER_MASK  0x0FFFFFFF
#define FAT32_CLUSTER_FREE  0x00000000

/* ── Minimal FAT32 structures ────────────────────── */
typedef struct {
    uint8_t  jmp[3];
    char     oem[8];
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t  num_fats;
    uint16_t root_entries;
    uint16_t total_sectors_16;
    uint8_t  media;
    uint16_t sectors_per_fat_16;
    uint16_t sectors_per_track;
    uint16_t num_heads;
    uint32_t hidden_sectors;
    uint32_t total_sectors_32;
    uint32_t sectors_per_fat_32;
    uint16_t ext_flags;
    uint16_t fs_version;
    uint32_t root_cluster;
    uint16_t fs_info;
    uint16_t backup_boot;
    uint8_t  reserved[12];
    uint8_t  drive_number;
    uint8_t  reserved1;
    uint8_t  boot_sig;
    uint32_t volume_id;
    char     volume_label[11];
    char     fs_type[8];
} __attribute__((packed)) FAT32_BPB;

typedef struct {
    uint8_t  name[11];
    uint8_t  attr;
    uint8_t  nt_reserved;
    uint8_t  creation_tenths;
    uint16_t creation_time;
    uint16_t creation_date;
    uint16_t access_date;
    uint16_t first_cluster_hi;
    uint16_t write_time;
    uint16_t write_date;
    uint16_t first_cluster_lo;
    uint32_t file_size;
} __attribute__((packed)) FAT32_DIRENT;

typedef struct {
    void    *dev;
    FAT32_BPB bpb;
    uint32_t fat_start_sector;
    uint32_t first_data_sector;
    uint32_t sectors_per_cluster;
    uint16_t bytes_per_sector;
    uint32_t root_cluster;
} fat32_fs_t;

/* ── Mock block device (in-memory) ────────────────── */
#define BLOCK_SIZE 512
#define BLOCK_COUNT 65536
static uint8_t mock_disk[BLOCK_SIZE * BLOCK_COUNT];

static int mock_block_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf) {
    (void)dev;
    if (lba + count > BLOCK_COUNT) return -1;
    memcpy(buf, mock_disk + lba * BLOCK_SIZE, count * BLOCK_SIZE);
    return 0;
}

static const struct block_device_ops mock_ops = {
    .read = mock_block_read,
};

static block_device_t mock_dev = {
    .name = "mock",
    .sector_count = BLOCK_COUNT,
    .sector_size = BLOCK_SIZE,
    .present = 1,
    .kind = BLOCK_DISK,
    .ops = &mock_ops,
};


/* ── Helper: format mock disk as FAT32 ────────────── */
static void format_mock_fat32(void) {
    memset(mock_disk, 0, sizeof(mock_disk));
    FAT32_BPB *bpb = (FAT32_BPB *)mock_disk;

    bpb->bytes_per_sector = 512;
    bpb->sectors_per_cluster = 1;
    bpb->reserved_sectors = 32;
    bpb->num_fats = 2;
    bpb->sectors_per_fat_32 = 64;
    bpb->root_cluster = 2;
    bpb->total_sectors_32 = 65536;
    bpb->media = 0xF8;
    bpb->sectors_per_fat_16 = 0;  /* indicates FAT32 */

    /* Boot signature */
    mock_disk[510] = 0x55;
    mock_disk[511] = 0xAA;

    /* FAT chain: cluster 2 = EOC (root dir is 1 cluster) */
    uint32_t fat_start = bpb->reserved_sectors;
    uint32_t *fat = (uint32_t *)(mock_disk + fat_start * BLOCK_SIZE);
    fat[2] = FAT32_EOC_MIN;  /* cluster 2 is end-of-chain */

    /* Root directory: empty (no entries) */
    uint32_t data_start = fat_start + bpb->num_fats * bpb->sectors_per_fat_32;
    uint32_t root_sector = data_start + (2 - 2) * bpb->sectors_per_cluster;
    /* root dir at root_sector — stays zeroed (empty) */
}

/* ── FAT32 logical functions (test targets) ───────── */

static uint32_t fat32_next_cluster(fat32_fs_t *fs, uint32_t current) {
    if (current >= FAT32_EOC_MIN) return FAT32_EOC_MIN;
    uint64_t fat_offset = (uint64_t)current * 4;
    uint64_t sector_lba = fs->fat_start_sector + (fat_offset / fs->bytes_per_sector);
    uint32_t entry_off = fat_offset % fs->bytes_per_sector;
    uint8_t sector[512];
    if (mock_block_read(NULL, sector_lba, 1, sector) != 0) return FAT32_EOC_MIN;
    return *(uint32_t *)(sector + entry_off) & FAT32_CLUSTER_MASK;
}

static uint64_t fat32_cluster_to_sector(fat32_fs_t *fs, uint32_t cluster) {
    if (cluster < 2) return fs->first_data_sector;
    return fs->first_data_sector + ((uint64_t)(cluster - 2) * fs->sectors_per_cluster);
}

/* ── Tests ──────────────────────────────────────────── */
static fat32_fs_t test_fs;

static void test_fat32_cluster_to_sector(void) {
    memset(&test_fs, 0, sizeof(test_fs));
    test_fs.bytes_per_sector = 512;
    test_fs.sectors_per_cluster = 1;
    test_fs.fat_start_sector = 32;
    test_fs.first_data_sector = 32 + 2 * 64; /* reserved + 2 FATs * 64 sectors */
    test_fs.root_cluster = 2;

    /* cluster 2 → first_data_sector (data_start + 0) */
    uint64_t s = fat32_cluster_to_sector(&test_fs, 2);
    assert_eq(s, (uint64_t)(32 + 2 * 64));
    s = fat32_cluster_to_sector(&test_fs, 3);
    assert_eq(s, (uint64_t)(32 + 2 * 64 + 1));
}

static void test_fat32_next_cluster_eoc(void) {
    assert_eq(fat32_next_cluster(&test_fs, FAT32_EOC_MIN), FAT32_EOC_MIN);
    assert_eq(fat32_next_cluster(&test_fs, FAT32_EOC_MIN + 1), FAT32_EOC_MIN);
}

static void test_fat32_mount_validation(void) {
    format_mock_fat32();
    FAT32_BPB *bpb = (FAT32_BPB *)mock_disk;

    /* Validate BPB signature */
    assert_eq(mock_disk[510], 0x55);
    assert_eq(mock_disk[511], 0xAA);

    /* Validate FAT32 detection */
    assert_eq(bpb->sectors_per_fat_16, 0);  /* must be 0 for FAT32 */
    assert_eq(bpb->sectors_per_fat_32, 64); /* must be > 0 */

    /* Validate computed offsets */
    uint32_t fat_start = bpb->reserved_sectors;
    uint32_t data_start = fat_start + bpb->num_fats * bpb->sectors_per_fat_32;
    assert_eq(fat_start, 32);
    assert_eq(data_start, 32 + 2 * 64);
}

static void test_fat32_root_dir_empty(void) {
    format_mock_fat32();
    fat32_fs_t fs;
    memset(&fs, 0, sizeof(fs));
    fs.bytes_per_sector = 512;
    fs.sectors_per_cluster = 1;
    fs.root_cluster = 2;
    fs.fat_start_sector = 32;
    fs.first_data_sector = 32 + 2 * 64;

    /* Read first entry in root dir — should be empty (all zeros) */
    uint32_t root_sector = (uint32_t)fat32_cluster_to_sector(&fs, fs.root_cluster);
    uint8_t sector[512];
    mock_block_read(NULL, root_sector, 1, sector);
    int empty = 1;
    for (int i = 0; i < 512; i += 32) {
        if (sector[i] != 0) { empty = 0; break; }
    }
    assert_true(empty);
}

static void test_fat32_next_cluster_chain(void) {
    format_mock_fat32();
    fat32_fs_t fs;
    memset(&fs, 0, sizeof(fs));
    fs.bytes_per_sector = 512;
    fs.sectors_per_cluster = 1;
    fs.fat_start_sector = 32;
    fs.first_data_sector = 32 + 2 * 64;

    /* Manually set up a chain: 2 → 3 → 4 → EOC */
    uint32_t *fat = (uint32_t *)(mock_disk + 32 * BLOCK_SIZE);
    fat[2] = 3;
    fat[3] = 4;
    fat[4] = FAT32_EOC_MIN;

    assert_eq(fat32_next_cluster(&fs, 2), 3);
    assert_eq(fat32_next_cluster(&fs, 3), 4);
    assert_eq(fat32_next_cluster(&fs, 4), FAT32_EOC_MIN);
}


/* ── elf_validate cases ── */


/* ── ELF constants ───────────────────────────────── */
#define EI_NIDENT 16
#define EI_MAG0   0
#define EI_MAG1   1
#define EI_MAG2   2
#define EI_MAG3   3
#define EI_CLASS  4
#define EI_DATA   5

#define ELFMAG0   0x7f
#define ELFMAG1   'E'
#define ELFMAG2   'L'
#define ELFMAG3   'F'
#define ELFCLASS64 2
#define ELFDATA2LSB 1

#define EM_X86_64 0x3e
#define ET_EXEC   2

typedef struct {
    unsigned char e_ident[EI_NIDENT];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} __attribute__((packed)) elf64_ehdr_t;

/* ── Simulated VFS node with read callback ────────── */
typedef struct elf_mock_node {
    void    *data;
    uint64_t size;
    int      id;
} elf_mock_node_t;

static int vfs_read(elf_mock_node_t *node, uint64_t offset, uint64_t size, void *buf) {
    if (offset + size > node->size) return -1;
    memcpy(buf, (uint8_t*)node->data + offset, size);
    return (int)size;
}

/* ── elf_validate (translated from kernel code) ──── */
static int elf_validate(elf_mock_node_t *node) {
    unsigned char ident[EI_NIDENT];
    int ret = vfs_read(node, 0, EI_NIDENT, ident);
    if (ret != EI_NIDENT) return -1;

    if (ident[EI_MAG0] != ELFMAG0 || ident[EI_MAG1] != ELFMAG1 ||
        ident[EI_MAG2] != ELFMAG2 || ident[EI_MAG3] != ELFMAG3)
        return -1;
    if (ident[EI_CLASS] != ELFCLASS64 || ident[EI_DATA] != ELFDATA2LSB)
        return -1;
    return 0;
}

/* ── Build a valid ELF64 header ───────────────────── */
static void build_valid_elf64_header(elf64_ehdr_t *hdr) {
    memset(hdr, 0, sizeof(elf64_ehdr_t));
    hdr->e_ident[EI_MAG0] = ELFMAG0;
    hdr->e_ident[EI_MAG1] = ELFMAG1;
    hdr->e_ident[EI_MAG2] = ELFMAG2;
    hdr->e_ident[EI_MAG3] = ELFMAG3;
    hdr->e_ident[EI_CLASS] = ELFCLASS64;
    hdr->e_ident[EI_DATA] = ELFDATA2LSB;
    hdr->e_type = ET_EXEC;
    hdr->e_machine = EM_X86_64;
    hdr->e_version = 1;
    hdr->e_entry = 0x401000;
    hdr->e_phoff = sizeof(elf64_ehdr_t);
    hdr->e_ehsize = sizeof(elf64_ehdr_t);
    hdr->e_phentsize = sizeof(uint64_t) * 8; /* sizeof(elf64_phdr_t) approx */
    hdr->e_phnum = 1;
}

/* ── Tests ──────────────────────────────────────────── */

static void test_elf_validate_valid(void) {
    elf64_ehdr_t hdr;
    build_valid_elf64_header(&hdr);

    elf_mock_node_t node;
    node.data = &hdr;
    node.size = sizeof(hdr);

    assert_eq(elf_validate(&node), 0);
}

static void test_elf_validate_bad_magic(void) {
    unsigned char data[16];
    memset(data, 0, sizeof(data));
    data[0] = 0x7F; data[1] = 'E'; data[2] = 'L'; data[3] = 'X'; /* wrong */
    data[4] = ELFCLASS64;
    data[5] = ELFDATA2LSB;

    elf_mock_node_t node;
    node.data = data;
    node.size = sizeof(data);

    assert_eq(elf_validate(&node), -1);
}

static void test_elf_validate_not_64bit(void) {
    elf64_ehdr_t hdr;
    build_valid_elf64_header(&hdr);
    hdr.e_ident[EI_CLASS] = 1; /* ELFCLASS32 */

    elf_mock_node_t node;
    node.data = &hdr;
    node.size = sizeof(hdr);

    assert_eq(elf_validate(&node), -1);
}

static void test_elf_validate_big_endian(void) {
    elf64_ehdr_t hdr;
    build_valid_elf64_header(&hdr);
    hdr.e_ident[EI_DATA] = 2; /* ELFDATA2MSB */

    elf_mock_node_t node;
    node.data = &hdr;
    node.size = sizeof(hdr);

    assert_eq(elf_validate(&node), -1);
}

static void test_elf_validate_truncated(void) {
    unsigned char data[4] = {0x7F, 'E', 'L', 'F'};

    elf_mock_node_t node;
    node.data = data;
    node.size = 4;

    assert_eq(elf_validate(&node), -1);
}


/* ── Aggregated from test_canon.c ── */
#include <tty/canon.h>
#include <string.h>
#include <stdlib.h>

#define RING_SZ 16

/* Simulated input ring (like tty ring: producer head, consumer tail) */
static void canon_push(char *ring, int *head, char c)
{
    ring[*head] = c;
    *head = (*head + 1) % RING_SZ;
}

TEST_FUNC(test_no_line_no_read) {
    char ring[RING_SZ] = {0};
    int head = 0, tail = 0;
    canon_buf_t cb = {{0}, 0};

    canon_push(ring, &head, 'a');
    canon_push(ring, &head, 'b');
    canon_accumulate(&cb, ring, &head, &tail, RING_SZ);
    assert_eq(2, cb.len);

    char buf[16];
    assert_eq(0, canon_read(&cb, buf, sizeof(buf)));
    assert_eq(2, cb.len);   /* incomplete line stays buffered */
}

TEST_FUNC(test_complete_line) {
    char ring[RING_SZ] = {0};
    int head = 0, tail = 0;
    canon_buf_t cb = {{0}, 0};

    canon_push(ring, &head, 'h');
    canon_push(ring, &head, 'i');
    canon_push(ring, &head, '\n');
    canon_accumulate(&cb, ring, &head, &tail, RING_SZ);

    char buf[16];
    assert_eq(3, canon_read(&cb, buf, sizeof(buf)));
    assert_mem_eq("hi\n", buf, 3);
    assert_eq(0, cb.len);   /* drained */
}

TEST_FUNC(test_multiline_remainder) {
    char ring[RING_SZ] = {0};
    int head = 0, tail = 0;
    canon_buf_t cb = {{0}, 0};

    canon_push(ring, &head, 'a');
    canon_push(ring, &head, '\n');
    canon_push(ring, &head, 'b');          /* second line partial */
    canon_accumulate(&cb, ring, &head, &tail, RING_SZ);

    char buf[16];
    assert_eq(2, canon_read(&cb, buf, sizeof(buf)));
    assert_mem_eq("a\n", buf, 2);
    assert_eq(2, tail);              /* 'b' still in the ring, not consumed */

    assert_eq(0, canon_read(&cb, buf, sizeof(buf)));  /* canon empty — nothing */

    canon_push(ring, &head, '\n');         /* complete the second line */
    canon_accumulate(&cb, ring, &head, &tail, RING_SZ);
    assert_eq(2, canon_read(&cb, buf, sizeof(buf)));
    assert_mem_eq("b\n", buf, 2);
}

TEST_FUNC(test_short_user_buffer) {
    char ring[RING_SZ] = {0};
    int head = 0, tail = 0;
    canon_buf_t cb = {{0}, 0};

    canon_push(ring, &head, 'h');
    canon_push(ring, &head, 'e');
    canon_push(ring, &head, 'l');
    canon_push(ring, &head, 'l');
    canon_push(ring, &head, 'o');
    canon_push(ring, &head, '\n');
    canon_accumulate(&cb, ring, &head, &tail, RING_SZ);

    char buf[3];
    assert_eq(3, canon_read(&cb, buf, sizeof(buf)));
    assert_mem_eq("hel", buf, 3);
    assert_eq(3, cb.len);            /* remainder kept */

    assert_eq(3, canon_read(&cb, buf, sizeof(buf)));
    assert_mem_eq("lo\n", buf, 3);
    assert_eq(0, cb.len);            /* drained */
}

TEST_FUNC(test_canon_buf_full) {
    /* ring must be larger than the canon buffer to fill it */
    #define BIG_RING (CANON_BUF_SIZE * 2)
    char ring[BIG_RING] = {0};
    int head = 0, tail = 0;
    canon_buf_t cb = {{0}, 0};

    for (int i = 0; i < CANON_BUF_SIZE + 10; i++) {
        ring[head] = 'x';              /* no newline — fills canon buffer */
        head = (head + 1) % BIG_RING;
    }
    canon_accumulate(&cb, ring, &head, &tail, BIG_RING);
    assert_eq(CANON_BUF_SIZE, cb.len);
    #undef BIG_RING
}

HOST_CASE(fs_basic_suite, test_vfs_case_insensitive, NULL, test_vfs_case_insensitive, NULL);
HOST_CASE(fs_basic_suite, test_vfs_readdir_root, NULL, test_vfs_readdir_root, NULL);
HOST_CASE(fs_basic_suite, test_vfs_read_file, NULL, test_vfs_read_file, NULL);
HOST_CASE(fs_basic_suite, test_vfs_path_tokenizer_simple, NULL, test_vfs_path_tokenizer_simple, NULL);
HOST_CASE(fs_basic_suite, test_vfs_path_tokenizer_root, NULL, test_vfs_path_tokenizer_root, NULL);
HOST_CASE(fs_basic_suite, test_vfs_path_tokenizer_relative, NULL, test_vfs_path_tokenizer_relative, NULL);
HOST_CASE(fs_basic_suite, test_vfs_path_tokenizer_trailing_slash, NULL, test_vfs_path_tokenizer_trailing_slash, NULL);
HOST_CASE(fs_basic_suite, test_vfs_readdir_all_entries, NULL, test_vfs_readdir_all_entries, NULL);
HOST_CASE(fs_basic_suite, test_fat32_cluster_to_sector, NULL, test_fat32_cluster_to_sector, NULL);
HOST_CASE(fs_basic_suite, test_fat32_next_cluster_eoc, NULL, test_fat32_next_cluster_eoc, NULL);
HOST_CASE(fs_basic_suite, test_fat32_mount_validation, NULL, test_fat32_mount_validation, NULL);
HOST_CASE(fs_basic_suite, test_fat32_root_dir_empty, NULL, test_fat32_root_dir_empty, NULL);
HOST_CASE(fs_basic_suite, test_fat32_next_cluster_chain, NULL, test_fat32_next_cluster_chain, NULL);
HOST_CASE(fs_basic_suite, test_elf_validate_valid, NULL, test_elf_validate_valid, NULL);
HOST_CASE(fs_basic_suite, test_elf_validate_bad_magic, NULL, test_elf_validate_bad_magic, NULL);
HOST_CASE(fs_basic_suite, test_elf_validate_not_64bit, NULL, test_elf_validate_not_64bit, NULL);
HOST_CASE(fs_basic_suite, test_elf_validate_big_endian, NULL, test_elf_validate_big_endian, NULL);
HOST_CASE(fs_basic_suite, test_elf_validate_truncated, NULL, test_elf_validate_truncated, NULL);

HOST_CASE(fs_basic_suite, test_no_line_no_read, NULL, test_no_line_no_read, NULL);
HOST_CASE(fs_basic_suite, test_complete_line, NULL, test_complete_line, NULL);
HOST_CASE(fs_basic_suite, test_multiline_remainder, NULL, test_multiline_remainder, NULL);
HOST_CASE(fs_basic_suite, test_short_user_buffer, NULL, test_short_user_buffer, NULL);
HOST_CASE(fs_basic_suite, test_canon_buf_full, NULL, test_canon_buf_full, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
