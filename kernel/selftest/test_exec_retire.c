#ifdef OS01_SELFTEST

#include <selftest/exec.h>
#include <selftest/process_exit.h>
#include <kernel.h>
#include <core/printk.h>
#include <log/log.h>
#include <sched/task.h>
#include <sched/internal.h>
#include <sched/process.h>
#include <memory/mm.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <memory/user_stack.h>
#if !defined(__aarch64__)
#include <memory/memory.h>
#include <memory/vma.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/vmm.h>
#endif
#include <fs/procfs.h>
#include <fs/vfs.h>
#include <fs/file.h>
#include <arch/spinlock.h>
#include <arch/irq.h>
#include <percpu/percpu.h>
#include <time/timer.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define EXEC_RETIRE_MAX_EVENTS  64
#define EXEC_RETIRE_WAIT_TICKS  500U
#define EXEC_RETIRE_SNAP_BUF_SZ 4096U

struct exec_retire_rec {
    int32_t pid;
    uint32_t cpu;
    enum exec_retire_event event;
    uintptr_t old_root;
    uintptr_t active_root;
    uintptr_t saved_root;
};

struct exec_retire_freed_rec {
    int64_t pid;
    uint64_t birth_id;
};

static spinlock_T g_rec_lock = SPINLOCK_INIT;
static bool g_rec_armed;
static struct exec_retire_rec g_recs[EXEC_RETIRE_MAX_EVENTS];
static unsigned g_rec_count;
static struct exec_retire_freed_rec g_freed_recs[EXEC_RETIRE_MAX_EVENTS];
static unsigned g_freed_count;

void exec_retire_test_record(task_t *tsk, enum exec_retire_event event,
                             uintptr_t old_root, uintptr_t active_root)
{
    uint64_t flags = spin_lock_irqsave(&g_rec_lock);
    if (g_rec_armed && g_rec_count < EXEC_RETIRE_MAX_EVENTS) {
        struct exec_retire_rec *r = &g_recs[g_rec_count++];
        r->pid = tsk ? (int32_t)tsk->pid : -1;
        r->cpu = (uint32_t)cpu_id();
        r->event = event;
        r->old_root = old_root;
        r->active_root = active_root;
#if !defined(__aarch64__)
        r->saved_root = ((event == EXEC_SWITCH || event == EXIT_SWITCH) &&
                         tsk && tsk->thread)
                            ? (uintptr_t)tsk->thread->cr3
                            : 0;
#else
        r->saved_root = 0;
#endif
    }
    spin_unlock_irqrestore(&g_rec_lock, flags);
}

void exec_retire_test_task_freed(int64_t pid, uint64_t birth_id)
{
    uint64_t flags = spin_lock_irqsave(&g_rec_lock);
    if (g_rec_armed && g_freed_count < EXEC_RETIRE_MAX_EVENTS) {
        struct exec_retire_freed_rec *fr = &g_freed_recs[g_freed_count++];
        fr->pid = pid;
        fr->birth_id = birth_id;
    }
    spin_unlock_irqrestore(&g_rec_lock, flags);
}

/* ── vma_free_all 栈叶归还观测（仅自测） ───────────────────────
 *
 * 生产侧唯一钩子在 x86 vma_free_all()：真实 take/finish 之后登记该
 * root 的 4 KiB 栈叶归还。  这里按受控旧 root 过滤并记录，去重 VA 由
 * 校验侧统计——不读取任何可能已被复用的 PA 内容。 */

#define ER_STACK_PAGES USER_PRODUCT_STACK_PAGES

static spinlock_T g_er_stack_lock = SPINLOCK_INIT;
static uintptr_t g_er_stack_root;
static bool g_er_stack_armed;
static bool g_er_stack_ranged;      /* VA 窗口与受控旧 root 的 PA 基线已就位 */
static uint64_t g_er_stack_vma_start;
static uint64_t g_er_stack_vma_end;
static uint64_t g_er_stack_pa[ER_STACK_PAGES];
static uint8_t g_er_stack_seen[ER_STACK_PAGES];
static unsigned g_er_stack_records;
static unsigned g_er_stack_unique;
static unsigned g_er_stack_pa_match;
static unsigned g_er_stack_out_of_range;
static unsigned g_er_stack_early;   /* 窗口就位之前的归还：必须为 0 */

void exec_retire_test_note_stack_reclaim(uintptr_t root, uint64_t va,
                                         uint64_t pa, int owner)
{
    (void)owner;
    /* 未武装时只是一次原子读：退休路径不能因为自测观测而变慢。 */
    if (!__atomic_load_n(&g_er_stack_armed, __ATOMIC_ACQUIRE))
        return;
    if (root != g_er_stack_root)
        return;

    uint64_t flags = spin_lock_irqsave(&g_er_stack_lock);
    if (!g_er_stack_ranged) {
        g_er_stack_early++;
    } else if (va < g_er_stack_vma_start || va >= g_er_stack_vma_end) {
        g_er_stack_out_of_range++;
    } else {
        uint64_t idx = (va - g_er_stack_vma_start) >> PAGE_4K_SHIFT;
        g_er_stack_records++;
        if (idx < ER_STACK_PAGES && !g_er_stack_seen[idx]) {
            g_er_stack_seen[idx] = 1;       /* 去重 VA 计数 */
            g_er_stack_unique++;
            if (g_er_stack_pa[idx] == pa)
                g_er_stack_pa_match++;
        }
    }
    spin_unlock_irqrestore(&g_er_stack_lock, flags);
}

/* 下面三个 watch 助手只被 x86 的 run_x86_retire_subtest 使用；aarch64
 * 只需要上面的钩子定义与状态（selftest/exec.h 无条件声明钩子，且
 * 唯一生产调用点是 x86 的 vma_free_all）。 */
#if !defined(__aarch64__)

static void er_stack_watch_arm(uintptr_t root)
{
    uint64_t flags = spin_lock_irqsave(&g_er_stack_lock);
    g_er_stack_root = root;
    g_er_stack_ranged = false;
    g_er_stack_records = 0;
    g_er_stack_unique = 0;
    g_er_stack_pa_match = 0;
    g_er_stack_out_of_range = 0;
    g_er_stack_early = 0;
    memset(g_er_stack_seen, 0, sizeof(g_er_stack_seen));
    g_er_stack_armed = true;
    spin_unlock_irqrestore(&g_er_stack_lock, flags);
}

static void er_stack_watch_disarm(void)
{
    uint64_t flags = spin_lock_irqsave(&g_er_stack_lock);
    g_er_stack_armed = false;
    spin_unlock_irqrestore(&g_er_stack_lock, flags);
}

/* 窗口就位之前（pinned 期间）的归还条数：必须为 0。 */
static unsigned er_stack_watch_early(void)
{
    uint64_t flags = spin_lock_irqsave(&g_er_stack_lock);
    unsigned n = g_er_stack_early;
    spin_unlock_irqrestore(&g_er_stack_lock, flags);
    return n;
}

#endif /* !__aarch64__ */

#if !defined(__aarch64__) || (defined(AARCH64_EL0_TEST) && AARCH64_EL0_TEST)

struct er_proc_handle {
    vfs_node_t node;
    file_t file;
};

static char g_snap_pre_maps[EXEC_RETIRE_SNAP_BUF_SZ];
static char g_snap_cur[EXEC_RETIRE_SNAP_BUF_SZ];
static char g_snap_reread[EXEC_RETIRE_SNAP_BUF_SZ];

static void rec_reset(void)
{
    uint64_t flags = spin_lock_irqsave(&g_rec_lock);
    g_rec_count = 0;
    g_freed_count = 0;
    memset(g_recs, 0, sizeof(g_recs));
    memset(g_freed_recs, 0, sizeof(g_freed_recs));
    g_rec_armed = true;
    spin_unlock_irqrestore(&g_rec_lock, flags);
}

static void rec_disarm(void)
{
    uint64_t flags = spin_lock_irqsave(&g_rec_lock);
    g_rec_armed = false;
    spin_unlock_irqrestore(&g_rec_lock, flags);
}

static unsigned rec_count(int32_t pid, enum exec_retire_event ev,
                          uintptr_t old_root)
{
    unsigned cnt = 0;
    uint64_t flags = spin_lock_irqsave(&g_rec_lock);
    for (unsigned i = 0; i < g_rec_count; i++) {
        if (g_recs[i].event == ev &&
            (pid < 0 || g_recs[i].pid == pid) &&
            (old_root == 0 || g_recs[i].old_root == old_root))
            cnt++;
    }
    spin_unlock_irqrestore(&g_rec_lock, flags);
    return cnt;
}

static bool rec_find(int32_t pid, enum exec_retire_event ev,
                     uintptr_t old_root, struct exec_retire_rec *out)
{
    bool found = false;
    uint64_t flags = spin_lock_irqsave(&g_rec_lock);
    for (unsigned i = 0; i < g_rec_count; i++) {
        if (g_recs[i].event == ev &&
            (pid < 0 || g_recs[i].pid == pid) &&
            (old_root == 0 || g_recs[i].old_root == old_root)) {
            if (out)
                *out = g_recs[i];
            found = true;
            break;
        }
    }
    spin_unlock_irqrestore(&g_rec_lock, flags);
    return found;
}

static unsigned freed_count(int64_t pid, uint64_t birth_id)
{
    unsigned cnt = 0;
    uint64_t flags = spin_lock_irqsave(&g_rec_lock);
    for (unsigned i = 0; i < g_freed_count; i++) {
        if (g_freed_recs[i].pid == pid &&
            g_freed_recs[i].birth_id == birth_id)
            cnt++;
    }
    spin_unlock_irqrestore(&g_rec_lock, flags);
    return cnt;
}

static bool check_task_tuple(int32_t pid, const char *want_comm,
                             uintptr_t *out_pgdir)
{
    bool ok = false;
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    task_t *t = task_find_by_pid_locked(pid);
    if (t && t->mm && strcmp(t->comm, want_comm) == 0) {
        if (out_pgdir)
            *out_pgdir = (uintptr_t)t->mm->pgdir;
        ok = true;
    }
    spin_unlock_irqrestore(&task_list_lock, flags);
    return ok;
}

static bool er_capture_target_tuple(int64_t pid, const char *want_comm,
                                    uint32_t want_cpu,
                                    uintptr_t *out_pgdir,
                                    uint64_t *out_birth_id)
{
    bool ok = false;
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    task_t *t = task_find_by_pid_locked((int)pid);
    if (t && t->mm && t->mm != &init_mm && t->mm->pgdir &&
        t->birth_id != 0 &&
        strcmp(t->comm, want_comm) == 0 &&
        __atomic_load_n(&t->cpu, __ATOMIC_ACQUIRE) == want_cpu &&
        cpumask_test(want_cpu, &t->allowed_cpus)) {
        if (out_pgdir)
            *out_pgdir = (uintptr_t)t->mm->pgdir;
        if (out_birth_id)
            *out_birth_id = t->birth_id;
        ok = true;
    }
    spin_unlock_irqrestore(&task_list_lock, flags);
    return ok;
}

static bool er_wait_record(int32_t pid, enum exec_retire_event ev,
                           uintptr_t old_root, struct exec_retire_rec *out)
{
    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (jiffies < deadline) {
        if (rec_find(pid, ev, old_root, out))
            return true;
        kthread_yield();
    }
    return rec_find(pid, ev, old_root, out);
}

static bool er_wait_zombie_off_cpu(int64_t pid, uint64_t birth_id)
{
    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (jiffies < deadline) {
        bool ready = false;
        uint64_t flags = spin_lock_irqsave(&task_list_lock);
        list_t *pos = init_task_union.task.list.next;
        while (pos != &init_task_union.task.list) {
            task_t *t = container_of(pos, task_t, list);
            if (t->pid == pid && t->birth_id == birth_id) {
                if (t->state == TASK_ZOMBIE &&
                    __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0)
                    ready = true;
                break;
            }
            pos = task_list_next(pos);
        }
        spin_unlock_irqrestore(&task_list_lock, flags);
        if (ready)
            return true;
        kthread_yield();
    }
    return false;
}

static bool er_wait_freed(int64_t pid, uint64_t birth_id)
{
    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (jiffies < deadline) {
        unsigned cnt = freed_count(pid, birth_id);
        if (cnt >= 1U)
            return cnt == 1U;
        kthread_yield();
    }
    return freed_count(pid, birth_id) == 1U;
}

static int er_proc_open(uint32_t type, int64_t pid, struct er_proc_handle **out_h)
{
    if (!out_h || pid <= 0)
        return -EINVAL;
    *out_h = NULL;

    struct er_proc_handle *h = kmalloc(sizeof(*h));
    if (!h)
        return -ENOMEM;
    memset(h, 0, sizeof(*h));
    h->node.type = VFS_FILE;
    h->node.fs_data = PROCFS_ENCODE(type, (uint32_t)pid);
    h->node.refcount = 1;
    h->file.type = FD_VFS;
    h->file.node = &h->node;
    h->file.flags = O_RDONLY;

    int rc = procfs_open_file(&h->file);
    if (rc < 0) {
        kfree(h);
        return rc;
    }
    *out_h = h;
    return 0;
}

static int er_proc_read_all(struct er_proc_handle *h, char *buf, size_t bufsz,
                            size_t *out_len)
{
    if (!h || !buf || bufsz == 0 || !out_len)
        return -EINVAL;

    size_t off = 0;
    while (off + 1U < bufsz) {
        int64_t n = procfs_read_file(&h->file, (uint64_t)off,
                                     (uint64_t)(bufsz - 1U - off),
                                     buf + off);
        if (n < 0)
            return (int)n;
        if (n == 0)
            break;
        off += (size_t)n;
    }

    char extra = 0;
    int64_t rem = procfs_read_file(&h->file, (uint64_t)off, 1, &extra);
    if (rem < 0)
        return (int)rem;
    if (rem > 0)
        return -EOVERFLOW;

    buf[off] = '\0';
    *out_len = off;
    return 0;
}

static void er_proc_close(struct er_proc_handle **hp)
{
    if (!hp || !*hp)
        return;
    procfs_release_file(&(*hp)->file);
    kfree(*hp);
    *hp = NULL;
}

static int er_proc_read_once(uint32_t type, int64_t pid, char *buf,
                             size_t bufsz, size_t *out_len)
{
    struct er_proc_handle *h = NULL;
    int rc = er_proc_open(type, pid, &h);
    if (rc < 0)
        return rc;
    rc = er_proc_read_all(h, buf, bufsz, out_len);
    er_proc_close(&h);
    return rc;
}

static bool er_status_has_line(const char *status_buf, const char *line)
{
    size_t len = strlen(line);
    const char *p = status_buf;
    while (p && *p) {
        if (strncmp(p, line, len) == 0)
            return true;
        const char *nl = strchr(p, '\n');
        if (!nl)
            break;
        p = nl + 1;
    }
    return false;
}

static bool er_status_matches(const char *status_buf, int64_t pid,
                              uint64_t birth_id, const char *comm)
{
    char line[128];
    if (!er_status_has_line(status_buf, "State:\tZ\n"))
        return false;
    snprintf(line, sizeof(line), "Pid:\t%lu\n", (unsigned long)pid);
    if (!er_status_has_line(status_buf, line))
        return false;
    snprintf(line, sizeof(line), "BirthId:\t%lu\n", (unsigned long)birth_id);
    if (!er_status_has_line(status_buf, line))
        return false;
    snprintf(line, sizeof(line), "Name:\t%s\n", comm);
    if (!er_status_has_line(status_buf, line))
        return false;
    return true;
}

static bool er_verify_retired_snapshots(int64_t pid, uint64_t birth_id,
                                        const char *comm, uintptr_t old_root,
                                        struct er_proc_handle *pre_maps_h,
                                        size_t pre_maps_len)
{
    size_t st_len = 0;
    int rc = er_proc_read_once(PROCFS_TYPE_STATUS, pid, g_snap_cur,
                               sizeof(g_snap_cur), &st_len);
    if (rc != 0 || st_len == 0 ||
        !er_status_matches(g_snap_cur, pid, birth_id, comm)) {
        serial_printk("[selftest] exec_retire: bad zombie status rc=%d len=%lu\n",
                      rc, (unsigned long)st_len);
        return false;
    }

    size_t maps_len = 0;
    rc = er_proc_read_once(PROCFS_TYPE_MAPS, pid, g_snap_cur,
                           sizeof(g_snap_cur), &maps_len);
    if (rc != 0 || maps_len != 0) {
        serial_printk("[selftest] exec_retire: expected empty post-exit maps rc=%d len=%lu\n",
                      rc, (unsigned long)maps_len);
        return false;
    }

    size_t reread_len = 0;
    rc = er_proc_read_all(pre_maps_h, g_snap_reread, sizeof(g_snap_reread),
                          &reread_len);
    if (rc != 0 || reread_len != pre_maps_len ||
        memcmp(g_snap_reread, g_snap_pre_maps, pre_maps_len) != 0) {
        serial_printk("[selftest] exec_retire: pre-exit maps snapshot changed rc=%d len=%lu/%lu\n",
                      rc, (unsigned long)reread_len,
                      (unsigned long)pre_maps_len);
        return false;
    }

    mm_t *probe_mm = task_mm_get_by_pid((int)pid);
    if (probe_mm != NULL) {
        mm_put(probe_mm);
        serial_printk("[selftest] exec_retire: task_mm_get_by_pid non-NULL after exit\n");
        return false;
    }

    if (rec_count(-1, FINAL_RELEASE, old_root) != 0) {
        serial_printk("[selftest] exec_retire: premature FINAL_RELEASE while pinned\n");
        return false;
    }
    if (freed_count(pid, birth_id) != 0) {
        serial_printk("[selftest] exec_retire: premature task_freed before wait\n");
        return false;
    }
    return true;
}

static bool er_verify_reaped_and_release(int64_t pid, uint64_t birth_id,
                                         uintptr_t old_root,
                                         mm_t **pinned_old_p)
{
    if (!er_wait_freed(pid, birth_id)) {
        serial_printk("[selftest] exec_retire: task_freed count != 1\n");
        return false;
    }

    size_t dead_len = 0;
    int dead_rc = er_proc_read_once(PROCFS_TYPE_STATUS, pid, g_snap_cur,
                                    sizeof(g_snap_cur), &dead_len);
    if (dead_rc != -ENOENT) {
        serial_printk("[selftest] exec_retire: expected -ENOENT after reap, got %d\n",
                      dead_rc);
        return false;
    }

    if (rec_count(-1, FINAL_RELEASE, old_root) != 0U) {
        serial_printk("[selftest] exec_retire: premature FINAL_RELEASE before mm_put\n");
        return false;
    }

    mm_put(*pinned_old_p);
    *pinned_old_p = NULL;
    if (rec_count(-1, FINAL_RELEASE, old_root) != 1U) {
        serial_printk("[selftest] exec_retire: FINAL_RELEASE != 1 after mm_put\n");
        return false;
    }
    return true;
}

#endif /* !__aarch64__ || AARCH64_EL0_TEST */

/* 栈叶 VA/PA 观测与归还校验依赖 x86 的 vmm_pt_walk / x86_pte_4k_pa /
 * PAGE_VALID / PAGE_PROTNONE，并且只被 x86 的 run_x86_retire_subtest
 * 调用，所以整块只在 x86_64 上编译。 */
#if !defined(__aarch64__)

/* ── 受控旧 root 的栈叶 VA/PA 观测 ────────────────────────────
 *
 * 观测全部栈叶（VA 由窗口推导，PA 逐页记录），并把窗口交给归还钩子。
 * 只读 PTE 字，绝不读取 PA 内容：末引用归还之后该 PA 可能已被复用，
 * 读内容无法判定回收。  归还证据完全来自钩子记录。 */
static bool er_snapshot_stack(mm_t *mm)
{
    if (!mm || !mm->pgdir)
        return false;

    uint64_t *root = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    uint64_t flags = spin_lock_irqsave(&mm->lock);

    vma_t *sv = NULL;
    for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list;
         pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_flags & VMA_STACK) {
            sv = v;
            break;
        }
    }
    if (!sv) {
        spin_unlock_irqrestore(&mm->lock, flags);
        return false;
    }

    uint64_t vm_start = sv->vm_start;
    uint64_t vm_end = sv->vm_end;
    uint64_t pages = (vm_end - vm_start) >> PAGE_4K_SHIFT;
    if (pages != ER_STACK_PAGES) {
        spin_unlock_irqrestore(&mm->lock, flags);
        return false;
    }
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t va = vm_start + (i << PAGE_4K_SHIFT);
        uint64_t *pte = vmm_pt_walk(root, va, 0, 0);
        if (!pte || !(*pte & (PAGE_VALID | PAGE_PROTNONE))) {
            spin_unlock_irqrestore(&mm->lock, flags);
            return false;
        }
        g_er_stack_pa[i] = x86_pte_4k_pa(*pte);
    }
    spin_unlock_irqrestore(&mm->lock, flags);

    uint64_t sflags = spin_lock_irqsave(&g_er_stack_lock);
    g_er_stack_vma_start = vm_start;
    g_er_stack_vma_end = vm_end;
    g_er_stack_ranged = true;
    spin_unlock_irqrestore(&g_er_stack_lock, sflags);
    return true;
}

static bool er_verify_stack_reclaim(void)
{
    uint64_t flags = spin_lock_irqsave(&g_er_stack_lock);
    unsigned records = g_er_stack_records;
    unsigned unique = g_er_stack_unique;
    unsigned pa_match = g_er_stack_pa_match;
    unsigned out_of_range = g_er_stack_out_of_range;
    spin_unlock_irqrestore(&g_er_stack_lock, flags);

    if (out_of_range != 0 || records != ER_STACK_PAGES ||
        unique != ER_STACK_PAGES || pa_match != ER_STACK_PAGES) {
        serial_printk("[selftest] exec_retire: stack reclaim records=%u "
                      "unique=%u pa_match=%u out_of_range=%u want=%u\n",
                      records, unique, pa_match, out_of_range,
                      (unsigned)ER_STACK_PAGES);
        return false;
    }
    return true;
}

#endif /* !__aarch64__ */

#if !defined(__aarch64__)

void exec_retire_test_after_detach(task_t *tsk)
{
    (void)tsk;
}

void exec_retire_test_before_wait(task_t *waiter, int64_t pid)
{
    (void)waiter;
    (void)pid;
}

int exec_retire_test_fork_cpu(task_t *parent, cpumask_t *allowed, int selected)
{
    (void)parent;
    (void)allowed;
    return selected;
}

#define PATH_ER_READY "/tmp/os01-exec-retire-ready"
#define PATH_ER_GO    "/tmp/os01-exec-retire-go"

static void er_cleanup_files(void)
{
    vfs_unlink(PATH_ER_READY, "/");
    vfs_unlink(PATH_ER_GO, "/");
}

static bool er_wait_file(const char *path)
{
    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (jiffies < deadline) {
        vfs_node_t *n = vfs_lookup(path);
        if (n) {
            vfs_node_put(n);
            return true;
        }
        kthread_yield();
    }
    return false;
}

static bool er_touch_file(const char *path)
{
    vfs_node_t *n = NULL;
    if (vfs_create_file(path, "/", &n) != 0 || !n)
        return false;
    uint8_t b = '1';
    int wr = vfs_write(n, 0, 1, &b);
    vfs_node_put(n);
    return wr == 1;
}

static bool er_wait_reap(int64_t pid, int *out_st)
{
    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (jiffies < deadline) {
        int st = 0;
        bool ready = false;
        uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
        list_t *pos = init_task_union.task.list.next;
        while (pos != &init_task_union.task.list) {
            task_t *t = container_of(pos, task_t, list);
            pos = task_list_next(pos);
            if (t->pid != pid)
                continue;
            if (t->parent == current &&
                (t->flags & PF_KERNEL_WAIT) &&
                t->state == TASK_ZOMBIE &&
                __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0) {
                st = (int)t->exit_code;
                ready = true;
            }
            break;
        }
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
        if (ready) {
            int64_t w = do_waitpid(pid, NULL, 1 /* WNOHANG */);
            if (w != pid) {
                serial_printk("[selftest] exec_retire: waitpid(%ld) err=%ld\n",
                              (long)pid, (long)w);
                return false;
            }
            if (out_st)
                *out_st = st;
            return true;
        }
        kthread_yield();
    }
    return false;
}

static int run_x86_retire_subtest(bool is_exec)
{
    const char *mode = is_exec ? "exec" : "exit";
    enum exec_retire_event sw_ev = is_exec ? EXEC_SWITCH : EXIT_SWITCH;
    mm_t *pinned_old = NULL;
    int rc = -1;

    er_cleanup_files();
    rec_reset();

    const char *argv[] = { "/bin/spin", "--exec-retire-probe", mode, NULL };
    int64_t pid = x86_spawn_waitable_selftest("/bin/spin", argv, -1);
    if (pid <= 0) {
        serial_printk("[selftest] exec_retire(%s): spawn failed %ld\n",
                      mode, (long)pid);
        goto out;
    }

    if (!er_wait_file(PATH_ER_READY)) {
        serial_printk("[selftest] exec_retire(%s): ready timeout\n", mode);
        goto out;
    }

    uintptr_t old_root = 0;
    if (!check_task_tuple((int32_t)pid, "spin", &old_root) || old_root == 0) {
        serial_printk("[selftest] exec_retire(%s): bad initial tuple\n", mode);
        er_touch_file(PATH_ER_GO);
        er_wait_reap(pid, NULL);
        goto out;
    }

    pinned_old = task_mm_get_by_pid((int)pid);
    if (!pinned_old || (uintptr_t)pinned_old->pgdir != old_root) {
        serial_printk("[selftest] exec_retire(%s): task_mm_get_by_pid failed\n",
                      mode);
        er_touch_file(PATH_ER_GO);
        er_wait_reap(pid, NULL);
        goto out;
    }

    /* 从摘根之前就开始记录：受控旧 root 上的任何 4 KiB 栈叶归还都会
     * 被抓到，pinned 窗口内必须一条都没有。 */
    er_stack_watch_arm(old_root);

    if (!er_touch_file(PATH_ER_GO))
        goto out;

    int st = 0;
    if (!er_wait_reap(pid, &st) || (!is_exec && ((st >> 8) & 0xff) != 42)) {
        serial_printk("[selftest] exec_retire(%s): waitpid bad/timeout st=0x%x\n",
                      mode, st);
        goto out;
    }

    struct exec_retire_rec sw = { 0 };
    bool sw_ok = rec_find((int32_t)pid, sw_ev, old_root, &sw) &&
                 sw.saved_root == sw.active_root &&
                 (is_exec ? (sw.active_root != 0 && sw.active_root != old_root)
                          : (sw.active_root == (uintptr_t)init_mm.pgdir));
    if (!sw_ok) {
        serial_printk("[selftest] exec_retire(%s): missing/bad %s\n",
                      mode, is_exec ? "EXEC_SWITCH" : "EXIT_SWITCH");
        goto out;
    }
    if (rec_count((int32_t)pid, OWNER_PUT, old_root) != 1) {
        serial_printk("[selftest] exec_retire(%s): missing OWNER_PUT\n", mode);
        goto out;
    }
    if (rec_count(-1, FINAL_RELEASE, old_root) != 0) {
        serial_printk("[selftest] exec_retire(%s): premature FINAL_RELEASE while pinned\n",
                      mode);
        goto out;
    }
    /* exec/exit 已摘除根，但只要还持有旧 mm 引用，就没有任何栈叶归还。 */
    if (er_stack_watch_early() != 0) {
        serial_printk("[selftest] exec_retire(%s): stack leaves returned while pinned\n",
                      mode);
        goto out;
    }

    /* 受控旧 root：按 VA 和 PA 观测全部栈叶，然后放掉最后一个引用。 */
    if (!er_snapshot_stack(pinned_old)) {
        serial_printk("[selftest] exec_retire(%s): old root stack snapshot failed\n",
                      mode);
        goto out;
    }

    mm_put(pinned_old);
    pinned_old = NULL;
    if (rec_count(-1, FINAL_RELEASE, old_root) != 1) {
        serial_printk("[selftest] exec_retire(%s): FINAL_RELEASE != 1 after mm_put\n",
                      mode);
        goto out;
    }
    /* 512 条唯一的 4 KiB 栈叶归还，PA 与受控旧 root 的观测一致。 */
    if (!er_verify_stack_reclaim()) {
        serial_printk("[selftest] exec_retire(%s): stack reclaim evidence mismatch\n",
                      mode);
        goto out;
    }

    rc = 0;
out:
    if (pinned_old)
        mm_put(pinned_old);
    er_stack_watch_disarm();
    rec_disarm();
    er_cleanup_files();
    return rc;
}

static int run_x86_smp_exit_subtest(void)
{
    mm_t *pinned_old = NULL;
    struct er_proc_handle *pre_maps_h = NULL;
    int64_t pid = -1;
    bool reaped = false;
    int rc = -1;

    if (cpu_id() != 0U) {
        serial_printk("[selftest] exec_retire(smp-exit): observer not on CPU0\n");
        return -1;
    }

    er_cleanup_files();
    rec_reset();

    const char *argv[] = { "/bin/spin", "--exec-retire-probe", "exit", NULL };
    pid = x86_spawn_waitable_selftest("/bin/spin", argv, 1);
    if (pid <= 0) {
        serial_printk("[selftest] exec_retire(smp-exit): spawn on CPU1 failed %ld\n",
                      (long)pid);
        goto out;
    }

    if (!er_wait_file(PATH_ER_READY)) {
        serial_printk("[selftest] exec_retire(smp-exit): ready timeout\n");
        goto out;
    }

    uintptr_t old_root = 0;
    uint64_t birth_id = 0;
    if (!er_capture_target_tuple(pid, "spin", 1U, &old_root, &birth_id)) {
        serial_printk("[selftest] exec_retire(smp-exit): bad target tuple\n");
        goto out;
    }

    pinned_old = task_mm_get_by_pid((int)pid);
    if (!pinned_old || (uintptr_t)pinned_old->pgdir != old_root) {
        serial_printk("[selftest] exec_retire(smp-exit): task_mm_get_by_pid failed\n");
        goto out;
    }

    size_t pre_maps_len = 0;
    int mrc = er_proc_open(PROCFS_TYPE_MAPS, pid, &pre_maps_h);
    if (mrc != 0 ||
        er_proc_read_all(pre_maps_h, g_snap_pre_maps,
                         sizeof(g_snap_pre_maps), &pre_maps_len) != 0 ||
        pre_maps_len == 0) {
        serial_printk("[selftest] exec_retire(smp-exit): pre-exit maps snapshot failed rc=%d len=%lu\n",
                      mrc, (unsigned long)pre_maps_len);
        goto out;
    }

    if (!er_touch_file(PATH_ER_GO))
        goto out;

    struct exec_retire_rec exw = { 0 };
    if (!er_wait_record((int32_t)pid, EXIT_SWITCH, old_root, &exw) ||
        exw.cpu != 1U ||
        exw.active_root == 0 ||
        exw.active_root == old_root ||
        exw.active_root != (uintptr_t)init_mm.pgdir ||
        exw.saved_root != exw.active_root) {
        serial_printk("[selftest] exec_retire(smp-exit): bad EXIT_SWITCH cpu=%u act=%lx sav=%lx old=%lx\n",
                      exw.cpu, (unsigned long)exw.active_root,
                      (unsigned long)exw.saved_root, (unsigned long)old_root);
        goto out;
    }

    if (!er_wait_record((int32_t)pid, OWNER_PUT, old_root, NULL) ||
        rec_count((int32_t)pid, OWNER_PUT, old_root) != 1U) {
        serial_printk("[selftest] exec_retire(smp-exit): missing OWNER_PUT\n");
        goto out;
    }

    if (!er_wait_zombie_off_cpu(pid, birth_id)) {
        serial_printk("[selftest] exec_retire(smp-exit): zombie off-CPU timeout\n");
        goto out;
    }

    if (!er_verify_retired_snapshots(pid, birth_id, "spin", old_root,
                                     pre_maps_h, pre_maps_len)) {
        goto out;
    }

    int st = 0;
    if (!er_wait_reap(pid, &st) || ((st >> 8) & 0xff) != 42) {
        serial_printk("[selftest] exec_retire(smp-exit): waitpid bad/timeout st=0x%x\n",
                      st);
        goto out;
    }
    reaped = true;

    if (!er_verify_reaped_and_release(pid, birth_id, old_root, &pinned_old))
        goto out;

    rc = 0;

out:
    er_proc_close(&pre_maps_h);
    if (pinned_old)
        mm_put(pinned_old);
    if (pid > 0 && !reaped) {
        er_touch_file(PATH_ER_GO);
        er_wait_reap(pid, NULL);
    }
    rec_disarm();
    er_cleanup_files();
    return rc;
}

int test_exec_retire(void)
{
    if (run_x86_retire_subtest(true) != 0)
        return -1;
    if (num_cpus < 2U) {
        if (run_x86_retire_subtest(false) != 0)
            return -1;
        return 0;
    }
    if (run_x86_smp_exit_subtest() != 0)
        return -1;
    return 0;
}

#elif defined(__aarch64__) && AARCH64_EL0_TEST

#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/vmm_gate.h>
#include <selftest/aarch64_scheduler.h>
#include <selftest/aarch64_sched_observer.h>
#include <selftest/aarch64_user_task.h>

extern const uint8_t _binary_aarch64_user_exec_main_elf_start[];
extern const uint8_t _binary_aarch64_user_exec_main_elf_end[];
extern const uint8_t _binary_aarch64_user_exec_child_elf_start[];
extern const uint8_t _binary_aarch64_user_exec_child_elf_end[];
extern const char _binary_aarch64_user_vm_normal_elf_start[];
extern const char _binary_aarch64_user_vm_normal_elf_end[];
extern const uint8_t _binary_aarch64_exit_retire_elf_start[];
extern const uint8_t _binary_aarch64_exit_retire_elf_end[];

#define ER_CAT_NAME         "exec_retire_cat"
#define ER_EXIT_PARENT_COMM "er_exit_parent"
#define ER_OBS_GEN          0x4d14U

static volatile int g_cat_armed;
static volatile int32_t g_cat_child_pid;
static volatile uintptr_t g_cat_old_root;
static volatile uintptr_t g_cat_new_root;
static volatile int g_prepare_paused;
static volatile int g_prepare_release;
static volatile int g_exit_paused;
static volatile int g_exit_release;

static volatile int g_vm_active_armed;
static volatile int g_vm_done_armed;
static volatile int32_t g_vm_pid;
static volatile int g_vm_active_paused;
static volatile int g_vm_active_release;
static volatile int g_vm_done_paused;
static volatile int g_vm_done_release;

static volatile int g_ex_armed;
static volatile int32_t g_ex_child_pid;
static volatile uint64_t g_ex_child_birth_id;
static volatile uintptr_t g_ex_old_root;
static volatile uint32_t g_ex_exit_cpu;
static volatile int g_ex_paused;
static volatile int g_ex_release;
static volatile int g_ex_wait_paused;
static volatile int g_ex_wait_release;
static volatile int g_ex_detach_armed;
static volatile uint32_t g_ex_detach_seq;
static volatile uint32_t g_ex_detach_round;
static volatile uint32_t g_ex_detach_ack_round;
static volatile int g_ex_detach_stop;
static volatile int g_ex_detach_helper_done;
static volatile int g_ex_detach_done;
static volatile int g_ex_detach_ok;
static volatile uint64_t g_ex_detach_ttbr0;
static volatile uint64_t g_ex_detach_t0;
static volatile uint64_t g_ex_detach_t1;
static volatile int g_ex_fork_cpu_bad;
static volatile int g_ex_identity_bad;
static volatile int32_t g_ex_parent_pid;
static volatile int g_ex_parent_reaped;
static volatile uint64_t g_ex_parent_status;

static void bounded_pause(volatile int *paused_flag, volatile int *release_flag)
{
    arch_irq_state_t irq = arch_local_irq_save();
    arch_local_irq_enable();
    __atomic_store_n(paused_flag, 1, __ATOMIC_RELEASE);
    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS * 4U;
    while (!__atomic_load_n(release_flag, __ATOMIC_ACQUIRE) &&
           jiffies < deadline)
        kthread_yield();
    arch_local_irq_restore(irq);
}

int exec_retire_test_fork_cpu(task_t *parent, cpumask_t *allowed, int selected)
{
    if (selected < 0 || !parent || !allowed || !allowed->bits)
        return selected;
    if (!__atomic_load_n(&g_ex_armed, __ATOMIC_ACQUIRE))
        return selected;
    if (strcmp(parent->comm, ER_EXIT_PARENT_COMM) != 0)
        return selected;
    if (num_cpus < 2U || !cpumask_test(1U, allowed)) {
        __atomic_store_n(&g_ex_fork_cpu_bad, 1, __ATOMIC_RELEASE);
        return -EINVAL;
    }
    cpumask_zero(allowed);
    cpumask_set(1U, allowed);
    return 1;
}

void exec_retire_a64_on_prepare(task_t *tsk, const char *path)
{
    if (!__atomic_load_n(&g_cat_armed, __ATOMIC_ACQUIRE) || !tsk || !path)
        return;

    bool match = false;
    uintptr_t old_root = 0;
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    if (strcmp(tsk->comm, ER_CAT_NAME) == 0 &&
        tsk->parent && strcmp(tsk->parent->comm, ER_CAT_NAME) == 0 &&
        strcmp(path, "/bin/exec_child") == 0 &&
        tsk->mm) {
        old_root = (uintptr_t)tsk->mm->pgdir;
        __atomic_store_n(&g_cat_child_pid, (int32_t)tsk->pid, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cat_old_root, old_root, __ATOMIC_RELEASE);
        match = true;
    }
    spin_unlock_irqrestore(&task_list_lock, flags);

    if (match)
        bounded_pause(&g_prepare_paused, &g_prepare_release);
}

void exec_retire_a64_on_exit_lock(task_t *tsk)
{
    if (__atomic_load_n(&g_ex_armed, __ATOMIC_ACQUIRE) && tsk) {
        bool ex_match = false;
        bool identity_bad = false;
        uint64_t flags = spin_lock_irqsave(&task_list_lock);
        if (strcmp(tsk->comm, ER_EXIT_PARENT_COMM) == 0 &&
            tsk->parent &&
            tsk->parent != tsk &&
            strcmp(tsk->parent->comm, ER_EXIT_PARENT_COMM) == 0 &&
            tsk->mm != NULL && tsk->mm != &init_mm) {
            int32_t cur_pid = (int32_t)tsk->pid;
            uint64_t cur_birth = tsk->birth_id;
            if (g_ex_child_pid == 0) {
                g_ex_child_pid = cur_pid;
                g_ex_child_birth_id = cur_birth;
                g_ex_old_root = (uintptr_t)tsk->mm->pgdir;
                ex_match = true;
            } else if (g_ex_child_pid == cur_pid &&
                       g_ex_child_birth_id == cur_birth) {
                if (g_ex_old_root == 0)
                    g_ex_old_root = (uintptr_t)tsk->mm->pgdir;
                ex_match = true;
            } else {
                identity_bad = true;
            }
        }
        spin_unlock_irqrestore(&task_list_lock, flags);

        if (identity_bad)
            __atomic_store_n(&g_ex_identity_bad, 1, __ATOMIC_RELEASE);
        if (ex_match) {
            __atomic_store_n(&g_ex_exit_cpu, cpu_id(), __ATOMIC_RELEASE);
            bounded_pause(&g_ex_paused, &g_ex_release);
            return;
        }
    }

    if (!__atomic_load_n(&g_cat_armed, __ATOMIC_ACQUIRE) || !tsk)
        return;
    int32_t cpid = __atomic_load_n(&g_cat_child_pid, __ATOMIC_ACQUIRE);
    if (cpid <= 0 || (int32_t)tsk->pid != cpid)
        return;
    if (tsk->mm)
        __atomic_store_n(&g_cat_new_root, (uintptr_t)tsk->mm->pgdir,
                         __ATOMIC_RELEASE);
    bounded_pause(&g_exit_paused, &g_exit_release);
}

void exec_retire_test_before_wait(task_t *waiter, int64_t pid)
{
    if (!__atomic_load_n(&g_ex_armed, __ATOMIC_ACQUIRE) || !waiter || pid <= 0)
        return;

    bool match = false;
    bool identity_bad = false;
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    if (strcmp(waiter->comm, ER_EXIT_PARENT_COMM) == 0) {
        list_t *pos = init_task_union.task.list.next;
        while (pos != &init_task_union.task.list) {
            task_t *t = container_of(pos, task_t, list);
            pos = task_list_next(pos);
            if (t->pid != pid || t->parent != waiter)
                continue;
            int32_t cur_pid = (int32_t)t->pid;
            uint64_t cur_birth = t->birth_id;
            if (g_ex_child_pid == 0) {
                g_ex_child_pid = cur_pid;
                g_ex_child_birth_id = cur_birth;
                if (t->mm && t->mm != &init_mm)
                    g_ex_old_root = (uintptr_t)t->mm->pgdir;
                match = true;
            } else if (g_ex_child_pid == cur_pid &&
                       g_ex_child_birth_id == cur_birth) {
                match = true;
            } else {
                identity_bad = true;
            }
            break;
        }
    }
    spin_unlock_irqrestore(&task_list_lock, flags);

    if (identity_bad)
        __atomic_store_n(&g_ex_identity_bad, 1, __ATOMIC_RELEASE);
    if (match)
        bounded_pause(&g_ex_wait_paused, &g_ex_wait_release);
}

void exec_retire_test_after_detach(task_t *tsk)
{
    if (!__atomic_load_n(&g_ex_armed, __ATOMIC_ACQUIRE) || !tsk)
        return;
    int32_t cpid = __atomic_load_n(&g_ex_child_pid, __ATOMIC_ACQUIRE);
    if (cpid <= 0 || (int32_t)tsk->pid != cpid)
        return;
    if (__atomic_exchange_n(&g_ex_detach_armed, 0, __ATOMIC_ACQ_REL) == 0)
        return;

    uint32_t round = __atomic_add_fetch(&g_ex_detach_seq, 1U, __ATOMIC_RELAXED);
    if (round == 0U)
        round = __atomic_add_fetch(&g_ex_detach_seq, 1U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_ex_detach_round, round, __ATOMIC_RELEASE);

    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    do {
        kthread_yield();
    } while (__atomic_load_n(&g_ex_detach_ack_round, __ATOMIC_ACQUIRE) != round &&
             !__atomic_load_n(&g_ex_detach_stop, __ATOMIC_ACQUIRE) &&
             jiffies < deadline);

    bool acked =
        (__atomic_load_n(&g_ex_detach_ack_round, __ATOMIC_ACQUIRE) == round);
    uint64_t ttbr0 = aarch64_user_vm_read_ttbr0();
    uint64_t t0 = 0, t1 = 0;
    aarch64_user_vm_save_tls(&t0, &t1);
    uint64_t kroot = aarch64_user_kernel_root_pa();
    uintptr_t old_root = __atomic_load_n(&g_ex_old_root, __ATOMIC_ACQUIRE);
    uint32_t cur_cpu = cpu_id();

    __atomic_store_n(&g_ex_detach_ttbr0, ttbr0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_t0, t0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_t1, t1, __ATOMIC_RELEASE);
    bool ok = acked &&
              kroot != 0 &&
              ttbr0 == kroot &&
              ttbr0 != old_root &&
              t0 == 0 &&
              t1 == 0 &&
              cur_cpu == 1U;
    __atomic_store_n(&g_ex_detach_ok, ok ? 1 : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_done, 1, __ATOMIC_RELEASE);
}

void exec_retire_a64_on_vm_edit_active(mm_t *mm)
{
    (void)mm;
    if (!__atomic_load_n(&g_vm_active_armed, __ATOMIC_ACQUIRE))
        return;
    task_t *t = arch_current_task();
    if (!t || strcmp(t->comm, "vm_edit_probe") != 0)
        return;
    if (__atomic_exchange_n(&g_vm_active_armed, 0, __ATOMIC_ACQ_REL) == 0)
        return;
    __atomic_store_n(&g_vm_pid, (int32_t)t->pid, __ATOMIC_RELEASE);
    bounded_pause(&g_vm_active_paused, &g_vm_active_release);
}

void exec_retire_a64_on_vm_edit_done(mm_t *mm)
{
    (void)mm;
    if (!__atomic_load_n(&g_vm_done_armed, __ATOMIC_ACQUIRE))
        return;
    task_t *t = arch_current_task();
    if (!t || strcmp(t->comm, "vm_edit_probe") != 0)
        return;
    if (__atomic_exchange_n(&g_vm_done_armed, 0, __ATOMIC_ACQ_REL) == 0)
        return;
    bounded_pause(&g_vm_done_paused, &g_vm_done_release);
}

static bool wait_flag(volatile int *flag)
{
    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (!__atomic_load_n(flag, __ATOMIC_ACQUIRE)) {
        if (jiffies >= deadline)
            return false;
        kthread_yield();
    }
    return true;
}

static uint64_t a64_detach_helper_fn(uint64_t arg)
{
    (void)arg;
    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS * 2U;
    while (!__atomic_load_n(&g_ex_detach_stop, __ATOMIC_ACQUIRE) &&
           jiffies < deadline) {
        uint32_t r = __atomic_load_n(&g_ex_detach_round, __ATOMIC_ACQUIRE);
        if (r != 0U && cpu_id() == 1U &&
            __atomic_load_n(&g_ex_detach_ack_round, __ATOMIC_ACQUIRE) != r) {
            __atomic_store_n(&g_ex_detach_ack_round, r, __ATOMIC_RELEASE);
        }
        kthread_yield();
    }
    __atomic_store_n(&g_ex_detach_helper_done, 1, __ATOMIC_RELEASE);
    return 0;
}

static void er_a64_reap_observe(struct task_struct *prev)
{
    if (!prev || prev->state != TASK_ZOMBIE)
        return;
    int32_t ppid = __atomic_load_n(&g_ex_parent_pid, __ATOMIC_ACQUIRE);
    if (ppid > 0 && (int32_t)prev->pid == ppid) {
        __atomic_store_n(&g_ex_parent_status, (uint64_t)prev->exit_code,
                         __ATOMIC_RELEASE);
        __atomic_store_n(&g_ex_parent_reaped, 1, __ATOMIC_RELEASE);
    }
}

static int run_a64_catalog_retire_test(void)
{
    const struct aarch64_user_elf_source catalog[2] = {
        {
            .bytes = _binary_aarch64_user_exec_main_elf_start,
            .size  = (size_t)(_binary_aarch64_user_exec_main_elf_end -
                              _binary_aarch64_user_exec_main_elf_start),
            .path  = "/bin/exec_main",
        },
        {
            .bytes = _binary_aarch64_user_exec_child_elf_start,
            .size  = (size_t)(_binary_aarch64_user_exec_child_elf_end -
                              _binary_aarch64_user_exec_child_elf_start),
            .path  = "/bin/exec_child",
        },
    };

    __atomic_store_n(&g_cat_child_pid, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_cat_old_root, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_cat_new_root, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_prepare_paused, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_prepare_release, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_exit_paused, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_exit_release, 0, __ATOMIC_RELEASE);

    uint64_t alloc_before = pmm_probe_4k_allocated_count();
    aarch64_sched_observer_begin(0, ER_OBS_GEN);
    uint64_t stack_rel_before =
        aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_STACK);
    uint64_t thread_rel_before =
        aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_THREAD);

    rec_reset();
    __atomic_store_n(&g_cat_armed, 1, __ATOMIC_RELEASE);

    int rc = 1;
    mm_t *old_mm = NULL;
    mm_t *new_mm = NULL;

    int parent_pid = aarch64_user_task_spawn_on_cpu(catalog, 2, 0, ER_CAT_NAME, 1);
    if (parent_pid < 0) {
        log_err("[exec_retire] a64 spawn failed (%d)\n", parent_pid);
        goto out;
    }

    if (!wait_flag(&g_prepare_paused)) {
        log_err("[exec_retire] a64 prepare pause timeout\n");
        goto out;
    }

    int32_t cpid = __atomic_load_n(&g_cat_child_pid, __ATOMIC_ACQUIRE);
    uintptr_t old_root = __atomic_load_n(&g_cat_old_root, __ATOMIC_ACQUIRE);
    uintptr_t obs_pgdir = 0;
    if (!check_task_tuple(cpid, ER_CAT_NAME, &obs_pgdir) ||
        obs_pgdir != old_root) {
        log_err("[exec_retire] a64 pre-exec tuple mismatch\n");
        __atomic_store_n(&g_prepare_release, 1, __ATOMIC_RELEASE);
        goto out;
    }

    old_mm = task_mm_get_by_pid(cpid);
    if (!old_mm || (uintptr_t)old_mm->pgdir != old_root) {
        log_err("[exec_retire] a64 old_mm pin failed\n");
        __atomic_store_n(&g_prepare_release, 1, __ATOMIC_RELEASE);
        goto out;
    }
    __atomic_store_n(&g_prepare_release, 1, __ATOMIC_RELEASE);

    if (!wait_flag(&g_exit_paused)) {
        log_err("[exec_retire] a64 exit pause timeout\n");
        goto out;
    }

    uintptr_t new_root = __atomic_load_n(&g_cat_new_root, __ATOMIC_ACQUIRE);
    struct exec_retire_rec sw = { 0 };
    if (!rec_find(cpid, EXEC_SWITCH, old_root, &sw) ||
        sw.active_root != new_root || new_root == old_root) {
        log_err("[exec_retire] a64 EXEC_SWITCH mismatch\n");
        __atomic_store_n(&g_exit_release, 1, __ATOMIC_RELEASE);
        goto out;
    }
    if (rec_count(cpid, OWNER_PUT, old_root) != 1 ||
        rec_count(-1, FINAL_RELEASE, old_root) != 0) {
        log_err("[exec_retire] a64 old_root prematurely released or missing OWNER_PUT\n");
        __atomic_store_n(&g_exit_release, 1, __ATOMIC_RELEASE);
        goto out;
    }
    if (!check_task_tuple(cpid, "exec_child", &obs_pgdir) ||
        obs_pgdir != new_root) {
        log_err("[exec_retire] a64 post-exec tuple mismatch\n");
        __atomic_store_n(&g_exit_release, 1, __ATOMIC_RELEASE);
        goto out;
    }

    mm_put(old_mm);
    old_mm = NULL;
    if (rec_count(-1, FINAL_RELEASE, old_root) != 1) {
        log_err("[exec_retire] a64 old_root FINAL_RELEASE != 1\n");
        __atomic_store_n(&g_exit_release, 1, __ATOMIC_RELEASE);
        goto out;
    }

    new_mm = task_mm_get_by_pid(cpid);
    if (!new_mm || (uintptr_t)new_mm->pgdir != new_root) {
        log_err("[exec_retire] a64 new_mm pin failed\n");
        __atomic_store_n(&g_exit_release, 1, __ATOMIC_RELEASE);
        goto out;
    }
    __atomic_store_n(&g_exit_release, 1, __ATOMIC_RELEASE);

    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (jiffies < deadline) {
        if (rec_count(cpid, EXIT_SWITCH, new_root) >= 1 &&
            rec_count(cpid, OWNER_PUT, new_root) >= 1)
            break;
        kthread_yield();
    }
    struct exec_retire_rec exw = { 0 };
    if (!rec_find(cpid, EXIT_SWITCH, new_root, &exw) ||
        exw.active_root == new_root ||
        rec_count(cpid, OWNER_PUT, new_root) != 1 ||
        rec_count(-1, FINAL_RELEASE, new_root) != 0) {
        log_err("[exec_retire] a64 exit retirement check failed\n");
        goto out;
    }

    mm_put(new_mm);
    new_mm = NULL;
    if (rec_count(-1, FINAL_RELEASE, new_root) != 1) {
        log_err("[exec_retire] a64 new_root FINAL_RELEASE != 1\n");
        goto out;
    }

    deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (jiffies < deadline) {
        uint64_t s_rel =
            aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_STACK) -
            stack_rel_before;
        uint64_t t_rel =
            aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_THREAD) -
            thread_rel_before;
        if (s_rel == 2 && t_rel == 2)
            break;
        kthread_yield();
    }

    if (aarch64_pt_published_root_count() != 1 ||
        pmm_probe_4k_allocated_count() != alloc_before) {
        log_err("[exec_retire] a64 leak after catalog test\n");
        goto out;
    }

    rc = 0;

out:
    if (old_mm) mm_put(old_mm);
    if (new_mm) mm_put(new_mm);
    __atomic_store_n(&g_prepare_release, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_exit_release, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_cat_armed, 0, __ATOMIC_RELEASE);
    rec_disarm();
    (void)aarch64_sched_observer_end(0, ER_OBS_GEN);
    return rc;
}

static int run_a64_vm_edit_active_test(void)
{
    const struct aarch64_user_elf_source cat = {
        .bytes = _binary_aarch64_user_vm_normal_elf_start,
        .size  = (size_t)(_binary_aarch64_user_vm_normal_elf_end -
                          _binary_aarch64_user_vm_normal_elf_start),
        .path  = "/bin/vm_normal",
    };

    __atomic_store_n(&g_vm_active_paused, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_vm_active_release, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_vm_done_paused, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_vm_done_release, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_vm_pid, 0, __ATOMIC_RELEASE);

    uint64_t alloc_before = pmm_probe_4k_allocated_count();
    aarch64_sched_observer_begin(0, ER_OBS_GEN + 1U);
    uint64_t stack_rel_before =
        aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_STACK);
    uint64_t thread_rel_before =
        aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_THREAD);

    __atomic_store_n(&g_vm_active_armed, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_vm_done_armed, 1, __ATOMIC_RELEASE);

    int rc = 1;
    int pid = aarch64_user_task_spawn_on_cpu(&cat, 1, 0, "vm_edit_probe", 1);
    if (pid < 0) {
        log_err("[exec_retire] a64 vm_normal spawn failed (%d)\n", pid);
        goto out;
    }
    __atomic_store_n(&g_vm_pid, (int32_t)pid, __ATOMIC_RELEASE);

    if (!wait_flag(&g_vm_active_paused)) {
        log_err("[exec_retire] a64 vm_edit active pause timeout\n");
        goto out;
    }

    static char maps_buf[1024];
    int mrc = procfs_generate_maps(pid, maps_buf, sizeof(maps_buf));
    __atomic_store_n(&g_vm_active_release, 1, __ATOMIC_RELEASE);
    if (mrc != -EAGAIN) {
        log_err("[exec_retire] expected -EAGAIN during active edit, got %d\n", mrc);
        goto out;
    }

    if (!wait_flag(&g_vm_done_paused)) {
        log_err("[exec_retire] a64 vm_edit done pause timeout\n");
        goto out;
    }

    mrc = procfs_generate_maps(pid, maps_buf, sizeof(maps_buf));
    __atomic_store_n(&g_vm_done_release, 1, __ATOMIC_RELEASE);
    if (mrc <= 0 || !strstr(maps_buf, "000040000000-")) {
        log_err("[exec_retire] expected committed VMA after edit end, mrc=%d\n", mrc);
        goto out;
    }

    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (jiffies < deadline) {
        uint64_t s_rel =
            aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_STACK) -
            stack_rel_before;
        uint64_t t_rel =
            aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_THREAD) -
            thread_rel_before;
        if (s_rel == 1 && t_rel == 1)
            break;
        kthread_yield();
    }

    if (aarch64_pt_published_root_count() != 1 ||
        pmm_probe_4k_allocated_count() != alloc_before) {
        log_err("[exec_retire] a64 leak after vm_edit test\n");
        goto out;
    }

    rc = 0;

out:
    __atomic_store_n(&g_vm_active_armed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_vm_done_armed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_vm_active_release, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_vm_done_release, 1, __ATOMIC_RELEASE);
    (void)aarch64_sched_observer_end(0, ER_OBS_GEN + 1U);
    return rc;
}

static int run_a64_exit_retire_test(void)
{
    if (cpu_id() != 0U) {
        log_err("[exec_retire] a64 smp exit observer not on CPU0\n");
        return -1;
    }

    const struct aarch64_user_elf_source catalog[1] = {
        {
            .bytes = _binary_aarch64_exit_retire_elf_start,
            .size  = (size_t)(_binary_aarch64_exit_retire_elf_end -
                              _binary_aarch64_exit_retire_elf_start),
            .path  = "/bin/exit_retire",
        },
    };

    __atomic_store_n(&g_ex_armed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_child_pid, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_child_birth_id, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_old_root, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_exit_cpu, UINT32_MAX, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_paused, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_release, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_wait_paused, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_wait_release, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_armed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_round, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_ack_round, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_stop, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_helper_done, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_done, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_ok, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_ttbr0, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_t0, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_t1, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_fork_cpu_bad, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_identity_bad, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_parent_pid, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_parent_reaped, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_parent_status, 0, __ATOMIC_RELEASE);

    uint64_t alloc_before = pmm_probe_4k_allocated_count();
    aarch64_sched_observer_begin(0, ER_OBS_GEN + 2U);
    uint64_t stack_rel_before =
        aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_STACK);
    uint64_t thread_rel_before =
        aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_THREAD);

    aarch64_sched_set_reap_observer(er_a64_reap_observe);
    rec_reset();

    int rc = 1;
    mm_t *pinned_old = NULL;
    struct er_proc_handle *pre_maps_h = NULL;
    int helper_pid = -1;
    int parent_pid = -1;
    uint64_t kernel_root = aarch64_user_kernel_root_pa();

    helper_pid = kernel_thread_on_cpu(a64_detach_helper_fn, 0, 1);
    if (helper_pid < 0) {
        log_err("[exec_retire] a64 helper spawn failed (%d)\n", helper_pid);
        goto out;
    }

    __atomic_store_n(&g_ex_detach_armed, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_armed, 1, __ATOMIC_RELEASE);

    parent_pid = aarch64_user_task_spawn_on_cpu(catalog, 1, 0,
                                                ER_EXIT_PARENT_COMM, 1);
    if (parent_pid < 0) {
        log_err("[exec_retire] a64 exit_retire spawn failed (%d)\n", parent_pid);
        goto out;
    }
    __atomic_store_n(&g_ex_parent_pid, (int32_t)parent_pid, __ATOMIC_RELEASE);

    if (!wait_flag(&g_ex_paused)) {
        log_err("[exec_retire] a64 smp exit pause timeout\n");
        goto out;
    }

    if (__atomic_load_n(&g_ex_fork_cpu_bad, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_ex_identity_bad, __ATOMIC_ACQUIRE)) {
        log_err("[exec_retire] a64 fork_cpu or identity mismatch\n");
        goto out;
    }

    int32_t cpid = __atomic_load_n(&g_ex_child_pid, __ATOMIC_ACQUIRE);
    uint64_t cbirth = __atomic_load_n(&g_ex_child_birth_id, __ATOMIC_ACQUIRE);
    uintptr_t old_root = __atomic_load_n(&g_ex_old_root, __ATOMIC_ACQUIRE);
    if (cpid <= 0 || cbirth == 0 || old_root == 0 ||
        __atomic_load_n(&g_ex_exit_cpu, __ATOMIC_ACQUIRE) != 1U) {
        log_err("[exec_retire] a64 bad captured child state\n");
        goto out;
    }

    uintptr_t obs_pgdir = 0;
    uint64_t obs_birth = 0;
    if (!er_capture_target_tuple(cpid, ER_EXIT_PARENT_COMM, 1U,
                                 &obs_pgdir, &obs_birth) ||
        obs_pgdir != old_root || obs_birth != cbirth) {
        log_err("[exec_retire] a64 child tuple mismatch\n");
        goto out;
    }

    bool child_pin_ok = false;
    {
        uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
        list_t *pos = init_task_union.task.list.next;
        while (pos != &init_task_union.task.list) {
            task_t *t = container_of(pos, task_t, list);
            if ((int32_t)t->pid == cpid) {
                child_pin_ok = (t->parent && (int)t->parent->pid == parent_pid &&
                                cpumask_test(1U, &t->allowed_cpus) &&
                                !cpumask_test(0U, &t->allowed_cpus));
                break;
            }
            pos = task_list_next(pos);
        }
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
    }
    if (!child_pin_ok) {
        log_err("[exec_retire] a64 child not pinned to CPU1 or bad parent\n");
        goto out;
    }

    pinned_old = task_mm_get_by_pid(cpid);
    if (!pinned_old || (uintptr_t)pinned_old->pgdir != old_root) {
        log_err("[exec_retire] a64 smp old_mm pin failed\n");
        goto out;
    }

    size_t pre_maps_len = 0;
    int mrc = er_proc_open(PROCFS_TYPE_MAPS, cpid, &pre_maps_h);
    if (mrc != 0 ||
        er_proc_read_all(pre_maps_h, g_snap_pre_maps,
                         sizeof(g_snap_pre_maps), &pre_maps_len) != 0 ||
        pre_maps_len == 0) {
        log_err("[exec_retire] a64 pre-exit maps snapshot failed rc=%d len=%lu\n",
                mrc, (unsigned long)pre_maps_len);
        goto out;
    }

    __atomic_store_n(&g_ex_release, 1, __ATOMIC_RELEASE);

    if (!wait_flag(&g_ex_detach_done) ||
        !__atomic_load_n(&g_ex_detach_ok, __ATOMIC_ACQUIRE)) {
        log_err("[exec_retire] a64 mid-exit switch check failed ttbr0=%lx kroot=%lx t0=%lx t1=%lx\n",
                (unsigned long)__atomic_load_n(&g_ex_detach_ttbr0, __ATOMIC_ACQUIRE),
                (unsigned long)kernel_root,
                (unsigned long)__atomic_load_n(&g_ex_detach_t0, __ATOMIC_ACQUIRE),
                (unsigned long)__atomic_load_n(&g_ex_detach_t1, __ATOMIC_ACQUIRE));
        goto out;
    }

    struct exec_retire_rec exw = { 0 };
    if (!er_wait_record(cpid, EXIT_SWITCH, old_root, &exw) ||
        exw.cpu != 1U ||
        exw.active_root == 0 ||
        exw.active_root == old_root ||
        exw.active_root != kernel_root) {
        log_err("[exec_retire] a64 smp EXIT_SWITCH mismatch cpu=%u act=%lx kroot=%lx old=%lx\n",
                exw.cpu, (unsigned long)exw.active_root,
                (unsigned long)kernel_root, (unsigned long)old_root);
        goto out;
    }

    if (!er_wait_record(cpid, OWNER_PUT, old_root, NULL) ||
        rec_count(cpid, OWNER_PUT, old_root) != 1U) {
        log_err("[exec_retire] a64 smp missing OWNER_PUT\n");
        goto out;
    }

    if (!er_wait_zombie_off_cpu(cpid, cbirth)) {
        log_err("[exec_retire] a64 smp zombie off-CPU timeout\n");
        goto out;
    }

    if (!er_verify_retired_snapshots(cpid, cbirth, ER_EXIT_PARENT_COMM,
                                     old_root, pre_maps_h, pre_maps_len)) {
        goto out;
    }

    __atomic_store_n(&g_ex_wait_release, 1, __ATOMIC_RELEASE);

    if (!er_verify_reaped_and_release(cpid, cbirth, old_root, &pinned_old))
        goto out;

    __atomic_store_n(&g_ex_detach_stop, 1, __ATOMIC_RELEASE);
    if (!wait_flag(&g_ex_detach_helper_done)) {
        log_err("[exec_retire] a64 helper exit timeout\n");
        goto out;
    }

    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (jiffies < deadline) {
        uint64_t s_rel =
            aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_STACK) -
            stack_rel_before;
        uint64_t t_rel =
            aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_THREAD) -
            thread_rel_before;
        if (s_rel == 3 && t_rel == 3)
            break;
        kthread_yield();
    }

    if (__atomic_load_n(&g_ex_fork_cpu_bad, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_ex_identity_bad, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&g_ex_parent_reaped, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_ex_parent_status, __ATOMIC_ACQUIRE) != 0 ||
        aarch64_pt_published_root_count() != 1 ||
        pmm_probe_4k_allocated_count() != alloc_before) {
        log_err("[exec_retire] a64 smp cleanup/parent/leak mismatch\n");
        goto out;
    }

    rc = 0;

out:
    er_proc_close(&pre_maps_h);
    if (pinned_old)
        mm_put(pinned_old);
    __atomic_store_n(&g_ex_release, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_wait_release, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_detach_stop, 1, __ATOMIC_RELEASE);
    if (helper_pid >= 0)
        (void)wait_flag(&g_ex_detach_helper_done);
    if (rc != 0) {
        uint64_t expected_rel = (helper_pid >= 0 ? 1ULL : 0ULL) +
                                (parent_pid >= 0 ? 1ULL : 0ULL) +
                                (__atomic_load_n(&g_ex_child_pid, __ATOMIC_ACQUIRE) > 0 ? 1ULL : 0ULL);
        uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
        while (jiffies < deadline) {
            uint64_t s_rel =
                aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_STACK) -
                stack_rel_before;
            uint64_t t_rel =
                aarch64_sched_observer_released(AARCH64_SCHED_RESOURCE_THREAD) -
                thread_rel_before;
            if (s_rel >= expected_rel && t_rel >= expected_rel)
                break;
            kthread_yield();
        }
    }
    __atomic_store_n(&g_ex_detach_armed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ex_armed, 0, __ATOMIC_RELEASE);
    aarch64_sched_set_reap_observer(NULL);
    rec_disarm();
    if (aarch64_sched_observer_end(0, ER_OBS_GEN + 2U) != 0 && rc == 0) {
        log_err("[exec_retire] a64 smp observer_end failed\n");
        rc = -1;
    }
    return rc;
}

static volatile bool g_er_a64_done;
static volatile int g_er_a64_rc;

static uint64_t er_a64_worker(uint64_t arg)
{
    (void)arg;
    int rc = 0;
    if (run_a64_catalog_retire_test() != 0)
        rc = -1;
    else if (run_a64_vm_edit_active_test() != 0)
        rc = -1;
    else if (num_cpus >= 2U && run_a64_exit_retire_test() != 0)
        rc = -1;
    g_er_a64_rc = rc;
    __atomic_store_n(&g_er_a64_done, true, __ATOMIC_RELEASE);
    return (uint64_t)rc;
}

int test_exec_retire(void)
{
    /* Run on a real PF_KTHREAD rather than rq->idle so kthread_yield()
     * in paused user tasks schedules the observer promptly. */
    __atomic_store_n(&g_er_a64_done, false, __ATOMIC_RELEASE);
    g_er_a64_rc = -1;
    kernel_thread_on_cpu(er_a64_worker, 0, 0);

    uint64_t deadline = jiffies + 8000;
    while (!__atomic_load_n(&g_er_a64_done, __ATOMIC_ACQUIRE) &&
           jiffies < deadline)
        kthread_yield();

    return __atomic_load_n(&g_er_a64_done, __ATOMIC_ACQUIRE) ? g_er_a64_rc : -1;
}

#else

void exec_retire_test_after_detach(task_t *tsk)
{
    (void)tsk;
}

void exec_retire_test_before_wait(task_t *waiter, int64_t pid)
{
    (void)waiter;
    (void)pid;
}

int exec_retire_test_fork_cpu(task_t *parent, cpumask_t *allowed, int selected)
{
    (void)parent;
    (void)allowed;
    return selected;
}

int test_exec_retire(void)
{
    return 0;
}

#endif

#endif /* OS01_SELFTEST */

#include <selftest/ktest.h>
#if defined(OS01_SELFTEST) && !defined(__aarch64__)
KTEST_CASE_EX(proc, exec_retire, KTEST_PHASE_POST_SMP, KTEST_FLAG_X86_ONLY,
              test_exec_retire);
#elif defined(__aarch64__) && defined(OS01_SELFTEST) && !defined(AARCH64_AP_SCHED_WAKE_TEST) && !defined(AARCH64_AP_SCHED_TEST_AP) && !defined(AARCH64_SCHED_TICK_TEST) && !defined(AARCH64_USER_RUNTIME_TEST) && AARCH64_EL0_TEST
KTEST_CASE_EX(proc, exec_retire, KTEST_PHASE_POST_SMP,
              KTEST_FLAG_AARCH64_ONLY | KTEST_FLAG_LATE_HOOK, NULL);
#endif
