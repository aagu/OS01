#ifdef OS01_SELFTEST

#include <selftest/exec.h>
#include <selftest/process_exit.h>
#include <kernel.h>
#include <core/printk.h>
#include <log/log.h>
#include <sched/task.h>
#include <sched/internal.h>
#include <sched/exec.h>
#include <memory/mm.h>
#include <memory/pmm.h>
#include <arch/spinlock.h>
#include <arch/irq.h>
#include <percpu/percpu.h>
#include <time/timer.h>
#include <errno.h>
#include <string.h>

#define EXEC_RETIRE_MAX_EVENTS 64
#define EXEC_RETIRE_WAIT_TICKS 500U

struct exec_retire_rec {
    int32_t pid;
    uint32_t cpu;
    enum exec_retire_event event;
    uintptr_t old_root;
    uintptr_t active_root;
};

static spinlock_T g_rec_lock = { 1L };
static bool g_rec_armed;
static struct exec_retire_rec g_recs[EXEC_RETIRE_MAX_EVENTS];
static unsigned g_rec_count;

static void rec_reset(void)
{
    uint64_t flags = spin_lock_irqsave(&g_rec_lock);
    g_rec_count = 0;
    memset(g_recs, 0, sizeof(g_recs));
    g_rec_armed = true;
    spin_unlock_irqrestore(&g_rec_lock, flags);
}

static void rec_disarm(void)
{
    uint64_t flags = spin_lock_irqsave(&g_rec_lock);
    g_rec_armed = false;
    spin_unlock_irqrestore(&g_rec_lock, flags);
}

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
    }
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

static bool check_task_tuple(int32_t pid, const char *want_comm,
                             uintptr_t *out_pgdir)
{
    bool ok = false;
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    list_t *pos = init_task_union.task.list.next;
    while (pos != &init_task_union.task.list) {
        task_t *t = container_of(pos, task_t, list);
        if ((int32_t)t->pid == pid) {
            if (t->mm && strcmp(t->comm, want_comm) == 0) {
                if (out_pgdir)
                    *out_pgdir = (uintptr_t)t->mm->pgdir;
                ok = true;
            }
            break;
        }
        pos = task_list_next(pos);
    }
    spin_unlock_irqrestore(&task_list_lock, flags);
    return ok;
}

#if !defined(__aarch64__)

#include <fs/vfs.h>
#include <fs/file.h>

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

    mm_put(pinned_old);
    pinned_old = NULL;
    if (rec_count(-1, FINAL_RELEASE, old_root) != 1) {
        serial_printk("[selftest] exec_retire(%s): FINAL_RELEASE != 1 after mm_put\n",
                      mode);
        goto out;
    }

    rc = 0;
out:
    if (pinned_old)
        mm_put(pinned_old);
    rec_disarm();
    er_cleanup_files();
    return rc;
}

int test_exec_retire(void)
{
    if (run_x86_retire_subtest(true) != 0)
        return -1;
    if (run_x86_retire_subtest(false) != 0)
        return -1;
    return 0;
}

#elif defined(__aarch64__) && AARCH64_EL0_TEST

#include <arch/aarch64/user_task.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/vmm_gate.h>
#include <fs/procfs.h>
#include <selftest/aarch64_scheduler.h>
#include <selftest/aarch64_sched_observer.h>
#include <selftest/aarch64_user_task.h>

extern const uint8_t _binary_aarch64_user_exec_main_elf_start[];
extern const uint8_t _binary_aarch64_user_exec_main_elf_end[];
extern const uint8_t _binary_aarch64_user_exec_child_elf_start[];
extern const uint8_t _binary_aarch64_user_exec_child_elf_end[];
extern const char _binary_aarch64_user_vm_normal_elf_start[];
extern const char _binary_aarch64_user_vm_normal_elf_end[];

#define ER_CAT_NAME "exec_retire_cat"
#define ER_OBS_GEN  0x4d14U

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

static void bounded_pause(volatile int *paused_flag, volatile int *release_flag)
{
    arch_irq_state_t irq = arch_local_irq_save();
    arch_local_irq_enable();
    __atomic_store_n(paused_flag, 1, __ATOMIC_RELEASE);
    uint64_t deadline = jiffies + EXEC_RETIRE_WAIT_TICKS;
    while (!__atomic_load_n(release_flag, __ATOMIC_ACQUIRE) &&
           jiffies < deadline)
        kthread_yield();
    arch_local_irq_restore(irq);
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

int test_exec_retire(void)
{
    if (run_a64_catalog_retire_test() != 0)
        return -1;
    if (run_a64_vm_edit_active_test() != 0)
        return -1;
    return 0;
}

#else

int test_exec_retire(void)
{
    return 0;
}

#endif

#endif /* OS01_SELFTEST */
