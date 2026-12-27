#ifndef OS01_EVENT_TRACE_PROCFS_RUNTIME_H
#define OS01_EVENT_TRACE_PROCFS_RUNTIME_H

/* Drives the REAL kernel/fs/procfs.c + procfs_snap.c for the event-trace
 * cases (compiled with tracing enabled).  procfs_runtime.c is a kernel
 * include-path TU that supplies every dependency the reachable procfs code
 * has; this header is what the glibc case TU sees: nodes stay opaque. */

#include <stddef.h>
#include <stdint.h>

#define EVT_PROCFS_FILES 2

/* Register procfs (capturing its fs_type), mount a test root. */
void evt_procfs_reset(void);
/* Root readdir by index: 0 and the entry filled in (type 1 = file,
 * 2 = directory), 1 past the end. */
int evt_procfs_readdir(uint64_t index, char *name, size_t namesz, int *type, uint64_t *size);
/* The base the root readdir handed to procfs_readdir_tasks at the last call. */
uint64_t evt_procfs_task_base(void);
/* Look a name up under the root: 0 and the node is kept as current, else
 * the negative errno. */
int evt_procfs_lookup(const char *name);
const struct vfs_node *evt_procfs_node(void);
void evt_procfs_drop(void);
/* A node that is not procfs but carries /proc/trace's fs_data value. */
const struct vfs_node *evt_procfs_foreign_node(void);
int evt_procfs_is_trace(const struct vfs_node *node);
/* Direct node read (no file): what a kernel-internal reader would get. */
int64_t evt_procfs_node_read(uint64_t offset, uint64_t size, void *buf);
/* Per-open file lifecycle over the current node, through the real f_ops. */
int evt_procfs_open(int slot, int flags);
int64_t evt_procfs_read(int slot, uint64_t offset, uint64_t size, void *buf);
void evt_procfs_release(int slot);
void *evt_procfs_private(int slot);

#endif
