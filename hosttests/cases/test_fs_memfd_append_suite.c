/* @os01-test
 * id: test_fs_memfd_append_suite
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: fs-memfd-append-suite
 * scenarios: [fs.vfs.atomic_append, fs.tmpfs.memfd_seals, fs.fat32.atomic_rename]
 */
/*
 * test_vfs_append.c — libc-completion Task T6: kernel atomic append.
 *
 * Drives the REAL production chain fd_write() → vfs_append() →
 * {tmpfs,ext2,fat}_vfs_append() with a real open-file description,
 * on real filesystem images inside a host RAM disk (ext2 and FAT32
 * are mounted from a byte-array block device exactly like the real
 * drivers see them).
 *
 * What is proven here (per the plan's T6 checklist):
 *   1. Two INDEPENDENT open-file descriptions appending to the same
 *      underlying file must not overwrite each other: the second
 *      appender's bytes land at the file's REAL end (the pre-T6
 *      fd_write wrote at the caller's own stale offset and clobbered
 *      the start — that behaviour fails this test, which is the RED
 *      evidence).
 *   2. A SHARED file_t whose offset went stale (another appender
 *      extended the file behind it) must come out of fd_write with
 *      offset == last commit end — proves fd_write does NOT re-assign
 *      the offset after the hook already did it ("A returns after B"
 *      clobber protection; the true SMP interleaving of that scenario
 *      is covered by the systest append case).
 *   3. size > UACCESS_BOUNCE_SIZE is a LEGAL short write of exactly
 *      one bounce, committed atomically; the rest follows in a second
 *      call.
 *   4. A failing user copy (EFAULT) and a failing bounce allocation
 *      (ENOMEM) commit NOTHING — content, size and offset are all
 *      untouched.
 *   5. truncate + append share the filesystem's serialization: after a
 *      truncate to 0 the next append lands at 0.
 *   6. The VFS-level dispatch errno contract: a filesystem with no
 *      write op is EROFS, a writable filesystem without an append hook
 *      is EOPNOTSUPP, and a device file opened O_APPEND stays on the
 *      plain write path (O_APPEND does not make devices appendable).
 *
 * Scenarios 1–4 run on tmpfs, ext2 AND FAT32 where the plan requires
 * it (per-FS EOF selection), the rest on tmpfs — the dispatch and
 * bounce logic above the FS hook is filesystem-independent.
 */

#include "test_framework.h"

#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include <fs/vfs.h>
#include <fs/file.h>
#include <stdint.h>
#include <fs/tmpfs.h>
#include <block/blockdev.h>
#include <memory/uaccess.h>      /* UACCESS_BOUNCE_SIZE */

#include "vfs_ram_disk.h"        /* RAM disk + ext2/FAT32 formatters */
#include "vfs_append_runtime.h"  /* fault injection + file.c stubs  */

/* ── Per-binary runtime surface (see test_vfs_fs_registry.c) ── */

static task_t s_test_task = {
    .pid = 1,
    .addr_limit = 0x00007fffffffffffULL,
};
task_t *vfs_test_current = &s_test_task;
int g_log_level = 0;
void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }

/* The REAL block-device dispatch: ext2/fat read and write the RAM
 * disk through this wrapper (the registry test stubs it -EIO because
 * it performs no IO; this test performs nothing else). */
int block_device_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    if (!dev || !dev->ops || !dev->ops->read) return -EIO;
    return dev->ops->read(dev, lba, count, buf);
}

/* Write-watch instrumentation for FAT32 atomic dirent overwrite tests */
static int      s_watch_active = 0;
static uint64_t s_watch_lba = 0;
static int      s_watch_writes = 0;
static int      s_watch_dst_missing_ever = 0;
static int      s_watch_src_deleted_before_dst_updated = 0;
static uint32_t s_watch_expected_new_size = 0;
static int      s_watch_dst_updated_seen = 0;

static int find_83_entry(const uint8_t *sec, const char name11[11], uint32_t *out_size)
{
    for (int off = 0; off < 512; off += 32) {
        if (sec[off] == 0x00) break;
        if (sec[off] == 0xE5) continue;
        if (memcmp(sec + off, name11, 11) == 0) {
            if (out_size) {
                uint32_t sz = (uint32_t)sec[off + 28] |
                              ((uint32_t)sec[off + 29] << 8) |
                              ((uint32_t)sec[off + 30] << 16) |
                              ((uint32_t)sec[off + 31] << 24);
                *out_size = sz;
            }
            return 1;
        }
    }
    return 0;
}

int block_device_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    if (!dev || !dev->ops || !dev->ops->write) return -EIO;
    if (s_watch_active && lba <= s_watch_lba && s_watch_lba < lba + count) {
        const uint8_t *sec = (const uint8_t *)buf + (s_watch_lba - lba) * 512;
        uint32_t dst_sz = 0;
        int has_dst = find_83_entry(sec, "KERNEL  BIN", &dst_sz);
        int has_src = find_83_entry(sec, "KERNEL  NEW", NULL);
        s_watch_writes++;
        if (!has_dst) {
            s_watch_dst_missing_ever = 1;
        } else if (dst_sz == s_watch_expected_new_size) {
            s_watch_dst_updated_seen = 1;
        }
        if (!has_src && !s_watch_dst_updated_seen) {
            s_watch_src_deleted_before_dst_updated = 1;
        }
    }
    return dev->ops->write(dev, lba, count, buf);
}

uint64_t alloc_4k_page(void) { return (uint64_t)(uintptr_t)calloc(1, 4096); }
void free_4k_page(uint64_t addr) { free((void *)(uintptr_t)addr); }

/* vfs_init() registers procfs too; the real procfs.c is not linked in
 * this binary (same override as test_vfs_fs_registry.c). */
static const vfs_inode_ops_t s_dummy_iops = {0};
static const vfs_file_ops_t  s_dummy_fops = {0};
static int host_procfs_mount(struct vfs_mount *mp, block_device_t *dev, void *data)
{
    (void)dev; (void)data;
    mp->i_ops = &s_dummy_iops;
    mp->f_ops = &s_dummy_fops;
    mp->root->i_ops = &s_dummy_iops;
    mp->root->f_ops = &s_dummy_fops;
    return 0;
}
static vfs_fs_type_t s_host_procfs_type = {
    .name     = "procfs",
    .fs_flags = VFS_FS_NO_DCACHE,
    .mount    = host_procfs_mount,
};
int procfs_register_fs(void) { return vfs_register_filesystem(&s_host_procfs_type); }

/* ── Open-file helpers (mirrors the sys_open FD_VFS path) ───── */

static file_t *open_vfs_file(const char *path, int flags)
{
    vfs_node_t *node = vfs_lookup(path);
    if (!node) return NULL;
    file_t *f = file_alloc();
    if (!f) { vfs_node_put(node); return NULL; }
    f->type = FD_VFS;
    f->node = node;          /* f owns the lookup ref */
    f->flags = flags;
    f->offset = 0;
    return f;
}

static void close_vfs_file(file_t *f)
{
    if (f) file_free(f);
}

/* Create the file and seed it with `seed` through the PLAIN write
 * path (no O_APPEND) — the pre-existing content every append must
 * preserve. */
static int seed_file(const char *path, const char *seed)
{
    vfs_node_t *node = NULL;
    int rc = vfs_create_file(path, "/", &node);
    if (rc != 0) return rc;
    vfs_node_put(node);

    if (*seed == '\0') return 0;      /* fd_write rejects size 0; nothing to seed */
    file_t *f = open_vfs_file(path, O_WRONLY);
    if (!f) return -ENOENT;
    int64_t n = fd_write(f, seed, strlen(seed));
    close_vfs_file(f);
    return (n == (int64_t)strlen(seed)) ? 0 : -EIO;
}

/* Read the whole file back through the node (independent of any
 * file_t state). */
static int read_file_node(const char *path, char *out, uint64_t cap, uint64_t *out_size)
{
    vfs_node_t *node = vfs_lookup(path);
    if (!node) return -ENOENT;
    int n = vfs_read(node, 0, cap, out);
    vfs_node_put(node);
    if (n < 0) return n;
    *out_size = (uint64_t)n;
    return 0;
}

static uint64_t file_size(const char *path)
{
    vfs_node_t *node = vfs_lookup(path);
    if (!node) return (uint64_t)-1;
    uint64_t s = node->size;
    vfs_node_put(node);
    return s;
}

/* Two independent opens, A then B: every append must land at the
 * file's real end (parameterised over the three writable FS). */
static void append_two_independent_opens(const char *path)
{
    char buf[256];
    uint64_t sz = 0;

    assert_eq(0, seed_file(path, "AAAA"));

    file_t *fa = open_vfs_file(path, O_WRONLY | O_APPEND);
    file_t *fb = open_vfs_file(path, O_WRONLY | O_APPEND);
    assert_not_null(fa);
    assert_not_null(fb);

    /* A appends token 1: lands at EOF 4, commits contiguously. */
    assert_eq(4, (int)fd_write(fa, "1111", 4));
    assert_eq(8, (uint64_t)file_size(path));
    assert_eq(8, (uint64_t)fa->offset);          /* hook moved it to the commit end */
    assert_eq(0, read_file_node(path, buf, sizeof(buf), &sz));
    assert_eq(8, sz);
    assert_mem_eq("AAAA1111", buf, 8);           /* initial content preserved, no overlap */

    /* B appends token 2: B's own offset is stale (0) — the bytes must
     * land at the REAL end 8, not at 0 (the pre-T6 defect overwrote
     * the start here). */
    assert_eq(4, (int)fd_write(fb, "2222", 4));
    assert_eq(12, (uint64_t)file_size(path));
    assert_eq(12, (uint64_t)fb->offset);
    assert_eq(8, (uint64_t)fa->offset);          /* independent descriptions, no cross-talk */
    assert_eq(0, read_file_node(path, buf, sizeof(buf), &sz));
    assert_eq(12, sz);
    assert_mem_eq("AAAA11112222", buf, 12);      /* every syscall's token contiguous */

    close_vfs_file(fa);
    close_vfs_file(fb);
}

/* Shared open-file description with a STALE offset: another appender
 * extended the file after `f` was opened; f's next O_APPEND write must
 * return with offset == last commit end (6), NOT old_offset + n (3)
 * and NOT its stale 0 — fd_write must not re-assign the offset the
 * hook already set. */
static void append_shared_stale_offset(const char *path)
{
    char buf[256];
    uint64_t sz = 0;

    assert_eq(0, seed_file(path, ""));

    file_t *f  = open_vfs_file(path, O_RDWR | O_APPEND);   /* offset 0, will go stale */
    file_t *fg = open_vfs_file(path, O_WRONLY | O_APPEND);
    assert_not_null(f);
    assert_not_null(fg);

    /* The other appender extends the file behind f's back. */
    assert_eq(3, (int)fd_write(fg, "111", 3));
    assert_eq(3, (uint64_t)file_size(path));
    assert_eq(0, (uint64_t)f->offset);           /* f's offset is now stale */

    /* f appends: the hook commits at EOF 3 and sets f->offset = 6.
     * A plain-path return would wrongly compute 0 + 3 = 3. */
    assert_eq(3, (int)fd_write(f, "222", 3));
    assert_eq(6, (uint64_t)file_size(path));
    assert_eq(6, (uint64_t)f->offset);           /* last commit end, never a stale value */
    assert_eq(0, read_file_node(path, buf, sizeof(buf), &sz));
    assert_mem_eq("111222", buf, 6);

    close_vfs_file(f);
    close_vfs_file(fg);
}

/* ── Synthetic nodes for the dispatch-contract cases ────────── */

static int g_recording_calls = 0;
static int recording_write(struct vfs_node *node, uint64_t offset,
                           uint64_t size, void *buffer)
{
    (void)node; (void)offset;
    g_recording_calls++;
    return (int)size;
}
static const vfs_file_ops_t s_appendless_fops = {
    .write = recording_write,               /* writable, no append hook */
};
static const vfs_file_ops_t s_readonly_fops = {
    /* no write, no append */
};

/* ── tmpfs section ──────────────────────────────────────────── */

static void test_append_two_independent_opens_tmpfs(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    append_two_independent_opens("/a.txt");
}

static void test_append_shared_stale_offset_tmpfs(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
    append_shared_stale_offset("/a.txt");
}

static void test_append_bounce_short_write_tmpfs(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    static uint8_t big[UACCESS_BOUNCE_SIZE + 64];
    for (size_t i = 0; i < sizeof(big); i++) big[i] = (uint8_t)(i & 0x7f);

    assert_eq(0, seed_file("/a.txt", "AAAA"));
    file_t *f = open_vfs_file("/a.txt", O_WRONLY | O_APPEND);
    assert_not_null(f);

    /* A request larger than one bounce is a LEGAL short write of
     * exactly one bounce: the hook is called once and the offset ends
     * at old EOF + committed bytes. */
    int64_t n = fd_write(f, big, sizeof(big));
    assert_eq((int64_t)UACCESS_BOUNCE_SIZE, (int64_t)n);
    assert_eq(4 + (uint64_t)UACCESS_BOUNCE_SIZE, (uint64_t)f->offset);
    assert_eq(4 + (uint64_t)UACCESS_BOUNCE_SIZE, (uint64_t)file_size("/a.txt"));

    /* The committed bytes are the FIRST bounce of the request, in
     * order. */
    static uint8_t tail[64];
    vfs_node_t *node = vfs_lookup("/a.txt");
    assert_not_null(node);
    assert_eq((int)sizeof(tail),
              vfs_read(node, 4 + (uint64_t)UACCESS_BOUNCE_SIZE - sizeof(tail),
                       sizeof(tail), tail));
    vfs_node_put(node);
    assert_mem_eq(big + UACCESS_BOUNCE_SIZE - sizeof(tail), tail, sizeof(tail));

    /* The rest follows in a second call. */
    assert_eq((int)sizeof(tail),
              (int)fd_write(f, big + UACCESS_BOUNCE_SIZE, sizeof(tail)));
    assert_eq(4 + (uint64_t)UACCESS_BOUNCE_SIZE + sizeof(tail),
              (uint64_t)f->offset);
    assert_eq(4 + (uint64_t)UACCESS_BOUNCE_SIZE + sizeof(tail),
              (uint64_t)file_size("/a.txt"));

    close_vfs_file(f);
}

static void test_append_efault_commits_nothing_tmpfs(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    char buf[64];
    uint64_t sz = 0;
    assert_eq(0, seed_file("/a.txt", "AAAA"));

    file_t *f = open_vfs_file("/a.txt", O_WRONLY | O_APPEND);
    assert_not_null(f);

    /* The user copy fails BEFORE the filesystem is touched: nothing is
     * committed, the error propagates, the offset is untouched. */
    vfs_append_user_copy_fault = 1;
    int64_t rc = fd_write(f, "1111", 4);
    vfs_append_user_copy_fault = 0;
    assert_eq(-EFAULT, (int)rc);
    assert_eq(4, (uint64_t)file_size("/a.txt"));
    assert_eq(0, (uint64_t)f->offset);
    assert_eq(0, read_file_node("/a.txt", buf, sizeof(buf), &sz));
    assert_mem_eq("AAAA", buf, 4);

    /* The same write succeeds once the fault is disarmed. */
    assert_eq(4, (int)fd_write(f, "1111", 4));
    assert_eq(8, (uint64_t)f->offset);

    close_vfs_file(f);
}

static void test_append_enomem_commits_nothing_tmpfs(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    char buf[64];
    uint64_t sz = 0;
    assert_eq(0, seed_file("/a.txt", "AAAA"));

    file_t *f = open_vfs_file("/a.txt", O_WRONLY | O_APPEND);
    assert_not_null(f);

    /* The bounce allocation fails before anything else happens. */
    vfs_append_bounce_alloc_fail = 1;
    int64_t rc = fd_write(f, "1111", 4);
    vfs_append_bounce_alloc_fail = 0;
    assert_eq(-ENOMEM, (int)rc);
    assert_eq(4, (uint64_t)file_size("/a.txt"));
    assert_eq(0, (uint64_t)f->offset);
    assert_eq(0, read_file_node("/a.txt", buf, sizeof(buf), &sz));
    assert_mem_eq("AAAA", buf, 4);

    assert_eq(4, (int)fd_write(f, "1111", 4));
    assert_eq(8, (uint64_t)f->offset);

    close_vfs_file(f);
}

static void test_append_after_truncate_lands_at_zero_tmpfs(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    char buf[64];
    uint64_t sz = 0;
    assert_eq(0, seed_file("/a.txt", "AAAA"));

    vfs_node_t *node = vfs_lookup("/a.txt");
    assert_not_null(node);
    assert_eq(0, vfs_truncate(node, 0));
    assert_eq(0, (uint64_t)node->size);
    vfs_node_put(node);

    /* Truncate and append serialize on the same mount mutex: the
     * append observes the truncated EOF (0), not a stale size. */
    file_t *f = open_vfs_file("/a.txt", O_WRONLY | O_APPEND);
    assert_not_null(f);
    assert_eq(2, (int)fd_write(f, "XY", 2));
    assert_eq(2, (uint64_t)f->offset);
    assert_eq(0, read_file_node("/a.txt", buf, sizeof(buf), &sz));
    assert_mem_eq("XY", buf, 2);

    close_vfs_file(f);
}

static void test_append_dispatch_erofs_eopnotsupp_and_dev(void) {
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));

    /* Writable FS without an append hook: fd_write(O_APPEND) fails
     * with EOPNOTSUPP and the plain write is NOT performed. */
    static vfs_node_t plain_node;
    memset(&plain_node, 0, sizeof(plain_node));
    plain_node.f_ops = &s_appendless_fops;

    static file_t plain_file;
    memset(&plain_file, 0, sizeof(plain_file));
    plain_file.type = FD_VFS;
    plain_file.node = &plain_node;
    plain_file.flags = O_WRONLY | O_APPEND;
    plain_file.offset = 0;
    g_recording_calls = 0;
    assert_eq(-EOPNOTSUPP, (int)fd_write(&plain_file, "zz", 2));
    assert_eq(0, g_recording_calls);
    assert_eq(0, (uint64_t)plain_file.offset);

    /* A read-only filesystem (no write op): EROFS, reported by the
     * VFS dispatch itself. */
    static vfs_node_t ro_node;
    memset(&ro_node, 0, sizeof(ro_node));
    ro_node.f_ops = &s_readonly_fops;

    static file_t ro_file;
    memset(&ro_file, 0, sizeof(ro_file));
    ro_file.type = FD_VFS;
    ro_file.node = &ro_node;
    ro_file.flags = O_WRONLY | O_APPEND;
    assert_eq(-EROFS, (int)vfs_append(&ro_file, 2, "zz"));
    /* fd_write's own write-op guard answers -1 BEFORE the append
     * dispatch is reached; EROFS is vfs_append's contract. */
    assert_eq(-1, (int)fd_write(&ro_file, "zz", 2));

    /* A DEVICE file opened O_APPEND stays on the plain write path —
     * O_APPEND must not reroute devices into the VFS append. */
    static vfs_node_t dev_node;
    memset(&dev_node, 0, sizeof(dev_node));
    dev_node.f_ops = &s_appendless_fops;

    static file_t dev_file;
    memset(&dev_file, 0, sizeof(dev_file));
    dev_file.type = FD_DEV;
    dev_file.node = &dev_node;
    dev_file.flags = O_WRONLY | O_APPEND;
    dev_file.offset = 0;
    g_recording_calls = 0;
    assert_eq(2, (int)fd_write(&dev_file, "zz", 2));
    assert_eq(1, g_recording_calls);             /* plain write happened */
    assert_eq(2, (uint64_t)dev_file.offset);     /* plain path advanced it */
}

/* ── ext2 section ───────────────────────────────────────────── */

static void test_append_two_independent_opens_ext2(void) {
    vfs_init();
    format_mock_ext2_disk();
    assert_eq(0, vfs_mount_fs("ext2", "/", &s_ram_block_dev, NULL));
    append_two_independent_opens("/a.txt");
    append_shared_stale_offset("/b.txt");
}

/* ── FAT32 section ──────────────────────────────────────────── */

static void test_append_two_independent_opens_fat(void) {
    vfs_init();
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));
    append_two_independent_opens("/a.txt");
    append_shared_stale_offset("/b.txt");
}


/* ── memfd_seals cases (from test_memfd_seals.c) ── */
static vfs_node_t *g_writable_node = NULL;
static uint32_t g_writable_refs = 0;

uint32_t shared_backing_writable_count(vfs_node_t *node)
{
    if (node && node == g_writable_node)
        return g_writable_refs;
    return 0;
}

static void init_vfs_once(void)
{
    static int inited = 0;
    if (inited) return;
    inited = 1;
    vfs_init();
    assert_eq(0, vfs_mount_fs("tmpfs", "/", NULL, NULL));
}

static file_t *wrap_node_file(vfs_node_t *node, int flags)
{
    file_t *f = file_alloc();
    assert_not_null(f);
    vfs_node_get(node);
    f->type = FD_VFS;
    f->node = node;
    f->flags = flags;
    f->offset = 0;
    return f;
}


static void test_memfd_create_validation_and_default_seals(void)
{
    init_vfs_once();
    vfs_node_t *n1 = NULL, *n2 = NULL;

    /* Bad flags */
    assert_eq(-EINVAL, tmpfs_memfd_create("bad", 0x8000u, &n1));
    assert_null(n1);

    /* Null name or out_node */
    assert_eq(-EINVAL, tmpfs_memfd_create(NULL, 0, &n1));
    assert_eq(-EINVAL, tmpfs_memfd_create("ok", 0, NULL));

    /* Oversized name (> 249 bytes) */
    char long_name[260];
    memset(long_name, 'a', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';
    assert_eq(-EINVAL, tmpfs_memfd_create(long_name, MFD_ALLOW_SEALING, &n1));

    /* Without MFD_ALLOW_SEALING => default F_SEAL_SEAL */
    assert_eq(0, tmpfs_memfd_create("noseal", MFD_CLOEXEC, &n1));
    assert_not_null(n1);
    uint32_t seals = 0;
    assert_eq(0, tmpfs_memfd_get_seals(n1, &seals));
    assert_eq(F_SEAL_SEAL, seals);
    assert_eq(-EPERM, tmpfs_memfd_add_seals(n1, F_SEAL_SHRINK));

    /* With MFD_ALLOW_SEALING => seals == 0 and distinct inode */
    assert_eq(0, tmpfs_memfd_create("sealable", MFD_ALLOW_SEALING, &n2));
    assert_not_null(n2);
    assert_true(n1->ino != 0 && n2->ino != 0 && n1->ino != n2->ino);
    assert_eq(0, tmpfs_memfd_get_seals(n2, &seals));
    assert_eq(0u, seals);

    /* Unknown seal bits rejected */
    assert_eq(-EINVAL, tmpfs_memfd_add_seals(n2, 0x1000u));

    vfs_node_put(n1);
    vfs_node_put(n2);
}

static void test_memfd_non_memfd_tmpfs_rejects_seals(void)
{
    init_vfs_once();
    vfs_node_t *regular = NULL;
    assert_eq(0, vfs_create_file("/regular_tmpfs_file", "/", &regular));
    assert_not_null(regular);

    uint32_t seals = 0;
    assert_eq(-EINVAL, tmpfs_memfd_get_seals(regular, &seals));
    assert_eq(-EINVAL, tmpfs_memfd_add_seals(regular, F_SEAL_SHRINK));

    vfs_node_put(regular);
}

static void test_memfd_seal_shrink_and_grow(void)
{
    init_vfs_once();
    vfs_node_t *node = NULL;
    assert_eq(0, tmpfs_memfd_create("sg", MFD_ALLOW_SEALING, &node));

    file_t *f = wrap_node_file(node, O_RDWR);
    const char payload[16] = "0123456789abcdef";
    assert_eq(16, fd_write(f, payload, 16));
    assert_eq(16u, node->size);

    /* Add F_SEAL_SHRINK */
    assert_eq(0, tmpfs_memfd_add_seals(node, F_SEAL_SHRINK));
    assert_eq(-EPERM, vfs_truncate(node, 8));
    assert_eq(16u, node->size);
    assert_eq(0, vfs_truncate(node, 16));
    assert_eq(0, vfs_truncate(node, 32));
    assert_eq(32u, node->size);

    /* Add F_SEAL_GROW */
    assert_eq(0, tmpfs_memfd_add_seals(node, F_SEAL_GROW));
    assert_eq(-EPERM, vfs_truncate(node, 64));
    assert_eq(32u, node->size);

    /* In-place write within size succeeds */
    f->offset = 0;
    assert_eq(16, fd_write(f, "ABCDEFGHIJKLMNOP", 16));
    assert_eq(32u, node->size);

    /* Write extending past EOF is rejected */
    f->offset = 24;
    assert_eq(-EPERM, fd_write(f, payload, 16));
    assert_eq(24u, f->offset);
    assert_eq(32u, node->size);

    /* O_APPEND write is rejected under F_SEAL_GROW */
    file_t *fa = wrap_node_file(node, O_RDWR | O_APPEND);
    assert_eq(-EPERM, fd_write(fa, "x", 1));
    assert_eq(32u, node->size);

    file_put(fa);
    file_put(f);
    vfs_node_put(node);
}

static void test_memfd_oversized_write_atomic_reject(void)
{
    init_vfs_once();
    vfs_node_t *node = NULL;
    assert_eq(0, tmpfs_memfd_create("big", MFD_ALLOW_SEALING, &node));

    assert_eq(0, vfs_truncate(node, 1024));
    assert_eq(0, tmpfs_memfd_add_seals(node, F_SEAL_GROW));

    /* Write > UACCESS_BOUNCE_SIZE starting at offset 0: must fail BEFORE
     * touching any bytes, even though the first chunk fits within 1024. */
    size_t big_sz = UACCESS_BOUNCE_SIZE + 512;
    char *buf = malloc(big_sz);
    assert_not_null(buf);
    memset(buf, 'Z', big_sz);

    file_t *f = wrap_node_file(node, O_RDWR);
    f->offset = 0;
    assert_eq(-EPERM, fd_write(f, buf, big_sz));
    assert_eq(0u, f->offset);
    assert_eq(1024u, node->size);

    /* Verify first byte is still 0 (nothing partially written). */
    char check[16];
    assert_eq(16, vfs_read(node, 0, 16, check));
    for (int i = 0; i < 16; i++)
        assert_eq(0, check[i]);

    free(buf);
    file_put(f);
    vfs_node_put(node);
}

static void test_memfd_seal_write_ebusy_and_future_write_writeback(void)
{
    init_vfs_once();
    vfs_node_t *node = NULL;
    assert_eq(0, tmpfs_memfd_create("wr", MFD_ALLOW_SEALING, &node));
    assert_eq(0, vfs_truncate(node, 64));

    /* Simulate active writable MAP_SHARED mapping */
    g_writable_node = node;
    g_writable_refs = 1;

    /* F_SEAL_WRITE must return -EBUSY while writable mappings exist */
    assert_eq(-EBUSY, tmpfs_memfd_add_seals(node, F_SEAL_WRITE));
    uint32_t seals = 0;
    assert_eq(0, tmpfs_memfd_get_seals(node, &seals));
    assert_eq(0u, seals);

    /* F_SEAL_FUTURE_WRITE is allowed even while writable mappings exist */
    assert_eq(0, tmpfs_memfd_add_seals(node, F_SEAL_FUTURE_WRITE));
    assert_eq(0, tmpfs_memfd_get_seals(node, &seals));
    assert_eq(F_SEAL_FUTURE_WRITE, seals);

    /* fd_write and vfs_truncate are blocked by F_SEAL_FUTURE_WRITE */
    file_t *f = wrap_node_file(node, O_RDWR);
    assert_eq(-EPERM, fd_write(f, "nope", 4));
    assert_eq(-EPERM, vfs_truncate(node, 32));

    /* Direct vfs_write (used by shared_backing writeback) remains unblocked */
    char wb[4] = {'w', 'b', 'o', 'k'};
    assert_eq(4, vfs_write(node, 0, 4, wb));
    char rd[4] = {0};
    assert_eq(4, vfs_read(node, 0, 4, rd));
    assert_eq(0, memcmp(rd, "wbok", 4));

    /* Once writable mapping drops, F_SEAL_WRITE succeeds */
    g_writable_refs = 0;
    assert_eq(0, tmpfs_memfd_add_seals(node, F_SEAL_WRITE | F_SEAL_SEAL));
    assert_eq(0, tmpfs_memfd_get_seals(node, &seals));
    assert_eq(F_SEAL_FUTURE_WRITE | F_SEAL_WRITE | F_SEAL_SEAL, seals);

    /* Further sealing is permanently blocked by F_SEAL_SEAL */
    assert_eq(-EPERM, tmpfs_memfd_add_seals(node, F_SEAL_SHRINK));

    g_writable_node = NULL;
    file_put(f);
    vfs_node_put(node);
}


/* ── Folded from test_fat32_atomic_rename.c ── */
/* ── Helpers ────────────────────────────────────────────────── */
static int write_entire_file(const char *path, const char *data, size_t len)
{
    vfs_node_t *node = NULL;
    int rc = vfs_create_file(path, "/", &node);
    if (rc != 0 || !node) return -1;
    int wr = vfs_write(node, 0, len, (void *)data);
    vfs_node_put(node);
    return (wr == (int)len) ? 0 : -1;
}

static int read_entire_file(const char *path, char *buf, size_t cap, size_t *out_len)
{
    vfs_node_t *node = vfs_lookup(path);
    if (!node) return -ENOENT;
    size_t sz = (size_t)node->size;
    if (sz > cap) {
        vfs_node_put(node);
        return -ENOSPC;
    }
    int rd = vfs_read(node, 0, sz, buf);
    vfs_node_put(node);
    if (rd != (int)sz) return -EIO;
    if (out_len) *out_len = sz;
    return 0;
}

/* ── Tests ──────────────────────────────────────────────────── */
TEST_FUNC(test_fat32_atomic_rename_inplace_no_missing_window) {
    vfs_init();
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));

    const char *v1 = "OLD_KERNEL_V1_PAYLOAD";
    const char *v2 = "NEW_KERNEL_V2_PAYLOAD_LONGER_IMAGE";
    assert_eq(0, write_entire_file("/KERNEL.BIN", v1, strlen(v1)));
    assert_eq(0, write_entire_file("/KERNEL.NEW", v2, strlen(v2)));

    /* Root dir LBA in format_mock_fat32_disk(): reserved(32) + 2 * fat_sz(64) = 160 */
    s_watch_lba = 32 + 2 * 16;
    s_watch_writes = 0;
    s_watch_dst_missing_ever = 0;
    s_watch_src_deleted_before_dst_updated = 0;
    s_watch_expected_new_size = (uint32_t)strlen(v2);
    s_watch_dst_updated_seen = 0;
    s_watch_active = 1;

    int rc = vfs_rename("/KERNEL.NEW", "/KERNEL.BIN", "/");
    s_watch_active = 0;

    assert_eq(0, rc);
    assert_true(s_watch_writes > 0);
    assert_eq(0, s_watch_dst_missing_ever);
    assert_eq(0, s_watch_src_deleted_before_dst_updated);
    assert_eq(1, s_watch_dst_updated_seen);

    char buf[128];
    size_t len = 0;
    assert_eq(0, read_entire_file("/KERNEL.BIN", buf, sizeof(buf), &len));
    assert_eq(strlen(v2), len);
    assert_mem_eq(v2, buf, len);
    assert_null(vfs_lookup("/KERNEL.NEW"));
}

TEST_FUNC(test_fat32_atomic_rename_while_target_open) {
    vfs_init();
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));

    const char *v1 = "OPEN_V1_CONTENT";
    const char *v2 = "REPLACED_V2_CONTENT_DATA";
    assert_eq(0, write_entire_file("/KERNEL.BIN", v1, strlen(v1)));
    assert_eq(0, write_entire_file("/KERNEL.NEW", v2, strlen(v2)));

    /* Hold an open reference to the old target across rename */
    vfs_node_t *old_node = vfs_lookup("/KERNEL.BIN");
    assert_not_null(old_node);

    assert_eq(0, vfs_rename("/KERNEL.NEW", "/KERNEL.BIN", "/"));

    /* New lookup sees v2 */
    char buf[64];
    size_t len = 0;
    assert_eq(0, read_entire_file("/KERNEL.BIN", buf, sizeof(buf), &len));
    assert_eq(strlen(v2), len);
    assert_mem_eq(v2, buf, len);

    /* Open handle still reads v1 until released */
    char old_buf[64];
    int rd = vfs_read(old_node, 0, strlen(v1), old_buf);
    assert_eq((int)strlen(v1), rd);
    assert_mem_eq(v1, old_buf, strlen(v1));

    vfs_node_put(old_node);
}

TEST_FUNC(test_fat32_atomic_rename_subdir_efi) {
    vfs_init();
    format_mock_fat32_disk();
    assert_eq(0, vfs_mount_fs("vfat", "/", &s_ram_block_dev, NULL));

    assert_eq(0, vfs_mkdir("/EFI", "/"));
    assert_eq(0, vfs_mkdir("/EFI/BOOT", "/"));

    const char *e1 = "EFI_LOADER_V1";
    const char *e2 = "EFI_LOADER_V2_UPDATED";
    assert_eq(0, write_entire_file("/EFI/BOOT/BOOTAA64.EFI", e1, strlen(e1)));
    assert_eq(0, write_entire_file("/EFI/BOOT/BOOTAA64.NEW", e2, strlen(e2)));

    assert_eq(0, vfs_rename("/EFI/BOOT/BOOTAA64.NEW", "/EFI/BOOT/BOOTAA64.EFI", "/"));

    char buf[64];
    size_t len = 0;
    assert_eq(0, read_entire_file("/EFI/BOOT/BOOTAA64.EFI", buf, sizeof(buf), &len));
    assert_eq(strlen(e2), len);
    assert_mem_eq(e2, buf, len);
    assert_null(vfs_lookup("/EFI/BOOT/BOOTAA64.NEW"));
}

HOST_CASE(fs_memfd_append_suite, test_append_two_independent_opens_tmpfs, NULL, test_append_two_independent_opens_tmpfs, NULL);
HOST_CASE(fs_memfd_append_suite, test_append_shared_stale_offset_tmpfs, NULL, test_append_shared_stale_offset_tmpfs, NULL);
HOST_CASE(fs_memfd_append_suite, test_append_bounce_short_write_tmpfs, NULL, test_append_bounce_short_write_tmpfs, NULL);
HOST_CASE(fs_memfd_append_suite, test_append_efault_commits_nothing_tmpfs, NULL, test_append_efault_commits_nothing_tmpfs, NULL);
HOST_CASE(fs_memfd_append_suite, test_append_enomem_commits_nothing_tmpfs, NULL, test_append_enomem_commits_nothing_tmpfs, NULL);
HOST_CASE(fs_memfd_append_suite, test_append_after_truncate_lands_at_zero_tmpfs, NULL, test_append_after_truncate_lands_at_zero_tmpfs, NULL);
HOST_CASE(fs_memfd_append_suite, test_append_dispatch_erofs_eopnotsupp_and_dev, NULL, test_append_dispatch_erofs_eopnotsupp_and_dev, NULL);
HOST_CASE(fs_memfd_append_suite, test_append_two_independent_opens_ext2, NULL, test_append_two_independent_opens_ext2, NULL);
HOST_CASE(fs_memfd_append_suite, test_append_two_independent_opens_fat, NULL, test_append_two_independent_opens_fat, NULL);
HOST_CASE(fs_memfd_append_suite, test_memfd_create_validation_and_default_seals, NULL, test_memfd_create_validation_and_default_seals, NULL);
HOST_CASE(fs_memfd_append_suite, test_memfd_non_memfd_tmpfs_rejects_seals, NULL, test_memfd_non_memfd_tmpfs_rejects_seals, NULL);
HOST_CASE(fs_memfd_append_suite, test_memfd_seal_shrink_and_grow, NULL, test_memfd_seal_shrink_and_grow, NULL);
HOST_CASE(fs_memfd_append_suite, test_memfd_oversized_write_atomic_reject, NULL, test_memfd_oversized_write_atomic_reject, NULL);
HOST_CASE(fs_memfd_append_suite, test_memfd_seal_write_ebusy_and_future_write_writeback, NULL, test_memfd_seal_write_ebusy_and_future_write_writeback, NULL);

HOST_CASE(fs_memfd_append_suite, test_fat32_atomic_rename_inplace_no_missing_window, NULL, test_fat32_atomic_rename_inplace_no_missing_window, NULL);
HOST_CASE(fs_memfd_append_suite, test_fat32_atomic_rename_while_target_open, NULL, test_fat32_atomic_rename_while_target_open, NULL);
HOST_CASE(fs_memfd_append_suite, test_fat32_atomic_rename_subdir_efi, NULL, test_fat32_atomic_rename_subdir_efi, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
