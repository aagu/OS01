# OSREF-4 Phase 3: Cross-Arch PCI Drivers `devres` Migration Plan

- **Spec**: `docs/superpowers/specs/2026-12-24-osref4-pci-drivers-devres-design.md`
- **Branch**: `feat/osref4-pci-drivers-devres`

## Commit Plan

1. **Commit 1 — `feat(pci-drivers): migrate pvpanic and ahci to UDM/PCI devres`**
   - Update `kernel/driver/pvpanic.c` to use `devm_pci_map_bar_mmio()`.
   - Update `kernel/driver/ahci.c` to use `devm_kzalloc()`, `devm_pci_iomap_range()`, and `devm_quarantine_retain_ptr()`.
   - Wire `pci_devres_production.o` into `LINK_GROUP_ahci-lifecycle` in `hosttests/mk/drivers.mk` and call `devres_release_all()` in `test_ahci_lifecycle.c` teardown + assert quarantine retention.
   - Verify `test_ahci_lifecycle` and `test_framework_suite` (normal + `HOST_SANITIZE=1`).

2. **Commit 2 — `feat(pci-drivers): migrate e1000 to UDM/PCI devres`**
   - Add `void *irq_handle;` to `struct e1000_instance` in `kernel/include/driver/e1000.h`.
   - Update `kernel/driver/e1000.c` to use `devm_pci_map_bar_mmio()`, `devm_kzalloc()`, `devm_quarantine_retain_ptr()`, `devm_pci_request_irq()` (Tier 1 MSI-X/MSI), and `devm_request_irq()` (Tier 2 INTx with ARCH-9 fault-injection redirect preserved).
   - Wire `pci_devres_production.o` into `LINK_GROUP_e1000-instances` in `hosttests/mk/net.mk` and call `devres_release_all()` in `test_e1000_instances.c` teardown.
   - Verify `test_e1000_instances` (normal + `HOST_SANITIZE=1`).

3. **Commit 3 — `feat(pci-drivers): migrate virtio_pci and virtio_net_pci to UDM/PCI devres`**
   - Update `kernel/bus/virtio/virtio_pci.c` (`vp_map_cap_region`) to use `devm_pci_iomap_range()`.
   - Update `kernel/driver/virtio_net_pci.c` to use `devm_kzalloc()`, `devm_quarantine_retain_ptr()`, `devm_pci_request_irq()`, and `devm_pci_free_irq()`.
   - Wire `pci_devres_production.o` into `LINK_GROUP_virtio-pci-net-suite` in `hosttests/mk/net.mk` and call `devres_release_all()` in `test_virtio_pci_net_suite.c` teardown.
   - Verify `test_virtio_pci_net_suite` (normal + `HOST_SANITIZE=1`).

4. **Commit 4 — `docs(osref4): add Phase 3 PCI drivers devres spec, plan, and roadmap update`**
   - Commit Design Spec, Implementation Plan, and `docs/roadmap.md` update after all hosttests, `HOST_SANITIZE=1`, catalog/scenarios, dual-arch kernel builds, and dual-arch QEMU E2E tests pass.
