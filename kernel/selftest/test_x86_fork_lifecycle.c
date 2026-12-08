/* kernel/selftest/test_x86_fork_lifecycle.c — x86_64 fork fault-injection
 * and concurrent-truncate selftests (OS01_SELFTEST only).
 */

#if defined(OS01_SELFTEST) && !defined(__aarch64__)

#include <selftest/x86_fork_lifecycle.h>
#include <selftest/fork.h>
#include <selftest/process_exit.h>
#include <kernel.h>
#include <core/printk.h>
#include <log/log.h>
#include <sched/task.h>
#include <fs/vfs.h>
#include <fs/file.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/vmm.h>
#include <memory/vma.h>
#include <memory/vm_area.h>
#include <memory/user_stack.h>
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/pte.h>
#include <arch/irq.h>
#include <percpu/percpu.h>
#include <lib/cpumask.h>
#include <time/timer.h>
#include <errno.h>
#include <string.h>

#define PROBE_BIN_PATH    "/bin/x86_fork_probe"
#define PROBE_META_MAGIC  0x58383646U /* 'X86F' */
#define FORK_WAIT_TICKS   500U        /* 5 seconds at 100 Hz */

#define PATH_META         "/tmp/x86_fork_meta"
#define PATH_READY        "/tmp/x86_fork_ready"
#define PATH_GO           "/tmp/x86_fork_go"
#define PATH_PARENT_READY "/tmp/x86_fork_parent_ready"
#define PATH_CHILD_READY  "/tmp/x86_fork_child_ready"
#define PATH_TRUNC_DONE   "/tmp/x86_fork_trunc_done"
#define PATH_DONE         "/tmp/x86_fork_done"
#define PATH_DETAIL       "/tmp/x86_fork_detail"
#define PATH_DETAIL_CHILD "/tmp/x86_fork_detail_child"
#define PATH_SHARED_RB    "/tmp/x86_fork_shared_rb"
#define PATH_TRUNC_FILE   "/tmp/x86_fork_trunc_file"

struct x86_fork_probe_meta {
    uint32_t magic;
    int32_t  pid;
    uint64_t stack_va;
    uint64_t elf_data_va;
    uint64_t prot_none_va;
    uint64_t fb_va;
    uint64_t shared_va0;
    uint64_t shared_va1;
    uint64_t existing_cow_va0;
    uint64_t existing_cow_va1;
    uint64_t first_cow_va0;
    uint64_t first_cow_va1;
};

struct page_baseline {
    bool     present;
    uint64_t pte;
    uint64_t pa;
    uint16_t cow_refs;
};

static struct {
    bool armed;
    bool is_truncate;
    bool publish_first;
    bool is_snapshot_first;
    bool snapshot_stash;
    pid_t target_parent_pid;
    pid_t observed_child_pid;
    enum sched_fork_test_point point;
    unsigned nth;
    int64_t expected_ret;
    unsigned parent_cpu;
    bool syscall_return_seen;
    bool kernel_check_ok;
    struct x86_fork_probe_meta meta;

    struct page_baseline base_existing[2];
    struct page_baseline base_first[2];
    struct page_baseline base_prot_none;
    struct page_baseline base_elf_data;
    struct page_baseline base_fb;
    struct page_baseline base_shared[2];
    struct page_baseline base_stack[2];
    uint64_t stack_va0;
    uint64_t stack_va1;
    bool stack_baseline_ok;
    int base_files_ref;
} g_ctx;

static uint64_t pte_4k_pa(uint64_t pte)
{
    return pte & 0x000FFFFFFFFFF000ULL;
}

static bool snapshot_4k_page(mm_t *mm, uint64_t va, struct page_baseline *out)
{
    memset(out, 0, sizeof(*out));
    if (!mm || !mm->pgdir || !va)
        return false;
    uint64_t flags = spin_lock_irqsave(&mm->lock);
    uint64_t *root = (uint64_t *)Phy_To_Virt((uint64_t)mm->pgdir);
    uint64_t *pte = vmm_pt_walk(root, va, 0, 0);
    if (pte && (*pte & (PAGE_VALID | PAGE_PROTNONE))) {
        out->present = true;
        out->pte = *pte;
        out->pa = pte_4k_pa(*pte);
        out->cow_refs = page_cow_refs(out->pa);
    }
    spin_unlock_irqrestore(&mm->lock, flags);
    return out->present;
}

static bool verify_4k_baseline(mm_t *mm, uint64_t va,
                               const struct page_baseline *base,
                               const char *label)
{
    if (!va)
        return true;
    struct page_baseline cur;
    snapshot_4k_page(mm, va, &cur);
    if (cur.present != base->present || cur.pte != base->pte ||
        cur.pa != base->pa || cur.cow_refs != base->cow_refs) {
        serial_printk("[selftest] x86_fork: %s mismatch: "
                      "cur(pres=%d pte=0x%llx pa=0x%llx refs=%u) != "
                      "base(pres=%d pte=0x%llx pa=0x%llx refs=%u)\n",
                      label,
                      (int)cur.present, (unsigned long long)cur.pte,
                      (unsigned long long)cur.pa, (unsigned)cur.cow_refs,
                      (int)base->present, (unsigned long long)base->pte,
                      (unsigned long long)base->pa, (unsigned)base->cow_refs);
        return false;
    }
    return true;
}

/* ── Product-stack commit snapshot (arch_fork_commit_child) ────
 *
 * The child is still unpublished at commit time, so the first and
 * last stack leaf are observed here and nowhere later: once the child
 * runs in user mode it may privatize its own stack top. */
static struct sched_fork_x86_stack_obs g_stack_obs;

void sched_fork_test_x86_arm_stack_watch(pid_t parent_pid)
{
    memset(&g_stack_obs, 0, sizeof(g_stack_obs));
    g_stack_obs.parent_pid = parent_pid;
    __atomic_store_n(&g_stack_obs.armed, true, __ATOMIC_RELEASE);
}

void sched_fork_test_x86_disarm_stack(struct sched_fork_x86_stack_obs *out)
{
    __atomic_store_n(&g_stack_obs.armed, false, __ATOMIC_RELEASE);
    if (out)
        *out = g_stack_obs;
}

void x86_fork_test_snapshot_child_stack(struct mm_struct *child_mm,
                                         pid_t parent_pid)
{
    if (!__atomic_load_n(&g_stack_obs.armed, __ATOMIC_ACQUIRE))
        return;
    if (parent_pid != g_stack_obs.parent_pid)
        return;
    if (!child_mm || !child_mm->pgdir)
        return;

    g_stack_obs.captured = true;
    uint64_t *root = (uint64_t *)Phy_To_Virt((uint64_t)child_mm->pgdir);

    vma_t *sv = NULL;
    for (list_t *pos = child_mm->vma_list.next; pos != &child_mm->vma_list;
         pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_flags & VMA_STACK) {
            sv = v;
            break;
        }
    }
    if (!sv)
        return;

    g_stack_obs.stack_vma_found = true;
    g_stack_obs.vma_start = sv->vm_start;
    g_stack_obs.vma_end = sv->vm_end;
    g_stack_obs.vma_flags = sv->vm_flags;
    g_stack_obs.pages = (sv->vm_end - sv->vm_start) >> PAGE_4K_SHIFT;

    uint64_t vas[2] = { sv->vm_start, sv->vm_end - PAGE_4K_SIZE };
    for (int i = 0; i < 2; i++) {
        struct sched_fork_x86_stack_slot_obs *s = &g_stack_obs.slots[i];
        s->va = vas[i];
        vma_t *at = vm_area_lookup(child_mm, vas[i]);
        s->vma_found = (at != NULL);
        s->vma_flags = at ? at->vm_flags : 0;
        s->huge_2m = x86_vmm_has_2m(root, vas[i]);
        uint64_t *pte = vmm_pt_walk(root, vas[i], 0, 0);
        s->pte = pte ? *pte : 0;
        s->present = (s->pte & (PAGE_VALID | PAGE_PROTNONE)) != 0;
        s->pa = s->present ? x86_pte_4k_pa(s->pte) : 0;
        s->cow = (s->pte & PAGE_COW) != 0;
        s->writable = (s->pte & PAGE_WRITE) != 0;
        s->cow_refs = s->present ? page_cow_refs(s->pa) : 0;
    }
}

static bool find_stack_vma(mm_t *mm, uint64_t *va0, uint64_t *va1)
{
    if (!mm)
        return false;
    for (list_t *pos = mm->vma_list.next; pos != &mm->vma_list;
         pos = pos->next) {
        vma_t *v = container_of(pos, vma_t, list);
        if (v->vm_flags & VMA_STACK) {
            *va0 = v->vm_start;
            *va1 = v->vm_end - PAGE_4K_SIZE;
            return true;
        }
    }
    return false;
}

static bool check_stack_commit_snapshot(
    const struct sched_fork_x86_stack_obs *sobs)
{
    if (!g_ctx.stack_baseline_ok) {
        serial_printk("[selftest] x86_fork: no parent stack baseline\n");
        return false;
    }
    if (!sobs->captured || !sobs->stack_vma_found) {
        serial_printk("[selftest] x86_fork: commit stack snapshot missing "
                      "(cap=%d vma=%d)\n",
                      (int)sobs->captured, (int)sobs->stack_vma_found);
        return false;
    }
    if (!(sobs->vma_flags & VMA_STACK) ||
        sobs->pages != USER_PRODUCT_STACK_PAGES) {
        serial_printk("[selftest] x86_fork: child stack VMA flags=0x%llx "
                      "pages=%llu\n",
                      (unsigned long long)sobs->vma_flags,
                      (unsigned long long)sobs->pages);
        return false;
    }
    if (sobs->vma_start != g_ctx.stack_va0 ||
        sobs->vma_end != g_ctx.stack_va1 + PAGE_4K_SIZE) {
        serial_printk("[selftest] x86_fork: child stack VMA range mismatch\n");
        return false;
    }

    for (int i = 0; i < 2; i++) {
        const struct sched_fork_x86_stack_slot_obs *s = &sobs->slots[i];
        if (!s->present || s->huge_2m) {
            serial_printk("[selftest] x86_fork: stack[%d] not a resident 4K "
                          "leaf (present=%d huge=%d)\n",
                          i, (int)s->present, (int)s->huge_2m);
            return false;
        }
        if (!s->vma_found || !(s->vma_flags & VMA_STACK)) {
            serial_printk("[selftest] x86_fork: stack[%d] same-VA VMA missing\n",
                          i);
            return false;
        }
        if (!s->cow || s->writable) {
            serial_printk("[selftest] x86_fork: stack[%d] not COW read-only "
                          "(pte=0x%llx)\n", i,
                          (unsigned long long)s->pte);
            return false;
        }
        if (s->pa != g_ctx.base_stack[i].pa) {
            serial_printk("[selftest] x86_fork: stack[%d] PA 0x%llx != parent "
                          "0x%llx\n", i, (unsigned long long)s->pa,
                          (unsigned long long)g_ctx.base_stack[i].pa);
            return false;
        }
        if (s->cow_refs != 2) {
            serial_printk("[selftest] x86_fork: stack[%d] refs=%u (want 2)\n",
                          i, (unsigned)s->cow_refs);
            return false;
        }
    }
    return true;
}

static task_t *find_task_locked(pid_t pid)
{
    list_t *pos = init_task_union.task.list.next;
    while (pos != &init_task_union.task.list) {
        task_t *t = container_of(pos, task_t, list);
        if (t->pid == pid)
            return t;
        pos = task_list_next(pos);
    }
    return NULL;
}

static bool check_task_pte_empty(pid_t pid, uint64_t va)
{
    bool empty = false;
    uint64_t tflags = spin_lock_irqsave(&task_list_lock);
    task_t *t = find_task_locked(pid);
    if (t && t->mm && t->mm->pgdir) {
        uint64_t mflags = spin_lock_irqsave(&t->mm->lock);
        uint64_t *root = (uint64_t *)Phy_To_Virt((uint64_t)t->mm->pgdir);
        uint64_t *pte = vmm_pt_walk(root, va, 0, 0);
        empty = (!pte || (*pte & (PAGE_VALID | PAGE_PROTNONE)) == 0);
        spin_unlock_irqrestore(&t->mm->lock, mflags);
    }
    spin_unlock_irqrestore(&task_list_lock, tflags);
    return empty;
}

void x86_fork_lifecycle_on_syscall_enter(void)
{
    if (!__atomic_load_n(&g_ctx.armed, __ATOMIC_ACQUIRE))
        return;
    if (!current || current->pid != g_ctx.target_parent_pid)
        return;

    __atomic_store_n(&g_ctx.parent_cpu, cpu_id(), __ATOMIC_RELEASE);

    if (g_ctx.is_truncate) {
        snapshot_4k_page(current->mm, g_ctx.meta.shared_va0, &g_ctx.base_shared[0]);
        snapshot_4k_page(current->mm, g_ctx.meta.shared_va1, &g_ctx.base_shared[1]);
        sched_fork_test_arm(current->pid, g_ctx.point, g_ctx.nth);
        return;
    }

    snapshot_4k_page(current->mm, g_ctx.meta.existing_cow_va0, &g_ctx.base_existing[0]);
    snapshot_4k_page(current->mm, g_ctx.meta.existing_cow_va1, &g_ctx.base_existing[1]);
    snapshot_4k_page(current->mm, g_ctx.meta.first_cow_va0, &g_ctx.base_first[0]);
    snapshot_4k_page(current->mm, g_ctx.meta.first_cow_va1, &g_ctx.base_first[1]);
    snapshot_4k_page(current->mm, g_ctx.meta.prot_none_va, &g_ctx.base_prot_none);
    snapshot_4k_page(current->mm, g_ctx.meta.elf_data_va, &g_ctx.base_elf_data);
    if (g_ctx.meta.fb_va)
        snapshot_4k_page(current->mm, g_ctx.meta.fb_va, &g_ctx.base_fb);
    snapshot_4k_page(current->mm, g_ctx.meta.shared_va0, &g_ctx.base_shared[0]);
    snapshot_4k_page(current->mm, g_ctx.meta.shared_va1, &g_ctx.base_shared[1]);

    /* 产品栈首尾页：fork 前的父基线，用来和 commit 快照比 PA。 */
    if (find_stack_vma(current->mm, &g_ctx.stack_va0, &g_ctx.stack_va1)) {
        snapshot_4k_page(current->mm, g_ctx.stack_va0, &g_ctx.base_stack[0]);
        snapshot_4k_page(current->mm, g_ctx.stack_va1, &g_ctx.base_stack[1]);
        g_ctx.stack_baseline_ok = true;
    }
    sched_fork_test_x86_arm_stack_watch(current->pid);

    g_ctx.base_files_ref = current->files
        ? __atomic_load_n(&current->files->refcount, __ATOMIC_ACQUIRE) : 0;

    sched_fork_test_arm(current->pid, g_ctx.point, g_ctx.nth);
}

static bool check_rollback_observation(int64_t ret,
                                       const struct sched_fork_test_observation *obs,
                                       const struct sched_fork_x86_stack_obs *sobs)
{
    bool ok = true;

    if (g_ctx.point == SCHED_FORK_TEST_NONE) {
        if (ret <= 0 || obs->child_pid != (pid_t)ret) {
            serial_printk("[selftest] x86_fork: success ret=%lld child=%d\n",
                          (long long)ret, (int)obs->child_pid);
            ok = false;
        }
        if (obs->event_counts[SCHED_FORK_EVENT_PUBLISH_ENTER] != 1 ||
            obs->event_counts[SCHED_FORK_EVENT_PID_ALLOCATED] != 1 ||
            obs->event_counts[SCHED_FORK_EVENT_COMMIT] != 1 ||
            obs->event_counts[SCHED_FORK_EVENT_LIST_INSERT] != 1 ||
            obs->event_counts[SCHED_FORK_EVENT_RQ_ENQUEUE] != 1) {
            serial_printk("[selftest] x86_fork: success event counts mismatch\n");
            ok = false;
        }
        if (obs->resource_delta[SCHED_FORK_RES_TASK_STACK] != 1 ||
            obs->resource_delta[SCHED_FORK_RES_THREAD] != 1 ||
            obs->resource_delta[SCHED_FORK_RES_TASK_MASK] != 1 ||
            obs->resource_delta[SCHED_FORK_RES_TEMP_MASK] != 0 ||
            obs->resource_delta[SCHED_FORK_RES_FILES] != 1 ||
            obs->resource_delta[SCHED_FORK_RES_X86_FPU] != 1 ||
            obs->resource_delta[SCHED_FORK_RES_X86_ROLLBACK_BLOCK] != 0 ||
            obs->resource_delta[SCHED_FORK_RES_X86_PRIVATE_2M] != 0 ||
            obs->resource_delta[SCHED_FORK_RES_X86_EXISTING_COW] < 2 ||
            obs->resource_delta[SCHED_FORK_RES_X86_FIRST_COW] < 2) {
            serial_printk("[selftest] x86_fork: success resource delta mismatch\n");
            ok = false;
        }
        if (g_ctx.meta.fb_va && g_ctx.base_fb.present &&
            page_cow_refs(g_ctx.base_fb.pa) != g_ctx.base_fb.cow_refs) {
            serial_printk("[selftest] x86_fork: fb borrowed page refs changed\n");
            ok = false;
        }
        /* 共享页（MAP_SHARED 文件映射）在 fork 里走 shared_backing 分支：
         * 父进程映射保持同一物理页，且不进入 COW 引用计数——若被私有化，
         * cow_refs 会从 0 变 2。失败回滚路径已核对同一组基线，成功路径
         * 此前只核对 base_fb，这里补齐 shared[0..1]。 */
        if (!verify_4k_baseline(current->mm, g_ctx.meta.shared_va0,
                                &g_ctx.base_shared[0], "shared[0]") ||
            !verify_4k_baseline(current->mm, g_ctx.meta.shared_va1,
                                &g_ctx.base_shared[1], "shared[1]")) {
            ok = false;
        }
        /* 产品栈：4 KiB / 同 PA / COW / refs==2，且同 VA 仍是显式栈 VMA。 */
        if (!check_stack_commit_snapshot(sobs))
            ok = false;
        return ok;
    }

    if (ret != g_ctx.expected_ret || obs->hit_count != 1) {
        serial_printk("[selftest] x86_fork: point=%d ret=%lld (exp %lld) hit=%u\n",
                      (int)g_ctx.point, (long long)ret,
                      (long long)g_ctx.expected_ret, obs->hit_count);
        ok = false;
    }

    if (g_ctx.point == SCHED_FORK_TEST_PUBLISH_B) {
        if (obs->child_pid <= 0 ||
            obs->event_counts[SCHED_FORK_EVENT_PUBLISH_ENTER] != 1 ||
            obs->event_counts[SCHED_FORK_EVENT_PID_ALLOCATED] != 1 ||
            obs->event_counts[SCHED_FORK_EVENT_COMMIT] != 0 ||
            obs->event_counts[SCHED_FORK_EVENT_LIST_INSERT] != 0 ||
            obs->event_counts[SCHED_FORK_EVENT_RQ_ENQUEUE] != 0) {
            serial_printk("[selftest] x86_fork: PUBLISH_B event mismatch\n");
            ok = false;
        }
    } else {
        if (obs->child_pid != 0)
            ok = false;
        for (unsigned i = 0; i < SCHED_FORK_EVENT_COUNT; i++) {
            if (obs->event_counts[i] != 0) {
                serial_printk("[selftest] x86_fork: unexpected event %u=%u\n",
                              i, obs->event_counts[i]);
                ok = false;
            }
        }
    }

    for (unsigned i = 0; i < SCHED_FORK_RES_COUNT; i++) {
        if (obs->resource_delta[i] != 0) {
            serial_printk("[selftest] x86_fork: resource leak kind=%u delta=%d\n",
                          i, obs->resource_delta[i]);
            ok = false;
        }
    }

    int cur_files = current->files
        ? __atomic_load_n(&current->files->refcount, __ATOMIC_ACQUIRE) : 0;
    if (cur_files != g_ctx.base_files_ref) {
        serial_printk("[selftest] x86_fork: files refcount %d != %d\n",
                      cur_files, g_ctx.base_files_ref);
        ok = false;
    }

    if (!verify_4k_baseline(current->mm, g_ctx.meta.existing_cow_va0, &g_ctx.base_existing[0], "existing[0]") ||
        !verify_4k_baseline(current->mm, g_ctx.meta.existing_cow_va1, &g_ctx.base_existing[1], "existing[1]") ||
        !verify_4k_baseline(current->mm, g_ctx.meta.first_cow_va0, &g_ctx.base_first[0], "first[0]") ||
        !verify_4k_baseline(current->mm, g_ctx.meta.first_cow_va1, &g_ctx.base_first[1], "first[1]") ||
        !verify_4k_baseline(current->mm, g_ctx.meta.prot_none_va, &g_ctx.base_prot_none, "prot_none") ||
        !verify_4k_baseline(current->mm, g_ctx.meta.elf_data_va, &g_ctx.base_elf_data, "elf_data") ||
        !verify_4k_baseline(current->mm, g_ctx.meta.fb_va, &g_ctx.base_fb, "fb") ||
        !verify_4k_baseline(current->mm, g_ctx.meta.shared_va0, &g_ctx.base_shared[0], "shared[0]") ||
        !verify_4k_baseline(current->mm, g_ctx.meta.shared_va1, &g_ctx.base_shared[1], "shared[1]")) {
        ok = false;
    }

    return ok;
}

static bool check_truncate_observation(int64_t ret,
                                       const struct sched_fork_test_observation *obs,
                                       const struct sched_fork_x86_shared_obs *sobs)
{
    bool ok = true;
    if (ret <= 0 || obs->child_pid != (pid_t)ret) {
        serial_printk("[selftest] x86_fork_truncate: fork ret=%lld child=%d\n",
                      (long long)ret, (int)obs->child_pid);
        return false;
    }
    __atomic_store_n(&g_ctx.observed_child_pid, (pid_t)ret, __ATOMIC_RELEASE);

    if (obs->event_counts[SCHED_FORK_EVENT_LIST_INSERT] != 1 ||
        obs->event_counts[SCHED_FORK_EVENT_RQ_ENQUEUE] != 1 ||
        obs->event_counts[SCHED_FORK_EVENT_COMMIT] != 1) {
        serial_printk("[selftest] x86_fork_truncate: publish events missing\n");
        ok = false;
    }

    if (!g_ctx.publish_first) {
        if (!sobs->paused || !sobs->released) {
            log_err("[selftest] x86_fork_truncate: pause state invalid (p=%d r=%d)\n",
                    (int)sobs->paused, (int)sobs->released);
            ok = false;
        }
        if ((sobs->slots[0].pre_publish_pte & (PAGE_VALID | PAGE_PROTNONE)) != 0 ||
            (sobs->slots[1].pre_publish_pte & (PAGE_VALID | PAGE_PROTNONE)) != 0) {
            serial_printk("[selftest] x86_fork_truncate: pre_publish slots not empty (0x%llx, 0x%llx)\n",
                          (unsigned long long)sobs->slots[0].pre_publish_pte,
                          (unsigned long long)sobs->slots[1].pre_publish_pte);
            ok = false;
        }
        if (g_ctx.is_snapshot_first) {
            uint64_t expected_bit = g_ctx.snapshot_stash ? PAGE_PROTNONE : PAGE_VALID;
            if ((sobs->slots[1].commit_parent_pte & (PAGE_VALID | PAGE_PROTNONE)) != expected_bit ||
                x86_pte_4k_pa(sobs->slots[1].commit_parent_pte) != g_ctx.base_shared[1].pa) {
                serial_printk("[selftest] x86_fork_truncate: snapshot_first parent pte mismatch (0x%llx, exp_pa=0x%llx)\n",
                              (unsigned long long)sobs->slots[1].commit_parent_pte,
                              (unsigned long long)g_ctx.base_shared[1].pa);
                ok = false;
            }
        }
        if (!sobs->slots[0].commit_seen || !sobs->slots[0].commit_written ||
            sobs->slots[0].commit_pa != g_ctx.base_shared[0].pa) {
            serial_printk("[selftest] x86_fork_truncate: kept slot commit mismatch\n");
            ok = false;
        }
        if (!sobs->slots[1].commit_seen || sobs->slots[1].commit_written ||
            sobs->slots[1].commit_pa != 0) {
            serial_printk("[selftest] x86_fork_truncate: truncated slot was committed!\n");
            ok = false;
        }
        if (!check_task_pte_empty((pid_t)ret, g_ctx.meta.shared_va1)) {
            serial_printk("[selftest] x86_fork_truncate: child truncated slot not empty\n");
            ok = false;
        }
    } else {
        if (!sobs->slots[0].commit_seen || !sobs->slots[0].commit_written ||
            !sobs->slots[1].commit_seen || !sobs->slots[1].commit_written) {
            serial_printk("[selftest] x86_fork_truncate: publish_first commit mismatch\n");
            ok = false;
        }
    }

    return ok;
}

void x86_fork_lifecycle_on_syscall_return(int64_t ret)
{
    if (!__atomic_load_n(&g_ctx.armed, __ATOMIC_ACQUIRE))
        return;
    if (!current || current->pid != g_ctx.target_parent_pid)
        return;

    __atomic_store_n(&g_ctx.armed, false, __ATOMIC_RELEASE);

    struct sched_fork_test_observation obs;
    sched_fork_test_disarm(&obs);

    bool ok;
    if (g_ctx.is_truncate) {
        struct sched_fork_x86_shared_obs sobs;
        sched_fork_test_x86_disarm_shared(&sobs);
        ok = check_truncate_observation(ret, &obs, &sobs);
    } else {
        struct sched_fork_x86_stack_obs stobs;
        sched_fork_test_x86_disarm_stack(&stobs);
        ok = check_rollback_observation(ret, &obs, &stobs);
    }

    g_ctx.kernel_check_ok = ok;
    __atomic_store_n(&g_ctx.syscall_return_seen, true, __ATOMIC_RELEASE);
}

static void cleanup_probe_files(void)
{
    static const char *const paths[] = {
        PATH_META, PATH_READY, PATH_GO, PATH_PARENT_READY,
        PATH_CHILD_READY, PATH_TRUNC_DONE, PATH_DONE,
        PATH_DETAIL, PATH_DETAIL_CHILD,
        PATH_SHARED_RB, PATH_TRUNC_FILE,
    };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
        vfs_unlink(paths[i], "/");
}

static bool wait_vfs_file(const char *path)
{
    uint64_t start = jiffies;
    while (jiffies - start < FORK_WAIT_TICKS) {
        vfs_node_t *n = vfs_lookup(path);
        if (n) {
            vfs_node_put(n);
            return true;
        }
        arch_local_irq_enable();
        schedule();
    }
    return false;
}

static bool write_vfs_flag(const char *path)
{
    vfs_node_t *n = NULL;
    if (vfs_create_file(path, "/", &n) != 0 || !n)
        return false;
    uint8_t b = 1;
    int wr = vfs_write(n, 0, 1, &b);
    vfs_node_put(n);
    return wr == 1;
}

static bool read_vfs_exact(const char *path, void *buf, size_t len)
{
    vfs_node_t *n = vfs_lookup(path);
    if (!n)
        return false;
    int rd = vfs_read(n, 0, len, buf);
    vfs_node_put(n);
    return rd == (int)len;
}

/* The probe has no console: its diagnostics travel through the VFS.
 * Read whatever the probe left there (short reads are normal) and print
 * it with the FAIL line, so a CI failure names the broken invariant. */
static void read_vfs_text(const char *path, char *buf, size_t cap)
{
    buf[0] = '\0';
    if (cap == 0)
        return;
    vfs_node_t *n = vfs_lookup(path);
    if (!n)
        return;
    int rd = vfs_read(n, 0, (int)(cap - 1), buf);
    vfs_node_put(n);
    if (rd <= 0) {
        buf[0] = '\0';
        return;
    }
    buf[rd] = '\0';
}

static bool wait_read_vfs_exact(const char *path, void *buf, size_t len)
{
    uint64_t start = jiffies;
    while (jiffies - start < FORK_WAIT_TICKS) {
        if (read_vfs_exact(path, buf, len))
            return true;
        arch_local_irq_enable();
        schedule();
    }
    return false;
}

/* Which file did the kernel actually read?  The probe publishes the inode it
 * wrote; a mismatch (or a length/byte mismatch) means the two sides
 * disagree about which file they are talking about. */
static void dump_probe_file(const char *tag, const char *path)
{
    vfs_node_t *n = vfs_lookup(path);
    if (!n) {
        serial_printk("[selftest] %s: <missing>\n", tag);
        return;
    }
    static uint8_t raw[16];
    int rd = vfs_read(n, 0, sizeof(raw), raw);
    serial_printk("[selftest] %s: ino=0x%llx size=%llu rd=%d raw=",
                  tag, (unsigned long long)n->ino,
                  (unsigned long long)n->size, rd);
    for (int i = 0; i < (rd > 0 ? rd : 0); i++)
        serial_printk("%02x", raw[i]);
    serial_printk("\n");
    vfs_node_put(n);
}

static bool wait_and_reap_probe(pid_t pid)
{
    uint64_t start = jiffies;
    while (jiffies - start < FORK_WAIT_TICKS) {
        int64_t r = do_waitpid(pid, NULL, 1 /* WNOHANG */);
        if (r == pid)
            return true;
        if (r < 0)
            return false;
        arch_local_irq_enable();
        schedule();
    }
    return false;
}

static int run_rollback_case(const char *mode,
                             enum sched_fork_test_point point,
                             unsigned nth,
                             int64_t expected_ret)
{
    cleanup_probe_files();
    memset(&g_ctx, 0, sizeof(g_ctx));

    const char *argv[] = { PROBE_BIN_PATH, mode, NULL };
    int64_t pid = x86_spawn_waitable_selftest(PROBE_BIN_PATH, argv, -1);
    if (pid <= 0) {
        serial_printk("[selftest] x86_fork_rollback(%s): spawn failed (%lld)\n",
                      mode, (long long)pid);
        return -1;
    }

    if (!wait_vfs_file(PATH_READY) ||
        !read_vfs_exact(PATH_META, &g_ctx.meta, sizeof(g_ctx.meta)) ||
        g_ctx.meta.magic != PROBE_META_MAGIC ||
        g_ctx.meta.pid != (int32_t)pid) {
        serial_printk("[selftest] x86_fork_rollback(%s): ready/meta handshake failed\n", mode);
        wait_and_reap_probe((pid_t)pid);
        cleanup_probe_files();
        return -1;
    }

    g_ctx.is_truncate = false;
    g_ctx.target_parent_pid = (pid_t)pid;
    g_ctx.point = point;
    g_ctx.nth = nth;
    g_ctx.expected_ret = expected_ret;
    g_ctx.syscall_return_seen = false;
    g_ctx.kernel_check_ok = false;
    __atomic_store_n(&g_ctx.armed, true, __ATOMIC_RELEASE);

    if (!write_vfs_flag(PATH_GO)) {
        __atomic_store_n(&g_ctx.armed, false, __ATOMIC_RELEASE);
        wait_and_reap_probe((pid_t)pid);
        cleanup_probe_files();
        return -1;
    }

    uint8_t user_ok = 0;
    bool read_ok = wait_read_vfs_exact(PATH_DONE, &user_ok, sizeof(user_ok));
    if (!read_ok) {
        serial_printk("[selftest] x86_fork_rollback(%s): probe done timeout\n", mode);
        __atomic_store_n(&g_ctx.armed, false, __ATOMIC_RELEASE);
        wait_and_reap_probe((pid_t)pid);
        cleanup_probe_files();
        return -1;
    }
    bool reaped = wait_and_reap_probe((pid_t)pid);
    if (user_ok != 1)
        dump_probe_file("rollback-done", PATH_DONE);
    /* The probe's detail files must be read BEFORE the cleanup unlinks
     * them: they are the only record of WHICH invariant broke. */
    /* static: the selftest runs on the CPU-0 idle task, and two 512-byte
     * locals would push this frame past the 512-byte kernel limit. */
    static char detail[512];
    static char detail_child[512];
    read_vfs_text(PATH_DETAIL_CHILD, detail_child, sizeof(detail_child));
    read_vfs_text(PATH_DETAIL, detail, sizeof(detail));
    cleanup_probe_files();

    if (!__atomic_load_n(&g_ctx.syscall_return_seen, __ATOMIC_ACQUIRE) ||
        !g_ctx.kernel_check_ok || !read_ok || user_ok != 1 || !reaped) {
        if (detail_child[0] != '\0')
            serial_printk("[selftest] x86_fork_rollback(%s): child detail: %s\n",
                          mode, detail_child);
        if (detail[0] != '\0')
            serial_printk("[selftest] x86_fork_rollback(%s): parent detail: %s\n",
                          mode, detail);
        serial_printk("[selftest] x86_fork_rollback(%s): FAIL "
                      "(seen=%d k_ok=%d u_ok=%d reap=%d)\n",
                      mode, (int)g_ctx.syscall_return_seen,
                      (int)g_ctx.kernel_check_ok, (int)user_ok, (int)reaped);
        return -1;
    }
    return 0;
}

int test_x86_fork_rollback(void)
{
    if (run_rollback_case("success", SCHED_FORK_TEST_NONE, 1, 0) != 0)
        return -1;
    if (run_rollback_case("clone_a", SCHED_FORK_TEST_CLONE_A, 1, -ENOMEM) != 0)
        return -1;
    if (run_rollback_case("publish_b", SCHED_FORK_TEST_PUBLISH_B, 1, -EINVAL) != 0)
        return -1;
    if (run_rollback_case("existing_cow", SCHED_FORK_TEST_X86_EXISTING_COW, 2, -EOVERFLOW) != 0)
        return -1;
    if (run_rollback_case("first_cow", SCHED_FORK_TEST_X86_FIRST_COW, 2, -EINVAL) != 0)
        return -1;
    return 0;
}

struct trunc_worker_ctx {
    vfs_node_t *node;
    bool check_ptes;
    pid_t parent_pid;
    pid_t child_pid;
    uint64_t va1;
    int trunc_rc;
    bool pte_ok;
    int done;
};

static uint64_t trunc_worker_fn(uint64_t arg)
{
    struct trunc_worker_ctx *w = (struct trunc_worker_ctx *)(uintptr_t)arg;
    w->trunc_rc = vfs_truncate(w->node, PAGE_4K_SIZE);
    w->pte_ok = true;
    if (w->trunc_rc == 0 && w->check_ptes) {
        bool p_empty = check_task_pte_empty(w->parent_pid, w->va1);
        bool c_empty = check_task_pte_empty(w->child_pid, w->va1);
        w->pte_ok = (p_empty && c_empty);
    }
    __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);
    return 0;
}

static void join_trunc_worker(struct trunc_worker_ctx *wctx)
{
    /* The worker borrows the caller's stack and VFS reference. The suite
     * watchdog bounds this join after the coordinator opens the gates. */
    /* The worker can wait for the BSP to acknowledge a TLB shootdown. */
    arch_local_irq_enable();
    while (!__atomic_load_n(&wctx->done, __ATOMIC_ACQUIRE))
        kthread_yield();
}

static bool wait_truncate_event(bool (*ready)(void))
{
    uint64_t start = jiffies;
    arch_local_irq_enable();
    do {
        if (ready())
            return true;
        kthread_yield();
    } while (jiffies - start < FORK_WAIT_TICKS);
    return ready();
}

static bool fork_return_seen(void)
{
    return __atomic_load_n(&g_ctx.syscall_return_seen, __ATOMIC_ACQUIRE);
}

static bool start_truncate_probe(pid_t pid)
{
    /* Initialize the release gate before GO so a late fork cannot reset it. */
    sched_fork_test_x86_arm_shared_watch(pid, g_ctx.meta.shared_va0,
                                        g_ctx.meta.shared_va1);
    __atomic_store_n(&g_ctx.armed, true, __ATOMIC_RELEASE);
    if (write_vfs_flag(PATH_GO))
        return true;

    /* The probe treats file creation as GO, even if writing the byte fails. */
    sched_fork_test_x86_release_pause();
    write_vfs_flag(PATH_TRUNC_DONE);
    if (wait_and_reap_probe(pid)) {
        __atomic_store_n(&g_ctx.armed, false, __ATOMIC_RELEASE);
        sched_fork_test_x86_disarm_shared(NULL);
    }
    return false;
}

static int run_truncate_case(bool publish_first)
{
    const char *mode = publish_first ? "publish_first" : "trunc_first";
    cleanup_probe_files();
    memset(&g_ctx, 0, sizeof(g_ctx));

    const char *argv[] = { PROBE_BIN_PATH, mode, NULL };
    int64_t pid = x86_spawn_waitable_selftest(PROBE_BIN_PATH, argv, -1);
    if (pid <= 0) {
        serial_printk("[selftest] x86_fork_truncate(%s): spawn failed\n", mode);
        return -1;
    }

    if (!wait_vfs_file(PATH_READY) ||
        !read_vfs_exact(PATH_META, &g_ctx.meta, sizeof(g_ctx.meta)) ||
        g_ctx.meta.magic != PROBE_META_MAGIC ||
        g_ctx.meta.pid != (int32_t)pid) {
        serial_printk("[selftest] x86_fork_truncate(%s): ready/meta failed\n", mode);
        wait_and_reap_probe((pid_t)pid);
        cleanup_probe_files();
        return -1;
    }

    vfs_node_t *node = vfs_lookup(PATH_TRUNC_FILE);
    if (!node) {
        serial_printk("[selftest] x86_fork_truncate(%s): vfs_lookup failed\n", mode);
        wait_and_reap_probe((pid_t)pid);
        cleanup_probe_files();
        return -1;
    }

    g_ctx.is_truncate = true;
    g_ctx.publish_first = publish_first;
    g_ctx.target_parent_pid = (pid_t)pid;
    g_ctx.point = publish_first ? SCHED_FORK_TEST_NONE
                                : SCHED_FORK_TEST_X86_BEFORE_PUBLISH;
    g_ctx.nth = 1;
    g_ctx.syscall_return_seen = false;
    g_ctx.kernel_check_ok = false;
    if (!start_truncate_probe((pid_t)pid)) {
        vfs_node_put(node);
        cleanup_probe_files();
        return -1;
    }

    struct trunc_worker_ctx wctx = {
        .node = node,
        .check_ptes = publish_first,
        .parent_pid = (pid_t)pid,
        .child_pid = 0,
        .va1 = g_ctx.meta.shared_va1,
        .trunc_rc = -1,
        .pte_ok = false,
        .done = 0,
    };

    bool ready = publish_first
        ? wait_truncate_event(fork_return_seen) &&
          wait_vfs_file(PATH_PARENT_READY) && wait_vfs_file(PATH_CHILD_READY)
        : wait_truncate_event(sched_fork_test_x86_is_paused);
    if (ready) {
        wctx.child_pid = __atomic_load_n(&g_ctx.observed_child_pid, __ATOMIC_ACQUIRE);
        unsigned pcpu = __atomic_load_n(&g_ctx.parent_cpu, __ATOMIC_ACQUIRE);
        unsigned wcpu = (pcpu == 0) ? 1U : 0U;
        if (kernel_thread_on_cpu(trunc_worker_fn, (uint64_t)(uintptr_t)&wctx, wcpu) >= 0)
            join_trunc_worker(&wctx);
    }
    if (!publish_first) {
        sched_fork_test_x86_release_pause();
        /* The child stays alive until the syscall-return PTE check finishes. */
        ready = wait_truncate_event(fork_return_seen) && ready;
    }
    bool signaled = write_vfs_flag(PATH_TRUNC_DONE);

    uint8_t user_ok = 0;
    bool read_ok = wait_read_vfs_exact(PATH_DONE, &user_ok, sizeof(user_ok));
    bool reaped = wait_and_reap_probe((pid_t)pid);
    vfs_node_put(node);
    /* The probe's detail files must be read BEFORE the cleanup unlinks
     * them: they name WHICH observation the truncate case lost. */
    static char detail[512];
    static char detail_child[512];
    read_vfs_text(PATH_DETAIL_CHILD, detail_child, sizeof(detail_child));
    read_vfs_text(PATH_DETAIL, detail, sizeof(detail));
    if (user_ok != 1)
        dump_probe_file("truncate-done", PATH_DONE);
    cleanup_probe_files();
    if (!ready || !signaled || !__atomic_load_n(&wctx.done, __ATOMIC_ACQUIRE) ||
        wctx.trunc_rc != 0 || !wctx.pte_ok || !fork_return_seen() ||
        !g_ctx.kernel_check_ok || !read_ok || user_ok != 1 || !reaped) {
        log_err("[selftest] x86_fork_truncate(%s): FAIL "
                "(ready=%d signaled=%d wdone=%d trc=%d pte=%d seen=%d k_ok=%d u_ok=%d reap=%d)\n",
                mode, (int)ready, (int)signaled, wctx.done, wctx.trunc_rc,
                (int)wctx.pte_ok, (int)fork_return_seen(),
                (int)g_ctx.kernel_check_ok, (int)user_ok, (int)reaped);
        if (detail_child[0] != '\0')
            serial_printk("[selftest] x86_fork_truncate(%s): child detail: %s\n",
                          mode, detail_child);
        if (detail[0] != '\0')
            serial_printk("[selftest] x86_fork_truncate(%s): parent detail: %s\n",
                          mode, detail);
        return -1;
    }
    return 0;
}

static int run_snapshot_truncate_case(bool stash)
{
    const char *mode = stash ? "snapshot_first_stash" : "snapshot_first_present";
    cleanup_probe_files();
    memset(&g_ctx, 0, sizeof(g_ctx));

    const char *argv[] = { PROBE_BIN_PATH, mode, NULL };
    int64_t pid = x86_spawn_waitable_selftest(PROBE_BIN_PATH, argv, -1);
    if (pid <= 0) {
        serial_printk("[selftest] x86_fork_truncate(%s): spawn failed\n", mode);
        return -1;
    }

    if (!wait_vfs_file(PATH_READY) ||
        !read_vfs_exact(PATH_META, &g_ctx.meta, sizeof(g_ctx.meta)) ||
        g_ctx.meta.magic != PROBE_META_MAGIC ||
        g_ctx.meta.pid != (int32_t)pid) {
        serial_printk("[selftest] x86_fork_truncate(%s): ready/meta failed\n", mode);
        wait_and_reap_probe((pid_t)pid);
        cleanup_probe_files();
        return -1;
    }

    vfs_node_t *node = vfs_lookup(PATH_TRUNC_FILE);
    if (!node) {
        serial_printk("[selftest] x86_fork_truncate(%s): vfs_lookup failed\n", mode);
        wait_and_reap_probe((pid_t)pid);
        cleanup_probe_files();
        return -1;
    }

    g_ctx.is_truncate = true;
    g_ctx.publish_first = false;
    g_ctx.is_snapshot_first = true;
    g_ctx.snapshot_stash = stash;
    g_ctx.target_parent_pid = (pid_t)pid;
    g_ctx.point = SCHED_FORK_TEST_X86_BEFORE_PUBLISH;
    g_ctx.nth = 1;
    g_ctx.syscall_return_seen = false;
    g_ctx.kernel_check_ok = false;
    x86_backing_test_arm_trunc_pause(1);
    if (!start_truncate_probe((pid_t)pid)) {
        x86_backing_test_disarm_trunc_pause();
        vfs_node_put(node);
        cleanup_probe_files();
        return -1;
    }

    bool parent_paused = wait_truncate_event(sched_fork_test_x86_is_paused);

    struct trunc_worker_ctx wctx = {
        .node = node,
        .check_ptes = true,
        .parent_pid = (pid_t)pid,
        .child_pid = 0,
        .va1 = g_ctx.meta.shared_va1,
        .trunc_rc = -1,
        .pte_ok = false,
        .done = 0,
    };

    bool worker_started = false;
    bool trunc_paused = false;
    if (parent_paused) {
        unsigned pcpu = __atomic_load_n(&g_ctx.parent_cpu, __ATOMIC_ACQUIRE);
        unsigned scpu = cpu_id();
        unsigned wcpu = (pcpu == 0) ? 1U : 0U;
        for (unsigned c = 0; c < num_cpus; c++) {
            if (c != pcpu && c != scpu) {
                wcpu = c;
                break;
            }
        }
        worker_started = kernel_thread_on_cpu(trunc_worker_fn,
                                               (uint64_t)(uintptr_t)&wctx,
                                               wcpu) >= 0;
        if (worker_started)
            trunc_paused = wait_truncate_event(x86_backing_test_trunc_is_paused);
    }

    sched_fork_test_x86_release_pause();

    if (trunc_paused && wait_truncate_event(fork_return_seen) &&
        __atomic_load_n(&g_ctx.observed_child_pid, __ATOMIC_ACQUIRE) > 0 &&
        wait_vfs_file(PATH_PARENT_READY) && wait_vfs_file(PATH_CHILD_READY)) {
        wctx.child_pid = __atomic_load_n(&g_ctx.observed_child_pid,
                                         __ATOMIC_ACQUIRE);
    }

    x86_backing_test_release_trunc_pause();
    if (worker_started)
        join_trunc_worker(&wctx);
    x86_backing_test_disarm_trunc_pause();
    bool signaled = write_vfs_flag(PATH_TRUNC_DONE);

    uint8_t user_ok = 0;
    bool read_ok = wait_read_vfs_exact(PATH_DONE, &user_ok, sizeof(user_ok));
    bool reaped = wait_and_reap_probe((pid_t)pid);
    vfs_node_put(node);
    cleanup_probe_files();

    if (!parent_paused || !trunc_paused || !signaled ||
        wctx.trunc_rc != 0 || !wctx.pte_ok || !fork_return_seen() ||
        !g_ctx.kernel_check_ok || !read_ok || user_ok != 1 || !reaped) {
        log_err("[selftest] x86_fork_truncate(%s): FAIL "
                "(pp=%d tp=%d signaled=%d wdone=%d trc=%d pte=%d seen=%d k_ok=%d u_ok=%d reap=%d b1p=%d)\n",
                mode, (int)parent_paused, (int)trunc_paused, (int)signaled,
                wctx.done, wctx.trunc_rc, (int)wctx.pte_ok, (int)fork_return_seen(),
                (int)g_ctx.kernel_check_ok, (int)user_ok, (int)reaped,
                (int)g_ctx.base_shared[1].present);
        return -1;
    }
    return 0;
}

int test_x86_fork_truncate(void)
{
    if (num_cpus < 2U)
        return 0;
    if (run_truncate_case(false) != 0)
        return -1;
    if (run_truncate_case(true) != 0)
        return -1;
    if (run_snapshot_truncate_case(false) != 0)
        return -1;
    if (run_snapshot_truncate_case(true) != 0)
        return -1;
    return 0;
}

#endif /* OS01_SELFTEST && !__aarch64__ */
