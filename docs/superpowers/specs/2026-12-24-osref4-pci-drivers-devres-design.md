# OSREF-4 Phase 3: Cross-Arch PCI Drivers `devres` Migration Design

- **Date**: 2026-12-24
- **Branch**: `feat/osref4-pci-drivers-devres`
- **Base**: `origin/master` (`f44f8cc`)
- **Scope**: Migrate the four remaining cross-arch PCI drivers (`pvpanic`, `ahci`, `e1000`, `virtio_net_pci` + `virtio_pci`) onto OSREF-4 Phase 2 UDM/PCI `devres` primitives (`devm_kzalloc`, `devm_pci_map_bar_mmio`, `devm_pci_iomap_range`, `devm_pci_request_irq`, `devm_request_irq`, `devm_quarantine_retain_ptr`), preserving all existing hardware teardown ordering, `DEVICE_UNSAFE` quarantine invariants, and ARCH-9 fault-injection hooks.

## 1. Motivation & Goals

OSREF-4 Phase 2 (`6061939`..`f44f8cc`) delivered the bus-neutral `devm_mmio_map`, PCI `devm_pci_iomap_range` / `devm_pci_map_bar_mmio` / `devm_pci_request_irq`, and `DEVRES_FLAG_RETAIN_ON_UNSAFE` (`devm_quarantine_retain_ptr`) semantics, and migrated `xhci_pci`.

The four remaining cross-arch PCI drivers in `kernel/driver/` still manage BAR MMIO mappings, private driver structs, PCI IRQ vectors, and quarantine memory retention manually:

1. **`kernel/driver/pvpanic.c`**: Maps BAR0 via raw `pci_map_bar_mmio()`; never unmaps on `cap == 0` failure or `pvpanic_pci_remove()`.
2. **`kernel/driver/ahci.c`**: Allocates `struct ahci_controller` with raw `kmalloc()` and maps ABAR5 with raw `pci_iomap_range()`, repeating unwind code across 4 error paths and checking `if (!pdev->dev.quarantined) kfree(ctrl)` in `ahci_remove()`.
3. **`kernel/driver/e1000.c`**: Maps BAR0 via raw `pci_map_bar_mmio()`, allocates `inst` and `ndev` with raw `kmalloc()`, duplicates MSI-X/MSI vector alloc + request + unwind boilerplate, and manually checks `if (!pdev->dev.quarantined) kfree(inst)` in `e1000_remove()`.
4. **`kernel/driver/virtio_net_pci.c` + `kernel/bus/virtio/virtio_pci.c`**: Allocates `inst` with raw `kmalloc()`, maps 4 VirtIO capability BARs with raw `pci_iomap_range()`, duplicates MSI-X/INTx allocation & release boilerplate (`vnp_setup_irqs` / `vnp_release_irqs`), and manually branches on `DEVICE_UNSAFE` (`device_quarantine(&pdev->dev, inst)` vs `kfree(inst)`).

## 2. Design Per Driver

### 2.1 `pvpanic` (`kernel/driver/pvpanic.c`)
- Replace `pci_map_bar_mmio(pdev, 0, 1ULL, ...)` with `devm_pci_map_bar_mmio(pdev, 0, 1ULL, ...)`.
- Both `cap == 0` probe failure and `pvpanic_pci_remove()` now automatically unmap BAR0 via `devres_release_all(&pdev->dev)`.

### 2.2 `ahci` (`kernel/driver/ahci.c`)
- Allocate `ctrl` with `devm_kzalloc(&pdev->dev, sizeof(*ctrl))` and tag it via `devm_quarantine_retain_ptr(&pdev->dev, ctrl)`.
- Map BAR5 ABAR with `devm_pci_iomap_range(pdev, 5, 0, sizeof(HBA_MEM), &hba_virt)` and tag `hba_virt` via `devm_quarantine_retain_ptr(&pdev->dev, hba_virt)`.
- Preserve exact hardware teardown order in `ahci_remove()`:
  1. `pci_interrupts_disable(pdev)`
  2. Per-port `ahci_port_teardown_dma(port, true)` (which calls `device_quarantine()` if engine stop fails) and `block_device_unregister_boot(port->bdev)`
  3. Unregister IRQ if registered
  4. `pci_set_bus_master(pdev, false)`
  5. Clear `pdev->driver_data = NULL` only when `!pdev->dev.quarantined`.
- Remove manual `kfree(ctrl)` in both `ahci_probe()` error paths and `ahci_remove()`; `devres_release_all(&pdev->dev)` frees `ctrl` and unmaps `hba_virt` normally, or retains both on `dev->devres_quarantined_head` when `pdev->dev.quarantined == true`.

### 2.3 `e1000` (`kernel/driver/e1000.c` + `kernel/include/driver/e1000.h`)
- Add `void *irq_handle;` to `struct e1000_instance`.
- Map BAR0 via `devm_pci_map_bar_mmio(pdev, 0U, 0x20000ULL, &mmio_phys, &mmio_virt, NULL)` and tag `mmio_virt` via `devm_quarantine_retain_ptr(&pdev->dev, mmio_virt)`.
- Allocate `inst` via `devm_kzalloc(&pdev->dev, sizeof(*inst))` and tag `inst` via `devm_quarantine_retain_ptr(&pdev->dev, inst)`.
- Tier 1 IRQ (MSI-X / MSI): use `devm_pci_request_irq(pdev, PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI, e1000_msi_handler, inst, "e1000", &irq_info)`. Store `inst->irq_handle = irq_info.handle`.
- Tier 2 IRQ (INTx): preserve `arch9_fault_should_force_irq_conflict()` GSI redirection verbatim and register via `devm_request_irq(&pdev->dev, gsi_to_register, e1000_msi_handler, inst, "e1000")`.
- Allocate `ndev` via `devm_kzalloc(&pdev->dev, sizeof(*ndev))`.
- On `err_unwind_irq` and `e1000_remove()`:
  - Silence hardware registers and `pci_interrupts_disable(pdev)` first.
  - Release IRQs synchronously (`devm_pci_free_irq(pdev, inst->irq_handle)` / `devm_free_irq(&pdev->dev, inst->gsi, inst)`) BEFORE unregistering `ndev` and freeing DMA rings so no IRQ handler can race teardown.
  - Unregister `ndev` (`net_device_unregister_boot`) and `devm_kfree(&pdev->dev, inst->ndev)`.
  - Disable bus master (`pci_set_bus_master(pdev, false)`) and free DMA (`e1000_free_dma(inst)`).
  - Clear `pdev->driver_data = NULL` when `!pdev->dev.quarantined`; `inst` and `mmio_virt` are released or retained by `devres_release_all(&pdev->dev)`.

### 2.4 `virtio_net_pci` & `virtio_pci` (`kernel/driver/virtio_net_pci.c`, `kernel/bus/virtio/virtio_pci.c`)
- In `virtio_pci.c` (`vp_map_cap_region`): replace `pci_iomap_range(...)` with `devm_pci_iomap_range(...)`.
- In `virtio_net_pci.c`:
  - Replace `msix_allocated`/`msix_requested`/`intx_registered`/`intx_gsi` fields in `struct virtio_net_pci_instance` with `void *irq_handle;`.
  - Allocate `inst` via `devm_kzalloc(&pdev->dev, sizeof(*inst))` and tag `inst` via `devm_quarantine_retain_ptr(&pdev->dev, inst)`.
  - After `virtio_pci_modern_init(&inst->vp, pdev)`, tag each mapped capability base (`common`, `notify`, `isr`, `device`) via `devm_quarantine_retain_ptr(&pdev->dev, ...)` so quarantined devices keep their MMIO windows intact.
  - Rewrite `vnp_setup_irqs()` using `devm_pci_request_irq()`:
    - Tier 1: `devm_pci_request_irq(pdev, PCI_IRQ_FLAG_MSIX, vnp_irq_handler, inst, "virtio-net-pci", &irq_info)`; if `virtio_pci_modern_set_config_msix(&inst->vp, VIRTIO_MSI_NO_VECTOR) != 0`, release via `devm_pci_free_irq()` and fall through.
    - Tier 2: `devm_pci_request_irq(pdev, PCI_IRQ_FLAG_INTX, vnp_irq_handler, inst, "virtio-net-pci", &irq_info)`.
    - Tier 3: `NIC_POLL`.
  - Rewrite `vnp_release_irqs()` to call `devm_pci_free_irq(inst->pdev, inst->irq_handle)` and clear `inst->irq_handle = NULL`.
  - Remove manual `kfree(inst)` from `virtio_net_pci_probe()` error paths and `virtio_net_pci_teardown()`; preserve `DEVICE_UNSAFE` + `device_quarantine(&pdev->dev, inst)` verbatim.

## 3. Host-Test & Build Wiring

- Add `$(TEST_BLD)/pci_devres_production.o` to `LINK_GROUP_ahci-lifecycle` (`hosttests/mk/drivers.mk`), `LINK_GROUP_e1000-instances` and `LINK_GROUP_virtio-pci-net-suite` (`hosttests/mk/net.mk`).
- In hosttests that call `probe()` / `remove()` directly bypassing `device_attach()` / `device_detach()` (`test_ahci_lifecycle.c`, `test_e1000_instances.c`, `test_virtio_pci_net_suite.c`), call `devres_release_all(&pdev->dev)` (and `devres_reclaim_quarantined_for_test(&pdev->dev)` where appropriate) in fixture teardown so direct-call unit tests exercise the same `devres` release path and stay leak-free under ASan/LSan.
- Add explicit quarantine-retention assertions to verify `devres_quarantined_count(&pdev->dev) > 0` on `DEVICE_UNSAFE` paths and `devres_count(&pdev->dev) == 0` on clean teardown.

## 4. Verification Criteria

1. Hosttests (`PROFILE=x86_64-clang`): `test_ahci_lifecycle`, `test_e1000_instances`, `test_virtio_pci_net_suite`, `test_framework_suite`, `test_devres`, `test_udm_driver_sandbox`, `test_pci_driver_model`, `test_lockdep`, `test_udm_suite`, `test_xhci_suite`, `test_xhci_ext_suite` — all PASS.
2. `HOST_SANITIZE=1` (`ASan + UBSan + LSan + CONFIG_KERNEL_LOCKDEP=1`): `test_devres`, `test_udm_driver_sandbox`, `test_ahci_lifecycle`, `test_e1000_instances`, `test_virtio_pci_net_suite` — all PASS.
3. `check-test-catalog` and `check-scenarios` — zero drift, all valid.
4. Dual-arch kernel builds (`x86_64-clang` `kernel.bin`; `aarch64-clang` across `qemu-virt`, `rpi5`, `dragon-q8b`).
5. Dual-arch QEMU E2E:
   - `x86_64-clang`: `test-qemu-usb-boot` PASS.
   - `aarch64-clang`: `test-aarch64-pcie` (`ahci-virt`, `virtio-net-pci`, `usb-devfs`, `ecam-virt`, `root-port`, `no-ecam`) and `test-aarch64-usb-hid` PASS.
