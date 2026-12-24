# ACPI / uACPI Physical Hardware Regression Checklist (AMD Ryzen 9 7845HX)

This checklist provides a repeatable verification procedure for OS01's uACPI `7.0.0` AML stack (AML-1 through AML-4: full AML namespace, `_PRT`/`_CRS` routing, shared level-triggered SCI via `IRQF_SHARED`, `MAX_GSI=64`, fixed power-button event, and GPE finalization) on bare-metal x86_64 hardware, anchored on the **AMD Ryzen 9 7845HX** test machine.

## 1. Build & Deploy

Build the x86_64 UEFI disk image (standard release image for timing baselines, or `KERNEL_LOCKDEP=1` variant for lock-ordering verification):

```bash
# Standard image (build/x86_64-clang/image/disk.img)
TMPDIR=/tmp make -j"$(nproc)" PROFILE=x86_64-clang lib kernel.bin validate-uefi disk.img

# Lockdep-enabled image (build/x86_64-clang/image/lockdep/disk.img)
TMPDIR=/tmp make -j"$(nproc)" PROFILE=x86_64-clang KERNEL_LOCKDEP=1 lib kernel.bin validate-uefi "$(pwd)/build/x86_64-clang/image/lockdep/disk.img"
```

Deploy to the target machine using whichever workflow is active on the bench:
- **UEFI ESP / USB flash**: write `build/x86_64-clang/image/disk.img` (or `image/lockdep/disk.img`) to the test media, or copy the built `kernel.bin` onto the existing ESP alongside a known-good fallback kernel.
- **Over SSH (`scp` / `ospkg`)**: transfer updated userland/kernel artifacts over the local LAN (`scp` into the mounted ESP or install via `ospkg` when packaging a kernel update), keeping the previous kernel entry intact for instant rollback.

## 2. Boot & `/proc/dmesg` Verification

After booting to the OS01 shell (or connecting via Dropbear SSH), inspect `/proc/dmesg` and verify each item below:

```sh
cat /proc/dmesg | grep -E "acpi:|irq:|ioapic:|LOCKDEP|PANIC"
```

| Check | Expected Observation |
| --- | --- |
| uACPI version & namespace init | `acpi: uACPI namespace initialized (v7.0.0)` present with zero `uacpi_initialize failed` or `uacpi_namespace_load failed` errors |
| Namespace load timing | Record boot timestamp delta from RSDP/FADT discovery to `uACPI namespace initialized`; flag any regression > 500 ms |
| `_PRT` PCI IRQ routing | `acpi: _PRT summary routed=<N>` reports non-zero routed links and matches PCIe/NVMe/NIC/USB devices without GSI overflow (`MAX_GSI=64`) |
| Fixed power-button event | `acpi: power button fixed event installed` logged cleanly |
| GPE finalization | `acpi: GPE initialization finalized` logged cleanly without AML execution faults |
| Lockdep & diagnostics | Zero `LOCKDEP VIOLATION`, `Assertion failed`, or unhandled exception lines |

## 3. Shared SCI & Interrupt Storm Check

On AMD Ryzen 9 7845HX laptops/mini-PCs, the ACPI SCI (typically GSI 9, level-triggered active-low) is frequently shared with PCIe PME, SMBus, or Embedded Controller (EC) sources.

1. Confirm the SCI vector was registered with `IRQF_SHARED | IRQF_TRIGGER_LEVEL` and does not collide destructively with PCI/IOAPIC devices.
2. Leave the system idle at the shell for 60 seconds and sample interrupt/log activity:
   - Verify no continuous SCI interrupt storm (CPU usage remains near idle and `/proc/dmesg` does not spam unhandled IRQ warnings).
   - Exercise NVMe disk I/O and network traffic (`ping` / `scp`) to confirm shared or adjacent GSIs up to GSI 63 deliver interrupts cleanly without starvation.
3. Verify `_OSI` firmware compatibility:
   - OS01 leaves uACPI's built-in Windows `_OSI` chain enabled by default so AMD Ryzen 9 7845HX firmware initializes PCIe/USB/power-button paths normally.
   - Only if a specific BIOS quirk surfaces should a board quirk call `acpi_osi_set_policy_hook()`.

## 4. Power Management & Physical Power Button

Run these three tests in order and confirm clean hardware transitions:

1. **Software `_S5` poweroff**:
   - Run `poweroff` in the OS01 shell.
   - Confirm `acpi: entering S5 sleep state via uACPI` is logged and the machine powers off cleanly (fans and power LED off without hanging).
2. **FADT reboot**:
   - Boot OS01 and run `reboot`.
   - Confirm `acpi: triggering reboot via uACPI FADT reset` is logged and the machine resets cleanly back through UEFI POST.
3. **Physical power button (shared SCI -> deferred `_S5`)**:
   - Boot OS01 to the shell prompt and press the chassis power button briefly once.
   - Confirm `acpi: power button event -> S5 poweroff` followed by `acpi: entering S5 sleep state via uACPI` is logged (on serial/console if attached) and the machine powers off cleanly without hard-IRQ deadlock or lockdep warnings.

## 5. Diagnostic Capture & Rollback

- **Collect a bugreport bundle** on any warning, hang, or unexpected ACPI failure:
  ```sh
  bugreport
  ```
  Archive the generated bundle (containing `/proc/dmesg`, ACPI summary logs, and system state) and copy it off the machine via `scp`.
- **Emergency rollback / barebones comparison**:
  - Boot the previous known-good kernel on the ESP, or rebuild with `OS01_HAS_AML=0` (where supported) to isolate AML-specific regressions from non-ACPI kernel changes.
