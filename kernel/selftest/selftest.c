#include <core/selftest.h>
#include <selftest/result.h>   /* selftest_register / _register_late / coordinator */
#include <selftest/ktest.h>
#include <core/printk.h>
#include <memory/slab.h>
#include <memory/vmm.h>
#include <memory/pmm.h>
#include <fs/vfs.h>
#include <sched/task.h>
#include <arch/spinlock.h>
#include <arch/cpu_features.h>
#include <fs/file.h>
#include <string.h>
#include <stdlib.h>

// ── Built-in tests ────────────────────────────────────────

static int test_slab_alloc_free(void)
{
    void *p1 = kmalloc(64);
    if (!p1) { serial_printk("[selftest] slab_alloc_free: kmalloc returned NULL\n"); return -1; }
    kfree(p1);
    void *p2 = kmalloc(64);
    if (p1 != p2) {
        serial_printk("[selftest] slab_alloc_free: hint: p1=%p != p2=%p\n", p1, p2);
    }
    kfree(p2);
    return 0;
}
KTEST_CASE_EX(mm, slab_alloc_free, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_NONE,
              test_slab_alloc_free);

static int test_slab_many_sizes(void)
{
    static const int sizes[] = {32, 64, 128, 256, 512, 1024, 2048, 4096};
    void *ptrs[8];
    for (int i = 0; i < 8; i++) {
        ptrs[i] = kmalloc(sizes[i]);
        if (!ptrs[i]) {
            serial_printk("[selftest] slab_many_sizes: kmalloc(%d) returned NULL\n", sizes[i]);
            return -1;
        }
        memset(ptrs[i], 0xAA, sizes[i]);
    }
    for (int i = 0; i < 8; i++)
        kfree(ptrs[i]);
    return 0;
}
KTEST_CASE_EX(mm, slab_many_sizes, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_NONE,
              test_slab_many_sizes);

#if !defined(__aarch64__)
/* x86_64-only bodies: vfs_lookup/vfs_read live in fs/, which is not
 * in the aarch64 kernel source whitelist. */
static int test_vfs_mount_root(void)
{
    struct vfs_node *root = vfs_lookup("/");
    if (!root) {
        serial_printk("[selftest] vfs_mount_root: vfs_lookup('/') returned NULL\n");
        return -1;
    }
    if (root->type != VFS_DIR) {
        serial_printk("[selftest] vfs_mount_root: '/' is not a directory (type=%d)\n",
                      (int)root->type);
        return -1;
    }
    return 0;
}
KTEST_CASE_EX(fs, vfs_mount_root, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              test_vfs_mount_root);

static int test_procfs_read_meminfo(void)
{
    struct vfs_node *mi = vfs_lookup("/proc/meminfo");
    if (!mi) {
        serial_printk("[selftest] procfs_read_meminfo: /proc/meminfo not found\n");
        return -1;
    }
    char buf[256];
    int n = vfs_read(mi, 0, sizeof(buf) - 1, buf);
    if (n <= 0) {
        serial_printk("[selftest] procfs_read_meminfo: vfs_read returned %d\n", n);
        return -1;
    }
    buf[n] = '\0';
    if (!strstr(buf, "MemTotal:")) {
        serial_printk("[selftest] procfs_read_meminfo: 'MemTotal:' not found\n");
        return -1;
    }
    return 0;
}
KTEST_CASE_EX(fs, procfs_read_meminfo, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              test_procfs_read_meminfo);
#endif /* !__aarch64__ */

static int test_spinlock_basic(void)
{
    spinlock_T lock;
    spin_init(&lock);
    uint32_t depth = preempt_count();
    spinlock_T outer = SPINLOCK_INIT;
    spin_lock(&outer);
    bool balanced = preempt_count() == depth + 1;
    uint64_t flags = spin_lock_irqsave_nested(&lock, 1);
    balanced &= preempt_count() == depth + 2;
    bool acquired_while_held = spin_trylock(&lock);
#if defined(__x86_64__)
    /* An x86 spin_lock waiter decrements the held lock word below zero. */
    lock.lock = (unsigned long)-1;
    acquired_while_held |= spin_trylock(&lock) != 0;
#endif
    balanced &= preempt_count() == depth + 2;
    spin_unlock_irqrestore(&lock, flags);
    balanced &= preempt_count() == depth + 1;
    spin_unlock(&outer);
    balanced &= preempt_count() == depth;
    if (acquired_while_held || !spin_trylock(&lock))
        return -1;
    balanced &= preempt_count() == depth + 1;
    spin_unlock(&lock);
    return balanced && preempt_count() == depth ? 0 : -1;
}
KTEST_CASE_EX(sync, spinlock_basic, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_NONE,
              test_spinlock_basic);

#if !defined(__aarch64__)
static int test_cpu_features(void)
{
    uint64_t f1 = arch_cpu_features();
    uint64_t f2 = arch_cpu_features();
    if (f1 != f2) {
        serial_printk("[selftest] cpu_features: non-deterministic bitmap 0x%llx != 0x%llx\n",
                      (unsigned long long)f1, (unsigned long long)f2);
        return -1;
    }
    if (!arch_cpu_has_fpu()) {
        serial_printk("[selftest] cpu_features: expected FPU on x86_64/aarch64 (0x%llx)\n",
                      (unsigned long long)f1);
        return -1;
    }
    if (!arch_cpu_has_cache_coherency()) {
        serial_printk("[selftest] cpu_features: expected cache coherency (0x%llx)\n",
                      (unsigned long long)f1);
        return -1;
    }
    uint64_t known = ARCH_CPU_FEAT_FPU | ARCH_CPU_FEAT_VIRT | ARCH_CPU_FEAT_CACHE_COHERENCY;
    if ((f1 & ~known) != 0) {
        serial_printk("[selftest] cpu_features: unknown bits set (0x%llx)\n",
                      (unsigned long long)f1);
        return -1;
    }
    return 0;
}
KTEST_CASE_EX(arch, cpu_features, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              test_cpu_features);
#endif /* !__aarch64__ */

/* NOTE: the former no-op pipe test (which returned 0 and so produced a
 * bogus PASS) is deliberately gone from both the body list and the
 * registration below.  Spec §5.2: an unimplemented test must be removed
 * from registration or reported as a SKIP with a reason — it must never
 * emit PASS.  Re-add a real pipe test here, registered via KTEST_CASE_EX,
 * when one exists. */

static int ktest_section_smoke(void)
{
    return 0;
}
KTEST_CASE_EX(ktest, section_smoke, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_NONE,
              ktest_section_smoke);

// ── Registration ───────────────────────────────────────────
// Populated once per run by selftest_begin_run() (kernel/selftest/result.c)
// from the link-time .ktest_cases section.
void selftest_register_builtin_tests(void)
{
    static const struct ktest_case *cases[64];
    int n = ktest_collect_phase(KTEST_PHASE_POST_DEVICES, cases, 64);
    for (int i = 0; i < n; i++) {
        if (cases[i]->fn)
            selftest_register(cases[i]->id, cases[i]->fn);
    }

    n = ktest_collect_phase(KTEST_PHASE_POST_SMP, cases, 64);
    for (int i = 0; i < n; i++) {
        selftest_register_late(cases[i]->id);
    }
}
