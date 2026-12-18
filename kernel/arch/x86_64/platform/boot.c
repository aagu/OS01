// kernel/arch/x86_64/platform/boot.c — Boot-time x86 helpers extracted
// from kernel/core/main.c as part of the kernel-main refactor (Tasks 2
// and 4).  Owns:
//
//   • x86_64_boot_device_nodes()  — register keyboard/mouse/fb chrdevs
//                                    (Task 2).
//   • x86_64_boot_early()         — framebuffer Pos + x86_task_init_early
//                                    + IDT (sys_vector + irq_install) +
//                                    serial + EFER NXE (Task 4).
//   • x86_64_boot_subsystems()    — arch_boot_rsdp + arch_register_subsys
//                                    + subsys_init_all phases 3-6 (Task 4).
//
// See kernel/include/arch/x86_64/boot.h for the public contracts.
//
// x86_64_boot_early() lives here (under platform/) because its payload is
// tightly bound to x86-only infrastructure: the EFER.NXE MSR, the IDT
// install helpers, and the 8250-style serial port.  x86_task_init_early()
// captures the boot CR3 into init_mm/init_thread, loads TR, and programs
// the early BSP TSS.
//
// x86_64_boot_subsystems() must run BEFORE any device driver that reads
// RSDP (acpi, ahci), which is why arch_boot_rsdp is assigned here, ahead
// of arch_register_subsys() and the subsys_init_all() walk that drains
// SUBSYS_INITCALL phase 3-6.
//
// The mouse branch in x86_64_boot_device_nodes() must remain gated on
// subsys_status("mouse") == 1; the i8042 PS/2 mouse subsystem is only
// present on machines where the QEMU -device ps2-mouse or equivalent is
// configured.  Without the gate, mouse_register would race into a
// half-initialised controller.
//
// Call order in kernel_main:
//   x86_64_boot_early(bootctx);
//   x86_64_boot_memory(bootctx);
//   x86_64_boot_subsystems(bootctx);
//   random_init(bootctx);          // stays in main.c
//   fs_boot_prepare();
//   pty_init();
//   x86_64_boot_device_nodes();
//   fs_boot_mounts();
//   tty_boot_init();
//   fs_boot_probe_devfs();
//   // per-CPU/AP boot

#include <arch/x86_64/boot.h>
#include <arch/boot.h>
#include <selftest/boot_contract_fixture.h>

#include <core/bootinfo.h>
#include <arch/x86_64/boot_ext.h>
#include <memory/memory.h>         /* struct boot_context (graphics,
                                      firmware fields)                   */
#include <core/printk.h>           /* Pos, frame_buffer_*                */
#include <driver/serial.h>         /* init_serial, serial_printk,
                                      write_serial                       */
#include <arch/cpu.h>              /* arch_cpu_enable_nx, arch_cpu_halt  */
#include <arch/x86_64/task_arch.h> /* x86_task_init_early                */
#include <arch/x86_64/gate.h>             /* sys_vector_install                 */
#include <intr/interrupt.h>        /* irq_install                        */
#include <arch/x86_64/spinlock.h>   /* spin_init                          */
#include <arch/subsys.h>           /* arch_boot_rsdp, arch_register_subsys*/
#include <subsys/subsys.h>         /* subsys_init_phase                  */
#include <arch/x86_64/platform/boot_irq.h>  /* BOOT-2 context/runtime  */
#include <arch/x86_64/apic.h>
#include <arch/x86_64/pat.h>

const struct boot_context *arch_boot_context_virt(const struct boot_context *bootctx)
{
    return bootctx;
}
#include <driver/fb_cache.h>             /* lapic_timer_calibrate (BOOT-2)     */
#include <arch/x86_64/smp_boot.h> /* x86_64_boot_percpu (BOOT-2 early)  */
#include <percpu/percpu.h>
#include <device/boot.h>
#include <core/panic.h>

#include <driver/keyboard.h>
#include <driver/mouse.h>
#include <driver/xhci_hid.h>
#include <driver/fb.h>
#include <driver/fb_state.h>
#include <log/log.h>
#include <driver/fb_test.h>
#include <driver/gfx.h>
#include <fs/devfs.h>
#include <log/log.h>
#include <errno.h>
#include <selftest/boot_failure_fixture.h>

// ── Stage 1 of 3: early CPU + interrupt infrastructure ───────
// Mirrors the legacy lines 90-108 of kernel_main(): record the firmware
// framebuffer base into Pos so the early printk layer can address it,
// then bring up the IDT (syscall + IRQ entries), bring up the serial
// port (hardware only — IER=0), and finally enable EFER.NXE so user
// pages can be marked no-execute.  All log lines and call ordering are
// preserved verbatim.
void x86_64_boot_early(const struct boot_context *bootctx)
{
    percpu_init_bsp_early();
    printk_boot_fb_init(&bootctx->graphics);

    struct fb_info info = {
        .width = bootctx->graphics.HorizontalResolution,
        .height = bootctx->graphics.VerticalResolution,
        .stride = (bootctx->graphics.PixelsPerScanLine ? bootctx->graphics.PixelsPerScanLine : bootctx->graphics.HorizontalResolution) * sizeof(uint32_t),
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    fb_bootstrap_state(bootctx->graphics.FrameBufferBase,
                       bootctx->graphics.FrameBufferSize,
                       &info);

    x86_task_init_early();

    sys_vector_install();      // syscall + exception IDT entries
    irq_install();             // IRQ 0x20–0x37 IDT entries

    // Serial: hardware init only (IER=0, no IRQ yet).
    init_serial();             // baud/line/FIFO — for serial_printk
    log_info("serial port init succeed\n");

    // EFER NXE — enable No-eXecute for user-space page tables
    arch_cpu_enable_nx();
    log_info("EFER: NXE enabled\n");

    // PAT — reprogram PAT1 to Write-Combining before early framebuffer mapping
    x86_pat_init();
    if (x86_pat_wc_supported()) {
        fb_cache_policy_set(FB_CACHE_POLICY_WRITECOMBINE);
        log_info("PAT: PAT1=WC enabled\n");
    }
}

// ── Stage 3 of 3: subsystem framework (phases 3-6) ───────────
// Mirrors the legacy lines 125-135 of kernel_main().  arch_boot_rsdp
// MUST be set before arch_register_subsys() because the registered
// phase-3 acpi initcall reads it.  subsys_init_all() then drains
// SUBSYS_INITCALL entries for:
//   Phase 3: interrupt controllers (apic, pic)
//   Phase 4: timers (timer, pit, lapic-timer)
//   Phase 5: device IRQs (keyboard, serial)
//   Phase 6: storage (ahci)
// (See kernel/include/subsys/subsys.h for the phase definitions.)
uint64_t arch_boot_rsdp = 0;

void x86_64_boot_controllers(const struct boot_context *bootctx)
{
    // ═══ RSDP: 传递给 arch 子系统 ═══
    arch_boot_rsdp = bootctx->firmware.acpi_rsdp;

    boot3_test_early_init();

    arch_register_subsys();
    if (subsys_status("apic") == -999) {
        kpanic("apic: required subsys registration missing\n");
    }
    boot4_test_register();

#if defined(X86_BOOT_IRQ_TIME_TEST)
    {
        /* Isolated variant identity (spec §7.2).  rtc-timeout implies
         * FORCE_RTC, so the more specific case must win the #if. */
#if defined(X86_BOOT_IRQ_TIME_RTC_TIMEOUT)
        log_info("[boot-2-test] variant=boot-irq-time-rtc-timeout\n");
#elif defined(X86_BOOT_IRQ_TIME_FORCE_RTC)
        log_info("[boot-2-test] variant=boot-irq-time-force-rtc\n");
#elif defined(X86_BOOT_IRQ_TIME_BSP_LAPIC_FAIL)
        log_info("[boot-2-test] variant=boot-irq-time-bsp-lapic-fail\n");
#elif defined(X86_BOOT_IRQ_TIME_UNSAFE_OPEN)
        log_info("[boot-2-test] variant=boot-irq-time-unsafe-open\n");
#endif
    }
#endif
#if defined(X86_BOOT_IRQ_TIME_UNSAFE_OPEN)
    /* unsafe-open: the controlled window is opened BEFORE the context
     * exists — the state machine must fail closed here, before any
     * sti/GS read. */
    x86_boot_irq_calibration_begin();
#endif
    /* BOOT-2 phased orchestration: controllers first */
    subsys_init_phase(SUBSYS_PHASE_CONTROLLERS);
}

void x86_64_boot_devices(const struct boot_context *bootctx)
{
    (void)bootctx;
    subsys_init_phase(SUBSYS_PHASE_TIME);

    /* BOOT-2 Task 3: the LAPIC calibration runs once at phase-4 end,
     * reading the FINAL clocksource result (no same-phase link-order
     * dependency; the stub was installed by lapic_timer_init above). */
    lapic_timer_calibrate();

    x86_boot_irq_runtime_open();

#ifdef X86_BOOT_IRQ_TIME_TEST
    log_info("[boot-2-test] devices-begin\n");
#endif
    subsys_init_phase(SUBSYS_PHASE_DEVICE_IRQ);
    subsys_init_phase(SUBSYS_PHASE_STORAGE);

    int dev_res = device_boot_result();
    if (dev_res != 0) {
        kpanic("device boot failed: %d\n", dev_res);
    }
}


// ── Task-2 helper: chrdev registration through devfs ─────────
// The keyboard and mouse operations tables live with their drivers
// (kernel/driver/keyboard.c and kernel/driver/mouse.c): the file-aware
// hooks (open / read_file / poll_file / release_file) reach the input
// route from there, so this boot path only registers them.
//
// /dev/mouse is gated on PS/2 mouse availability or a bound USB Boot mouse.

int x86_64_boot_device_nodes(void)
{
    int ret;

    if (subsys_status("keyboard") == 1 || xhci_hid_keyboard_bound()) {
        keyboard_input_init();
        ret = devfs_register_chrdev("keyboard", NULL, &keyboard_ops);
        if (ret != 0 && ret != -EEXIST) {
            log_err("keyboard: failed to register /dev/keyboard (%d)\n", ret);
            return ret;
        }
    }

    if (subsys_status("mouse") == 1 || xhci_hid_mouse_bound()) {
        mouse_input_init();
        ret = devfs_register_chrdev("mouse", NULL, &mouse_ops);
        if (ret != 0 && ret != -EEXIST)
            log_err("mouse: failed to register /dev/mouse (%d)\n", ret);
    }

    // fb_ops is defined in kernel/driver/fb.c; no header declares it
    // (it's only consumed from this boot path).
    extern const struct devfs_ops fb_ops;
    ret = devfs_register_chrdev("fb", NULL, &fb_ops);
    if (ret != 0 && ret != -EEXIST) {
        log_err("fb: failed to register /dev/fb (%d)\n", ret);
        return ret;
    }

    // /dev/gfx0 — bounded 2D present device (gfx 2D API plan, Task 2).
    // Gate gfx_init() consumer startup on successful devfs registration.
    ret = devfs_register_chrdev("gfx0", NULL, &gfx_ops);
    if (ret == 0 || ret == -EEXIST) {
        gfx_init();
    } else {
        log_err("gfx0: failed to register /dev/gfx0 (%d)\n", ret);
    }

#ifdef FB_RESOLUTION_TEST
    // /dev/fbtest — controlled fault-injection surface (QEMU resolution
    // switcher Task 9).  Registered here (post-devfs_init) rather than in
    // bga_probe: the BGA probe runs in subsystem phase 6, before
    // fs_boot_prepare() mounts devfs.  Production builds do not compile
    // this branch or link driver/fb_test.c.
    if (fb_test_init() != 0)
        log_err("fbtest: failed to register /dev/fbtest\n");
#endif

    return 0;
}

// ── Boot Facade Strong Overrides ─────────────────────────────

void arch_early_init(const struct boot_context *bootctx)
{
    x86_64_boot_early(bootctx);
    extern void debugcon_init(void);
    debugcon_init();
}

void arch_boot_controllers(const struct boot_context *bootctx)
{
    x86_64_boot_controllers(bootctx);
}

void arch_boot_devices(const struct boot_context *bootctx)
{
    x86_64_boot_devices(bootctx);
}

int arch_boot_device_nodes(void)
{
    return x86_64_boot_device_nodes();
}

int arch_boot_ext_check_required(const struct boot_context *bootctx)
{
    if (!bootctx || !boot_context_valid(bootctx))
        return -EINVAL;
    if ((bootctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return 0;
    if (bootctx->ext.phys > X86_64_EARLY_DIRECT_MAP_LIMIT ||
        (uint64_t)bootctx->ext.size > X86_64_EARLY_DIRECT_MAP_LIMIT - bootctx->ext.phys)
        return -EINVAL;
    const void *ext_va = (const void *)Phy_To_Virt(bootctx->ext.phys);
    int rc = x86_64_boot_ext_check_required_at(bootctx, ext_va,
                                               X86_64_EARLY_DIRECT_MAP_LIMIT);
    if (rc == BOOT_EXT_OK)
        return 0;
    return (rc == BOOT_EXT_ERR_UNSUPPORTED) ? -ENOTSUP : -EINVAL;
}

int arch_boot_disk_profile_id(const struct boot_context *bootctx,
                              uint32_t *profile_id_out)
{
    (void)bootctx;
    if (!profile_id_out)
        return -EINVAL;
    *profile_id_out = 0u;
    return 0;
}

void arch_early_panic(const char *msg)
{
    (void)msg;
    const char *p = "\n*** Corrupt UEFI handoff ***\n";
    for (; *p; p++) write_serial(*p);
    while (1) arch_cpu_halt();
}

static int x86_usb_host_init(void)
{
    return 0;
}

static const char *const x86_usb_host_requires[] = { "device-boot" };

static int x86_usb_host_register(void)
{
    return register_subsys_deps("usb-host", x86_usb_host_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                x86_usb_host_requires, 1);
}
SUBSYS_INITCALL(x86_usb_host_register);

const char *arch_platform_name(void)
{
    return "x86_64-uefi";
}

