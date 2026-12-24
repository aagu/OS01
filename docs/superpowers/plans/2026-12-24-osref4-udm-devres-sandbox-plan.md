# OSREF-4 Implementation Plan: UDM `devres` & Host-Side Driver Sandbox

- **Date**: 2026-12-24
- **Spec**: `docs/superpowers/specs/2026-12-24-osref4-udm-devres-sandbox-design.md` (Approved)
- **Branch**: `feat/osref4-udm-devres-sandbox`
- **Commit Author**: `aagu <aaguisme@gmail.com>`
- **Status**: Revised (Addressing Plan Review Round 1 Findings)

---

## Milestone Overview

| Milestone | Scope | Verification Gate |
|-----------|-------|-------------------|
| **M1** | `devres` core (`devres.h`, `devres.c`) + UDM core hooks (`device.h`, `core.c`) + build wiring (`kernel/Makefile`, `hosttests/mk/{drivers,net}.mk`, `test_udm_suite.c`) | Existing `test_udm_suite`, `test_serial_suite`, `test_xhci_suite`, `test_pci_driver_model` pass |
| **M2** | First-wave driver migrations (`serial_udm.c`, `xhci_pci.c`, `xhci_platform.c`, `rp1_xhci.c`, `q8b_xhci.c`) | Existing `test_serial_suite`, `test_xhci_suite`, `test_xhci_ext_suite`, `test_q8b_xhci_resources` pass |
| **M3** | `HOST_SANITIZE=1` plumbing (`tools/tests/scan_tests.py`, `mk/project.mk`, `mk/profiles/*.mk`, `hosttests/mk/common.mk`) + UDM Mock PCI/IRQ/DMA Sandbox (`udm_sandbox_runtime.h`, `udm_sandbox.{h,c}`) + real `CONFIG_KERNEL_LOCKDEP=1` test suites (`test_devres.c`, `test_udm_driver_sandbox.c`) + catalog/scenario registration | `check-test-catalog`, `check-scenarios`, normal + `HOST_SANITIZE=1` runs of `test_devres` and `test_udm_driver_sandbox` pass with 0 leaks and 0 lockdep violations |
| **M4** | Dual-arch kernel compile verification (`x86_64-clang`, `aarch64-clang` across `qemu-virt`, `rpi5`, `dragon-q8b`), roadmap status update, clean commit series & patch export | All hosttests + dual-arch compiles exit 0 |

---

## Detailed Tasks

### Milestone 1: UDM `devres` Core & Lifecycle Integration

1. **Create `kernel/include/device/devres.h`**:
   - Declare `devres_action_fn_t`, `devm_kmalloc`, `devm_kzalloc`, `devm_kfree`, `devm_add_action`, `devm_add_action_or_reset`, `devm_remove_action`, `devm_request_irq` (using `arch_gsi_handler_fn` from `<arch/irq.h>`), `devm_free_irq`, `devres_release_all`, `devres_count`.
2. **Update `kernel/include/device/device.h`**:
   - Include `<arch/spinlock.h>`.
   - Forward-declare `struct devres_node;` and add `spinlock_T devres_lock; bool devres_lock_init; struct devres_node *devres_head;` to `struct device`.
3. **Create `kernel/device/devres.c`**:
   - Implement LIFO stack with `struct devres_node` (`__attribute__((aligned(16))) uint8_t data[]`), overflow checks in `devm_kmalloc`, `devres_ensure_lock()` guard for zero-initialized legacy structs, leaf-lock discipline (`dev->devres_lock` never held across `kmalloc`, `kfree`, `arch_irq_*`, or `release` callbacks), pop-one-at-a-time re-entrant `devres_release_all()`.
   - Under `#ifdef OS01_HOST_TEST`, provide weak fallback definitions of `arch_irq_register_gsi` and `arch_irq_unregister_gsi` returning `-ENOSYS` so non-IRQ hosttests link cleanly while `udm_sandbox.c` and kernel arch backends override with strong symbols (verify zero `-Wattributes` warnings).
4. **Integrate lifecycle hooks in `kernel/device/core.c`**:
   - Include `<device/devres.h>`.
   - `device_init()`: after `memset(dev, 0, sizeof(*dev))`, call `spin_init(&dev->devres_lock); dev->devres_lock_init = true; dev->devres_head = NULL;`.
   - `device_bind_driver()`: when `rc != 0`, call `devres_release_all(dev)` after `probe()` returns and before re-acquiring `s_registry_lock`.
   - `bus_bind_device()`: same exact hook when `rc != 0`.
   - `device_unbind_driver()`: after `remove()` completes and `s_registry_lock` is unlocked, call `devres_release_all(dev)`.
   - `device_unregister()`: call idempotent `devres_release_all(dev)` after unlocking `s_registry_lock` and before `device_put(dev)`.
   - `device_put()`: under `#ifdef CONFIG_KERNEL_LOCKDEP`, when `refcount` hits 0 and before `dev->release(dev)`, call `if (dev->devres_lock_init) { lockdep_destroy_lock(&dev->devres_lock); dev->devres_lock_init = false; }`.
5. **Wire build & existing hosttests**:
   - `kernel/Makefile`: add `device/devres.c` to `NEUTRAL_KERNEL_C_SOURCES`.
   - `hosttests/mk/drivers.mk`: add `$(TEST_BLD)/device_devres_production.o` rule and add it alongside `$(TEST_BLD)/device_core_production.o` in all 14 link groups in `drivers.mk`.
   - `hosttests/mk/net.mk`: add `$(TEST_BLD)/device_devres_production.o` alongside `$(TEST_BLD)/device_core_production.o` in all 3 link groups (`net-lwip-suite`, `e1000-instances`, `virtio-pci-net-suite`).
   - `hosttests/cases/test_udm_suite.c`: align `kmalloc`/`kfree` stubs to `void *kmalloc(size_t size)` and `size_t kfree(void *ptr)` (matching `<memory/slab.h>`).
6. **M1 Gate**:
   ```bash
   TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES="test_udm_suite test_serial_suite test_xhci_suite test_pci_driver_model"
   ```
   Commit M1 as: `feat(udm): add devres managed resource core and lifecycle hooks`

---

### Milestone 2: First-Wave Driver Migrations

1. **`kernel/driver/serial_udm.c`**:
   - Include `<device/devres.h>`.
   - Register `devm_add_action_or_reset(&pdev->dev, serial_udm_devres_clear_drvdata, &pdev->dev)` in `serial_udm_probe_common()`.
   - Remove manual `pdev->dev.driver_data = NULL` from `serial_udm_remove()` (now handled automatically by `devres_release_all()` after `remove()`).
2. **`kernel/driver/xhci_pci.c`**:
   - Include `<device/devres.h>`.
   - Allocate `struct xhci_pci_devres_ctx *dctx = devm_kzalloc(&pdev->dev, sizeof(*dctx))` and register `xhci_pci_devres_restore_cmd` (Action 1) via `devm_add_action_or_reset`.
   - After `ctrl = kmalloc(sizeof(*ctrl))`, immediately set `dctx->ctrl = ctrl; ctrl->halted_confirmed = true;` and register `xhci_pci_devres_release_ctrl` (Action 2) via `devm_add_action_or_reset` (which guards `if (ctrl->dma_retained || !ctrl->halted_confirmed) return;` before `xhci_free_dma(ctrl); kfree(ctrl);`).
   - Simplify all error return paths in `xhci_probe()` to set quarantine flags (`ctrl->halted_confirmed = false; ctrl->dma_retained = true;`) when hardware fails to halt and call `devres_release_all(&pdev->dev)` before returning `rc`.
   - Set `dctx->probe_committed = true;` after `xhci_pci_setup_irq()` completes right before `return 0;`.
   - Gate `xhci_pci_setup_irq()` under `#if !defined(OS01_HOST_TEST) || defined(OS01_UDM_SANDBOX_IRQ)`:
     - Tier 1 (MSI/MSI-X): manage `pci_free_irq_vectors` and `pci_irq_free` + `xhci_irq_disable` with `devm_add_action_or_reset`.
     - Tier 2 (INTx via GSI): use `devm_request_irq(&pdev->dev, gsi, xhci_pci_irq_cb, ctrl, "xhci")` and manage `pci_set_intx(pdev, false)` + `xhci_irq_disable` with `devm_add_action_or_reset`.
   - Simplify `xhci_remove()`: keep hardware/service quiesce (`xhci_hid_detach_controller`, `xhci_unpublish_controller`, `xhci_irq_disable`, `xhci_free_slot` loop, `pdev->driver_data = NULL`), remove duplicate manual IRQ-unregister / `xhci_free_dma` / PCI-cmd-clear / `kfree(ctrl)`, and call `devres_release_all(&pdev->dev)`.
3. **`kernel/driver/xhci_platform.c`, `kernel/arch/aarch64/driver/rp1_xhci.c`, `kernel/arch/aarch64/driver/q8b_xhci.c`**:
   - Include `<device/devres.h>` in `xhci_platform.c`.
   - Define `static void xhci_platform_devres_release_ctrl(void *data)` (must be `static` because `test_xhci_ext_suite` compiles `xhci_platform.c` twice with symbol-rename `-D` flags!) which calls `xhci_free_dma(ctrl); kfree(ctrl);` iff `!ctrl->dma_retained && ctrl->halted_confirmed`.
   - In `xhci_platform_prepare(..., struct device *parent, ...)`: when `parent != NULL`, set `ctrl->halted_confirmed = true;` and register `devm_add_action_or_reset(parent, xhci_platform_devres_release_ctrl, ctrl)` without touching `parent->driver_data`.
   - **Single-owner rule (no double-free)**:
     - In `xhci_platform_start(ctrl)` and `q8b_xhci.c:125-128` (`validated_win` check), when `ctrl->udm_parent != NULL`, do **not** call `xhci_free_dma(ctrl)` or `kfree(ctrl)` directly — `devres_release_all(ctrl->udm_parent)` owns cleanup (and `device_bind_driver()` / probe failure triggers it once).
     - When `ctrl->udm_parent == NULL` (direct non-UDM attach calls in `test_xhci_ext_suite.c`, which assert `s_rp1_kfree_calls == 1` and `s_q8b_kfree_calls == 1`), retain the direct `xhci_free_dma(ctrl)` / `kfree(ctrl)` fallback unchanged.
4. **M2 Gate**:
   ```bash
   TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES="test_serial_suite test_xhci_suite test_xhci_ext_suite test_q8b_xhci_resources"
   ```
   Commit M2 as: `refactor(drivers): migrate serial_udm and xhci drivers to UDM devres`

---

### Milestone 3: `HOST_SANITIZE=1`, UDM Mock Sandbox, Lockdep Suites & Catalog

1. **Add `HOST_SANITIZE=1` support**:
   - `mk/project.mk`: add `HOST_SANITIZE` to `OS01_SUBMAKE_ALLOWED`.
   - `mk/profiles/x86_64-clang.mk` & `mk/profiles/aarch64-clang.mk`:
     `HOST_TEST_BUILD_DIR := $(BUILD_DIR)/host-test$(if $(filter 1,$(HOST_SANITIZE)),-san)`
   - `hosttests/mk/common.mk`: define `HOST_LDFLAGS ?=` and when `HOST_SANITIZE=1`, append `-fsanitize=address,undefined -fno-omit-frame-pointer` to both `HOST_CFLAGS` and `HOST_LDFLAGS`.
   - `tools/tests/scan_tests.py` (line ~906): emit `$(HOST_CC) $(HOST_LDFLAGS) $(LINK_LDFLAGS_<link>) -o $@ $^` in the generated link rule so `HOST_LDFLAGS` is passed to the linker for all hosttest binaries (regenerated into `mk/generated/test-link-rules.mk` via `make regen-test-catalog`).
2. **Create `hosttests/mock/udm_sandbox_runtime.h`**:
   - Modeled on `hosttests/mock/det_conc_runtime.h`: includes `<arch/spinlock.h>`, `<arch/irq.h>`, `<sync/lockdep.h>` directly without hijacking `_ARCH_SPINLOCK_H` or `_ARCH_IRQ_H`, provides minimal kernel log/percpu/slab/pmm/pci-ready declarations compatible with UDM + `serial_udm` + `xhci_pci` under `-DOS01_HOST_TEST -DCONFIG_KERNEL_LOCKDEP=1 -DOS01_UDM_SANDBOX_IRQ=1`.
3. **Create `hosttests/mock/udm_sandbox.h` and `hosttests/mock/udm_sandbox.c`**:
   - Implement tracked `kmalloc`/`kzalloc`/`kfree` with `udm_sandbox_fail_kmalloc_after(int n)`.
   - Implement mock `pci_backend` (`arch_pci_backend()`, `udm_sandbox_pci_add_device()`, ASan-protected BAR0 MMIO buffer, config space R/W).
   - Implement mock IRQ controller (`arch_irq_register_gsi`, `arch_irq_unregister_gsi`, `pci_alloc_irq_vectors`, `pci_free_irq_vectors`, `pci_irq_request`, `pci_irq_free`, `pci_irq_vector_info`, `pci_set_intx`, `udm_sandbox_fire_gsi`, `udm_sandbox_fire_msi` wrapped in `lockdep_irq_enter()`/`lockdep_irq_exit()`).
   - Implement mock DMA/PMM page tracker (`pmm_alloc_pages`/`pmm_free_pages` + `udm_sandbox_dma_*`).
   - Implement `udm_sandbox_reset()` and `udm_sandbox_assert_clean()`.
4. **Create `hosttests/cases/test_devres.c`** (`@os01-test`, `id: test_devres`, `link: devres-lockdep`, `tier: pr`, `scenarios: [drivers.udm.devres]`):
   - Implement all 8 test cases from Spec §4.4 Suite 1 (including the positive ABBA lockdep liveness self-check).
5. **Create `hosttests/cases/test_udm_driver_sandbox.c`** (`@os01-test`, `id: test_udm_driver_sandbox`, `link: udm-driver-sandbox`, `tier: pr`, `scenarios: [drivers.udm.driver_sandbox]`):
   - Implement all 4 test suites from Spec §4.4 Suite 2 (synthetic PCI lifecycle + OOM sweep, real `serial_udm`, real `xhci_pci` with IRQ + rollback + `DEVICE_UNSAFE` quarantine).
6. **Wire `hosttests/mk/drivers.mk`, `config/test-scenarios.json`, and regenerate catalog**:
   - Add `UDM_SANDBOX_CFLAGS`, `udm_ld_*.o` compilation rules, `LINK_GROUP_devres-lockdep`, `LINK_CFLAGS_devres-lockdep`, `LINK_GROUP_udm-driver-sandbox`, `LINK_CFLAGS_udm-driver-sandbox`.
   - Add `drivers.udm.devres` and `drivers.udm.driver_sandbox` entries to `config/test-scenarios.json`.
   - Run `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog`.
7. **M3 Gate**:
   ```bash
   TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog check-scenarios
   TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES="test_devres test_udm_driver_sandbox test_lockdep"
   TMPDIR=/tmp make PROFILE=x86_64-clang HOST_SANITIZE=1 test-host-case \
     HOST_TEST_BINARIES="test_devres test_udm_driver_sandbox"
   ```
   Commit M3 as: `test(udm): add UDM mock PCI/IRQ/DMA driver sandbox with lockdep and ASan/UBSan`

---

### Milestone 4: Dual-Arch Kernel Build Verification, Docs & Patch Export

1. **Dual-arch kernel compilation check**:
   - Compile all modified/added kernel objects (`device/devres.o`, `device/core.o`, `driver/serial_udm.o`, `driver/xhci_pci.o`, `driver/xhci_platform.o`, and on `aarch64`: `arch/aarch64/driver/rp1_xhci.o`, `arch/aarch64/driver/q8b_xhci.o`) under both `x86_64-clang` and `aarch64-clang` (note: hosttests run under `x86_64-clang` per `require_capability,x86-qemu`; full kernel link also verified if submodules/disk space allow).
2. **Update `docs/roadmap.md`**:
   - Mark `OSREF-4` implementation progress concisely under Direction 4.
3. **Final Regression Sweep**:
   - Re-run `check-test-catalog`, `check-scenarios`, normal + `HOST_SANITIZE=1` hosttests (`test_devres`, `test_udm_driver_sandbox`, `test_udm_suite`, `test_serial_suite`, `test_xhci_suite`, `test_xhci_ext_suite`, `test_pci_driver_model`, `test_q8b_xhci_resources`, `test_lockdep`).
4. **Commit & Export Patches**:
   - Commit spec + plan + roadmap update cleanly.
   - Export `git format-patch` series into `/working_dir/c_4eadd02a6b0197ac/artifacts/file_generation/ttl=63d/output/osref4-udm-devres-sandbox-patches.tar.gz` and write `APPLY.md` with exact `git am` instructions, then display via `google:show_file`.
