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
#ifdef OS01_SELFTEST
#include <selftest/aarch64_scheduler.h>
#endif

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

#if !defined(__aarch64__)
/* x86_64-only bodies: vfs_lookup/vfs_read live in fs/*.c, which is not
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
#endif /* !__aarch64__ */

/* NOTE: the former no-op pipe test (which returned 0 and so produced a
 * bogus PASS) is deliberately gone from both the body list and the
 * registration below.  Spec §5.2: an unimplemented test must be removed
 * from registration or reported as a SKIP with a reason — it must never
 * emit PASS.  Re-add a real pipe test here, registered below, when one
 * exists. */

int test_rwlock_basic(void);
int test_seqlock_basic(void);
int test_slab_16_caches(void);
int test_aarch64_page_table_selftest(void);

// ── External test functions (defined in subsystem .c files) ──
// Forward-declared here instead of polluting public headers.
// Only available when KERNEL_SELFTEST=1 (guarded by OS01_SELFTEST in each .c file).

#ifdef OS01_SELFTEST
int ext2_selftest_magic(void);
int ext2_selftest_struct_sizes(void);
int ext2_selftest_block_alloc(void);
int ext2_selftest_inode_alloc(void);
int ext2_selftest_dirent_roundtrip(void);
int ext2_selftest_write_read(void);
int ext2_selftest_sparse_read(void);
int gpt_selftest_crc32(void);
int tmpfs_selftest_mounted(void);
int test_timer_tsc_freq(void);
int test_timer_jiffies_hz(void);
int selftest_uaccess(void);
int symlink_selftest_resolver(void);
int symlink_selftest_ext2_rollback(void);
int deep_copy_argv_selftest_empty(void);
int deep_copy_argv_selftest_overcap(void);
int at_random_selftest_layout(void);
int at_random_selftest_layout_even(void);
int at_random_selftest_entropy(void);
int test_at_random_strong_only(void);
int test_aslr_mmap(void);
int test_canary_single_source(void);
int test_arch_atomic_u64_or_and(void);
int entropy_quality_selftest_current_mode(void);
int test_msr_safe(void);
int test_thermal_affinity(void);
int test_thermal_decode(void);
int test_sched_accounting(void);
#endif

static int ktest_section_smoke(void)
{
    return 0;
}
KTEST_CASE_EX(ktest, section_smoke, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_NONE, ktest_section_smoke);

// ── Registration ───────────────────────────────────────────
// Populated once per run by selftest_begin_run() (kernel/selftest/result.c),
// which then executes the early subset via selftest_run_all().  The
// protocol publisher emits START/SELECT/BEGIN/terminal/END around this
// selection; the `[selftest] ...` lines are diagnostics only.
void selftest_register_builtin_tests(void)
{
    selftest_register("slab_alloc_free",   test_slab_alloc_free);
    selftest_register("slab_many_sizes",   test_slab_many_sizes);
    /* M2 Task 6: all 16 kmalloc caches. Portable — kmalloc/kfree and
     * the cache table exist on both aarch64 and x86_64. Prints the
     * parser-asserted '[selftest] slab: 16/16 PASS' marker. */
    selftest_register("slab_16_caches",    test_slab_16_caches);
#if defined(__aarch64__)
    /* M3.4 Task 22: aarch64 VMM change primitive coverage on a
     * kernel-internal SCRATCH root. Exercises gic_target_bit
     * cache, map/update/unmap/query 4K, map/unmap 2M block, and
     * split_block_2m (the unpublished-root path). Prints the
     * parser-asserted '[selftest] m3: 4/4 PASS' marker; on
     * x86_64 the body is a no-op stub so registration stays
     * portable. */
    selftest_register("aarch64_pt_vmm",            test_aarch64_page_table_selftest);
#if AARCH64_EL0_TEST
    extern int test_aarch64_el0(void);
    extern int test_aarch64_el0_switch(void);
    selftest_register("aarch64_el0", test_aarch64_el0);
    selftest_register("aarch64_el0_switch", test_aarch64_el0_switch);
#endif
#endif /* __aarch64__ */
#if !defined(__aarch64__)
    /* x86_64-only: these tests pull in subsystems (VFS, ext2, sync
     * primitives, TSC timer, ...) that are not in the aarch64 kernel
     * source whitelist, so registering them there would break the
     * link. */
    selftest_register("vfs_mount_root",    test_vfs_mount_root);
    selftest_register("procfs_read_meminfo", test_procfs_read_meminfo);
#endif /* !__aarch64__ */
    selftest_register("spinlock_basic",    test_spinlock_basic);
#if !defined(__aarch64__)
    selftest_register("cpu_features",      test_cpu_features);
    /* Bodies in selftest/test_sync.c (not in the aarch64 whitelist). */
    selftest_register("rwlock_basic",      test_rwlock_basic);
    selftest_register("seqlock_basic",     test_seqlock_basic);
#endif /* !__aarch64__ */

#ifdef OS01_SELFTEST
#if defined(__aarch64__) && defined(AARCH64_AP_SCHED_WAKE_TEST)
    /* P1 seven cases plus six wake cases. */
    selftest_register_late("entry");
    selftest_register_late("yield");
    selftest_register_late("reap");
    selftest_register_late("work");
    selftest_register_late("admission");
    selftest_register_late("default-mask");
    selftest_register_late("ready");
    selftest_register_late("remote-wake");
    selftest_register_late("wake-switch");
    selftest_register_late("idle-race");
    selftest_register_late("sgi");
    selftest_register_late("work-sleep");
    selftest_register_late("scan-fallback");
#elif defined(__aarch64__) && defined(AARCH64_AP_SCHED_TEST_AP)
    /* The AP production-path variant declares EXACTLY its seven case
     * IDs — the old scheduler suite's late IDs are not part of this
     * variant's manifest. */
    selftest_register_late("ready");
    selftest_register_late("entry");
    selftest_register_late("yield");
    selftest_register_late("reap");
    selftest_register_late("work");
    selftest_register_late("admission");
    selftest_register_late("default-mask");
#elif defined(__aarch64__) && defined(AARCH64_SCHED_TICK_TEST)
    /* The per-CPU tick variant declares EXACTLY its seven frozen case
     * IDs — the evidence rows are published per CPU before the
     * matching selftest_record_late() records. */
    selftest_register_late("tick-ready");
    selftest_register_late("tick-idle");
    selftest_register_late("tick-busy");
    selftest_register_late("tick-yield");
    selftest_register_late("tick-deadline");
    selftest_register_late("tick-global");
    selftest_register_late("tick-remote");
#elif defined(__aarch64__) && defined(AARCH64_USER_RUNTIME_TEST)
#ifdef AARCH64_USER_RUNTIME_CASE_SMP
    selftest_register_late("aarch64_user_runtime_smp");
#elif defined(AARCH64_USER_RUNTIME_CASE_ASID)
    selftest_register_late("aarch64_user_runtime_asid");
#elif defined(AARCH64_USER_RUNTIME_CASE_MIGRATION)
    selftest_register_late("aarch64_user_runtime_migration");
#else
    selftest_register_late("aarch64_user_runtime_irq");
#endif
#elif defined(__aarch64__)
    selftest_register_late("aarch64_sched_yield");
    selftest_register_late("aarch64_sched_regs");
    selftest_register_late("aarch64_sched_entry");
    selftest_register_late("aarch64_sched_irq");
    selftest_register_late("aarch64_sched_blocker");
    selftest_register_late("aarch64_sched_reclaim");
    selftest_register_late("aarch64_sched_idle");
    selftest_register_late("aarch64_sched_timer");
    selftest_register_late("aarch64_sched_ap");
#if AARCH64_EL0_TEST
    selftest_register_late("aarch64_el0_irq");
    selftest_register_late("aarch64_el0_preempt");
    selftest_register_late("aarch64_el0_task");
    selftest_register_late("aarch64_user_mm");
    selftest_register_late("aarch64_user_task_lifecycle");
    selftest_register_late("aarch64_user_svc_uaccess");
    selftest_register_late("aarch64_user_vm");
    selftest_register_late("aarch64_user_fork_cow");
    selftest_register_late("aarch64_user_waitpid");
    selftest_register_late("aarch64_user_exec");
    selftest_register_late("aarch64_user_signal");
    selftest_register_late("exec_retire");
#endif
    /* aarch64 VFS gate acceptance (2026-11-18): runs from the late
     * (post-scheduler) context, after the FS bring-up has mounted the
     * GPT selftest disk (ESP FAT32 /boot + ext2 root). */
    selftest_register_late("aarch64_vfs");
#endif
#if !defined(__aarch64__)
    selftest_register("ext2_magic",        ext2_selftest_magic);
    selftest_register("ext2_struct_sizes", ext2_selftest_struct_sizes);
    selftest_register("ext2_block_alloc",      ext2_selftest_block_alloc);
    selftest_register("ext2_inode_alloc",      ext2_selftest_inode_alloc);
    selftest_register("ext2_dirent_roundtrip", ext2_selftest_dirent_roundtrip);
    selftest_register("ext2_write_read",       ext2_selftest_write_read);
    selftest_register("ext2_sparse_read",      ext2_selftest_sparse_read);
    selftest_register("gpt_crc32",         gpt_selftest_crc32);
    selftest_register("tmpfs_mounted",     tmpfs_selftest_mounted);
    selftest_register("timer_tsc_freq",    test_timer_tsc_freq);
    selftest_register("timer_jiffies_hz",  test_timer_jiffies_hz);
    selftest_register("uaccess",           selftest_uaccess);
    selftest_register("symlink_resolver",  symlink_selftest_resolver);
    selftest_register("symlink_ext2_rollback", symlink_selftest_ext2_rollback);
    selftest_register("deep_copy_argv_empty", deep_copy_argv_selftest_empty);
    selftest_register("deep_copy_argv_overcap", deep_copy_argv_selftest_overcap);
    selftest_register("at_random_layout",       at_random_selftest_layout);
    selftest_register("at_random_layout_even",  at_random_selftest_layout_even);
    selftest_register("at_random_entropy",      at_random_selftest_entropy);
    selftest_register("at_random_strong_only",  test_at_random_strong_only);
    selftest_register("aslr_mmap",              test_aslr_mmap);
    selftest_register("canary_single_source",   test_canary_single_source);
    selftest_register("arch_atomic_u64_or_and", test_arch_atomic_u64_or_and);
    selftest_register("entropy_quality_selftest_current_mode",
                      entropy_quality_selftest_current_mode);
    selftest_register("msr_safe",          test_msr_safe);
    selftest_register("thermal_affinity",  test_thermal_affinity);
    selftest_register("thermal_decode",    test_thermal_decode);
#endif /* !__aarch64__ */

    /* ── Scheduled (late) cases ─────────────────────────────────
     * Executed from task_init() in kernel/arch/x86_64/cpu/sched_boot.c once
     * the scheduler is live and reported with selftest_record_late().
     * These ids are the two-sided contract with the record calls in
     * sched_boot.c: a declared late case that never runs is a failure,
     * so a drifting id cannot silently drop a scheduled test.  AArch64
     * has no scheduler-side tests, so it declares none. */
#if !defined(__aarch64__)
    selftest_register_late("kernel_mutex");
    selftest_register_late("kthread_self_reap");
    /* P5 Task 4 (spec §10.1 item 4): the boot-window probe — creation
     * happened in task_init() while CPU0 scheduler_ok was still 0; this
     * case proves the marker thread actually ran under the scheduler
     * and that the runtime negative calls are rejected. */
    selftest_register_late("sched_boot_probe");
    selftest_register_late("init_pid");
    selftest_register_late("fd_refcount");
    selftest_register_late("bcache_smp_coherence");
    /* Monitor parked ⑥: per-CPU busy/idle attribution across CPUs plus
     * the epoch-idempotency contract, at tick granularity (the QEMU
     * monitor suite's epoch probe can miss sub-0.2 s migrations). */
    selftest_register_late("sched_accounting");
    selftest_register_late("pgrp_signal");
    selftest_register_late("tty_vintr");
    selftest_register_late("x86_intr");
    selftest_register_late("x86_fork_rollback");
    selftest_register_late("exec_retire");
    if (num_cpus >= 2U) {
        selftest_register_late("x86_fork_truncate");
        selftest_register_late("sched_scan_wake");
    }
    /* P4 Task 12b (spec §4.1 rows 1-3): the last-CPU resched/TLB/procstat
     * producer exists only above the historical 8-core gate, so the
     * low-core selection stays unchanged.  The expected late count
     * follows the same condition in arch_post_smp_selftest(). */
    if (num_cpus > 8U)
        selftest_register_late("dynamic_smp_last_cpu");
#endif /* !__aarch64__ */
#endif /* OS01_SELFTEST */
}
