# OPI6P-M3 Design Spec: Dual RTL8126 5GbE, PCIe `_CRS` / BAR Pre-Mapping, and SMMUv3 Bypass Check

> Date: 2026-12-30
> Milestone: `OPI6P-M3` (Orange Pi 6 Plus / CIX P1 CD8160 wired networking & SSH bring-up)
> Hardware Baseline: `docs/superpowers/reports/2026-12-29-orangepi6plus-uefi-hardware-info.md`

## 1. Goals & Scope

Deliver full wired Ethernet support for Orange Pi 6 Plus (`AARCH64_PLATFORM=opi6plus`) on top of OS01's existing `pci` bus, GICv3/GICv4 ITS MSI-X, `net_device`, and lwIP stack:

1. **ACPI IORT SMMUv3 parsing & early bypass/IRQ-storm quiescing**:
   - Parse IORT Type 4 (`SMMUV3`) nodes (`0x0B010000` PCIe SMMU, `0x0B1B0000` MMHub SMMU) in `shared/src/acpi_parse.c`.
   - Map and inspect each SMMUv3 instance during `arch_boot_controllers()` before PCIe DMA begins (`kernel/arch/aarch64/driver/smmuv3_check.c`).
   - Enforce `SMMU_IRQ_CTRL = 0` (preventing the `BiosV1.4` SMMUv3 event interrupt storm), `SMMU_CR0` bypass (`SMMUEN=0`, queues disabled), and `SMMU_GBPA.ABORT = 0` (bypass transactions pass through).
2. **Multi-root PCIe `_CRS` windows & RTL8126 BAR2/BAR4 pre-mapping**:
   - Fix `acpi_populate_pcie_ranges()` in `kernel/arch/aarch64/platform/dtb.c` to match roots by `(domain, bus)` rather than `domain` alone, because Sky1 exposes multiple non-contiguous ECAM roots on Segment 0 (`PCI3` Bus `0x30–0x4F`, `PCI2` Bus `0x60–0x7F`).
   - Populate Sky1 DSDT `_CRS` MMIO32/MMIO64 apertures (`PCI0`–`PCI4`) on `opi6plus` when `root->range_count == 0`, resolving the M1 `BAR translate failed (rc=-2)` warning on `0:49:0.0` (`00:31:00.0`) and `0:97:0.0` (`00:61:00.0`).
   - Add `pcie_prepare_rtl8126_bars()` in `kernel/arch/aarch64/bus/pci.c` to ensure upstream PCIe bridges (`00:30:00.0`, `00:60:00.0`) have Memory Space (`0x0002`) + Bus Master (`0x0004`) enabled, and pre-record/pre-map BAR2 (64 KiB MAC MMIO) and BAR4 (16 KiB MSI-X Table/PBA) for `10ec:8126` so `aarch64_pci_prepared_bar_size()`, `aarch64_pci_map_mmio()`, and `arch_pci_device_ready()` succeed cleanly.
3. **Realtek RTL8126 5GbE PCIe NIC Driver (`10ec:8126`)**:
   - Bus-neutral hardware core + production PCIe UDM driver (`kernel/driver/rtl8126.c`, `kernel/include/driver/rtl8126.h`) compiled under `ARCH_ENABLE_LWIP != 0` for both `x86_64` and `aarch64`.
   - Enables PCI Command Memory Space + Bus Master (`0x0006`) on `00:31:00.0` / `00:61:00.0` (firmware leaves `Command = 0x0000`).
   - Uses RTL8125/RTL8126 register layout: `INT_CFG0_8125` (`0x34`), `ChipCmd` (`0x37`), 32-bit `IntrMask_8125` (`0x38`) / `IntrStatus_8125` (`0x3C`), `TxPoll_8125` (`0x90`, `NPQ_8125=0x01`), `RSS_CTRL_8125` (`0x4500 = 0`), `Q_NUM_CTRL_8125` (`0x4800 = 0`), `TxDescStartAddrLow/High` (`0x20/0x24`), `RxDescAddrLow/High` (`0xE4/0xE8`), `RxMaxSize` (`0xDA`), `MaxTxPacketSize` (`0xEC`), `PHYstatus` (`0x6C`, 16-bit for 10M/100M/1G/2.5G/5G).
   - Allocates 64-bit DMA TX/RX descriptor rings (`64` TX + `64` RX, 256-byte aligned) and 2048 B packet buffers with explicit cache maintenance (`arch_flush_dcache` / `arch_inval_dcache`) for portability across both coherent (`_CCA=1`) and non-coherent buses.
   - Acquires IRQ via `devm_pci_request_irq(pdev, PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI | PCI_IRQ_FLAG_INTX, ...)` (using GICv3 ITS MSI-X -> MSI on OPI6P), waking lwIP via `sys_mbox_wake()`, with graceful polling fallback if IRQ setup fails.
   - Registers each port via `net_device_register()` (`eth0`, `eth1`) for lwIP DHCP, `wget`/`curl`, and Dropbear SSH.
   - Firmware microcode (`rtl_nic/rtl8126a-*.fw`) is intentionally deferred pending real-hardware link stability testing; the driver boots cleanly using the on-chip default PHY/MAC configuration.

## 2. Key Contracts & Safety Invariants

- **Stack-frame budget**: All new functions in `kernel/arch/aarch64/` and `kernel/driver/rtl8126.c` stay well under the 512-byte stack-frame audit budget; ring/device state is heap-allocated.
- **UEFI LLP64 compatibility**: `shared/include/arch/aarch64/acpi.h` and `shared/src/acpi_parse.c` are compiled into `BOOTAA64.EFI` (`posix-uefi`); use fixed-width `uint32_t`/`uint64_t` and zero `UINT16_C` macros.
- **DMA quarantine on teardown**: `rtl8126_stop()` disables interrupts, clears `ChipCmd`, and waits for DMA quiesce before releasing DMA pages; if the chip is unresponsive (`0xFFFFFFFF` / timeout), it returns `DEVICE_UNSAFE` and leaks DMA pages rather than freeing live DMA memory.
- **Multi-port independence**: Dual RTL8126 devices (`00:31:00.0`, `00:61:00.0`) carry fully independent per-device state (`struct rtl8126_dev`), DMA rings, IRQ handlers, and `struct net_device` instances.

## 3. Verification Gates

1. `python3 scripts/audit_libc_api.py --audit`
2. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4` (including new `test_aarch64_smmuv3` and `test_rtl8126` suites)
3. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel.bin`
4. `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel build/aarch64-clang/uefi/BOOTAA64.EFI` for `qemu-virt`, `rpi5`, `dragon-q8b`, and `opi6plus`
5. Headless QEMU `aarch64` regression check (zero breakage on `qemu-virt`)
6. Real-hardware verification checklist on Orange Pi 6 Plus: SMMUv3 bypass log, `00:31:00.0` + `00:61:00.0` BAR2/BAR4 + ITS MSI-X bind, `eth0`/`eth1` link up, DHCP lease, `wget`/`curl`, and Dropbear SSH login.
