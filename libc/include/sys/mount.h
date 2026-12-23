#ifndef _SYS_MOUNT_H
#define _SYS_MOUNT_H

/* Mount flags (must match kernel/include/uapi/mount.h) */
#define MS_RDONLY       1UL
#define MS_NOSUID       2UL
#define MS_NODEV        4UL
#define MS_NOEXEC       8UL
#define MS_SYNCHRONOUS  16UL
#define MS_REMOUNT      32UL

/* Unmount flags (must match kernel/include/uapi/mount.h) */
#define MNT_FORCE       1
#define MNT_DETACH      2

#ifdef __cplusplus
extern "C" {
#endif

int mount(const char *source, const char *target,
          const char *filesystemtype, unsigned long mountflags,
          const void *data);
int umount(const char *target);
int umount2(const char *target, int flags);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_MOUNT_H */
