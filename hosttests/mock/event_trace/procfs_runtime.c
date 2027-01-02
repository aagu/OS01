/* Drives the REAL kernel/fs/procfs.c and kernel/fs/procfs_snap.c (built
 * with CONFIG_KERNEL_EVENT_TRACE=1) from the event-trace cases.
 *
 * Compiled with the kernel include paths, unlike the case TU.  procfs.c is
 * linked with --gc-sections: only the root lookup/readdir, the node read,
 * the file hooks and the trace checks are reachable, and everything they
 * reference is answered here — by a capturing double where the case needs
 * to observe the call (vfs_register_filesystem, procfs_readdir_tasks via
 * --wrap), by a benign stub otherwise.  None of the snapshot producers
 * behind the PID nodes is ever executed; they only have to link. */

#include <fs/procfs.h>
#include <fs/vfs.h>
#include <fs/file.h>
#include <sched/task.h>
#include <sched/accounting.h>
#include <arch/thermal.h>
#include <arch/cpufreq.h>
#include <arch/clocksource.h>
#include <log/klog_ring.h>
#include <memory/pmm.h>
#include <net/device.h>
#include <net/net.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "procfs_runtime.h"

/* ── doubles with something to observe ─────────────────────────── */

static vfs_fs_type_t *g_fs_type;

int vfs_register_filesystem(vfs_fs_type_t *fs_type)
{
    g_fs_type = fs_type;
    return 0;
}

/* The root readdir hands the PID scan its start index; the case reads it
 * back and gets three synthetic task directories. */
static uint64_t g_task_base;

int __wrap_procfs_readdir_tasks(uint64_t index, struct vfs_dirent *entry, uint64_t base)
{
    g_task_base = base;
    entry->name[0] = '\0';
    if (index - base < 3) {
        snprintf(entry->name, VFS_NAME_MAX, "%llu", (unsigned long long)(100 + index - base));
        entry->type = VFS_DIR;
        entry->size = 0;
    }
    return 0;
}

/* ── benign stubs for everything else the reachable code references ── */

vfs_node_t *vfs_node_get(struct vfs_node *node)
{
    if (node)
        node->refcount++;
    return node;
}

void vfs_node_put(struct vfs_node *node)
{
    if (!node || --node->refcount > 0)
        return;
    free(node->name);
    free(node);
}

int vfs_read(struct vfs_node *node, uint64_t offset, uint64_t size, void *buffer)
{
    (void)node; (void)offset; (void)size; (void)buffer;
    return -EIO;              /* trace never takes the legacy fallback */
}

int vfs_resolve_path(vfs_node_t *node, char *path, size_t pathsz)
{
    (void)node; (void)path; (void)pathsz;
    return -ENOENT;
}

task_t *host_test_current;
spinlock_T task_list_lock;
union task_union init_task_union;
mm_t init_mm;

files_t *task_files_pin_by_pid(int pid) { (void)pid; return NULL; }
file_t *files_get_file(files_t *fs, int fd) { (void)fs; (void)fd; return NULL; }
void files_put_file(file_t *f) { (void)f; }
void files_unpin(files_t *fs) { (void)fs; }
mm_t *task_mm_get_by_pid(int pid) { (void)pid; return NULL; }
void mm_put(mm_t *mm) { (void)mm; }

void klog_reader_init(struct klog_reader *r) { memset(r, 0, sizeof(*r)); }
int64_t klog_reader_read(struct klog_reader *r, char *out, size_t size)
{
    (void)r; (void)out; (void)size;
    return 0;
}

uint64_t arch_clocksource_read_ns(void) { return 0; }
void pmm_get_stats(struct pmm_stats *out) { memset(out, 0, sizeof(*out)); }
int sched_accounting_read(unsigned cpu, struct cpu_usage_snapshot *out)
{
    (void)cpu; memset(out, 0, sizeof(*out)); return 0;
}
struct sched_cpu_capacity_info {
    uint32_t online;
    uint32_t capacity;
    uint32_t tier;
    uint32_t arch_id;
};
bool sched_is_asymmetric(void) { return false; }
uint32_t sched_capacity_max(void) { return 1024u; }
uint32_t sched_capacity_min(void) { return 1024u; }
int sched_capacity_read_cpu(uint32_t cpu, struct sched_cpu_capacity_info *out)
{
    (void)cpu;
    if (!out) return -EINVAL;
    out->online = 1u;
    out->capacity = 1024u;
    out->tier = 0u;
    out->arch_id = 0u;
    return 0;
}
void thermal_read(uint32_t cpu, struct thermal_sample *out)
{
    (void)cpu; memset(out, 0, sizeof(*out));
}
void cpufreq_read(uint32_t cpu, struct cpufreq_sample *out)
{
    (void)cpu; memset(out, 0, sizeof(*out));
}
void arch_cpufreq_global_info(struct cpufreq_global_info *out)
{
    if (!out) return;
    out->backend_name = "none";
    out->tsc_invariant = -1;
    out->arat = -1;
}
unsigned net_device_count(void) { return 0; }
struct net_device *net_device_get(unsigned index) { (void)index; return NULL; }
void net_wake_stats_get(struct net_wake_stats *out) { memset(out, 0, sizeof(*out)); }

/* ── the driven procfs instance ─────────────────────────────────── */

static struct vfs_mount g_mount;
static vfs_node_t *g_root;
static vfs_node_t *g_node;         /* current looked-up node */
static vfs_node_t *g_foreign;      /* same fs_data, not procfs */
static const vfs_file_ops_t g_foreign_fops;
static file_t *g_files[EVT_PROCFS_FILES];
static char g_dirent_name[VFS_NAME_MAX];

void evt_procfs_reset(void)
{
    g_fs_type = NULL;
    if (procfs_register_fs() != 0 || !g_fs_type)
        abort();

    memset(&g_mount, 0, sizeof(g_mount));
    g_mount.root = calloc(1, sizeof(vfs_node_t));
    g_mount.root->name = strdup("proc");
    g_mount.root->type = VFS_DIR;
    g_mount.root->fs_data = PROCFS_ENCODE(PROCFS_TYPE_ROOT, 0);
    g_mount.root->refcount = 1;
    if (g_fs_type->mount(&g_mount, NULL, NULL) != 0)
        abort();
    g_root = g_mount.root;

    if (!g_foreign) {
        g_foreign = calloc(1, sizeof(vfs_node_t));
        g_foreign->name = strdup("foreign");
        g_foreign->type = VFS_FILE;
        g_foreign->fs_data = PROCFS_ENCODE(PROCFS_TYPE_TRACE, 0);
        g_foreign->f_ops = &g_foreign_fops;
        g_foreign->refcount = 1;
    }
    g_node = NULL;
    for (int i = 0; i < EVT_PROCFS_FILES; i++)
        g_files[i] = NULL;
}

int evt_procfs_readdir(uint64_t index, char *name, size_t namesz, int *type, uint64_t *size)
{
    vfs_dirent_t entry;
    entry.name = g_dirent_name;
    entry.name[0] = '\0';
    entry.type = 0;
    entry.size = 0;
    entry.ino = 0;
    if (g_root->f_ops->readdir(g_root, index, &entry) != 0)
        return 1;
    if (entry.name[0] == '\0')
        return 1;
    snprintf(name, namesz, "%s", entry.name);
    *type = entry.type;
    *size = entry.size;
    return 0;
}

uint64_t evt_procfs_task_base(void)
{
    return g_task_base;
}

int evt_procfs_lookup(const char *name)
{
    evt_procfs_drop();
    vfs_node_t *child = NULL;
    int rc = g_root->i_ops->lookup(g_root, name, &child);
    if (rc == 0)
        g_node = child;
    return rc;
}

const struct vfs_node *evt_procfs_node(void)
{
    return g_node;
}

void evt_procfs_drop(void)
{
    if (g_node) {
        vfs_node_put(g_node);
        g_node = NULL;
    }
}

const struct vfs_node *evt_procfs_foreign_node(void)
{
    return g_foreign;
}

int evt_procfs_is_trace(const struct vfs_node *node)
{
    return procfs_is_trace_node(node);
}

int64_t evt_procfs_node_read(uint64_t offset, uint64_t size, void *buf)
{
    return g_node->f_ops->read(g_node, offset, size, buf);
}

int evt_procfs_open(int slot, int flags)
{
    file_t *f = calloc(1, sizeof(*f));
    f->type = FD_VFS;
    f->node = vfs_node_get(g_node);
    f->flags = flags;
    g_files[slot] = f;
    return g_node->f_ops->open_file(f);
}

int64_t evt_procfs_read(int slot, uint64_t offset, uint64_t size, void *buf)
{
    return g_files[slot]->node->f_ops->read_file(g_files[slot], offset, size, buf);
}

void evt_procfs_release(int slot)
{
    file_t *f = g_files[slot];
    if (!f)
        return;
    f->node->f_ops->release_file(f);
    f->node->f_ops->release_file(f);  /* a repeated release must be harmless */
    vfs_node_put(f->node);
    free(f);
    g_files[slot] = NULL;
}

void *evt_procfs_private(int slot)
{
    return g_files[slot] ? g_files[slot]->fs_private : NULL;
}

static int foreign_read(struct vfs_node *node, uint64_t offset, uint64_t size, void *buffer)
{
    (void)node; (void)offset; (void)size; (void)buffer;
    return -EIO;
}

static const vfs_file_ops_t g_foreign_fops = {
    .read = foreign_read,
};
