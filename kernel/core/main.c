#include <core/printk.h>      // serial_printk (still printed from kernel_main)
#include <core/bootinfo.h>    // struct boot_context (used by signature)
#include <core/boot_failure.h>
#include <core/panic.h>
#include <driver/testchan.h>
#include <driver/pvpanic.h>
#include <selftest/ktest.h>
#include <log/log.h>
#include <memory/memory.h>
#include <arch/cpu.h>         // arch_cycle_counter, arch_cpu_halt
#include <arch/boot.h>        // arch_* boot facade hooks and OS01_HAS_* feature gates
#include <random/random.h>    // random_init
#include <trace/event.h>    // event_trace_init

_Static_assert(BOOT_CONTEXT_VERSION_V3 == 3u, "boot_context v3");
_Static_assert(BOOT_CONTEXT_V3_SIZE == 200u, "boot_context v3 wire size");
_Static_assert(BOOT_CONTEXT_VERSION == 6u, "boot_context v6");
_Static_assert(sizeof(struct boot_device_info) == 40, "boot_device_info ABI");
_Static_assert(__builtin_offsetof(struct boot_context, boot_device) == 136,
               "boot_device offset");
_Static_assert(__builtin_offsetof(struct boot_context, ext) == BOOT_CONTEXT_V3_SIZE,
               "ext offset");
_Static_assert(sizeof(struct boot_context) == BOOT_CONTEXT_SIZE,
               "boot_context v6 frozen ABI");

#if OS01_HAS_VFS
#include <fs/boot.h>          // fs_boot_prepare / _mounts / _probe_devfs
#include <tty/boot.h>         // tty_boot_init
#include <tty/pty.h>          // pty_init
#endif

#if OS01_HAS_USERSPACE
#include <init/userspace.h>   // kernel_start_userspace
#endif

#if defined(OS01_SELFTEST) && OS01_HAS_INTR_FAULT_PROBE
#include <selftest/ktest.h>
#include <arch/x86_64/intr_fault_probe.h>   // x86_intr_fault_probe_run
#endif

// ── Stack canary (single source: kernel/core/stack_chk.c) ──
// kernel_main() replaces __stack_chk_guard with arch_cycle_counter() as
// its first statement (canary fail-closed if CSPRNG is not yet seeded).
// __stack_chk_fail itself lives in stack_chk.c per AAGU-4 spec §2.1.
extern unsigned long __stack_chk_guard;

#ifdef OS01_CANARY_SELFTEST
void arch_canary_selftest_trip(void);
#endif

// ═══════════════════════════════════════════════════════════════
//  Kernel init — called from head.S after bootloader handoff
// ═══════════════════════════════════════════════════════════════
//
//  Init phases (ordered by dependency):
//    1. CPU + interrupt infrastructure
//    2. Memory subsystem (PMM, VMM)
//    3. Interrupt controllers
//    4. Timers & per-CPU local structures
//    5. Device IRQ registration & subsystems
//    6. Storage + filesystem (AHCI, VFS, FAT, devfs) [if OS01_HAS_VFS]
//    7. Console TTY [if OS01_HAS_VFS]
//    8. Per-CPU + SMP bringup
//    9. Scheduler + user-space init (/init.elf) [if OS01_HAS_USERSPACE]
//
__attribute__((no_stack_protector))
int kernel_main(const struct boot_context *bootctx)
{
    // ═══ 0. Stack canary — MUST be the first statement ════════
    __stack_chk_guard = arch_cycle_counter() ^ 0xDEADBEEFCAFEBABE;

#ifdef OS01_CANARY_SELFTEST
    arch_canary_selftest_trip();
    __builtin_unreachable();
#endif

    // ═══ 0.5. Handoff sanity ══════════════════════════════════
    if (!boot_context_valid(arch_boot_context_virt(bootctx))) {
        arch_early_panic("corrupt UEFI handoff");
    }

    // ═══ 1. CPU + interrupt infrastructure ═══════════════════
    arch_early_init(bootctx);
    bootctx = arch_boot_context_virt(bootctx);

    {
        int ext_rc = arch_boot_ext_check_required(bootctx);
        if (ext_rc != 0) {
            log_err("boot: required boot_ext check failed (rc=%d)\n", ext_rc);
            boot_failure_stop("boot", "boot-ext", ext_rc, -1, -1);
        }
    }

    ktest_config_init_early(bootctx);

    // ═══ 2. Memory subsystem ═════════════════════════════════
    arch_boot_memory(bootctx);

    // ═══ 2.5. Pre-subsystem selftest / fault probe ════════════
    arch_pre_subsys_selftest(bootctx);

    // ═══ 3. Subsystem framework / interrupt controller ═══════
    arch_boot_controllers(bootctx);

    // ═══ 4. BSP per-CPU registration ══════════════════════════
    arch_boot_percpu();

    // ═══ 5. Devices & time facilities ═════════════════════════
    ktest_config_init();
    arch_boot_devices(bootctx);
    virtio_console_init();
    pvpanic_init();

    // ═══ 5.1. Checkpoint: devices ═════════════════════════════
    {
        const char *comp = NULL;
        int rc = arch_boot_validate(ARCH_BOOT_CHECK_DEVICES, &comp);
        if (rc != 0)
            boot_failure_stop("subsys", comp ? comp : "boot-contract", rc, -1, 0);
        log_info("[boot-4] checkpoint=devices status=ok\n");
    }

    // ═══ 5.2. Seed the CSPRNG pool ════════════════════════════
    random_init(arch_boot_context_virt(bootctx));

#if defined(OS01_SELFTEST) && OS01_HAS_INTR_FAULT_PROBE
    if (KTEST_FAILPOINT("x86.intr_fault.bp") ||
        KTEST_FAILPOINT("x86.intr_fault.nmi") ||
        KTEST_FAILPOINT("x86.intr_fault.trace_read") ||
        KTEST_FAILPOINT("x86.intr_fault.trace_bad_fp")) {
        x86_intr_fault_probe_run();
        for (;;) arch_cpu_halt();
    }
#endif

#if OS01_HAS_VFS
    // ═══ 6. FS bring-up + device node registration ═══════════
    int fs_prep = fs_boot_prepare();
    if (fs_prep != 0)
        boot_failure_stop("fs", "devfs", fs_prep, -1, -1);

#if defined(CAPACITY_TEST) && CAPACITY_TEST
    void arch10_capacity_fixture_init(void);
    arch10_capacity_fixture_init();
#endif

#if defined(KERNEL_SANITIZER_TEST_UBSAN) || defined(KERNEL_SANITIZER_TEST_KASAN) || \
    defined(KERNEL_SANITIZER_TEST_KASAN_STACK) || defined(KERNEL_SANITIZER_TEST_KASAN_GLOBAL)
    // Sanitizer probe fixture (KERNEL_SANITIZER_TEST=ubsan|kasan): trigger
    // one genuine compiler-instrumented violation, report + panic.  The
    // fixture source is only linked in sanitizer-probe builds; the normal
    // build carries neither the call nor the symbol.
    void sanitizer_probe_run(void);
    sanitizer_probe_run();
#endif

    int pty_rc = pty_init();
    if (pty_rc != 0)
        boot_failure_stop("pty", "ptmx", pty_rc, -1, -1);

    if (arch_boot_device_nodes() != 0)
        kpanic("arch_boot_device_nodes failed\n");
    (void)testchan_devfs_init();
#ifdef OS01_SELFTEST
    if (ktest_fault_active("panic")) {
        kpanic("ktest controlled panic");
    }
#endif

    fs_boot_mounts(boot_context_valid(bootctx) ? bootctx : NULL);
    fs_boot_scan_secondary_disks();

    // ═══ 7. Console TTY + /dev smoke probe ════════════════════
    int tty_rc = tty_boot_init();
    if (tty_rc != 0)
        boot_failure_stop("tty", "console", tty_rc, -1, -1);
    fs_boot_probe_devfs();
#endif /* OS01_HAS_VFS */

    // ═══ 7.5. SMP prepare ═════════════════════════════════════
    arch_boot_smp_prepare();

    // ═══ 7.6. Checkpoint: pre-smp ═════════════════════════════
    {
        const char *comp = NULL;
        int rc = arch_boot_validate(ARCH_BOOT_CHECK_PRE_SMP, &comp);
        if (rc != 0)
            boot_failure_stop("subsys", comp ? comp : "boot-contract", rc, -1, 0);
        log_info("[boot-4] checkpoint=pre-smp status=ok\n");
    }

    // ═══ 8. Per-CPU + SMP ════════════════════════════════════
    arch_boot_aps();

    // ═══ 8.2. Arch runtime bringup ════════════════════════════
    arch_boot_runtime();

    // ═══ 8.3. Checkpoint: runtime ═════════════════════════════
    {
        const char *comp = NULL;
        int rc = arch_boot_validate(ARCH_BOOT_CHECK_RUNTIME, &comp);
        if (rc != 0)
            boot_failure_stop("subsys", comp ? comp : "boot-contract", rc, -1, 0);
        log_info("[boot-4] checkpoint=runtime status=ok\n");
    }

#ifdef CONFIG_KERNEL_EVENT_TRACE
    // ═══ 8.4. Per-CPU event tracing ════════════════════════════
    // The topology is published and TSC calibration has ended.  Losing
    // the ring table only costs /proc/trace; the kernel keeps booting.
    if (event_trace_init() != 0) {
        log_warn("trace: per-CPU event ring table unavailable\n");
    }
#ifdef CONFIG_EVENT_TRACE_TESTD
    else {
        // One real cross-CPU TLB shootdown while nothing else runs, so
        // the acceptance can match its completion in a later snapshot.
        event_trace_testd_probe();
    }
#endif
#endif

    // ═══ 8.5. Post-SMP selftest & probes ══════════════════════
    arch_post_smp_selftest();

#if OS01_HAS_USERSPACE
    // ═══ 9. Scheduler + user-space init ══════════════════════
    kernel_start_userspace();
#else
    // ═══ Non-userspace architectures: enter kernel idle loop ══
    arch_start_kernel_idle();
#endif

    while (1) arch_cpu_halt();
    return 0;
}
