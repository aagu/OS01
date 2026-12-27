/*
 * hosttests/mock/poll_vfs_stubs.c
 *
 * The poll link group compiles the REAL kernel/fs/file.c and now reaches
 * file_put()/file_free() (poll_table_cleanup drops a registered owner's
 * reference).  file_free() keeps the VFS/DEV close path linked, so the
 * group needs these two teardown entries.  Weak: a case that drives a
 * real node (test_poll_requested) still provides its own strong one.
 */

struct vfs_node;
struct file;

__attribute__((weak)) void vfs_node_put(struct vfs_node *node)
{
    (void)node;
}

__attribute__((weak)) void devfs_release_file(struct file *f)
{
    (void)f;
}

/* file.c's weak socket_free() teardown reaches the lwIP destructors. */
struct netconn;
struct netbuf;

__attribute__((weak)) void netconn_delete(struct netconn *conn)
{
    (void)conn;
}

__attribute__((weak)) void netbuf_delete(struct netbuf *nb)
{
    (void)nb;
}

int sched_pgrp_is_orphaned_locked(pid_t pgrp, pid_t sid)
{
    (void)pgrp;
    (void)sid;
    return 0;
}
