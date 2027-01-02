#ifndef _FS_PROCFS_H
#define _FS_PROCFS_H

#include <stdbool.h>
#include <stddef.h>   // size_t (procfs_generate_node)
#include <stdint.h>

// ── procfs node types (packed in node->fs_data, lower 32 bits) ─
// bits 24-31: node type (8 bits, 0-255)
// bits  0-23: PID or zero for non-per-task nodes

#define PROCFS_TYPE(fsdata)  ((((uint32_t)(uintptr_t)(fsdata)) >> 24) & 0xFF)
#define PROCFS_PID(fsdata)   (((uint32_t)(uintptr_t)(fsdata)) & 0xFFFFFF)
#define PROCFS_ENCODE(t, p)  ((void *)(uintptr_t)((((uint32_t)(t)) << 24) | ((uint32_t)(p) & 0xFFFFFF)))

#define PROCFS_TYPE_ROOT      0   // /proc/
#define PROCFS_TYPE_SELF_DIR  1   // /proc/self/
#define PROCFS_TYPE_PID_DIR   2   // /proc/<pid>/
#define PROCFS_TYPE_STATUS    3   // .../status
#define PROCFS_TYPE_MEMINFO   4   // /proc/meminfo
#define PROCFS_TYPE_MAPS      5   // /proc/<pid>/maps
#define PROCFS_TYPE_FD_DIR    7   // /proc/<pid>/fd/   (directory)
#define PROCFS_TYPE_FD_ENTRY  8   // /proc/<pid>/fd/<N> (synthetic file)
// Monitor plan Task 4 (spec §6): previously unused type numbers — the
// existing values above are unchanged.
#define PROCFS_TYPE_STAT      9   // /proc/stat     (per-CPU tick accounting)
#define PROCFS_TYPE_THERMAL   10  // /proc/thermal  (cached thermal sample)
#define PROCFS_TYPE_NETSTAT   11  // /proc/netstat  (network IRQ/poll attribution)
#define PROCFS_TYPE_DEVICES   12  // /proc/devices  (UDM-3 read-only device tree & root diag)
#define PROCFS_TYPE_PLATFORM  13  // /proc/platform (target arch-board tuple)
#define PROCFS_TYPE_BOOT_ID   14  // /proc/boot_id  (per-boot random UUID)
#define PROCFS_TYPE_BLOCK     15  // /proc/block    (registered block devices)
#define PROCFS_TYPE_MOUNTS    16  // /proc/mounts   (mounted filesystems)
#define PROCFS_TYPE_DMESG     17  // /proc/dmesg    (kernel log ring buffer)
#define PROCFS_TYPE_USBSTAT   18  // /proc/usbstat  (xHCI IRQ/polling stats)
#define PROCFS_TYPE_PID_STAT  19  // /proc/<pid>/stat
#define PROCFS_TYPE_CMDLINE   20  // /proc/<pid>/cmdline
#define PROCFS_TYPE_TRACE     21  // /proc/trace    (per-CPU event snapshot; KERNEL_EVENT_TRACE=1 builds)
#define PROCFS_TYPE_CPUINFO   22  // /proc/cpuinfo  (per-CPU capacity & tier topology)
#define PROCFS_TYPE_CPUFREQ   23  // /proc/cpufreq  (read-only per-CPU frequency telemetry)

#define PROCFS_PID_SELF       0xFFFFFF   // sentinel: resolve to current->pid in read()

// ── Public API ─────────────────────────────────────────────────

int procfs_register_fs(void);
int procfs_init(void);

// ── Monitor plan Task 4: per-file snapshot lifecycle (spec §6) ──
// The four statistics nodes (stat/thermal/meminfo/status) generate
// their text ONCE per open (procfs_open_file → fs_private snapshot),
// serve slices of that snapshot (procfs_read_file — stable EOF, so
// segmented reads never mix two generations), and free it on the last
// file_put (procfs_release_file, fired from file_free).  Implemented in
// fs/procfs_snap.c, wired into procfs_ops in fs/procfs.c; non-static so
// the host harness can drive them directly.  open_file returns 0,
// -ENOMEM (allocation), -EOVERFLOW (formatting exceeds the fixed
// capacity) or -ENOENT (PID already gone for status).
struct file;
int      procfs_open_file(struct file *f);
int64_t  procfs_read_file(struct file *f, uint64_t offset,
                          uint64_t size, void *buffer);
void     procfs_release_file(struct file *f);

// /proc root task-range readdir: the PID-directory scan (index >= base)
// runs as ONE traversal under task_list_lock, so a task deleted mid-
// scan can never be dereferenced after free; across calls the scan is
// still dynamic (spec §5.2 — users dedups by PID, a later scan fills
// the gaps).  Fills entry, returns 0; entry->name[0]='\0' when the
// index is past the last task.
struct vfs_dirent;
int procfs_readdir_tasks(uint64_t index, struct vfs_dirent *entry,
                         uint64_t base);

// ── /proc/trace access checks (OSREF-5 ①) ─────────────────────────
// The trace node serves an immutable per-open snapshot through the same
// open_file/read_file/release_file hooks as the other snapshot nodes.
// It is identified by BOTH the procfs f_ops identity and its type, so a
// node of another filesystem that happens to carry the same fs_data
// value is never mistaken for it.
struct vfs_node;
bool procfs_is_trace_node(const struct vfs_node *node);
// 0 when the open may proceed; -EACCES for a trace node opened for
// writing or with O_TRUNC.  Called by sys_open_at before any truncation
// and again by procfs_open_file.  Any other node: 0.
int  procfs_trace_open_check(const struct vfs_node *node, int flags);
// Checked seek for a trace node (its node size is 0, so the shared size
// must never be used): SEEK_SET and SEEK_CUR with an overflow-checked
// addition; SEEK_END, a base or result outside [0, INT64_MAX] give
// -EINVAL and leave *result untouched.  0 on success with *result set.
int  procfs_trace_seek(const struct vfs_node *node, uint64_t old_offset,
                       int64_t delta, int whence, int64_t *result);

// Legacy no-file_t node read fallback: regenerate CURRENT content for a
// statistics node through the same snapshot producers procfs_open_file
// uses (one formatting source).  A direct vfs_read on the node — no
// file_t, no open_file hook — remains a legal path (Task 1 contract),
// so procfs_read() delegates here for stat/thermal/meminfo/status.
// Copies text bytes without a trailing NUL; cap equal to the text length
// is sufficient. Returns bytes written or a negative errno (-EOVERFLOW
// when text length > cap); procfs_read maps failures to an empty read.
int procfs_generate_node(uint32_t type, uint32_t pid, char *buf, size_t cap);

// Generate /proc/<pid>/maps text into buf (at most bufsz - 1 bytes + NUL).
// Returns bytes written (>= 0; 0 if task or user mm is absent), or a
// negative errno (-EINVAL for invalid args, -EAGAIN when AArch64 VM edit
// is active).
int procfs_generate_maps(int pid, char *buf, int bufsz);

#endif // _FS_PROCFS_H
