/* @os01-test
 * id: test_boot_failure_mounts
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: nightly
 * scenarios: [boot.failure.mounts_host]
 */
/* hosttests/cases/test_boot_failure_mounts.c — BOOT-3 Task 2.
 *
 * Verifies root filesystem requirement, optional mount degradation,
 * and error propagation in fs_boot_mounts(), tmpfs_init(), and procfs_init().
 */

#include "test_framework.h"
#include <fs/boot.h>
#include <fs/vfs.h>
#include <fs/gpt.h>
#include <fs/tmpfs.h>
#include <fs/procfs.h>
#include <block/blockdev.h>
#include <core/boot_failure.h>
#include <device/inspect.h>
#include <errno.h>
#include <string.h>
#include <setjmp.h>

static int stop_calls = 0;
static char last_stop_stage[32];
static char last_stop_component[64];
static int64_t last_stop_rc = 0;
static int last_stop_phase = 0;
static int last_stop_cpu = 0;
static jmp_buf stop_jmp;
static int jump_on_stop = 0;

__attribute__((noreturn))
void boot_failure_stop(const char *stage, const char *component,
                       int64_t rc, int phase, int cpu)
{
    stop_calls++;
    snprintf(last_stop_stage, sizeof(last_stop_stage), "%s", stage ? stage : "unknown");
    snprintf(last_stop_component, sizeof(last_stop_component), "%s", component ? component : "unknown");
    last_stop_rc = rc;
    last_stop_phase = phase;
    last_stop_cpu = cpu;

    if (jump_on_stop) {
        longjmp(stop_jmp, 1);
    }
    abort();
}

static int warn_calls = 0;
static char last_warn_stage[32];
static char last_warn_component[64];
static int64_t last_warn_rc = 0;
static int last_warn_phase = 0;
static int last_warn_cpu = 0;

void boot_failure_warn(const char *stage, const char *component,
                       int64_t rc, int phase, int cpu)
{
    warn_calls++;
    snprintf(last_warn_stage, sizeof(last_warn_stage), "%s", stage ? stage : "unknown");
    snprintf(last_warn_component, sizeof(last_warn_component), "%s", component ? component : "unknown");
    last_warn_rc = rc;
    last_warn_phase = phase;
    last_warn_cpu = cpu;
}

/* Logging mock */
int g_log_level = 0;
void _log_info_impl(const char *f, ...) { (void)f; }
void _log_warn_impl(const char *f, ...) { (void)f; }
void _log_err_impl(const char *f, ...) { (void)f; }
void _log_debug_impl(const char *f, ...) { (void)f; }
void kpanic(const char *fmt, ...) { (void)fmt; abort(); }

/* Mocks for block device & VFS */
void *kmalloc(size_t size) { return malloc(size ? size : 1); }
void kfree(void *ptr) { (void)ptr; }
static block_device_t mock_disk;
static int mock_disk_count = 0;
static gpt_info_t *mock_gpt = NULL;
static int mock_ext2_mount_rc = 0;
static int mock_vfat_mount_rc = 0;
static int mock_tmpfs_init_rc = 0;
static int mock_procfs_init_rc = 0;
static int tmpfs_init_calls = 0;
static int procfs_init_calls = 0;

int block_device_count(void) { return mock_disk_count; }
block_device_t *block_device_get(int index)
{
    if (index == 0 && mock_disk_count > 0) return &mock_disk;
    return NULL;
}
int devfs_register_blkdev(const char *name, block_device_t *dev)
{
    (void)name; (void)dev; return 0;
}

gpt_info_t *gpt_scan(block_device_t *disk)
{
    (void)disk;
    return mock_gpt;
}

int gpt_read_table(block_device_t *disk, struct gpt_table **out)
{
    (void)disk;
    if (out) *out = NULL;
    assert_true(false && "legacy fs_boot_mounts(NULL) must not call gpt_read_table");
    return -ENOSYS;
}

void gpt_free_table(struct gpt_table *t)
{
    (void)t;
    assert_true(false && "legacy fs_boot_mounts(NULL) must not call gpt_free_table");
}

size_t gpt_table_count(const struct gpt_table *t)
{
    (void)t;
    assert_true(false && "legacy fs_boot_mounts(NULL) must not call gpt_table_count");
    return 0;
}

bool gpt_table_entry(const struct gpt_table *t, size_t ordinal, gpt_partition_t *out)
{
    (void)t; (void)ordinal; (void)out;
    assert_true(false && "legacy fs_boot_mounts(NULL) must not call gpt_table_entry");
    return false;
}

gpt_info_t *gpt_publish_table(const struct gpt_table *t, bool strict)
{
    (void)t; (void)strict;
    assert_true(false && "legacy fs_boot_mounts(NULL) must not call gpt_publish_table");
    return NULL;
}

int vfs_mount_fs(const char *type_name, const char *path,
                 block_device_t *dev, void *data)
{
    (void)dev; (void)data;
    if (strcmp(path, "/") == 0) {
        if (strcmp(type_name, "ext2") == 0) return mock_ext2_mount_rc;
        if (strcmp(type_name, "vfat") == 0) return mock_vfat_mount_rc;
    }
    if (strcmp(path, "/boot") == 0) {
        return mock_vfat_mount_rc;
    }
    return 0;
}

void vfs_init(void) {}
int devfs_init(void) { return 0; }
void vfs_debug_list(const char *path) { (void)path; }
vfs_node_t *vfs_lookup(const char *path) { (void)path; return NULL; }
int vfs_read(vfs_node_t *node, uint64_t off, uint64_t size, void *buf) { (void)node; (void)off; (void)size; (void)buf; return 0; }
int vfs_write(vfs_node_t *node, uint64_t off, uint64_t size, void *buf) { (void)node; (void)off; (void)size; (void)buf; return 0; }
void vfs_node_put(vfs_node_t *node) { (void)node; }

/* In tests where we test fs_boot_mounts, we stub tmpfs_init / procfs_init to track calls */
int tmpfs_init(void)
{
    tmpfs_init_calls++;
    return mock_tmpfs_init_rc;
}

int procfs_init(void)
{
    procfs_init_calls++;
    return mock_procfs_init_rc;
}

static void reset_mount_test_state(void)
{
    stop_calls = 0;
    warn_calls = 0;
    last_stop_stage[0] = '\0';
    last_stop_component[0] = '\0';
    last_stop_rc = 0;
    last_stop_phase = 0;
    last_stop_cpu = 0;
    last_warn_stage[0] = '\0';
    last_warn_component[0] = '\0';
    last_warn_rc = 0;
    last_warn_phase = 0;
    last_warn_cpu = 0;
    jump_on_stop = 0;

    memset(&mock_disk, 0, sizeof(mock_disk));
    mock_disk.kind = BLOCK_DISK;
    strncpy(mock_disk.name, "hda", sizeof(mock_disk.name) - 1);
    mock_disk_count = 0;
    mock_gpt = NULL;
    mock_ext2_mount_rc = 0;
    mock_vfat_mount_rc = 0;
    mock_tmpfs_init_rc = 0;
    mock_procfs_init_rc = 0;
    tmpfs_init_calls = 0;
    procfs_init_calls = 0;
}

static void test_root_missing_disk(void)
{
    reset_mount_test_state();
    jump_on_stop = 1;
    mock_disk_count = 0;

    if (setjmp(stop_jmp) == 0) {
        fs_boot_mounts(NULL);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("fs", last_stop_stage);
    assert_str_eq("root", last_stop_component);
    assert_eq(-ENODEV, last_stop_rc);
    assert_eq(0, tmpfs_init_calls);
    assert_eq(0, procfs_init_calls);
}

static void test_root_gpt_insufficient_partitions(void)
{
    reset_mount_test_state();
    jump_on_stop = 1;
    mock_disk_count = 1;

    gpt_info_t fake_gpt;
    memset(&fake_gpt, 0, sizeof(fake_gpt));
    fake_gpt.count = 1; /* only 1 partition, needs at least 2 */
    mock_gpt = &fake_gpt;

    if (setjmp(stop_jmp) == 0) {
        fs_boot_mounts(NULL);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("fs", last_stop_stage);
    assert_str_eq("root", last_stop_component);
    assert_eq(-EINVAL, last_stop_rc);
    assert_eq(0, tmpfs_init_calls);
    assert_eq(0, procfs_init_calls);
}

static void test_root_ext2_mount_fails(void)
{
    reset_mount_test_state();
    jump_on_stop = 1;
    mock_disk_count = 1;

    gpt_info_t fake_gpt;
    memset(&fake_gpt, 0, sizeof(fake_gpt));
    fake_gpt.count = 2;
    mock_gpt = &fake_gpt;
    mock_ext2_mount_rc = -EIO;

    if (setjmp(stop_jmp) == 0) {
        fs_boot_mounts(NULL);
    }

    assert_eq(1, stop_calls);
    assert_str_eq("fs", last_stop_stage);
    assert_str_eq("root", last_stop_component);
    assert_eq(-EIO, last_stop_rc);
    assert_eq(0, tmpfs_init_calls);
    assert_eq(0, procfs_init_calls);
}

static void test_boot_mount_fails_root_continues(void)
{
    reset_mount_test_state();
    jump_on_stop = 1;
    mock_disk_count = 1;

    gpt_info_t fake_gpt;
    memset(&fake_gpt, 0, sizeof(fake_gpt));
    fake_gpt.count = 2;
    mock_gpt = &fake_gpt;
    mock_ext2_mount_rc = 0;
    mock_vfat_mount_rc = -EIO; /* /boot fails */

    if (setjmp(stop_jmp) == 0) {
        fs_boot_mounts(NULL);
    }

    assert_eq(0, stop_calls);
    assert_eq(1, warn_calls);
    assert_str_eq("fs", last_warn_stage);
    assert_str_eq("/boot", last_warn_component);
    assert_eq(-EIO, last_warn_rc);
    assert_eq(1, tmpfs_init_calls);
    assert_eq(1, procfs_init_calls);
}

static void test_tmpfs_fails_procfs_still_runs(void)
{
    reset_mount_test_state();
    jump_on_stop = 1;
    mock_disk_count = 1;

    gpt_info_t fake_gpt;
    memset(&fake_gpt, 0, sizeof(fake_gpt));
    fake_gpt.count = 2;
    mock_gpt = &fake_gpt;
    mock_ext2_mount_rc = 0;
    mock_vfat_mount_rc = 0;
    mock_tmpfs_init_rc = -ENOMEM; /* tmpfs fails */
    mock_procfs_init_rc = 0;

    if (setjmp(stop_jmp) == 0) {
        fs_boot_mounts(NULL);
    }

    assert_eq(0, stop_calls);
    assert_eq(1, warn_calls);
    assert_str_eq("fs", last_warn_stage);
    assert_str_eq("tmpfs", last_warn_component);
    assert_eq(-ENOMEM, last_warn_rc);
    assert_eq(1, tmpfs_init_calls);
    assert_eq(1, procfs_init_calls);
}

static void test_procfs_fails_warns(void)
{
    reset_mount_test_state();
    jump_on_stop = 1;
    mock_disk_count = 1;

    gpt_info_t fake_gpt;
    memset(&fake_gpt, 0, sizeof(fake_gpt));
    fake_gpt.count = 2;
    mock_gpt = &fake_gpt;
    mock_ext2_mount_rc = 0;
    mock_vfat_mount_rc = 0;
    mock_tmpfs_init_rc = 0;
    mock_procfs_init_rc = -ENOMEM; /* procfs fails */

    if (setjmp(stop_jmp) == 0) {
        fs_boot_mounts(NULL);
    }

    assert_eq(0, stop_calls);
    assert_eq(1, warn_calls);
    assert_str_eq("fs", last_warn_stage);
    assert_str_eq("procfs", last_warn_component);
    assert_eq(-ENOMEM, last_warn_rc);
    assert_eq(1, tmpfs_init_calls);
    assert_eq(1, procfs_init_calls);
}


static enum root_diag_stage s_diag_stage;
static char s_diag_source[32];
static unsigned int s_diag_candidates;
static char s_diag_disk[32];
static char s_diag_part[32];
static int s_diag_err;

void device_inspect_set_root_diag(enum root_diag_stage stage,
                                  const char *source,
                                  unsigned int candidates,
                                  const char *selected_disk,
                                  const char *selected_part,
                                  int last_error)
{
    s_diag_stage = stage;
    snprintf(s_diag_source, sizeof(s_diag_source), "%s", source ? source : "");
    s_diag_candidates = candidates;
    snprintf(s_diag_disk, sizeof(s_diag_disk), "%s", selected_disk ? selected_disk : "");
    snprintf(s_diag_part, sizeof(s_diag_part), "%s", selected_part ? selected_part : "");
    s_diag_err = last_error;
}

static uint32_t s_mock_profile_id = 0u;
int arch_boot_disk_profile_id(const struct boot_context *bootctx,
                              uint32_t *profile_id_out)
{
    (void)bootctx;
    if (profile_id_out)
        *profile_id_out = s_mock_profile_id;
    return 0;
}

static void test_root_diag_branches(void)
{
    /* 1. No disk -> ROOT_DIAG_ROOT_MATCH, candidates=0, err=-ENODEV */
    reset_mount_test_state();
    s_mock_profile_id = 0u;
    s_diag_stage = ROOT_DIAG_NONE;
    jump_on_stop = 1;
    mock_disk_count = 0;
    if (setjmp(stop_jmp) == 0) {
        fs_boot_mounts(NULL);
    }
    assert_eq(ROOT_DIAG_ROOT_MATCH, s_diag_stage);
    assert_str_eq("first-disk", s_diag_source);
    assert_eq(0u, s_diag_candidates);
    assert_eq(-ENODEV, s_diag_err);

    /* 2. Whole-disk FAT32 -> disk == part == "hda", stage=MOUNTED, err=0 */
    reset_mount_test_state();
    mock_disk_count = 1;
    mock_gpt = NULL;
    fs_boot_mounts(NULL);
    assert_eq(ROOT_DIAG_MOUNTED, s_diag_stage);
    assert_str_eq("first-disk", s_diag_source);
    assert_eq(1u, s_diag_candidates);
    assert_str_eq("hda", s_diag_disk);
    assert_str_eq("hda", s_diag_part);
    assert_eq(0, s_diag_err);

    /* 3. ext2 mount fails -> preserves disk="hda", part, err=-EIO */
    reset_mount_test_state();
    mock_disk_count = 1;
    block_device_t p0 = { .kind = BLOCK_PARTITION, .name = "hda1" };
    block_device_t p1 = { .kind = BLOCK_PARTITION, .name = "hda2" };
    gpt_info_t fake_gpt;
    memset(&fake_gpt, 0, sizeof(fake_gpt));
    fake_gpt.count = 2;
    fake_gpt.partitions[0].dev = &p0;
    fake_gpt.partitions[1].dev = &p1;
    mock_gpt = &fake_gpt;
    mock_ext2_mount_rc = -EIO;
    jump_on_stop = 1;
    if (setjmp(stop_jmp) == 0) {
        fs_boot_mounts(NULL);
    }
    assert_eq(ROOT_DIAG_ROOT_MATCH, s_diag_stage);
    assert_str_eq("hda", s_diag_disk);
    assert_str_eq("hda2", s_diag_part);
    assert_eq(-EIO, s_diag_err);

    /* 4. /boot mount fails -> still MOUNTED with err=0 */
    reset_mount_test_state();
    mock_disk_count = 1;
    mock_gpt = &fake_gpt;
    mock_vfat_mount_rc = -ENOENT;
    fs_boot_mounts(NULL);
    assert_eq(ROOT_DIAG_MOUNTED, s_diag_stage);
    assert_eq(0, s_diag_err);
}

HOST_CASE(boot_failure_mounts, test_root_missing_disk, NULL, test_root_missing_disk, NULL);
HOST_CASE(boot_failure_mounts, test_root_gpt_insufficient_partitions, NULL, test_root_gpt_insufficient_partitions, NULL);
HOST_CASE(boot_failure_mounts, test_root_ext2_mount_fails, NULL, test_root_ext2_mount_fails, NULL);
HOST_CASE(boot_failure_mounts, test_boot_mount_fails_root_continues, NULL, test_boot_mount_fails_root_continues, NULL);
HOST_CASE(boot_failure_mounts, test_tmpfs_fails_procfs_still_runs, NULL, test_tmpfs_fails_procfs_still_runs, NULL);
HOST_CASE(boot_failure_mounts, test_procfs_fails_warns, NULL, test_procfs_fails_warns, NULL);
HOST_CASE(boot_failure_mounts, test_root_diag_branches, NULL, test_root_diag_branches, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
