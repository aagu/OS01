/* @os01-test
 * id: test_memfd_seals
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * scenarios: [fs.tmpfs.memfd_seals]
 */
/*
 * test_memfd_seals.c — memfd_create + file sealing host tests.
 *
 * Exercises the REAL production tmpfs.c + vfs.c + file.c chain:
 *   - tmpfs_memfd_create() validation, unique inodes, default F_SEAL_SEAL
 *   - tmpfs_memfd_get_seals() / tmpfs_memfd_add_seals() contracts
 *   - F_SEAL_SHRINK, F_SEAL_GROW, F_SEAL_WRITE, F_SEAL_FUTURE_WRITE, F_SEAL_SEAL
 *   - Atomic rejection of oversized fd_write() (> UACCESS_BOUNCE_SIZE)
 *   - F_SEAL_WRITE -EBUSY while shared_backing_writable_count(node) > 0
 *   - Direct vfs_write() writeback path remains unblocked under F_SEAL_FUTURE_WRITE
 */

#include "test_framework.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <block/blockdev.h>
#include <fs/file.h>
#include <fs/tmpfs.h>
#include <fs/vfs.h>
#include <memory/uaccess.h>

#include "vfs_append_runtime.h"

/* ── Per-binary runtime surface ─────────────────────────────── */

static task_t s_test_task = {
    .pid = 1,
    .addr_limit = 0x00007fffffffffffULL,
};
task_t *vfs_test_current = &s_test_task;
int g_log_level = 0;
void _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }

int block_device_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    (void)dev; (void)lba; (void)count; (void)buf;
    return -EIO;
}

int block_device_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    (void)dev; (void)lba; (void)count; (void)buf;
    return -EIO;
}

uint64_t alloc_4k_page(void) { return (uint64_t)(uintptr_t)calloc(1, 4096); }
void free_4k_page(uint64_t addr) { free((void *)(uintptr_t)addr); }

/* Override weak stub so we can simulate active writable MAP_SHARED mappings. */
static vfs_node_t *g_writable_node = NULL;
static uint32_t g_writable_refs = 0;

uint32_t shared_backing_writable_count(vfs_node_t *node)
{
    if (node && node == g_writable_node)
        return g_writable_refs;
    return 0;
}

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

/* ── Tests ──────────────────────────────────────────────────── */

TEST_FUNC(test_memfd_create_validation_and_default_seals)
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

TEST_FUNC(test_memfd_non_memfd_tmpfs_rejects_seals)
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

TEST_FUNC(test_memfd_seal_shrink_and_grow)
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

TEST_FUNC(test_memfd_oversized_write_atomic_reject)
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

TEST_FUNC(test_memfd_seal_write_ebusy_and_future_write_writeback)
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

TEST_LIST_BEGIN
    TEST_ENTRY(test_memfd_create_validation_and_default_seals),
    TEST_ENTRY(test_memfd_non_memfd_tmpfs_rejects_seals),
    TEST_ENTRY(test_memfd_seal_shrink_and_grow),
    TEST_ENTRY(test_memfd_oversized_write_atomic_reject),
    TEST_ENTRY(test_memfd_seal_write_ebusy_and_future_write_writeback),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
