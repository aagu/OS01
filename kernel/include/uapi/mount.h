#ifndef _UAPI_MOUNT_H
#define _UAPI_MOUNT_H

/* Mount flags (Linux UAPI compatible values) */
#define MS_RDONLY       1UL
#define MS_NOSUID       2UL
#define MS_NODEV        4UL
#define MS_NOEXEC       8UL
#define MS_SYNCHRONOUS  16UL
#define MS_REMOUNT      32UL

#define OS01_MS_SUPPORTED_MASK \
    (MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_SYNCHRONOUS)

/* Unmount flags (Linux UAPI compatible values) */
#define MNT_FORCE       1
#define MNT_DETACH      2

#define OS01_MNT_SUPPORTED_MASK (MNT_FORCE | MNT_DETACH)

#endif /* _UAPI_MOUNT_H */
