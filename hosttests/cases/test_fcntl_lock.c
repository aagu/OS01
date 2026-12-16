/* @os01-test
 * id: test_fcntl_lock
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: fcntl-lock
 */
/*
 * test_fcntl_lock.c — white-box unit tests for kernel/fs/flock.c
 *
 * Covers POSIX advisory byte-range record locking used by SQLite3's unix VFS:
 *   - Shared F_RDLCK concurrency and F_WRLCK exclusion across processes
 *   - F_GETLK conflict inspection (PID, type, start, length) and F_UNLCK result
 *   - Same-owner upgrade, downgrade, range splitting, and coalescing
 *   - SEEK_SET / SEEK_CUR / SEEK_END, l_len == 0 (to EOF), and negative l_len
 *   - Open access-mode checks (O_RDONLY / O_WRONLY / O_RDWR)
 *   - Inode isolation by (mount, ino)
 *   - Release-on-close via flock_release_file()
 *   - Blocking F_SETLKW wakeup via wait queue
 */
#include "test_framework.h"

#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include <sched/task.h>
#include <fs/file.h>
#include <fs/vfs.h>
#include <fs/flock.h>

static task_t g_task;
task_t *host_test_current = &g_task;
mm_t init_mm;
thread_t init_thread;

void (*host_test_schedule_hook)(void) = NULL;

uint64_t vfs_node_live_size(vfs_node_t *node) { return node ? node->size : 0; }

static vfs_mount_t g_mnt_a;
static vfs_mount_t g_mnt_b;
static vfs_node_t  g_node_1;
static vfs_node_t  g_node_2;
static vfs_node_t  g_node_b1;
static files_t     g_owner_a;
static files_t     g_owner_b;
static file_t      g_file_a;
static file_t      g_file_b;

static void reset_env(void)
{
    flock_test_reset();
    host_test_schedule_hook = NULL;

    memset(&g_task, 0, sizeof(g_task));
    g_task.pid = 100;
    g_task.tgid = 100;
    host_test_current = &g_task;

    memset(&g_mnt_a, 0, sizeof(g_mnt_a));
    memset(&g_mnt_b, 0, sizeof(g_mnt_b));

    memset(&g_node_1, 0, sizeof(g_node_1));
    g_node_1.mount = &g_mnt_a;
    g_node_1.ino = 42;
    g_node_1.size = 1024;
    g_node_1.type = VFS_FILE;

    memset(&g_node_2, 0, sizeof(g_node_2));
    g_node_2.mount = &g_mnt_a;
    g_node_2.ino = 43;
    g_node_2.size = 2048;
    g_node_2.type = VFS_FILE;

    memset(&g_node_b1, 0, sizeof(g_node_b1));
    g_node_b1.mount = &g_mnt_b;
    g_node_b1.ino = 42;
    g_node_b1.size = 1024;
    g_node_b1.type = VFS_FILE;

    memset(&g_owner_a, 0, sizeof(g_owner_a));
    memset(&g_owner_b, 0, sizeof(g_owner_b));

    memset(&g_file_a, 0, sizeof(g_file_a));
    g_file_a.type = FD_VFS;
    g_file_a.node = &g_node_1;
    g_file_a.flags = O_RDWR;
    g_file_a.offset = 0;

    memset(&g_file_b, 0, sizeof(g_file_b));
    g_file_b.type = FD_VFS;
    g_file_b.node = &g_node_1;
    g_file_b.flags = O_RDWR;
    g_file_b.offset = 0;
}

static struct flock make_fl(short type, short whence, off_t start, off_t len)
{
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = type;
    fl.l_whence = whence;
    fl.l_start = start;
    fl.l_len = len;
    return fl;
}

static void test_shared_and_exclusive_conflicts(void)
{
    reset_env();

    struct flock fl = make_fl(F_RDLCK, SEEK_SET, 0, 100);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    /* Second owner can also acquire a shared read lock on overlapping range. */
    fl = make_fl(F_RDLCK, SEEK_SET, 50, 100);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));

    /* Second owner cannot acquire write lock overlapping owner A's read lock. */
    fl = make_fl(F_WRLCK, SEEK_SET, 80, 40);
    assert_eq(-EAGAIN, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));

    /* F_GETLK from owner B reports owner A's conflicting read lock. */
    fl = make_fl(F_WRLCK, SEEK_SET, 80, 40);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_GETLK, &fl));
    assert_eq(F_RDLCK, fl.l_type);
    assert_eq(101, fl.l_pid);
    assert_eq(0, (int)fl.l_start);
    assert_eq(100, (int)fl.l_len);

    /* Non-overlapping write lock succeeds for owner B. */
    fl = make_fl(F_WRLCK, SEEK_SET, 200, 50);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));

    /* Owner A probing [210, 220) with F_RDLCK sees owner B's write lock. */
    fl = make_fl(F_RDLCK, SEEK_SET, 210, 10);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_GETLK, &fl));
    assert_eq(F_WRLCK, fl.l_type);
    assert_eq(202, fl.l_pid);
    assert_eq(200, (int)fl.l_start);
    assert_eq(50, (int)fl.l_len);
}

static void test_same_owner_split_upgrade_coalesce(void)
{
    reset_env();

    /* Owner A locks [0, 300) exclusively. */
    struct flock fl = make_fl(F_WRLCK, SEEK_SET, 0, 300);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    /* Owner A unlocks the middle [100, 200), splitting into [0, 100) and [200, 300). */
    fl = make_fl(F_UNLCK, SEEK_SET, 100, 100);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    /* Owner B can lock the unlocked hole [100, 200). */
    fl = make_fl(F_WRLCK, SEEK_SET, 100, 100);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));

    /* Owner B still conflicts with [0, 100) and [200, 300). */
    fl = make_fl(F_RDLCK, SEEK_SET, 99, 1);
    assert_eq(-EAGAIN, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));
    fl = make_fl(F_RDLCK, SEEK_SET, 200, 1);
    assert_eq(-EAGAIN, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));

    /* Owner B unlocks [100, 200); Owner A downgrades [0, 100) to F_RDLCK. */
    fl = make_fl(F_UNLCK, SEEK_SET, 100, 100);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));

    fl = make_fl(F_RDLCK, SEEK_SET, 0, 100);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    /* Owner B can now take F_RDLCK on [0, 100). */
    fl = make_fl(F_RDLCK, SEEK_SET, 0, 100);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));

    /* Owner A cannot upgrade [0, 100) to F_WRLCK while B holds F_RDLCK. */
    fl = make_fl(F_WRLCK, SEEK_SET, 0, 100);
    assert_eq(-EAGAIN, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    /* Once B unlocks, A upgrades [0, 200) to F_WRLCK which coalesces with [200, 300). */
    fl = make_fl(F_UNLCK, SEEK_SET, 0, 100);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));
    fl = make_fl(F_WRLCK, SEEK_SET, 0, 200);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    fl = make_fl(F_RDLCK, SEEK_SET, 50, 10);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_GETLK, &fl));
    assert_eq(F_WRLCK, fl.l_type);
    assert_eq(0, (int)fl.l_start);
    assert_eq(300, (int)fl.l_len);
}

static void test_whence_negative_len_and_eof(void)
{
    reset_env();

    /* SEEK_CUR with negative l_len: offset=500, start=0, len=-100 -> [400, 500) */
    g_file_a.offset = 500;
    struct flock fl = make_fl(F_WRLCK, SEEK_CUR, 0, -100);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    fl = make_fl(F_RDLCK, SEEK_SET, 400, 1);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_GETLK, &fl));
    assert_eq(F_WRLCK, fl.l_type);
    assert_eq(400, (int)fl.l_start);
    assert_eq(100, (int)fl.l_len);

    /* Byte 399 and byte 500 are outside [400, 500). */
    fl = make_fl(F_RDLCK, SEEK_SET, 399, 1);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_GETLK, &fl));
    assert_eq(F_UNLCK, fl.l_type);

    fl = make_fl(F_RDLCK, SEEK_SET, 500, 1);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_GETLK, &fl));
    assert_eq(F_UNLCK, fl.l_type);

    /* SEEK_END with l_len == 0 (lock from EOF=1024 to infinity). */
    fl = make_fl(F_WRLCK, SEEK_END, 0, 0);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    fl = make_fl(F_RDLCK, SEEK_SET, 1073741824LL, 1); /* SQLite PENDING_BYTE */
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_GETLK, &fl));
    assert_eq(F_WRLCK, fl.l_type);
    assert_eq(1024, (int)fl.l_start);
    assert_eq(0, (int)fl.l_len);

    /* Negative resulting start is rejected with -EINVAL. */
    fl = make_fl(F_WRLCK, SEEK_SET, -1, 10);
    assert_eq(-EINVAL, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));
}

static void test_access_mode_and_inode_isolation(void)
{
    reset_env();

    /* O_RDONLY cannot take F_WRLCK; O_WRONLY cannot take F_RDLCK. */
    g_file_a.flags = O_RDONLY;
    struct flock fl = make_fl(F_WRLCK, SEEK_SET, 0, 10);
    assert_eq(-EBADF, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    fl = make_fl(F_RDLCK, SEEK_SET, 0, 10);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    g_file_b.flags = O_WRONLY;
    fl = make_fl(F_RDLCK, SEEK_SET, 0, 10);
    assert_eq(-EBADF, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));

    /* Different ino on same mount does not conflict. */
    g_file_b.flags = O_RDWR;
    g_file_b.node = &g_node_2;
    fl = make_fl(F_WRLCK, SEEK_SET, 0, 10);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));

    /* Same ino on different mount does not conflict. */
    g_file_b.node = &g_node_b1;
    fl = make_fl(F_WRLCK, SEEK_SET, 0, 10);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));
}

static void test_release_on_close(void)
{
    reset_env();

    /* Owner A holds SQLite's RESERVED_BYTE lock. */
    struct flock fl = make_fl(F_WRLCK, SEEK_SET, 0x40000001LL, 1);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLK, &fl));

    /* Closing owner A's file releases all locks held by owner A on that inode. */
    flock_release_file(&g_owner_a, &g_file_a);

    fl = make_fl(F_WRLCK, SEEK_SET, 0x40000001LL, 1);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));
    flock_release_file(&g_owner_b, &g_file_b);
}

static int g_setlkw_hook_calls;
static void release_owner_b_hook(void)
{
    g_setlkw_hook_calls++;
    flock_release_file(&g_owner_b, &g_file_b);
}

static void test_setlkw_blocks_until_holder_unlocks(void)
{
    reset_env();
    g_setlkw_hook_calls = 0;

    struct flock fl = make_fl(F_WRLCK, SEEK_SET, 0x40000000LL, 512);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_SETLK, &fl));

    host_test_schedule_hook = release_owner_b_hook;
    fl = make_fl(F_WRLCK, SEEK_SET, 0x40000000LL, 512);
    assert_eq(0, flock_fcntl(&g_file_a, &g_owner_a, 101, F_SETLKW, &fl));
    assert_eq(1, g_setlkw_hook_calls);

    /* Owner A now holds the lock. */
    fl = make_fl(F_RDLCK, SEEK_SET, 0x40000000LL, 1);
    assert_eq(0, flock_fcntl(&g_file_b, &g_owner_b, 202, F_GETLK, &fl));
    assert_eq(F_WRLCK, fl.l_type);
    assert_eq(101, fl.l_pid);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_shared_and_exclusive_conflicts),
    TEST_ENTRY(test_same_owner_split_upgrade_coalesce),
    TEST_ENTRY(test_whence_negative_len_and_eof),
    TEST_ENTRY(test_access_mode_and_inode_isolation),
    TEST_ENTRY(test_release_on_close),
    TEST_ENTRY(test_setlkw_blocks_until_holder_unlocks),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    TEST_RESULTS();
    return __test_stats.failed ? 1 : 0;
}
