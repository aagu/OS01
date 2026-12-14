// kernel/include/fs/tmpfs.h — Memory-backed filesystem (tmpfs) & memfd interface
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct vfs_node;

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC       0x0001u
#endif
#ifndef MFD_ALLOW_SEALING
#define MFD_ALLOW_SEALING 0x0002u
#endif

#ifndef F_ADD_SEALS
#define F_ADD_SEALS       1033
#endif
#ifndef F_GET_SEALS
#define F_GET_SEALS       1034
#endif

#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL         0x0001u
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK       0x0002u
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW         0x0004u
#endif
#ifndef F_SEAL_WRITE
#define F_SEAL_WRITE        0x0008u
#endif
#ifndef F_SEAL_FUTURE_WRITE
#define F_SEAL_FUTURE_WRITE 0x0010u
#endif

#define TMPFS_MEMFD_KNOWN_SEALS \
    (F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)

int tmpfs_register_fs(void);
int tmpfs_init(void);

int tmpfs_memfd_create(const char *name, unsigned int flags, struct vfs_node **out_node);
int tmpfs_memfd_get_seals(struct vfs_node *node, uint32_t *out_seals);
int tmpfs_memfd_add_seals(struct vfs_node *node, uint32_t seals);
int tmpfs_node_check_write_seals(struct vfs_node *node, uint64_t offset,
                                 size_t size, bool is_append);
