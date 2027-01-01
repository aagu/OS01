#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <uapi/uio.h>
#include <uapi/mount.h>
#include <block/blockdev.h>
#include <sched/task.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <memory/shared_backing.h>
#include <fs/vfs.h>
#include <fs/tmpfs.h>
#include <fs/unix_socket.h>
#include <fs/devfs.h>
#include <fs/file.h>
#include <fs/procfs.h>       // procfs_is_trace_node / procfs_trace_* (OSREF-5 ①)
#include <driver/wm_control.h>
#include <fs/flock.h>
#include <fs/poll.h>
#include <fs/select.h>
#include <fs/kqueue.h>
#include <sys/stat.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <log/log.h>
#include <arch/features.h>
#if OS01_HAS_NET
#include <net/socket.h>
#endif
#include <arch/mmu.h>            // ARCH_PAGE_OFFSET (kernel VA lower bound)    // OS01_HAS_VFS gate on the fs syscall group

// ── COPY_USER_STR macro (Task 7, symlink support) ───────────
// Returns the string length (>=0) on success.
// Returns -EFAULT on bad user pointer (strnlen_user < 0).
// Returns -ENAMETOOLONG when strnlen_user returns `max` (no NUL within max).
// strnlen_user semantics (kernel/arch/x86_64/memory/uaccess.c:377 and kernel/arch/aarch64/memory/uaccess.c:463): returns [0, max]
// where _l==max means the string had no NUL within `max` bytes (over-long),
// or -EFAULT on fault.
static inline int64_t copy_user_path(char *kbuf, const char *uptr, size_t max)
{
    long l = syscall_strnlen_user((uint64_t)(uintptr_t)uptr, max);
    if (l < 0) return -EFAULT;
    if (l >= (long)max) return -ENAMETOOLONG;
    if (copy_from_user_ft(kbuf, uptr, (size_t)l + 1) < 0)
        return -EFAULT;
    return l;
}


static void resolve_user_abs_path(const char *path, const char *cwd,
                                  char *out, size_t outsz)
{
    if (!out || outsz == 0)
        return;
    if (!path || path[0] == '\0') {
        out[0] = '\0';
        return;
    }
    if (path[0] == '/') {
        strncpy(out, path, outsz - 1);
        out[outsz - 1] = '\0';
        return;
    }
    const char *base = (cwd && cwd[0] == '/') ? cwd : "/";
    size_t blen = strlen(base);
    if (blen > 1 && base[blen - 1] == '/')
        blen--;
    size_t pos = 0;
    if (blen == 1 && base[0] == '/') {
        if (pos + 1 < outsz) out[pos++] = '/';
    } else {
        size_t copy_b = blen < outsz - 1 ? blen : outsz - 1;
        memcpy(out, base, copy_b);
        pos = copy_b;
        if (pos + 1 < outsz) out[pos++] = '/';
    }
    size_t plen = strlen(path);
    if (pos < outsz - 1) {
        size_t copy_p = plen < (outsz - 1 - pos) ? plen : (outsz - 1 - pos);
        memcpy(out + pos, path, copy_p);
        pos += copy_p;
    }
    out[pos] = '\0';
}

static bool fstype_is_virtual(const char *fstype)
{
    return strcmp(fstype, "tmpfs") == 0 ||
           strcmp(fstype, "procfs") == 0 ||
           strcmp(fstype, "devfs") == 0 ||
           strcmp(fstype, "sysfs") == 0;
}

static __attribute__((noinline)) int64_t sys_mount(const char *source,
                                                   const char *target,
                                                   const char *fstype,
                                                   unsigned long mountflags,
                                                   const void *data)
{
    if (!target || !fstype)
        return -EFAULT;
    if ((mountflags & MS_REMOUNT) != 0)
        return -ENOSYS;
    if ((mountflags & ~OS01_MS_SUPPORTED_MASK) != 0)
        return -EINVAL;

    size_t buf_total = (size_t)VFS_NAME_MAX * 3u + 64u + 256u;
    char *kmem = kmalloc(buf_total);
    if (!kmem)
        return -ENOMEM;

    char *src_copy    = kmem;
    char *tgt_copy    = kmem + VFS_NAME_MAX;
    char *abs_tgt     = kmem + VFS_NAME_MAX * 2u;
    char *fs_copy     = kmem + VFS_NAME_MAX * 3u;
    char *data_copy   = fs_copy + 64u;
    src_copy[0] = '\0';

    int64_t ret = 0;

    if (source) {
        int64_t slen = copy_user_path(src_copy, source, VFS_NAME_MAX);
        if (slen < 0) { ret = slen; goto out; }
    }

    int64_t tlen = copy_user_path(tgt_copy, target, VFS_NAME_MAX);
    if (tlen < 0) { ret = tlen; goto out; }
    if (tlen == 0) { ret = -EINVAL; goto out; }

    int64_t flen = copy_user_path(fs_copy, fstype, 64u);
    if (flen < 0) { ret = flen; goto out; }
    if (flen == 0) { ret = -EINVAL; goto out; }

    if (data) {
        int64_t dlen = copy_user_path(data_copy, (const char *)data, 256u);
        if (dlen < 0) { ret = dlen; goto out; }
    }

    const char *cwd = (current && current->files) ? current->files->cwd : "/";
    resolve_user_abs_path(tgt_copy, cwd, abs_tgt, VFS_NAME_MAX);

    block_device_t *dev = NULL;
    if (!fstype_is_virtual(fs_copy)) {
        if (src_copy[0] == '\0') {
            ret = -ENODEV;
            goto out;
        }
        const char *dev_name = src_copy;
        if (strncmp(dev_name, "/dev/", 5) == 0)
            dev_name += 5;
        if (dev_name[0] == '\0') {
            ret = -ENODEV;
            goto out;
        }
        dev = block_device_find_by_name(dev_name);
        if (!dev) {
            ret = -ENODEV;
            goto out;
        }
    }

    uint32_t vfs_flags = 0;
    if (mountflags & MS_RDONLY)
        vfs_flags |= VFS_MNT_RDONLY;

    ret = vfs_mount_fs_flags(fs_copy, abs_tgt, dev, vfs_flags, data ? data_copy : NULL);

out:
    kfree(kmem);
    return ret;
}

static __attribute__((noinline)) int64_t sys_umount2(const char *target, int flags)
{
    if (!target)
        return -EFAULT;
    if (((uint32_t)flags & ~OS01_MNT_SUPPORTED_MASK) != 0)
        return -EINVAL;

    char *kmem = kmalloc((size_t)VFS_NAME_MAX * 2u);
    if (!kmem)
        return -ENOMEM;

    char *tgt_copy = kmem;
    char *abs_tgt  = kmem + VFS_NAME_MAX;
    int64_t ret = 0;

    int64_t tlen = copy_user_path(tgt_copy, target, VFS_NAME_MAX);
    if (tlen < 0) { ret = tlen; goto out; }
    if (tlen == 0) { ret = -EINVAL; goto out; }

    const char *cwd = (current && current->files) ? current->files->cwd : "/";
    resolve_user_abs_path(tgt_copy, cwd, abs_tgt, VFS_NAME_MAX);

    ret = vfs_umount(abs_tgt, (uint32_t)flags);

out:
    kfree(kmem);
    return ret;
}

// ── SYS_symlink(71): symlink(target, linkpath) ──────────────
// Create a symbolic link at linkpath whose target is the string `target`.
// Spec §5.3, task-7 brief. Key invariants:
//   - Empty target -> -ENOENT (v3 fix)
//   - linkpath == "/" -> -EEXIST (v5 fix, before vfs_split_parent):
//     refuses to overwrite the filesystem root with a symlink.
//   - Reuse vfs_split_parent for relative linkpaths (v3 fix) — handles
//     "/dir/file" → parent="/dir" name="file", "/file" → parent="/"
//     name="file", and "file" (no slash) → parent=cwd name="file".
//   - parent->type != VFS_DIR -> -ENOTDIR
//   - !parent->ops || !parent->ops->symlink -> -EOPNOTSUPP (v2 fix)
static __attribute__((noinline)) int64_t sys_symlink(const char *target, const char *linkpath)
{
    char *paths = kmalloc(2 * VFS_NAME_MAX);
    if (!paths) return -ENOMEM;
    char *target_copy = paths;
    char *linkpath_copy = paths + VFS_NAME_MAX;

    int64_t ret = 0;
    long tlen = copy_user_path(target_copy, target, VFS_NAME_MAX);
    if (tlen < 0) { ret = tlen; goto out; }
    if (tlen == 0) { ret = -ENOENT; goto out; }

    long llen = copy_user_path(linkpath_copy, linkpath, VFS_NAME_MAX);
    if (llen < 0) { ret = llen; goto out; }

    const char *cwd = current->files ? current->files->cwd : "/";
    ret = vfs_symlink(target_copy, linkpath_copy, cwd);

out:
    kfree(paths);
    return ret;
}

// ── SYS_readlink(72): readlink(path, buf, bufsize) ──────────
// Read the contents of a symlink (the target string) into user buf.
// Spec §5.3, task-7 brief. Key invariants:
//   - !buf || bufsize == 0 -> -EINVAL
//   - LOOKUP_NOFOLLOW: readlink MUST NOT follow any symlink (neither
//     intermediate nor final).
//   - node->type != VFS_SYMLINK -> -EINVAL
//   - !node->ops || !node->ops->readlink -> -EOPNOTSUPP
//   - Truncate output to caller's bufsize; copy via copy_to_user_ft.
static __attribute__((noinline)) int64_t sys_readlink(const char *path, char *buf, size_t bufsize)
{
    if (!buf || bufsize == 0)
        return -EINVAL;

    char *paths = kmalloc(2 * VFS_NAME_MAX);
    if (!paths) return -ENOMEM;
    char *path_copy = paths;
    char *kbuf = paths + VFS_NAME_MAX;

    int64_t ret = 0;
    long plen = copy_user_path(path_copy, path, VFS_NAME_MAX);
    if (plen < 0) { ret = plen; goto out; }

    vfs_node_t *node = NULL;
    int rc = vfs_lookup_at(AT_FDCWD, path_copy, LOOKUP_NOFOLLOW, &node);
    if (rc < 0) { ret = rc; goto out; }
    if (node->type != VFS_SYMLINK) {
        vfs_node_put(node);
        ret = -EINVAL;
        goto out;
    }
    if (!node->i_ops || !node->i_ops->readlink) {
        vfs_node_put(node);
        ret = -EOPNOTSUPP;
        goto out;
    }

    int tlen = node->i_ops->readlink(node, kbuf, VFS_NAME_MAX - 1);
    vfs_node_put(node);
    if (tlen < 0) { ret = tlen; goto out; }

    if ((size_t)tlen > bufsize)
        tlen = (int)bufsize;
    {
        ssize_t user_copy_rc = copy_to_user_ft(buf, kbuf, (size_t)tlen);
        if (user_copy_rc < 0) { ret = user_copy_rc; goto out; }
    }
    ret = tlen;

out:
    kfree(paths);
    return ret;
}

// ── SYS_lstat(73): lstat(path, buf) — NOFOLLOW ──────────────
// Stat a path WITHOUT following a trailing symlink (i.e. return the
// symlink's own stat, S_IFLNK).  Intermediate symlinks are still followed
// (POSIX AT_SYMLINK_NOFOLLOW semantics).
// Spec §5.3, task-7 brief. Key invariants:
//   - !buf -> -EFAULT
//   - LOOKUP_NOFOLLOW
//   - v2 fix: build kernel-local kstat, then copy_to_user_ft — never
//     write user buf directly (a memset into a bad user pointer would
//     fault mid-handler).
static __attribute__((noinline)) int64_t sys_lstat(const char *path, struct stat *buf)
{
    if (!buf)
        return -EFAULT;

    char *path_copy = kmalloc(VFS_NAME_MAX);
    if (!path_copy)
        return -ENOMEM;

    int64_t ret = 0;
    long plen = copy_user_path(path_copy, path, VFS_NAME_MAX);
    if (plen < 0) { ret = plen; goto out; }

    vfs_node_t *node = NULL;
    int rc = vfs_lookup_at(AT_FDCWD, path_copy, LOOKUP_NOFOLLOW, &node);
    if (rc < 0) { ret = rc; goto out; }

    struct stat kstat;
    rc = vfs_stat(node, &kstat);
    vfs_node_put(node);
    if (rc < 0) { ret = rc; goto out; }

    {
        ssize_t user_copy_rc = copy_to_user_ft(buf, &kstat, sizeof(kstat));
        if (user_copy_rc < 0) { ret = user_copy_rc; goto out; }
    }
    ret = 0;

out:
    kfree(path_copy);
    return ret;
}

// ── SYS_fstatat(74): fstatat(dirfd, path, buf, flags) ──────
// POSIX fstatat: stat a path relative to a directory fd.  In OS01,
// only AT_FDCWD is supported (no real openat yet); other dirfd values
// produce -EBADF from vfs_lookup_at.  Flags are strictly validated:
//   - AT_SYMLINK_NOFOLLOW → LOOKUP_NOFOLLOW; else LOOKUP_FOLLOW.
//   - any unknown flag bit → -EINVAL (v3 fix; silent ignoring breaks
//     caller expectations).
// Spec §5.3, task-7 brief.
#define FSTATAT_SUPPORTED_FLAGS (AT_SYMLINK_NOFOLLOW)

static __attribute__((noinline)) int64_t sys_fstatat(int dirfd, const char *path, struct stat *buf,
                    int flags)
{
    if (!buf)
        return -EFAULT;
    if (flags & ~FSTATAT_SUPPORTED_FLAGS)
        return -EINVAL;                       // v3: reject unknown flags

    char *path_copy = kmalloc(VFS_NAME_MAX);
    if (!path_copy)
        return -ENOMEM;

    int64_t ret = 0;
    long plen = copy_user_path(path_copy, path, VFS_NAME_MAX);
    if (plen < 0) { ret = plen; goto out; }

    lookup_flags_t lflags =
        (flags & AT_SYMLINK_NOFOLLOW) ? LOOKUP_NOFOLLOW : LOOKUP_FOLLOW;

    vfs_node_t *node = NULL;
    int rc = vfs_lookup_at(dirfd, path_copy, lflags, &node);
    if (rc < 0) { ret = rc; goto out; }

    struct stat kstat;
    rc = vfs_stat(node, &kstat);
    vfs_node_put(node);
    if (rc < 0) { ret = rc; goto out; }

    {
        ssize_t user_copy_rc = copy_to_user_ft(buf, &kstat, sizeof(kstat));
        if (user_copy_rc < 0) { ret = user_copy_rc; goto out; }
    }
    ret = 0;

out:
    kfree(path_copy);
    return ret;
}

static __attribute__((noinline)) int64_t sys_open_at(int dirfd, const char *path, int flags, uint32_t mode)
{
    char *path_copy = NULL;
    file_t *f = NULL;
    vfs_node_t *node = NULL;
    int64_t ret = 0;

    if ((uint64_t)path >= current->addr_limit)
        return -EFAULT;
    if (!current->files)
        return -EMFILE;

    int plen = syscall_strnlen_user((uint64_t)(uintptr_t)path, VFS_NAME_MAX);
    if (plen < 0) return -EFAULT;
    if (plen >= VFS_NAME_MAX) return -ENAMETOOLONG;
    path_copy = kmalloc(plen + 1);
    if (!path_copy) return -ENOMEM;
    if (copy_from_user_ft(path_copy, path, plen + 1) < 0) {
        kfree(path_copy);
        return -EFAULT;
    }

    int lookup_rc = vfs_lookup_at(dirfd, path_copy, LOOKUP_FOLLOW, &node);
    if (lookup_rc < 0 && !(lookup_rc == -ENOENT && (flags & O_CREAT))) {
        ret = lookup_rc;
        goto out_open;
    }

    if (lookup_rc == -ENOENT && (flags & O_CREAT)) {
        char *base_buf = NULL;
        const char *base_dir = current->files ? current->files->cwd : "/";
        if (dirfd != AT_FDCWD && path_copy[0] != '/') {
            file_t *df = (dirfd >= 0 && dirfd < NOFILE) ? current->files->fd[dirfd] : NULL;
            if (!df || !df->node) { ret = -EBADF; goto out_open; }
            if (df->node->type != VFS_DIR) { ret = -ENOTDIR; goto out_open; }
            base_buf = kmalloc(VFS_NAME_MAX);
            if (!base_buf) { ret = -ENOMEM; goto out_open; }
            if (vfs_resolve_path(df->node, base_buf, VFS_NAME_MAX) < 0) {
                kfree(base_buf);
                ret = -ENOENT;
                goto out_open;
            }
            base_dir = base_buf;
        }
        int create_rc = vfs_create_file_mode(path_copy, base_dir, mode, &node);
        if (base_buf) kfree(base_buf);
        if (create_rc < 0) {
            ret = create_rc;
            goto out_open;
        }
    }

    if (!node) {
        ret = -ENOENT;
        goto out_open;
    }

    /* /proc/trace is read-only: refuse a writing or truncating open
     * before vfs_truncate can touch the node. */
    int trace_rc = procfs_trace_open_check(node, flags);
    if (trace_rc < 0) {
        ret = trace_rc;
        goto out_open;
    }

    if ((flags & O_TRUNC) && node->type == VFS_FILE) {
        int trunc_rc = vfs_truncate(node, 0);
        if (trunc_rc < 0) {
            ret = trunc_rc;
            goto out_open;
        }
    }

    int rc = devfs_open_node(node, path_copy, flags, &f);
    if (rc == -ENOSYS) {
        f = file_alloc();
        if (!f) { vfs_node_put(node); node = NULL; ret = -ENOMEM; goto out_open; }
        f->type = FD_VFS;
        f->node = node;
        node = NULL;
        f->flags = flags;
        int open_rc = vfs_file_open(f);
        if (open_rc < 0) { ret = open_rc; goto out_open; }
    } else {
        vfs_node_put(node);
        node = NULL;
        if (rc < 0) { ret = rc; goto out_open; }
        if (!f) { ret = -ENOMEM; goto out_open; }
    }

    int newfd = fd_alloc(current->files, f);
    if (newfd < 0) {
        file_free(f);
        f = NULL;
        ret = newfd;
        goto out_open;
    }
    if (wm_ctl_is_file(f) && (flags & O_CLOEXEC))
        fd_set_flags(current->files, newfd, FD_CLOEXEC);
    f = NULL;
    ret = newfd;
out_open:
    if (node) vfs_node_put(node);
    if (f) file_free(f);
    if (path_copy) kfree(path_copy);
    return ret;
}

static __attribute__((noinline)) int64_t sys_memfd_create_impl(
    const char *user_name, unsigned int flags)
{
    if (!current || !current->files)
        return -EBADF;
    if (!user_name)
        return -EFAULT;
    if (flags & ~(MFD_CLOEXEC | MFD_ALLOW_SEALING))
        return -EINVAL;

    char *kname = kmalloc(256);
    if (!kname)
        return -ENOMEM;

    int nlen = syscall_strnlen_user((uint64_t)(uintptr_t)user_name, 256);
    if (nlen < 0) {
        kfree(kname);
        return -EFAULT;
    }
    if (nlen >= 256 || nlen > 249) {
        kfree(kname);
        return -EINVAL;
    }
    if (nlen > 0 && copy_from_user_ft(kname, user_name, (size_t)nlen) < 0) {
        kfree(kname);
        return -EFAULT;
    }
    kname[nlen] = '\0';

    vfs_node_t *node = NULL;
    int rc = tmpfs_memfd_create(kname, flags, &node);
    kfree(kname);
    if (rc < 0)
        return rc;

    file_t *f = file_alloc();
    if (!f) {
        vfs_node_put(node);
        return -ENOMEM;
    }
    f->type  = FD_VFS;
    f->node  = node;
    f->flags = O_RDWR | ((flags & MFD_CLOEXEC) ? O_CLOEXEC : 0);

    int newfd = fd_alloc(current->files, f);
    if (newfd < 0) {
        file_free(f);
        return newfd;
    }
    if (flags & MFD_CLOEXEC)
        fd_set_flags(current->files, newfd, FD_CLOEXEC);
    return newfd;
}

int64_t sys_fs_dispatch(syscall_ctx_t *ctx)
{
    int64_t syscall_result = -EINVAL;
    switch (ctx->nr) {
    case SYS_write: {
        // write(int fd, const void *buf, size_t len) — fd-based
        int fd = (int)ctx->args[0];
        const void *buf = (const void *)ctx->args[1];
        uint64_t size = ctx->args[2];

        if (fd < 0 || fd >= NOFILE || !current->files) {
            syscall_result = -EBADF;
            break;
        }
        if ((uint64_t)buf >= current->addr_limit) {
            syscall_result = -EFAULT;
            break;
        }

        file_t *f = files_get_file(current->files, fd);
        if (!f) {
            syscall_result = -EBADF;
            break;
        }
        syscall_result = fd_write(f, buf, size);
        files_put_file(f);
        break;
    }
    case SYS_read: {
        // read(int fd, void *buf, size_t len) — fd-based
        int fd = (int)ctx->args[0];
        void *buf = (void *)ctx->args[1];
        uint64_t size = ctx->args[2];

        if (fd < 0 || fd >= NOFILE || !current->files) {
            syscall_result = -EBADF;
            break;
        }
        if ((uint64_t)buf >= current->addr_limit) {
            syscall_result = -EFAULT;
            break;
        }

        file_t *f = files_get_file(current->files, fd);
        if (!f) {
            syscall_result = -EBADF;
            break;
        }
        syscall_result = fd_read(f, buf, size);
        files_put_file(f);
        break;
    }
    case SYS_readv:
    case SYS_writev: {
        int fd = (int)ctx->args[0];
        const struct iovec *u_iov = (const struct iovec *)ctx->args[1];
        int iovcnt = (int)(int64_t)ctx->args[2];
        bool is_write = (ctx->nr == SYS_writev);

        if (fd < 0 || fd >= NOFILE || !current->files ||
            !current->files->fd[fd]) {
            syscall_result = -EBADF;
            break;
        }
        if (iovcnt < 0 || iovcnt > UIO_MAXIOV) {
            syscall_result = -EINVAL;
            break;
        }
        if (iovcnt == 0) {
            syscall_result = 0;
            break;
        }
        size_t iov_bytes = (size_t)iovcnt * sizeof(struct iovec);
        uint64_t u_addr = (uint64_t)(uintptr_t)u_iov;
        if (u_addr == 0 || u_addr >= current->addr_limit ||
            iov_bytes > current->addr_limit - u_addr) {
            syscall_result = -EFAULT;
            break;
        }

        struct iovec *kiov = (struct iovec *)kmalloc(iov_bytes);
        if (!kiov) {
            syscall_result = -ENOMEM;
            break;
        }
        if (copy_from_user_ft(kiov, u_iov, iov_bytes) < 0) {
            kfree(kiov);
            syscall_result = -EFAULT;
            break;
        }

        size_t sum = 0;
        int64_t prep_err = 0;
        for (int i = 0; i < iovcnt; i++) {
            if (kiov[i].iov_len > (size_t)(INT64_MAX - (int64_t)sum)) {
                prep_err = -EINVAL;
                break;
            }
            sum += kiov[i].iov_len;
            if (kiov[i].iov_len > 0) {
                uint64_t base = (uint64_t)(uintptr_t)kiov[i].iov_base;
                if (base >= current->addr_limit ||
                    kiov[i].iov_len > current->addr_limit - base) {
                    prep_err = -EFAULT;
                    break;
                }
            }
        }
        if (prep_err < 0) {
            kfree(kiov);
            syscall_result = prep_err;
            break;
        }

        file_t *f = files_get_file(current->files, fd);
        if (!f) {
            kfree(kiov);
            syscall_result = -EBADF;
            break;
        }
        if (is_write && wm_ctl_is_file(f)) {
            int nonempty = 0;
            for (int i = 0; i < iovcnt; i++) {
                if (kiov[i].iov_len > 0)
                    nonempty++;
            }
            if (nonempty > 1) {
                file_put(f);
                kfree(kiov);
                syscall_result = -EINVAL;
                break;
            }
        }
        int64_t total = 0;
        for (int i = 0; i < iovcnt; i++) {
            if (kiov[i].iov_len == 0)
                continue;
            int64_t rc = is_write
                ? fd_write(f, kiov[i].iov_base, kiov[i].iov_len)
                : fd_read(f, kiov[i].iov_base, kiov[i].iov_len);
            if (rc < 0) {
                syscall_result = (total > 0) ? total : rc;
                goto rwv_done;
            }
            total += rc;
            if ((size_t)rc < kiov[i].iov_len)
                break;
        }
        syscall_result = total;
rwv_done:
        files_put_file(f);
        kfree(kiov);
        break;
    }
    case SYS_open: {
        syscall_result = sys_open_at(AT_FDCWD,
                                     (const char *)ctx->args[0],
                                     (int)ctx->args[1],
                                     (uint32_t)ctx->args[2]);
        break;
    }
    case SYS_openat: {
        syscall_result = sys_open_at((int)ctx->args[0],
                                     (const char *)ctx->args[1],
                                     (int)ctx->args[2],
                                     (uint32_t)ctx->args[3]);
        break;
    }
    case SYS_close: {
        // close(int fd) → 0 / -EBADF
        int fd = (int)ctx->args[0];

        if (fd < 0 || fd >= NOFILE || !current->files || !current->files->fd[fd]) {
            syscall_result = -EBADF;
            break;
        }
        fd_close(current->files, fd);
        syscall_result = 0;
        break;
    }
    case SYS_dup: {
        // dup(int oldfd) → newfd / -errno
        int oldfd = (int)ctx->args[0];
        syscall_result = fd_dup(current->files, oldfd);
        break;
    }
    case SYS_dup2: {
        // dup2(int oldfd, int newfd) → newfd / -errno
        int oldfd = (int)ctx->args[0];
        int newfd = (int)ctx->args[1];
        syscall_result = fd_dup2(current->files, oldfd, newfd);
        break;
    }
    case SYS_dup3: {
        int oldfd = (int)ctx->args[0];
        int newfd = (int)ctx->args[1];
        int flags = (int)ctx->args[2];
        if (oldfd == newfd || (flags & ~O_CLOEXEC)) {
            syscall_result = -EINVAL;
            break;
        }
        syscall_result = fd_dup2(current->files, oldfd, newfd);
        break;
    }
    case SYS_pipe: {
        // pipe(int fds[2]) → 0 / -errno
        int *fds = (int *)ctx->args[0];
        if (!fds ||
            !syscall_check_user_range((uint64_t)fds, sizeof(int) * 2, true)) {
            syscall_result = -EFAULT;
            break;
        }
        syscall_result = do_pipe(fds);
        break;
    }
    case SYS_pipe2: {
        int *fds = (int *)ctx->args[0];
        int flags = (int)ctx->args[1];
        if (flags & ~(O_CLOEXEC | O_NONBLOCK)) {
            syscall_result = -EINVAL;
            break;
        }
        if (!fds ||
            !syscall_check_user_range((uint64_t)fds, sizeof(int) * 2, true)) {
            syscall_result = -EFAULT;
            break;
        }
        syscall_result = do_pipe_flags(fds, flags);
        break;
    }
    case SYS_chdir: {
        // chdir(const char *path) → 0 / -errno
        const char *path = (const char *)ctx->args[0];
        char *path_copy = NULL;
        char *new_cwd = NULL;
        if ((uint64_t)path >= current->addr_limit) {
            syscall_result = -EFAULT;
            break;
        }
        if (!current->files) {
            syscall_result = -ENOENT;
            break;
        }

        // Bounded fault-tolerant copy.  After this point, `path` (the
        // raw user pointer) MUST NOT be touched — all uses go through
        // path_copy.  kfree(path_copy) is at `out:`.
        int plen = syscall_strnlen_user((uint64_t)(uintptr_t)path, VFS_NAME_MAX);
        if (plen < 0) { syscall_result = -EFAULT; break; }
        if (plen >= VFS_NAME_MAX) { syscall_result = -ENAMETOOLONG; break; }
        path_copy = kmalloc(plen + 1);
        if (!path_copy) { syscall_result = -ENOMEM; break; }
        if (copy_from_user_ft(path_copy, path, plen + 1) < 0) {
            syscall_result = -EFAULT;
            goto out;
        }

        vfs_node_t *node = NULL;
        int lookup_rc = vfs_lookup_at(AT_FDCWD, path_copy, LOOKUP_FOLLOW, &node);
        if (lookup_rc < 0) { syscall_result = lookup_rc; goto out; }
        if (node->type != VFS_DIR) { vfs_node_put(node); syscall_result = -ENOTDIR; goto out; }
        vfs_node_put(node);

        // Build the new absolute cwd from path_copy (NEVER the raw user
        // pointer — that window was the old chdir bug).
        new_cwd = kmalloc(2 * VFS_NAME_MAX);
        if (!new_cwd) { syscall_result = -ENOMEM; goto out; }
        if (path_copy[0] == '/') {
            // absolute
            size_t len = plen;
            if (len >= 2 * VFS_NAME_MAX - 1) { syscall_result = -EINVAL; goto out; }
            memcpy(new_cwd, path_copy, len + 1);
        } else {
            // relative: cwd + "/" + path_copy
            int cwd_len = (int)strlen(current->files->cwd);
            if (cwd_len + 1 + plen >= 2 * VFS_NAME_MAX) { syscall_result = -EINVAL; goto out; }
            memcpy(new_cwd, current->files->cwd, cwd_len);
            new_cwd[cwd_len] = '/';
            memcpy(new_cwd + cwd_len + 1, path_copy, plen + 1);
        }
        // Collapse "//" and trailing "/"
        // For now, simple store
        kfree(current->files->cwd);
        current->files->cwd = new_cwd;          // transfer ownership
        new_cwd = NULL;
        log_info("chdir: pid=%d -> '%s'\n", (int)current->pid, current->files->cwd);
        syscall_result = 0;
    out:
        if (new_cwd) kfree(new_cwd);
        if (path_copy) kfree(path_copy);
        break;
    }
    case SYS_getcwd: {
        // getcwd(char *buf, size_t size) → buf / NULL(-errno)
        char *buf = (char *)ctx->args[0];
        uint64_t size = ctx->args[1];
        if (!current->files) {
            syscall_result = -ENOENT;
            break;
        }
        uint64_t len = strlen(current->files->cwd) + 1;
        // NULL buf with size=0 means "allocate" — we allocate on
        // the user heap via brk.  For simplicity, just require a
        // buffer of at least 256 bytes when size=0.
        if (buf == NULL) {
            syscall_result = -EINVAL;
            break;
        }
        if (!syscall_check_user_range((uint64_t)buf, size, true)) {
            syscall_result = -EFAULT;
            break;
        }
        if (len > size) { syscall_result = -ERANGE; break; }
        ssize_t r = copy_to_user_ft(buf, current->files->cwd, len);
        if (r < 0) { syscall_result = r; break; }
        syscall_result = (int64_t)(uint64_t)buf;
        break;
    }
    case SYS_stat: {
        // stat(const char *path, struct stat *buf) → 0 / -errno
        // Cat B: build kernel struct stat first, then _ft write to user.
        const char *path = (const char *)ctx->args[0];
        struct stat *buf = (struct stat *)ctx->args[1];

        if (!buf) {
            syscall_result = -EFAULT;
            break;
        }

        int plen = syscall_strnlen_user((uint64_t)(uintptr_t)path, VFS_NAME_MAX);
        if (plen < 0) { syscall_result = -EFAULT; break; }
        if (plen >= VFS_NAME_MAX) { syscall_result = -ENAMETOOLONG; break; }
        char *path_copy = kmalloc(plen + 1);
        if (!path_copy) { syscall_result = -ENOMEM; break; }
        if (copy_from_user_ft(path_copy, path, plen + 1) < 0) {
            kfree(path_copy);
            syscall_result = -EFAULT;
            break;
        }

        vfs_node_t *node = NULL;
        int lookup_rc = vfs_lookup_at(AT_FDCWD, path_copy, LOOKUP_FOLLOW, &node);
        kfree(path_copy);  /* preserve sys_stat's existing ownership boundary */
        if (lookup_rc < 0) {
            syscall_result = lookup_rc;
            break;  /* path_copy was freed immediately after lookup above */
        }

        // Fill kernel struct, then _ft write to user.
        struct stat kstat;
        int ret = vfs_stat(node, &kstat);
        vfs_node_put(node);
        if (ret != 0) { syscall_result = -EIO; break; }
        ssize_t r = copy_to_user_ft(buf, &kstat, sizeof(kstat));
        if (r < 0) { syscall_result = r; break; }
        syscall_result = 0;
        break;
    }
    case SYS_fstat: {
        // fstat(int fd, struct stat *buf) → 0 / -errno
        // Cat B: build kernel struct first, then _ft write to user.
        int fd = (int)ctx->args[0];
        struct stat *buf = (struct stat *)ctx->args[1];

        if (fd < 0 || fd >= NOFILE || !current->files ||
            !current->files->fd[fd]) {
            syscall_result = -EBADF;
            break;
        }
        if (!buf) {
            syscall_result = -EFAULT;
            break;
        }

        file_t *f = current->files->fd[fd];

        // PTY and pipe fds have no vfs_node — fill a synthetic stat
        struct stat kstat;
        if (!f->node) {
            memset(&kstat, 0, sizeof(kstat));
            if (f->type == FD_PTY_MASTER || f->type == FD_PTY_SLAVE)
                kstat.st_mode = S_IFCHR | 0600;
            else if (f->type == FD_PIPE)
                kstat.st_mode = S_IFIFO | 0600;
            else if (f->type == FD_UNIX_SOCKET)
                kstat.st_mode = S_IFSOCK | 0600;
            else if (f->type == FD_KQUEUE)
                kstat.st_mode = S_IFCHR | 0600;
            else { syscall_result = -ENOENT; break; }
            ssize_t r = copy_to_user_ft(buf, &kstat, sizeof(kstat));
            if (r < 0) { syscall_result = r; break; }
            syscall_result = 0;
            break;
        }

        if (vfs_stat(f->node, &kstat) != 0) {
            syscall_result = -EIO;
            break;
        }
        ssize_t r = copy_to_user_ft(buf, &kstat, sizeof(kstat));
        if (r < 0) { syscall_result = r; break; }
        syscall_result = 0;
        break;
    }
    case SYS_lseek: {
        // lseek(int fd, int64_t offset, int whence) → new offset / -errno
        int fd = (int)ctx->args[0];
        int64_t offset = (int64_t)ctx->args[1];
        int whence = (int)ctx->args[2];

        if (fd < 0 || fd >= NOFILE || !current->files ||
            !current->files->fd[fd]) {
            syscall_result = -EBADF;
            break;
        }

        file_t *f = files_get_file(current->files, fd);
        if (!f) { syscall_result = -EBADF; break; }
        if (wm_ctl_is_file(f) || !f->node) {
            file_put(f);
            syscall_result = -ESPIPE;
            break;
        }

        bool lock_pos = (f->type == FD_VFS);
        if (lock_pos) {
            mutex_lock(&f->pos_lock);
        }

        int64_t new_offset;
        if (procfs_is_trace_node(f->node)) {
            /* /proc/trace: immutable per-open snapshot with a zero node
             * size — the checked trace seek replaces the shared-size
             * arithmetic; on failure the old offset stays in place. */
            int rc = procfs_trace_seek(f->node, f->offset, offset, whence, &new_offset);
            if (rc < 0) {
                if (lock_pos)
                    mutex_unlock(&f->pos_lock);
                file_put(f);
                syscall_result = rc;
                break;
            }
            f->offset = (uint64_t)new_offset;
            if (lock_pos)
                mutex_unlock(&f->pos_lock);
            file_put(f);
            syscall_result = new_offset;
            break;
        }
        switch (whence) {
        case SEEK_SET:
            new_offset = offset;
            break;
        case SEEK_CUR:
            new_offset = (int64_t)f->offset + offset;
            break;
        case SEEK_END:
            new_offset = (int64_t)vfs_node_live_size(f->node) + offset;
            break;
        default:
            new_offset = -1;
            break;
        }
        if (new_offset < 0) {
            if (lock_pos)
                mutex_unlock(&f->pos_lock);
            file_put(f);
            syscall_result = -EINVAL;
            break;
        }
        f->offset = (uint64_t)new_offset;
        if (lock_pos)
            mutex_unlock(&f->pos_lock);
        file_put(f);
        syscall_result = new_offset;
        break;
    }
    case SYS_fcntl: {
        // fcntl(int fd, int cmd, uint64_t arg) → result / -errno
        int fd = (int)ctx->args[0];
        int cmd = (int)ctx->args[1];
        uint64_t arg = ctx->args[2];

        // F_DUPFD / F_DUPFD_CLOEXEC decide their errno themselves:
        // the requested minimum is validated BEFORE the source
        // descriptor (POSIX/Linux order), so they must run before the
        // generic source-descriptor check below.
        if (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC) {
            int start = (int)arg;
            if (start < 0) start = 0;
            syscall_result = fd_dupfd(current->files, fd, start);
            if (syscall_result >= 0 && cmd == F_DUPFD_CLOEXEC)
                fd_set_flags(current->files, (int)syscall_result, FD_CLOEXEC);
            break;
        }

        if (fd < 0 || fd >= NOFILE || !current->files) {
            syscall_result = -EBADF;
            break;
        }

        file_t *f = files_get_file(current->files, fd);
        if (!f) {
            syscall_result = -EBADF;
            break;
        }

        switch (cmd) {
        case F_GETFD:
            syscall_result = fd_get_flags(current->files, fd);
            break;
        case F_SETFD:
            syscall_result = fd_set_flags(current->files, fd, (int)(arg & FD_CLOEXEC));
            break;
        case F_GETFL:
            syscall_result = (int64_t)f->flags;
            break;
        case F_SETFL: {
            if (wm_ctl_is_file(f) && (arg & O_APPEND)) {
                syscall_result = -EINVAL;
                break;
            }
            int modifiable = O_APPEND | O_NONBLOCK;
            f->flags = (f->flags & ~modifiable) | (int)(arg & modifiable);
#if OS01_HAS_NET
            if (f->type == FD_SOCKET && f->sock) {
                socket_set_nonblocking(f->sock, (f->flags & O_NONBLOCK) != 0);
            }
#endif
            syscall_result = 0;
            break;
        }
        case F_GET_SEALS: {
            if (f->type != FD_VFS || !f->node) {
                syscall_result = -EINVAL;
            } else {
                uint32_t seals = 0;
                int src = tmpfs_memfd_get_seals(f->node, &seals);
                syscall_result = (src == 0) ? (int64_t)seals : (int64_t)src;
            }
            break;
        }
        case F_ADD_SEALS: {
            if (f->type != FD_VFS || !f->node) {
                syscall_result = -EINVAL;
            } else {
                int acc = f->flags & 3;
                if (acc != O_WRONLY && acc != O_RDWR) {
                    syscall_result = -EPERM;
                } else {
                    syscall_result = (int64_t)tmpfs_memfd_add_seals(f->node, (uint32_t)arg);
                }
            }
            break;
        }
        case F_GETLK:
        case F_SETLK:
        case F_SETLKW: {
            struct flock kfl;
            void *ufl = (void *)(uintptr_t)arg;
            if (!ufl) {
                syscall_result = -EFAULT;
                break;
            }
            if (copy_from_user_ft(&kfl, ufl, sizeof(kfl)) < 0) {
                syscall_result = -EFAULT;
                break;
            }
            pid_t owner_pid = current->tgid ? (pid_t)current->tgid : (pid_t)current->pid;
            int frc = flock_fcntl(f, current->files, owner_pid, cmd, &kfl);
            if (frc == 0 && cmd == F_GETLK) {
                if (copy_to_user_ft(ufl, &kfl, sizeof(kfl)) < 0)
                    frc = -EFAULT;
            }
            syscall_result = (int64_t)frc;
            break;
        }
        default:
            syscall_result = -EINVAL;
            break;
        }
        files_put_file(f);
        break;
    }
case SYS_ioctl: {
    // ioctl(int fd, unsigned long request, void *arg) -> 0 / -errno
    int fd = (int)ctx->args[0];
    int request = (int)ctx->args[1];
    void *arg = (void *)ctx->args[2];

    // Spec §3: pin the file via files_get_file so a concurrent
    // close on another fd table (e.g. dup'd sibling dropped
    // to zero) cannot release the file_t and its dev_private
    // out from under the ioctl dispatch.  Always file_put
    // after fd_ioctl — including on negative return — so the
    // refcount stays balanced.  fd_ioctl takes no fd-table
    // lock of its own, so pinning once around the call is
    // sufficient.
    file_t *f = (current->files)
        ? files_get_file(current->files, fd)
        : NULL;
    if (!f) {
        syscall_result = -EBADF;
        break;
    }

    // Cat B: per-request bounce happens inside the
    // ioctl handler (e.g. tty_phys_ioctl in tty.c).
    // The syscall entry does NOT pre-validate arg
    // because each request has its own size/perm
    // semantics; arg may be NULL.

    syscall_result = fd_ioctl(f, request, arg);
    file_put(f);
    break;
}
    case SYS_getdents64: {
        // getdents64(int fd, struct linux_dirent64 *buf, unsigned int count)
        // → bytes read / -errno
        // Cat B: kernel bounce (cap = UACCESS_BOUNCE_SIZE) + offset
        // commit ONLY on successful _ft write-back.  If the user
        // pointer is bogus, the offset is NOT advanced (so the next
        // call retries — no silently-lost directory entries).
        int fd = (int)ctx->args[0];
        struct linux_dirent64 *buf = (struct linux_dirent64 *)ctx->args[1];
        unsigned int count = (unsigned int)ctx->args[2];

        if (fd < 0 || fd >= NOFILE || !current->files ||
            !current->files->fd[fd]) {
            syscall_result = -EBADF;
            break;
        }
        if (!buf) {
            syscall_result = -EFAULT;
            break;
        }

        file_t *f = current->files->fd[fd];
        if (!f->node || f->node->type != VFS_DIR) {
            syscall_result = -ENOTDIR;
            break;
        }

        uint64_t cap = count;
        if (cap > UACCESS_BOUNCE_SIZE) cap = UACCESS_BOUNCE_SIZE;
        uint8_t *kbuf = kmalloc(cap);
        if (!kbuf) { syscall_result = -ENOMEM; break; }

        bool lock_pos = (f->type == FD_VFS);
        if (lock_pos) {
            file_get(f);
            mutex_lock(&f->pos_lock);
        }

        uint64_t next_offset = f->offset;
        int n = vfs_getdents(f->node, (struct linux_dirent64 *)kbuf,
                             (unsigned)cap, &next_offset);
        if (n < 0) {
            if (lock_pos) {
                mutex_unlock(&f->pos_lock);
                file_put(f);
            }
            kfree(kbuf);
            syscall_result = -EIO;
            break;
        }
        ssize_t rc;
        if (n == 0) {
            // No entries: nothing to copy.  Treat as EOF — do NOT
            // commit next_offset (which equals f->offset) since it
            // would be a no-op anyway; just return 0.
            rc = 0;
        } else {
            rc = copy_to_user_ft(buf, kbuf, n);
        }
        kfree(kbuf);
        if (rc < 0) {
            syscall_result = -EFAULT;     // offset NOT advanced
        } else {
            f->offset = next_offset; // commit only on success
            syscall_result = n;
        }
        if (lock_pos) {
            mutex_unlock(&f->pos_lock);
            file_put(f);
        }
        break;
    }
    case SYS_access: {
        // access(const char *path, int mode) → 0 / -errno
        const char *path = (const char *)ctx->args[0];
        int mode = (int)ctx->args[1];

        if ((uint64_t)path >= current->addr_limit) {
            syscall_result = -EFAULT;
            break;
        }

        int plen = syscall_strnlen_user((uint64_t)(uintptr_t)path, VFS_NAME_MAX);
        if (plen < 0) { syscall_result = -EFAULT; break; }
        if (plen >= VFS_NAME_MAX) { syscall_result = -ENAMETOOLONG; break; }
        char *path_copy = kmalloc(plen + 1);
        if (!path_copy) { syscall_result = -ENOMEM; break; }
        if (copy_from_user_ft(path_copy, path, plen + 1) < 0) {
            kfree(path_copy);
            syscall_result = -EFAULT;
            break;
        }

        const char *cwd = current->files ? current->files->cwd : "/";
        vfs_node_t *node = vfs_lookup_from(path_copy, cwd);
        kfree(path_copy);

        if (!node) { syscall_result = -ENOENT; break; }

        // Check access mode
        int ok = 1;
        if (mode & R_OK) {
            // For now, all files are readable
        }
        if (mode & W_OK) {
            // Check if filesystem is writable (not devfs)
            if (node->type == VFS_CHRDEV || node->type == VFS_BLKDEV) {
                // Devices: check if write op exists
                if (!node->f_ops || (uint64_t)node->f_ops < ARCH_PAGE_OFFSET ||
                    !node->f_ops->write)
                    ok = 0;
            }
        }
        if (mode & X_OK) {
            // For now, no execute permission checks
        }

        vfs_node_put(node);

        if (!ok) { syscall_result = -EACCES; break; }
        syscall_result = 0;
        break;
    }
    case SYS_unlink: {
        // unlink(const char *path) → 0 / -errno
        const char *path = (const char *)ctx->args[0];

        if ((uint64_t)path >= current->addr_limit) {
            syscall_result = -EFAULT;
            break;
        }

        int plen = syscall_strnlen_user((uint64_t)(uintptr_t)path, VFS_NAME_MAX);
        if (plen < 0) { syscall_result = -EFAULT; break; }
        if (plen >= VFS_NAME_MAX) { syscall_result = -ENAMETOOLONG; break; }
        char *path_copy = kmalloc(plen + 1);
        if (!path_copy) { syscall_result = -ENOMEM; break; }
        if (copy_from_user_ft(path_copy, path, plen + 1) < 0) {
            kfree(path_copy);
            syscall_result = -EFAULT;
            break;
        }

        const char *cwd = current->files ? current->files->cwd : "/";
        int ret = vfs_unlink(path_copy, cwd);
        if (ret == -ENOENT)
            ret = unix_bind_unlink_path(path_copy, cwd);
        kfree(path_copy);

        syscall_result = (int64_t)ret;
        break;
    }
    case SYS_mkdir: {
        // mkdir(const char *path, int mode) → 0 / -errno
        // (mode is ignored for now — always 0755)
        const char *path = (const char *)ctx->args[0];
        // int mode = (int)ctx->args[1];  // ignored for now

        if ((uint64_t)path >= current->addr_limit) {
            syscall_result = -EFAULT;
            break;
        }

        int plen = syscall_strnlen_user((uint64_t)(uintptr_t)path, VFS_NAME_MAX);
        if (plen < 0) { syscall_result = -EFAULT; break; }
        if (plen >= VFS_NAME_MAX) { syscall_result = -ENAMETOOLONG; break; }
        char *path_copy = kmalloc(plen + 1);
        if (!path_copy) { syscall_result = -ENOMEM; break; }
        if (copy_from_user_ft(path_copy, path, plen + 1) < 0) {
            kfree(path_copy);
            syscall_result = -EFAULT;
            break;
        }

        const char *cwd = current->files ? current->files->cwd : "/";
        int ret = vfs_mkdir(path_copy, cwd);
        kfree(path_copy);

        syscall_result = (int64_t)ret;
        break;
    }
    case SYS_rmdir: {
        // rmdir(const char *path) → 0 / -errno
        const char *path = (const char *)ctx->args[0];

        if ((uint64_t)path >= current->addr_limit) {
            syscall_result = -EFAULT;
            break;
        }

        int plen = syscall_strnlen_user((uint64_t)(uintptr_t)path, VFS_NAME_MAX);
        if (plen < 0) { syscall_result = -EFAULT; break; }
        if (plen >= VFS_NAME_MAX) { syscall_result = -ENAMETOOLONG; break; }
        char *path_copy = kmalloc(plen + 1);
        if (!path_copy) { syscall_result = -ENOMEM; break; }
        if (copy_from_user_ft(path_copy, path, plen + 1) < 0) {
            kfree(path_copy);
            syscall_result = -EFAULT;
            break;
        }

        const char *cwd = current->files ? current->files->cwd : "/";
        int ret = vfs_rmdir(path_copy, cwd);
        kfree(path_copy);

        syscall_result = (int64_t)ret;
        break;
    }
    case SYS_rename: {
        // rename(const char *oldpath, const char *newpath) → 0 / -errno
        const char *oldpath = (const char *)ctx->args[0];
        const char *newpath = (const char *)ctx->args[1];
        char *old_copy = NULL;
        char *new_copy = NULL;

        if ((uint64_t)oldpath >= current->addr_limit ||
            (uint64_t)newpath >= current->addr_limit) {
            syscall_result = -EFAULT;
            break;
        }

        // Bounded copy of oldpath.
        int olen = syscall_strnlen_user((uint64_t)(uintptr_t)oldpath, VFS_NAME_MAX);
        if (olen < 0) { syscall_result = -EFAULT; break; }
        if (olen >= VFS_NAME_MAX) { syscall_result = -ENAMETOOLONG; break; }
        old_copy = kmalloc(olen + 1);
        if (!old_copy) { syscall_result = -ENOMEM; break; }
        if (copy_from_user_ft(old_copy, oldpath, olen + 1) < 0) {
            kfree(old_copy);
            syscall_result = -EFAULT;
            break;
        }

        // Bounded copy of newpath.
        int nlen = syscall_strnlen_user((uint64_t)(uintptr_t)newpath, VFS_NAME_MAX);
        if (nlen < 0) { kfree(old_copy); syscall_result = -EFAULT; break; }
        if (nlen >= VFS_NAME_MAX) { kfree(old_copy); syscall_result = -ENAMETOOLONG; break; }
        new_copy = kmalloc(nlen + 1);
        if (!new_copy) { kfree(old_copy); syscall_result = -ENOMEM; break; }
        if (copy_from_user_ft(new_copy, newpath, nlen + 1) < 0) {
            kfree(old_copy);
            kfree(new_copy);
            syscall_result = -EFAULT;
            break;
        }

        const char *cwd = current->files ? current->files->cwd : "/";
        int ret = vfs_rename(old_copy, new_copy, cwd);
        kfree(old_copy);
        kfree(new_copy);

        syscall_result = (int64_t)ret;
        break;
    }
    case SYS_truncate: {
        // truncate(const char *path, off_t length) → 0 / -errno
        const char *path = (const char *)ctx->args[0];
        int64_t length = (int64_t)ctx->args[1];

        if ((uint64_t)path >= current->addr_limit) {
            syscall_result = -EFAULT;
            break;
        }

        int plen = syscall_strnlen_user((uint64_t)(uintptr_t)path, VFS_NAME_MAX);
        if (plen < 0) { syscall_result = -EFAULT; break; }
        if (plen >= VFS_NAME_MAX) { syscall_result = -ENAMETOOLONG; break; }
        char *path_copy = kmalloc(plen + 1);
        if (!path_copy) { syscall_result = -ENOMEM; break; }
        if (copy_from_user_ft(path_copy, path, plen + 1) < 0) {
            kfree(path_copy);
            syscall_result = -EFAULT;
            break;
        }

        const char *cwd = current->files ? current->files->cwd : "/";
        vfs_node_t *node = vfs_lookup_from(path_copy, cwd);
        kfree(path_copy);

        if (!node) { syscall_result = -ENOENT; break; }

        int ret = vfs_truncate(node, (uint64_t)length);
        vfs_node_put(node);
        syscall_result = (int64_t)ret;
        break;
    }
    case SYS_ftruncate: {
        // ftruncate(int fd, off_t length) → 0 / -errno
        int fd = (int)ctx->args[0];
        int64_t length = (int64_t)ctx->args[1];

        if (length < 0) {
            syscall_result = -EINVAL;
            break;
        }
        if (fd < 0 || fd >= NOFILE || !current->files) {
            syscall_result = -EBADF;
            break;
        }

        file_t *f = files_get_file(current->files, fd);
        if (!f) {
            syscall_result = -EBADF;
            break;
        }
        if (f->type != FD_VFS || !f->node) {
            files_put_file(f);
            syscall_result = -EINVAL;
            break;
        }
        int acc = f->flags & 3;
        if (acc != O_WRONLY && acc != O_RDWR) {
            files_put_file(f);
            syscall_result = -EINVAL;
            break;
        }

        int ret = vfs_truncate(f->node, (uint64_t)length);
        files_put_file(f);
        syscall_result = (int64_t)ret;
        break;
    }
    case SYS_memfd_create: {
        syscall_result = sys_memfd_create_impl(
            (const char *)ctx->args[0], (unsigned int)ctx->args[1]);
        break;
    }
    case SYS_fsync: {
        // fsync(int fd) → 0 / -errno
        int fd = (int)ctx->args[0];
        if (fd < 0 || fd >= NOFILE || !current->files) {
            syscall_result = -EBADF;
            break;
        }
        file_t *f = files_get_file(current->files, fd);
        if (!f) {
            syscall_result = -EBADF;
            break;
        }
        if (!f->node) {
            files_put_file(f);
            syscall_result = -EINVAL;
            break;
        }
        int ret;
        if (f->type == FD_VFS) {
            ret = shared_backing_sync_file(f->node);
        } else if (f->type == FD_DEV) {
            ret = devfs_fsync_file(f);
        } else {
            ret = -EINVAL;
        }
        files_put_file(f);
        syscall_result = (int64_t)ret;
        break;
    }
    case SYS_symlink: {
        // symlink(target, linkpath) — local kernel handler.
        // Both args are user pointers; the handler runs COPY_USER_STR
        // and vfs_split_parent, so this entry is a thin wrapper.
        syscall_result = sys_symlink((const char *)ctx->args[0],
                                (const char *)ctx->args[1]);
        break;
    }
    case SYS_readlink: {
        // readlink(path, buf, bufsize) — NOFOLLOW; non-symlink → -EINVAL.
        syscall_result = sys_readlink((const char *)ctx->args[0],
                                 (char *)ctx->args[1],
                                 (size_t)ctx->args[2]);
        break;
    }
    case SYS_lstat: {
        // lstat(path, buf) — NOFOLLOW (last component); kernel-local kstat
        // then copy_to_user_ft (v2 fix).
        syscall_result = sys_lstat((const char *)ctx->args[0],
                              (struct stat *)ctx->args[1]);
        break;
    }
    case SYS_fstatat: {
        // fstatat(dirfd, path, buf, flags) — flags are the fourth argument.
        // v3 fix: flags & ~AT_SYMLINK_NOFOLLOW → -EINVAL.
        syscall_result = sys_fstatat((int)ctx->args[0],
                                (const char *)ctx->args[1],
                                (struct stat *)ctx->args[2],
                                (int)ctx->args[3]);
        break;
    }
    case SYS_chmod: {
        // chmod(const char *path, mode_t mode) — stub: always success
        syscall_result = 0;
        break;
    }
    case SYS_fchmod: {
        // fchmod(int fd, mode_t mode) — stub: always success
        syscall_result = 0;
        break;
    }
    case SYS_poll: {
        int64_t nfds64 = (int64_t)ctx->args[1];
        syscall_result = do_poll((struct pollfd *)ctx->args[0],
                            (uint64_t)nfds64,
                            (int)ctx->args[2]);
        break;
    }
    case SYS_ppoll: {
        syscall_result = -ENOSYS;
        break;
    }
    case SYS_select: {
        syscall_result = do_select((int)ctx->args[0],
                              (void *)ctx->args[1], (void *)ctx->args[2],
                              (void *)ctx->args[3], (void *)ctx->args[4]);
        break;
    }
    case SYS_pselect6: {
        syscall_result = do_pselect6((int)ctx->args[0],
                                (void *)ctx->args[1], (void *)ctx->args[2],
                                (void *)ctx->args[3], (void *)ctx->args[4],
                                (const void *)ctx->args[5]);
        break;
    }
    case SYS_kqueue: {
        syscall_result = do_kqueue();
        break;
    }
    case SYS_kevent: {
        syscall_result = do_kevent((int)ctx->args[0],
                                   (const struct kevent *)ctx->args[1],
                                   (int)ctx->args[2],
                                   (struct kevent *)ctx->args[3],
                                   (int)ctx->args[4],
                                   (const struct timespec *)ctx->args[5]);
        break;
    }
    case SYS_mount: {
        syscall_result = sys_mount((const char *)ctx->args[0],
                                   (const char *)ctx->args[1],
                                   (const char *)ctx->args[2],
                                   (unsigned long)ctx->args[3],
                                   (const void *)ctx->args[4]);
        break;
    }
    case SYS_umount2: {
        syscall_result = sys_umount2((const char *)ctx->args[0],
                                     (int)ctx->args[1]);
        break;
    }
    default:
        break;
    }
    return syscall_result;
}
