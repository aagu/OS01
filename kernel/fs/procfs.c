#include <fs/procfs.h>
#include <fs/procfs_fmt.h>
#include <device/inspect.h>
#include <driver/xhci.h>
extern uint8_t xhci_controller_count(void) __attribute__((weak));
extern struct xhci_controller *xhci_controller_get(uint8_t index) __attribute__((weak));
extern const char *xhci_irq_mode_name(enum xhci_irq_mode mode) __attribute__((weak));
extern void xhci_hotplug_stats_get(struct xhci_hotplug_stats *out) __attribute__((weak));
#include <fs/vfs.h>
#include <errno.h>
#include <core/debug.h>
#include <sched/task.h>
#include <memory/mm.h>
#include <memory/vma.h>
#include <arch/irq.h>
#include <arch/spinlock.h>
#include <percpu/percpu.h>
#include <memory/pmm.h>
#include <memory/memory.h>
#include <memory/slab.h>
#include <kernel.h>
#include <arch/features.h>
#include <fs/file.h>   // file_t / files_t full definition
#include <tty/pty.h>    // pty_struct full definition (file.h only fwd-declares)
#if OS01_HAS_NET
#include <net/device.h>
#include <net/net.h>
#endif
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <fcntl.h>
#ifdef CONFIG_KERNEL_EVENT_TRACE
#include <trace/export.h>
#endif

// Root index of the first per-process directory: the fixed entries come
// first and /proc/trace (tracing builds) sits right after /proc/usbstat.
#ifdef CONFIG_KERNEL_EVENT_TRACE
#define PROCFS_ROOT_TASK_INDEX 15
#else
#define PROCFS_ROOT_TASK_INDEX 14
#endif

// ── State char for /proc/<pid>/status ───────────────────────
// (Moved to fs/procfs_snap.c in monitor plan Task 4 — the statistics
// snapshot producers live there now.)

// ── Strict decimal fd parse ────────────────────────────────
// Rejects negative, leading garbage, trailing chars, and overflow.
// NOT atoi(): we own the name (from readdir) but parse defensively.
static int parse_fd(const char *s)
{
    if (!s || *s < '0' || *s > '9') return -1;
    int v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (*s - '0');
        if (v >= NOFILE) return -1;
    }
    return v;
}

// ── Render an fd's target as a text line ──────────────────
// f must be a stable reference (from files_get_file).
// Returns bytes written (excluding NUL).
static int gen_fd_target(file_t *f, char *buf, int bufsz)
{
    if (!f || !buf || bufsz <= 0) return 0;

    switch (f->type) {
    case FD_VFS:
    case FD_DEV: {
        if (!f->node) return snprintf(buf, bufsz, "?\n");
        char path_buf[280];
        int n = vfs_resolve_path(f->node, path_buf, sizeof(path_buf) - 4);
        return snprintf(buf, bufsz, "%s\n", n < 0 ? "?" : path_buf);
    }
    case FD_PIPE:
        return snprintf(buf, bufsz, "pipe:[?]\n");
    case FD_PTY_MASTER:
        return snprintf(buf, bufsz, "/dev/ptmx\n");
    case FD_PTY_SLAVE: {
        int idx = f->pty ? f->pty->index : -1;
        return snprintf(buf, bufsz, "/dev/pts%d\n", idx);
    }
    case FD_SOCKET:
    case FD_UNIX_SOCKET:
        return snprintf(buf, bufsz, "socket:[?]\n");
    case FD_KQUEUE:
        return snprintf(buf, bufsz, "anon_inode:[kqueue]\n");
    default:
        return 0;
    }
}

// ── procfs_stat: fill stat buffer for a procfs node ──────────
// Called from the generic vfs_stat when node type is a procfs node.
// Replaces node->ops->stat if present... but vfs_ops_t has no stat ptr.
//
// Instead, procfs nodes set `size` at creation time.  For synthetic
// files we set size=4096 (an upper bound) so ls -l shows a non-zero
// value; the real size is determined by the content generated at
// read() time.  size=0 for directories.

// ── Generate /proc/<pid>/status ──────────────────────────────
// (Moved to fs/procfs_snap.c in monitor plan Task 4: status is now a
// per-open snapshot via the vfs_ops open_file/read_file/release_file
// hooks, formatted by procfs_fmt_status outside task_list_lock.)

// ── Generate /proc/meminfo ───────────────────────────────────
// (Moved to fs/procfs_snap.c in monitor plan Task 4: meminfo now
// snapshots the locked pmm_get_stats() counters (spec §4.1) per open;
// the kB units are kept, the legacy Zones line is gone because the
// locked snapshot exports bytes, not zone bookkeeping.)

// ── Generate /proc/<pid>/maps ────────────────────────────────
//
// Synthesises rows from mm_t fields (ELF code, stack, heap) which
// are NOT in vma_list (elf_load and task.c map them directly with
// 2MB pages).  Then merges with do_mmap-produced vma_list entries.
//
// Two-way merge assumes synthetic addresses increase monotonically
// (ELF < brk < stack), which holds for ≤4MB binaries.  vma_list is
// already sorted by vm_start.  No allocation needed.
//
// Concurrency: procfs_generate_maps() pins mm via task_mm_get_by_pid(),
// gen_maps_mm() holds mm->lock across the walk and returns -EAGAIN if
// the lock is busy or maps_edit_active is set. mm_put() runs outside all locks.
//
// Returns bytes written (excluding NUL, at most bufsz - 1) or -EAGAIN.
static int gen_maps_mm(mm_t *mm, char *buf, int bufsz)
{
    if (!mm || mm == &init_mm || !buf || bufsz <= 0)
        return 0;

    /* A preempted lock owner may need this CPU to finish editing. */
    arch_irq_state_t vm_flags = arch_local_irq_save();
    if (!spin_trylock(&mm->lock)) {
        arch_local_irq_restore(vm_flags);
        return -EAGAIN;
    }
    if (mm->maps_edit_active) {
        spin_unlock_irqrestore(&mm->lock, vm_flags);
        return -EAGAIN;
    }

    int off = 0;
    buf[0] = '\0';

    // Buffer for vfs_resolve_path — call with pathsz - 4 to
    // reserve room for possible "...\0" truncation marker.
    char path_buf[280];
    #define PATH_RESOLVE_BUF (sizeof(path_buf) - 4)

    // ── Helper: emit one maps line ─────────────────────────
    #define EMIT(s, e, pstr, off_val, dev_str, ino_val, path_str) do {  \
        int _rem = bufsz - off;                                           \
        if (_rem <= 1) {                                                  \
            off = bufsz - 1;                                              \
            buf[off] = '\0';                                              \
            goto out_unlock;                                              \
        }                                                                 \
        int _n = snprintf(buf + off, (size_t)_rem,                        \
            "%012lx-%012lx %s %08lx %s %8x %s\n",                        \
            (unsigned long)(s), (unsigned long)(e),                       \
            pstr, (unsigned long)(off_val),                               \
            dev_str, (unsigned)(ino_val), path_str);                      \
        if (_n < 0) {                                                     \
            buf[off] = '\0';                                              \
            goto out_unlock;                                              \
        }                                                                 \
        if (_n >= _rem) {                                                 \
            off = bufsz - 1;                                              \
            buf[off] = '\0';                                              \
            goto out_unlock;                                              \
        }                                                                 \
        off += _n;                                                        \
    } while (0)

    int code_done  = 0;
    int brk_done   = 0;
    int stack_done = 0;
    list_t *vma_pos = mm->vma_list.next;

    /* An explicit VMA_STACK node reports the real stack range, so the
     * synthetic row is suppressed and exactly one [stack] line is
     * emitted, in normal address order. */
    for (list_t *p = mm->vma_list.next; p != &mm->vma_list; p = p->next) {
        vma_t *v = container_of(p, vma_t, list);
        if (v->vm_flags & VMA_STACK) {
            stack_done = 1;
            break;
        }
    }

    // ── Two-way merge: synthetic rows + vma_list rows ──────

    for (;;) {
        // Determine next synthetic row (lowest unseen address)
        uint64_t next_synth = UINT64_MAX;
        int      which      = -1;  // 0=code, 1=brk, 2=stack

        if (!code_done && mm->start_code < mm->end_code) {
            next_synth = mm->start_code;
            which = 0;
        }
        if (!brk_done && mm->start_brk < mm->end_brk) {
            if (mm->start_brk < next_synth) {
                next_synth = mm->start_brk;
                which = 1;
            }
        }
        if (!stack_done && mm->start_stack != 0) {
            uint64_t sb = mm->start_stack & PAGE_4K_MASK;
            if (sb < next_synth) {
                next_synth = sb;
                which = 2;
            }
        }

        // Determine next vma_list row address
        uint64_t next_vma_start = UINT64_MAX;
        vma_t   *next_vma       = NULL;
        if (vma_pos != &mm->vma_list) {
            next_vma = container_of(vma_pos, vma_t, list);
            next_vma_start = next_vma->vm_start;
        }

        // Neither source has more rows
        if (which < 0 && !next_vma)
            break;

        // ── Emit whichever is lower ────────────────────────
        if (which >= 0 && next_synth <= next_vma_start) {
            switch (which) {
            case 0: {  // ELF code — round to PAGE_4K
                code_done = 1;
                uint64_t s = mm->start_code & PAGE_4K_MASK;
                uint64_t e = (mm->end_code + PAGE_4K_SIZE - 1)
                             & PAGE_4K_MASK;
                EMIT(s, e, "rwxp", 0, "00", 0, "");
                break;
            }
            case 1:  // heap — round to PAGE_4K
                brk_done = 1;
                {
                    uint64_t hs = mm->start_brk & PAGE_4K_MASK;
                    uint64_t he = (mm->end_brk + PAGE_4K_SIZE - 1)
                                  & PAGE_4K_MASK;
                    EMIT(hs, he, "rwxp", 0, "00", 0, "[heap]");
                }
                break;
            case 2: {  // stack
                stack_done = 1;
                uint64_t sb = mm->start_stack & PAGE_4K_MASK;
                uint64_t st = sb + 0x200000;  // 2MB stack page
                EMIT(sb, st, "rw-p", 0, "00", 0, "[stack]");
                break;
            }
            }
        } else {
            // Emit vma_list row
            char perm[5];
            perm[0] = (next_vma->vm_flags & VMA_PROT_READ)   ? 'r' : '-';
            perm[1] = (next_vma->vm_flags & VMA_PROT_WRITE)  ? 'w' : '-';
            perm[2] = (next_vma->vm_flags & VMA_PROT_EXEC)   ? 'x' : '-';
            perm[3] = (next_vma->vm_flags & VMA_SHARED) ? 's' : 'p';
            perm[4] = '\0';

            uint64_t pgoff = next_vma->vm_pgoff << 12;
            const char *dev_str  = "00";
            unsigned    ino_val  = 0;
            const char *path_str = "";

            if (next_vma->vm_flags & VMA_STACK) {
                path_str = "[stack]";
                pgoff = 0;
            } else if (next_vma->vm_file) {
                ino_val = (unsigned)(uintptr_t)next_vma->vm_file->fs_data;
                int pn = vfs_resolve_path(next_vma->vm_file, path_buf,
                                          PATH_RESOLVE_BUF);
                if (pn >= 0) {
                    // vfs_resolve_path always NUL-terminates.
                    // If truncated (pn >= PATH_RESOLVE_BUF), find the
                    // actual NUL position and append "..." there.
                    // NOTE: at the exact-fit boundary (pn == PATH_RESOLVE_BUF),
                    // the last byte is NUL rather than a path character
                    // (TERM overwrites path[pathsz-1] with '\0'), so 1
                    // character is lost.  This is inherent: a pathsz-byte
                    // buffer cannot hold a pathsz-length string + NUL.
                    // We still flag with "..." since content was lost.
                    if ((size_t)pn >= PATH_RESOLVE_BUF) {
                        size_t r = strlen(path_buf);
                        if (r + 3 < sizeof(path_buf)) {
                            memcpy(path_buf + r, "...", 3);
                            path_buf[r + 3] = '\0';
                        }
                    }
                    path_str = path_buf;
                } else {
                    path_str = "?";
                }
            }

            EMIT(next_vma->vm_start, next_vma->vm_end,
                 perm, pgoff, dev_str, ino_val, path_str);

            vma_pos = vma_pos->next;
        }
    }

out_unlock:
    #undef EMIT
    #undef PATH_RESOLVE_BUF
    spin_unlock_irqrestore(&mm->lock, vm_flags);
    return off;
}

int procfs_generate_maps(int pid, char *buf, int bufsz)
{
    if (!buf || bufsz <= 0)
        return -EINVAL;

    mm_t *mm = task_mm_get_by_pid(pid);
    if (!mm)
        return 0;

    int ret = gen_maps_mm(mm, buf, bufsz);
    mm_put(mm);
    return ret;
}

// ── procfs_read: generate file content on-the-fly ────────────
//
// Content is always freshly generated per call — no caching.
// The buffer sizes are small (< 1 KB) so this is cheap.

extern size_t device_inspect_format(char *buf, size_t bufsz) __attribute__((weak));
extern const char *arch_platform_name(void) __attribute__((weak));
extern void get_random_bytes(void *buf, size_t len) __attribute__((weak));

static int gen_platform(char *buf, int bufsz)
{
    if (!buf || bufsz <= 0)
        return 0;
    const char *plat = arch_platform_name ? arch_platform_name() : "unknown";
    if (!plat)
        plat = "unknown";
    int n = snprintf(buf, (size_t)bufsz, "%s\n", plat);
    if (n < 0) return 0;
    if (n >= bufsz) return bufsz - 1;
    return n;
}

static spinlock_T s_boot_id_lock = SPINLOCK_INIT;
static char s_boot_id[40];
static bool s_boot_id_ready = false;

static int gen_boot_id(char *buf, int bufsz)
{
    if (!buf || bufsz <= 0)
        return 0;
    uint64_t fl = spin_lock_irqsave(&s_boot_id_lock);
    if (!s_boot_id_ready) {
        uint8_t raw[16];
        if (get_random_bytes) {
            get_random_bytes(raw, sizeof(raw));
        } else {
            for (size_t i = 0; i < sizeof(raw); i++)
                raw[i] = (uint8_t)(0xA5u ^ (uint8_t)(i * 17u));
        }
        raw[6] = (uint8_t)((raw[6] & 0x0Fu) | 0x40u);
        raw[8] = (uint8_t)((raw[8] & 0x3Fu) | 0x80u);
        snprintf(s_boot_id, sizeof(s_boot_id),
                 "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x\n",
                 raw[0], raw[1], raw[2], raw[3],
                 raw[4], raw[5], raw[6], raw[7],
                 raw[8], raw[9], raw[10], raw[11],
                 raw[12], raw[13], raw[14], raw[15]);
        s_boot_id_ready = true;
    }
    int n = snprintf(buf, (size_t)bufsz, "%s", s_boot_id);
    spin_unlock_irqrestore(&s_boot_id_lock, fl);
    if (n < 0) return 0;
    if (n >= bufsz) return bufsz - 1;
    return n;
}

static int gen_devices(char *buf, int bufsz)
{
    if (!buf || bufsz <= 0)
        return 0;
    if (device_inspect_format)
        return (int)device_inspect_format(buf, (size_t)bufsz);
    buf[0] = '\0';
    return 0;
}

static int gen_netstat(char *buf, int bufsz)
{
    if (!buf || bufsz <= 0)
        return 0;
#if OS01_HAS_NET
    struct net_wake_stats ws = {0};
    net_wake_stats_get(&ws);
    int n = snprintf(buf, (size_t)bufsz,
                     "irq_wakes %lu\n"
                     "timer_wakes %lu\n"
                     "irq_rx_frames %lu\n"
                     "timer_rx_frames %lu\n",
                     (unsigned long)ws.irq_wakes,
                     (unsigned long)ws.timer_wakes,
                     (unsigned long)ws.irq_rx_frames,
                     (unsigned long)ws.timer_rx_frames);
    if (n < 0)
        return 0;
    if (n >= bufsz)
        return bufsz - 1;
    unsigned count = net_device_count();
    for (unsigned i = 0; i < count && n < bufsz - 1; i++) {
        struct net_device *dev = net_device_get(i);
        if (!dev)
            continue;
        const char *mode = dev->irq_mode == NIC_MSIX ? "msix" :
                           dev->irq_mode == NIC_INTX ? "irq" : "poll";
        uint64_t irqs = (dev->ops && dev->ops->get_irq_count)
                        ? dev->ops->get_irq_count(dev) : 0;
        int m = snprintf(buf + n, (size_t)(bufsz - n),
                         "dev %s irq_mode=%s irq_count=%lu\n",
                         dev->name, mode, (unsigned long)irqs);
        if (m < 0)
            break;
        if (m >= bufsz - n) {
            n = bufsz - 1;
            break;
        }
        n += m;
    }
    return n;
#else
    return snprintf(buf, (size_t)bufsz, "net_disabled 1\n");
#endif
}

static int gen_usbstat(char *buf, int bufsz)
{
    if (!buf || bufsz <= 0)
        return 0;
    struct xhci_hotplug_stats hs = {0};
    if (xhci_hotplug_stats_get)
        xhci_hotplug_stats_get(&hs);
    uint64_t total_fallbacks = 0;
    uint8_t nctrl = xhci_controller_count ? xhci_controller_count() : 0;
    for (uint8_t i = 0; i < nctrl; i++) {
        struct xhci_controller *c = xhci_controller_get ? xhci_controller_get(i) : NULL;
        if (c)
            total_fallbacks += c->poll_fallback_count;
    }
    int n = snprintf(buf, (size_t)bufsz,
                     "irq_wakes %lu\n"
                     "timer_wakes %lu\n"
                     "irq_events %lu\n"
                     "poll_fallbacks %lu\n",
                     (unsigned long)hs.irq_wakes,
                     (unsigned long)hs.timer_wakes,
                     (unsigned long)hs.irq_events,
                     (unsigned long)total_fallbacks);
    if (n < 0)
        return 0;
    if (n >= bufsz)
        return bufsz - 1;
    for (uint8_t i = 0; i < nctrl && n < bufsz - 1; i++) {
        struct xhci_controller *c = xhci_controller_get ? xhci_controller_get(i) : NULL;
        if (!c)
            continue;
        const char *mode = xhci_irq_mode_name ? xhci_irq_mode_name(c->irq_mode) : "poll";
        uint64_t cnt = __atomic_load_n(&c->irq_count, __ATOMIC_RELAXED);
        int m = snprintf(buf + n, (size_t)(bufsz - n),
                         "ctrl xhci%u loc=%s irq_mode=%s irq_count=%lu irq_vector=%u poll_fallbacks=%u\n",
                         (unsigned)i, xhci_ctrl_loc(c), mode,
                         (unsigned long)cnt, (unsigned)c->irq_vector,
                         (unsigned)c->poll_fallback_count);
        if (m < 0)
            break;
        if (m >= bufsz - n) {
            n = bufsz - 1;
            break;
        }
        n += m;
    }
    return n;
}

static int procfs_read(vfs_node_t *node, uint64_t offset,
                       uint64_t size, void *buffer)
{
    if (!node || !buffer || size == 0)
        return 0;

    int      type = PROCFS_TYPE(node->fs_data);
    uint32_t pid  = PROCFS_PID(node->fs_data);

    // Resolve "self"-sentinel to current task PID
    if (pid == PROCFS_PID_SELF) {
        task_t *cur = current;
        if (!cur) return 0;
        pid = (uint32_t)cur->pid;
    }

    // Auto-detect PID from current if a plain PID_DIR node is read
    // (shouldn't happen — PID_DIRs are directories, not files)
    if (type == PROCFS_TYPE_PID_DIR || type == PROCFS_TYPE_ROOT ||
        type == PROCFS_TYPE_SELF_DIR || type == PROCFS_TYPE_FD_DIR)
        return 0;

#ifdef CONFIG_KERNEL_EVENT_TRACE
    // /proc/trace exists only as per-open snapshots; a direct node read
    // has no snapshot to serve and must not fall into the legacy path.
    if (type == PROCFS_TYPE_TRACE)
        return -EOPNOTSUPP;
#endif

    if (type == PROCFS_TYPE_DEVICES) {
        char *devbuf = kmalloc(DEVICE_INSPECT_MAX_TEXT);
        if (!devbuf)
            return 0;
        int dlen = procfs_generate_node(PROCFS_TYPE_DEVICES, 0, devbuf, DEVICE_INSPECT_MAX_TEXT);
        int copied = 0;
        if (dlen > 0 && offset < (uint64_t)dlen) {
            uint64_t avail = (uint64_t)dlen - offset;
            if (avail > size)
                avail = size;
            memcpy(buffer, devbuf + offset, avail);
            copied = (int)avail;
        }
        kfree(devbuf);
        return copied;
    }

    // ── Generate content ──────────────────────────────────
    char *local = kmalloc(4096);
    if (!local) return 0;
    int len = 0;
    int ret = 0;

    switch (type) {
    case PROCFS_TYPE_STATUS:
    case PROCFS_TYPE_STAT:
    case PROCFS_TYPE_CPUINFO:
    case PROCFS_TYPE_CPUFREQ:
    case PROCFS_TYPE_THERMAL:
    case PROCFS_TYPE_MEMINFO:
    case PROCFS_TYPE_BLOCK:
    case PROCFS_TYPE_MOUNTS:
        // Monitor plan Task 4 legacy fallback: a direct node read (no
        // file_t, therefore no open_file snapshot) is still a legal path
        // (Task 1 contract: "无 hook 走旧 node read") — kernel-internal
        // readers and the KERNEL_SELFTEST procfs case use it.  Regenerate
        // through the same snapshot producers the hook path uses, so
        // both paths share one formatting source.  A vanished status PID
        // (-ENOENT) or overflow reads as empty, matching the old
        // behaviour of this regenerate-per-call path.
        len = procfs_generate_node(type, pid, local, 4096);
        if (len < 0)
            len = 0;
        break;
    case PROCFS_TYPE_NETSTAT:
        len = gen_netstat(local, 4096);
        break;
    case PROCFS_TYPE_USBSTAT:
        len = gen_usbstat(local, 4096);
        break;
    case PROCFS_TYPE_DEVICES:
        len = gen_devices(local, 4096);
        break;
    case PROCFS_TYPE_PLATFORM:
        len = gen_platform(local, 4096);
        break;
    case PROCFS_TYPE_BOOT_ID:
        len = gen_boot_id(local, 4096);
        break;
    case PROCFS_TYPE_MAPS:
        len = procfs_generate_maps((int)pid, local, 4096);
        if (len < 0) {
            ret = len;
            len = 0;
        }
        break;
    case PROCFS_TYPE_FD_ENTRY: {
        uint32_t p = pid;
        if (p == PROCFS_PID_SELF) { if (!current) break; p = (uint32_t)current->pid; }
        int fd = parse_fd(node->name);
        if (fd < 0) break;

        files_t *fs = task_files_pin_by_pid((int)p);
        if (!fs) break;
        file_t *f = files_get_file(fs, fd);
        files_unpin(fs);                 // drop table ref early
        if (!f) break;

        len = gen_fd_target(f, local, 4096);
        files_put_file(f);
        break;
    }
    default:
        break;
    }

    // ── Return the requested slice ────────────────────────
    if (len > 0 && offset < (uint64_t)len && offset < 4096) {
        uint64_t remain = (uint64_t)len - offset;
        uint64_t n = remain < size ? remain : size;
        uint64_t avail = 4096 - offset;
        if (n > avail)
            n = avail;
        memcpy(buffer, local + offset, n);
        ret = (int)n;
    }

    kfree(local);
    return ret;
}

// ── procfs_readdir: enumerate files/dirs ─────────────────────
//
// The mapping from index→entry is dynamic for per-pid directories
// because tasks can be created/destroyed.  We re-scan the task
// list on every call.  This is lockless; the worst case is a
// stale or duplicate entry.

static int procfs_readdir(vfs_node_t *node, uint64_t index,
                          vfs_dirent_t *entry)
{
    if (!node || !entry) return -1;
    if (node->type != VFS_DIR) return -1;

    int      type = PROCFS_TYPE(node->fs_data);
    uint32_t pid  = PROCFS_PID(node->fs_data);

    switch (type) {

    // ── /proc/ ─────────────────────────────────────────
    case PROCFS_TYPE_ROOT: {
        switch (index) {
        case 0:
            // /proc/self → magic directory
            strcpy(entry->name, "self");
            entry->type = VFS_DIR;
            entry->size = 0;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_SELF_DIR, PROCFS_PID_SELF);
            return 0;
        case 1:
            // /proc/meminfo → synthetic file
            strcpy(entry->name, "meminfo");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_MEMINFO, 0);
            return 0;
        case 2:
            // /proc/stat → per-CPU tick accounting (monitor plan Task 4)
            strcpy(entry->name, "stat");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_STAT, 0);
            return 0;
        case 3:
            // /proc/thermal → cached thermal sample (monitor plan Task 4)
            strcpy(entry->name, "thermal");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_THERMAL, 0);
            return 0;
        case 4:
            // /proc/netstat → network IRQ/polling attribution counters
            strcpy(entry->name, "netstat");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_NETSTAT, 0);
            return 0;
        case 5:
            // /proc/devices → UDM-3 read-only device tree & root diagnostic snapshot
            strcpy(entry->name, "devices");
            entry->type = VFS_FILE;
            entry->size = DEVICE_INSPECT_MAX_TEXT;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_DEVICES, 0);
            return 0;
        case 6:
            // /proc/platform → target arch-board tuple
            strcpy(entry->name, "platform");
            entry->type = VFS_FILE;
            entry->size = 64;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_PLATFORM, 0);
            return 0;
        case 7:
            // /proc/boot_id → per-boot random UUID
            strcpy(entry->name, "boot_id");
            entry->type = VFS_FILE;
            entry->size = 64;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_BOOT_ID, 0);
            return 0;
        case 8:
            // /proc/block → registered block devices
            strcpy(entry->name, "block");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_BLOCK, 0);
            return 0;
        case 9:
            // /proc/mounts → mounted filesystems
            strcpy(entry->name, "mounts");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_MOUNTS, 0);
            return 0;
        case 10:
            // /proc/dmesg → kernel log ring buffer
            strcpy(entry->name, "dmesg");
            entry->type = VFS_FILE;
            entry->size = 65536;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_DMESG, 0);
            return 0;
        case 11:
            // /proc/usbstat → xHCI IRQ/polling attribution counters
            strcpy(entry->name, "usbstat");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_USBSTAT, 0);
            return 0;
        case 12:
            // /proc/cpuinfo → per-CPU capacity, arch ID, and asymmetry summary
            strcpy(entry->name, "cpuinfo");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_CPUINFO, 0);
            return 0;
        case 13:
            // /proc/cpufreq → read-only per-CPU frequency telemetry
            strcpy(entry->name, "cpufreq");
            entry->type = VFS_FILE;
            entry->size = PROCFS_CPUFREQ_CAP;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_CPUFREQ, 0);
            return 0;
#ifdef CONFIG_KERNEL_EVENT_TRACE
        case PROCFS_ROOT_TASK_INDEX - 1:
            // /proc/trace → per-CPU event trace, one snapshot per open
            strcpy(entry->name, "trace");
            entry->type = VFS_FILE;
            entry->size = 0;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(PROCFS_TYPE_TRACE, 0);
            return 0;
#endif
        default:
            // /proc/<pid> → per-process directories.  The PID scan runs
            // as one traversal under task_list_lock (monitor plan Task 4,
            // spec §5.2) in fs/procfs_snap.c; across calls it stays
            // dynamic.  User tasks start after the fixed entries.
            return procfs_readdir_tasks(index, entry, PROCFS_ROOT_TASK_INDEX);
        }
    }

    // ── /proc/self/ ─────────────────────────────────────
    case PROCFS_TYPE_SELF_DIR:
        switch (index) {
        case 0:
            strcpy(entry->name, "status");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_STATUS, PROCFS_PID_SELF);
            return 0;
        case 1:
            strcpy(entry->name, "maps");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_MAPS, PROCFS_PID_SELF);
            return 0;
        case 2:
            strcpy(entry->name, "fd");
            entry->type = VFS_DIR;
            entry->size = 0;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_FD_DIR, PROCFS_PID_SELF);
            return 0;
        case 3:
            strcpy(entry->name, "stat");
            entry->type = VFS_FILE;
            entry->size = 512;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_PID_STAT, PROCFS_PID_SELF);
            return 0;
        case 4:
            strcpy(entry->name, "cmdline");
            entry->type = VFS_FILE;
            entry->size = 256;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_CMDLINE, PROCFS_PID_SELF);
            return 0;
        default:
            entry->name[0] = '\0';
            return 0;
        }

    // ── /proc/<pid>/ ────────────────────────────────────
    case PROCFS_TYPE_PID_DIR:
        if (index == 0) {
            strcpy(entry->name, "status");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_STATUS, pid);
            return 0;
        }
        if (index == 1) {
            strcpy(entry->name, "maps");
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_MAPS, pid);
            return 0;
        }
        if (index == 2) {
            strcpy(entry->name, "fd");
            entry->type = VFS_DIR;
            entry->size = 0;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_FD_DIR, pid);
            return 0;
        }
        if (index == 3) {
            strcpy(entry->name, "stat");
            entry->type = VFS_FILE;
            entry->size = 512;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_PID_STAT, pid);
            return 0;
        }
        if (index == 4) {
            strcpy(entry->name, "cmdline");
            entry->type = VFS_FILE;
            entry->size = 256;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_CMDLINE, pid);
            return 0;
        }
        entry->name[0] = '\0';
        return 0;

    // ── /proc/<pid>/fd/ ──────────────────────────────────
    case PROCFS_TYPE_FD_DIR: {
        uint32_t p = pid;
        if (p == PROCFS_PID_SELF) { if (!current) return -1; p = (uint32_t)current->pid; }

        files_t *fs = task_files_pin_by_pid((int)p);   // pin under task_list_lock
        if (!fs) return -1;

        uint64_t k = index;
        int found = -1;
        {
            uint64_t fl = spin_lock_irqsave(&fs->lock); // single scan, held
            for (int fd = 0; fd < NOFILE; fd++) {
                if (!fs->fd[fd]) continue;
                if (k == 0) { found = fd; break; }
                k--;
            }
            spin_unlock_irqrestore(&fs->lock, fl);
        }

        if (found >= 0) {
            snprintf(entry->name, VFS_NAME_MAX, "%d", found);
            entry->type = VFS_FILE;
            entry->size = 4096;
            entry->ino  = (uint32_t)(uintptr_t)PROCFS_ENCODE(
                PROCFS_TYPE_FD_ENTRY, pid);
        } else {
            entry->name[0] = '\0';
        }

        files_unpin(fs);   // outside any lock
        return 0;
    }

    default:
        entry->name[0] = '\0';
        return 0;
    }
}

// ── ops vector ────────────────────────────────────────────────
// Monitor plan Task 4: the statistics nodes (stat/thermal/meminfo/
// status) use the Task-1 per-file snapshot lifecycle hooks; every other
// procfs node keeps the legacy regenerate-per-read behaviour (read_file
// falls back to vfs_read → procfs_read when no snapshot is attached).
static const vfs_inode_ops_t procfs_iops;
static const vfs_file_ops_t procfs_fops;

static int procfs_parse_uint(const char *s, uint32_t *out_val)
{
    if (!s || s[0] == '\0') return -1;
    if (s[0] == '0' && s[1] != '\0') return -1; // reject leading zeros like "01"
    uint64_t val = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        val = val * 10 + (uint64_t)(*p - '0');
        if (val > 0x7FFFFFULL) return -1;
    }
    *out_val = (uint32_t)val;
    return 0;
}

static int procfs_iop_lookup(vfs_node_t *dir, const char *name, vfs_node_t **out)
{
    if (!out) return -EINVAL;
    *out = NULL;
    if (!dir || !name) return -EINVAL;
    if (dir->type != VFS_DIR) return -ENOTDIR;

    int      dir_type = PROCFS_TYPE(dir->fs_data);
    uint32_t pid      = PROCFS_PID(dir->fs_data);

    uint8_t  child_type = 0;
    uint64_t child_size = 0;
    void    *child_fs_data = NULL;

    switch (dir_type) {
    case PROCFS_TYPE_ROOT: {
        if (strcmp(name, "self") == 0) {
            child_type = VFS_DIR;
            child_size = 0;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_SELF_DIR, PROCFS_PID_SELF);
            break;
        }
        if (strcmp(name, "meminfo") == 0) {
            child_type = VFS_FILE;
            child_size = 4096;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_MEMINFO, 0);
            break;
        }
        if (strcmp(name, "stat") == 0) {
            child_type = VFS_FILE;
            child_size = 4096;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_STAT, 0);
            break;
        }
        if (strcmp(name, "cpuinfo") == 0) {
            child_type = VFS_FILE;
            child_size = 4096;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_CPUINFO, 0);
            break;
        }
        if (strcmp(name, "cpufreq") == 0) {
            child_type = VFS_FILE;
            child_size = PROCFS_CPUFREQ_CAP;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_CPUFREQ, 0);
            break;
        }
        if (strcmp(name, "thermal") == 0) {
            child_type = VFS_FILE;
            child_size = 4096;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_THERMAL, 0);
            break;
        }
        if (strcmp(name, "netstat") == 0) {
            child_type = VFS_FILE;
            child_size = 4096;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_NETSTAT, 0);
            break;
        }
        if (strcmp(name, "usbstat") == 0) {
            child_type = VFS_FILE;
            child_size = 4096;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_USBSTAT, 0);
            break;
        }
#ifdef CONFIG_KERNEL_EVENT_TRACE
        if (strcmp(name, "trace") == 0) {
            child_type = VFS_FILE;
            child_size = 0;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_TRACE, 0);
            break;
        }
#endif
        if (strcmp(name, "devices") == 0) {
            child_type = VFS_FILE;
            child_size = DEVICE_INSPECT_MAX_TEXT;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_DEVICES, 0);
            break;
        }
        if (strcmp(name, "platform") == 0) {
            child_type = VFS_FILE;
            child_size = 64;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_PLATFORM, 0);
            break;
        }
        if (strcmp(name, "boot_id") == 0) {
            child_type = VFS_FILE;
            child_size = 64;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_BOOT_ID, 0);
            break;
        }
        if (strcmp(name, "block") == 0) {
            child_type = VFS_FILE;
            child_size = 4096;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_BLOCK, 0);
            break;
        }
        if (strcmp(name, "mounts") == 0) {
            child_type = VFS_FILE;
            child_size = 4096;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_MOUNTS, 0);
            break;
        }
        if (strcmp(name, "dmesg") == 0) {
            child_type = VFS_FILE;
            child_size = 65536;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_DMESG, 0);
            break;
        }
        uint32_t target_pid = 0;
        if (procfs_parse_uint(name, &target_pid) != 0 || target_pid == 0)
            return -ENOENT;
        uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
        task_t *t = task_find_by_pid_locked((int)target_pid);
        int valid = (t && t->pid > 0 && !(t->flags & PF_KTHREAD));
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
        if (!valid) return -ENOENT;
        child_type = VFS_DIR;
        child_size = 0;
        child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_PID_DIR, target_pid);
        break;
    }
    case PROCFS_TYPE_SELF_DIR:
    case PROCFS_TYPE_PID_DIR: {
        if (dir_type == PROCFS_TYPE_PID_DIR) {
            uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
            task_t *t = task_find_by_pid_locked((int)pid);
            int valid = (t && t->pid > 0 && !(t->flags & PF_KTHREAD));
            spin_unlock_irqrestore(&task_list_lock, tl_flags);
            if (!valid) return -ENOENT;
        }
        uint32_t enc_pid = (dir_type == PROCFS_TYPE_SELF_DIR) ? PROCFS_PID_SELF : pid;
        if (strcmp(name, "status") == 0) {
            child_type = VFS_FILE;
            child_size = 4096;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_STATUS, enc_pid);
        } else if (strcmp(name, "maps") == 0) {
            child_type = VFS_FILE;
            child_size = 4096;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_MAPS, enc_pid);
        } else if (strcmp(name, "fd") == 0) {
            child_type = VFS_DIR;
            child_size = 0;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_FD_DIR, enc_pid);
        } else if (strcmp(name, "stat") == 0) {
            child_type = VFS_FILE;
            child_size = 512;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_PID_STAT, enc_pid);
        } else if (strcmp(name, "cmdline") == 0) {
            child_type = VFS_FILE;
            child_size = 256;
            child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_CMDLINE, enc_pid);
        } else {
            return -ENOENT;
        }
        break;
    }
    case PROCFS_TYPE_FD_DIR: {
        int fd_num = parse_fd(name);
        if (fd_num < 0) return -ENOENT;
        uint32_t p = pid;
        if (p == PROCFS_PID_SELF) {
            if (!current) return -ENOENT;
            p = (uint32_t)current->pid;
        }
        files_t *fs = task_files_pin_by_pid((int)p);
        if (!fs) return -ENOENT;
        uint64_t fl = spin_lock_irqsave(&fs->lock);
        int open_ok = (fs->fd[fd_num] != NULL);
        spin_unlock_irqrestore(&fs->lock, fl);
        files_unpin(fs);
        if (!open_ok) return -ENOENT;
        child_type = VFS_FILE;
        child_size = 4096;
        child_fs_data = PROCFS_ENCODE(PROCFS_TYPE_FD_ENTRY, pid);
        break;
    }
    default:
        return -ENOENT;
    }

    vfs_node_t *child = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    if (!child) return -ENOMEM;
    child->name = strndup(name, VFS_NAME_MAX - 1);
    if (!child->name) {
        kfree(child);
        return -ENOMEM;
    }
    child->type = child_type;
    child->size = child_size;
    child->ino = (uint64_t)(uintptr_t)child_fs_data;
    child->mode = (child_type == VFS_DIR) ? (S_IFDIR | 0555) : (S_IFREG | 0444);
    child->nlink = (child_type == VFS_DIR) ? 2 : 1;
    child->mount = dir->mount;
    child->parent = vfs_node_get(dir);
    child->fs_data = child_fs_data;
    child->i_ops = &procfs_iops;
    child->f_ops = &procfs_fops;
    child->refcount = 1;
    *out = child;
    return 0;
}

static const vfs_inode_ops_t procfs_iops = {
    .lookup = procfs_iop_lookup,
};

static const vfs_file_ops_t procfs_fops = {
    .read         = procfs_read,
    .write        = NULL,
    .readdir      = procfs_readdir,
    .open_file    = procfs_open_file,
    .read_file    = procfs_read_file,
    .release_file = procfs_release_file,
};

static int procfs_fs_mount(struct vfs_mount *mp, block_device_t *dev, void *data)
{
    (void)dev;
    (void)data;
    mp->i_ops = &procfs_iops;
    mp->f_ops = &procfs_fops;
    mp->fs_data = NULL;
    mp->root->i_ops = &procfs_iops;
    mp->root->f_ops = &procfs_fops;
    mp->root->ino = VFS_SYNTH_ROOT_INO;
    mp->root->mode = S_IFDIR | 0555;
    mp->root->nlink = 2;
    return 0;
}

static vfs_fs_type_t procfs_fs_type = {
    .name     = "procfs",
    .fs_flags = VFS_FS_NO_DCACHE,
    .mount    = procfs_fs_mount,
    .unmount  = NULL,
};

int procfs_register_fs(void)
{
    return vfs_register_filesystem(&procfs_fs_type);
}

// ── /proc/trace access checks ───────────────────────────────────
// Access mode is the low two bits of the flags: O_RDONLY 0, O_WRONLY 1,
// O_RDWR 2 (this tree has no O_ACCMODE).
bool procfs_is_trace_node(const struct vfs_node *node)
{
#ifdef CONFIG_KERNEL_EVENT_TRACE
    return node && node->f_ops == &procfs_fops &&
           PROCFS_TYPE(node->fs_data) == PROCFS_TYPE_TRACE;
#else
    (void)node;
    return false;
#endif
}

int procfs_trace_open_check(const struct vfs_node *node, int flags)
{
#ifdef CONFIG_KERNEL_EVENT_TRACE
    if (!procfs_is_trace_node(node))
        return 0;
    if ((flags & 3) != O_RDONLY || (flags & O_TRUNC))
        return -EACCES;
#else
    (void)node;
    (void)flags;
#endif
    return 0;
}

int procfs_trace_seek(const struct vfs_node *node, uint64_t old_offset,
                      int64_t delta, int whence, int64_t *result)
{
#ifdef CONFIG_KERNEL_EVENT_TRACE
    if (!procfs_is_trace_node(node) || !result)
        return 0;

    int64_t base = 0;
    switch (whence) {
    case SEEK_SET:
        break;
    case SEEK_CUR:
        if (old_offset > (uint64_t)INT64_MAX)
            return -EINVAL;
        base = (int64_t)old_offset;
        break;
    default:            // SEEK_END would need the shared node size
        return -EINVAL;
    }
    int64_t target;
    if (__builtin_add_overflow(base, delta, &target) || target < 0)
        return -EINVAL; // *result untouched, the caller keeps its offset
    *result = target;
#else
    (void)node; (void)old_offset; (void)delta; (void)whence; (void)result;
#endif
    return 0;
}

// ── Initialise and mount ─────────────────────────────────────
int procfs_init(void)
{
    int reg = procfs_register_fs();
    if (reg != 0 && reg != -EEXIST) {
        return reg;
    }
    int ret = vfs_mount_fs("procfs", "/proc", NULL, NULL);
    if (ret == 0) {
        debug_fs("procfs: mounted at /proc\n");
    } else {
        debug_fs("procfs: mount FAILED\n");
    }
    return ret;
}
