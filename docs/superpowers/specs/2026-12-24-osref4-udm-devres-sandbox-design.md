# OSREF-4 Design Spec: UDM Managed Device Resources (`devres`) & Host-Side Driver Sandbox

- **Date**: 2026-12-24
- **Roadmap Item**: `docs/roadmap.md` — `OSREF-4` (P1, Direction 4: UDM 设备托管资源 `devres` 与宿主机驱动沙箱)
- **Branch**: `feat/osref4-udm-devres-sandbox`
- **Status**: Revised (Addressing Review Round 1 Findings)

---

## 1. Background & Problem Statement

OS01's Unified Device Model (UDM: `kernel/device/core.c`, `class.c`, `pm.c`, `inspect.c`) already supports multi-bus registration, `device_bind_driver` / `device_unbind_driver`, subtree `device_hot_unplug`, and `DEVICE_UNSAFE` quarantine. However, individual drivers still manage their own heap allocations, IRQ registrations, PCI state restoration, and class bindings through ad-hoc `goto`/inline rollback branches in `probe()` and manual teardown in `remove()`:

1. **Error-path resource leaks & drift**: `kernel/driver/xhci_pci.c` duplicates `kfree(ctrl)` and `xhci_pci_write_cmd16(pdev, safe_restore)` across 6+ early-return branches in `xhci_probe()`, while `kernel/driver/serial_udm.c` and `kernel/arch/aarch64/driver/{rp1_xhci,q8b_xhci}.c` have partial rollback paths on mid-probe failures.
2. **Hot-unplug safety**: `device_hot_unplug()` tears down subtrees bottom-up, relying on each driver's `remove()` to undo every resource in exact reverse order of acquisition. Any missed teardown leaks memory or leaves dangling GSI/MSI IRQ handlers.
3. **Host-side driver verification gap**: Existing driver hosttests (`test_pci_driver_model.c`, `test_xhci_suite.c`, `test_udm_suite.c`) each reinvent ad-hoc `kmalloc`, PCI backend, and IRQ stubs, and `xhci_pci.c` currently `#ifndef OS01_HOST_TEST`-stubs out its entire IRQ setup/teardown path. Furthermore, `hosttests/mock/arch9/boot_runtime.h` and `test_platform.h` hijack `_ARCH_SPINLOCK_H` with no-op spinlocks, so UDM driver lifecycles have never been verified under real `CONFIG_KERNEL_LOCKDEP=1` or ASan/UBSan in hosttests.

### Goals

1. Implement a minimal, architecture-neutral LIFO managed-resource (`devres`) subsystem on `struct device` with automatic reverse-order release on `probe()` failure, `device_unbind_driver()`, and `device_unregister()` / `device_hot_unplug()`.
2. Preserve OS01's `DEVICE_UNSAFE` / `dev->quarantined` / `dma_retained` safety invariant so hardware that fails to halt never has its live DMA buffers or controller struct freed out from under it.
3. Migrate first-wave drivers (`serial_udm.c`, `xhci_pci.c`, `xhci_platform.c`, `rp1_xhci.c`, `q8b_xhci.c`) to `devres` without breaking any existing hosttests or dual-arch (`x86_64-clang`, `aarch64-clang`) builds.
4. Provide a reusable, architecture-neutral UDM Mock PCI/IRQ/DMA host-side driver sandbox under `hosttests/mock/` that compiles production UDM core + `devres` + drivers against **real** `<arch/spinlock.h>` + `<sync/lockdep_spin.h>` (`-DCONFIG_KERNEL_LOCKDEP=1`) and optional `HOST_SANITIZE=1` (`-fsanitize=address,undefined`).

### Non-Goals

- Full Linux `devres` group API (`devres_open_group` / `devres_release_group`) — unnecessary complexity for OS01's current driver set.
- `devm_ioremap` virtual-address unmapping for kernel MMIO apertures (OS01 currently uses permanent kernel MMIO mappings / `pci_map_bar_mmio` without an `iounmap` primitive; custom cleanup actions via `devm_add_action_or_reset` cover any future unmap hook).
- Migrating every driver in the tree (e.g., `ahci`, `e1000`, `virtio_blk`, `virtio_net`) in this first vertical slice — those will follow incrementally once `devres` and the sandbox are proven.

---

## 2. UDM `devres` Core Architecture

### 2.1 Files

- **New public header**: `kernel/include/device/devres.h`
- **New core implementation**: `kernel/device/devres.c` (added to `NEUTRAL_KERNEL_C_SOURCES` in `kernel/Makefile` so it builds for both `x86_64-clang` and `aarch64-clang`)
- **UDM core integration**: `kernel/include/device/device.h`, `kernel/device/core.c`

### 2.2 Data Structures

In `struct device` (`kernel/include/device/device.h`):

```c
#include <arch/spinlock.h>

struct devres_node;

struct device {
    ...
    /* Managed resource list (OSREF-4 devres, LIFO) */
    spinlock_T          devres_lock;
    bool                devres_lock_init;
    struct devres_node *devres_head;
};
```

- **Header compatibility**: `kernel/include/device/device.h` adds `#include <arch/spinlock.h>`. In kernel builds this pulls in the real arch `spinlock_T`. In legacy hosttests that define `_ARCH_SPINLOCK_H` or `__SPINLOCK_H__` (`test_platform.h`, `boot_runtime.h`, `POLL_HOST_CFLAGS`, `SERIAL_CORE_HOST_CFLAGS`), `test_platform.h` is already force-included before `device.h` and defines `spinlock_T`.
- **Safe initialization & zero-initialized legacy struct guard**:
  - `device_init()` runs `memset(dev, 0, sizeof(*dev))` first, then explicitly initializes `spin_init(&dev->devres_lock); dev->devres_lock_init = true; dev->devres_head = NULL;`.
  - Because OS01 spinlocks encode `1 = unlocked, 0 = locked`, a legacy direct-call test that zero-initializes `struct pci_device` without calling `device_init()` would otherwise have `devres_lock == 0` (deadlocked). Therefore `devres.c` includes an internal helper `devres_ensure_lock(struct device *dev)`:
    ```c
    static inline void devres_ensure_lock(struct device *dev)
    {
        if (!dev->devres_lock_init) {
            spin_init(&dev->devres_lock);
            dev->devres_lock_init = true;
        }
    }
    ```
    We also ensure direct-call callers in `test_xhci_suite.c` initialize `pdev->dev` properly where needed, so `devres_ensure_lock()` acts as a belt-and-suspenders guard.
- **Lockdep address-reuse hygiene**: Under `#ifdef CONFIG_KERNEL_LOCKDEP`, when `device_put()` drops `dev->refcount` to `0` (right before invoking `dev->release(dev)`), call `if (dev->devres_lock_init) { lockdep_destroy_lock(&dev->devres_lock); dev->devres_lock_init = false; }` to prevent stale instance-hash collisions if the same memory address is reused by a subsequent `struct device`.
- **Zero overhead for non-users**: Devices that never call `devm_*` incur zero heap allocations and an O(1) null check on `devres_release_all()`.

Internal node structure in `kernel/device/devres.c`:

```c
typedef enum devres_kind {
    DEVRES_KIND_MEM    = 1,
    DEVRES_KIND_ACTION = 2,
    DEVRES_KIND_IRQ    = 3,
} devres_kind_t;

typedef void (*devres_release_fn_t)(struct device *dev, void *payload);

struct devres_node {
    struct devres_node  *next;
    devres_release_fn_t  release;
    devres_kind_t        kind;
    uint32_t             reserved;
    /* Aligned payload returned to callers of devm_kmalloc() (preserves >=8B slab alignment, 16B relative offset) */
    __attribute__((aligned(16))) uint8_t data[];
};
```

- For `DEVRES_KIND_MEM`, `devm_kmalloc(dev, size)` allocates `sizeof(struct devres_node) + size` in a single `kmalloc()` call (checking for `size_t` overflow) and returns `node->data`. Note: `offsetof(struct devres_node, data)` is a multiple of 16, so `node->data` preserves the full alignment guaranteed by `kmalloc()` (8-byte minimum in OS01 slab, 16-byte in host `malloc`). `devm_kfree(dev, ptr)` locates `node` by matching `node->data == ptr` while holding `dev->devres_lock` (never blindly doing pointer arithmetic on an untrusted pointer without verifying membership in `dev->devres_head`), unlinks it, unlocks, and calls `kfree(node)`.
- For `DEVRES_KIND_ACTION`, `node->data` holds `struct devres_action_payload { devres_action_fn_t fn; void *ctx; }`.
- For `DEVRES_KIND_IRQ`, `node->data` holds `struct devres_irq_payload { uint32_t gsi; void *ctx; }`. Its `release` callback calls `arch_irq_unregister_gsi(p->gsi)`.

### 2.3 Public API (`kernel/include/device/devres.h`)

```c
#ifndef _KERNEL_DEVICE_DEVRES_H
#define _KERNEL_DEVICE_DEVRES_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <arch/irq.h>

struct device;

typedef void (*devres_action_fn_t)(void *data);

/* Managed memory */
void *devm_kmalloc(struct device *dev, size_t size);
void *devm_kzalloc(struct device *dev, size_t size);
void  devm_kfree(struct device *dev, void *ptr);

/* Managed custom rollback/cleanup actions */
int   devm_add_action(struct device *dev, devres_action_fn_t action, void *data);
int   devm_add_action_or_reset(struct device *dev, devres_action_fn_t action, void *data);
int   devm_remove_action(struct device *dev, devres_action_fn_t action, void *data);

/* Managed GSI IRQ registration (wraps arch_irq_register_gsi / arch_irq_unregister_gsi) */
int   devm_request_irq(struct device *dev, uint32_t gsi,
                       arch_gsi_handler_fn handler, void *ctx, const char *name);
void  devm_free_irq(struct device *dev, uint32_t gsi, void *ctx);

/* Lifecycle release (called by UDM core; safe to call multiple times) */
void  devres_release_all(struct device *dev);

/* Diagnostic / test inspection */
size_t devres_count(struct device *dev);

#endif /* _KERNEL_DEVICE_DEVRES_H */
```

#### Behavioral Contract & Edge Cases

1. **`devm_kmalloc(dev, size)` / `devm_kzalloc(dev, size)`**:
   - Returns `NULL` if `dev == NULL`, `size == 0`, or `size > SIZE_MAX - sizeof(struct devres_node)`.
   - Allocates `sizeof(struct devres_node) + size` via `kmalloc()` (from `<memory/slab.h>`). `devm_kzalloc` zeroes `size` bytes of `node->data`.
   - Calls `devres_ensure_lock(dev)`, pushes `node` onto `dev->devres_head` under `spin_lock_irqsave(&dev->devres_lock)`, and returns `(void *)node->data`.
2. **`devm_kfree(dev, ptr)`**:
   - No-op if `dev == NULL || ptr == NULL`.
   - Walks `dev->devres_head` under `dev->devres_lock` looking for `node->kind == DEVRES_KIND_MEM && (void *)node->data == ptr`.
   - If found, unlinks `node`, releases `dev->devres_lock`, and calls `kfree(node)`.
   - If not found, logs a warning (`log_warn`) and returns safely without double-freeing or corrupting memory.
3. **`devm_add_action(dev, action, data)`**:
   - Returns `-EINVAL` if `dev == NULL || action == NULL`.
   - Allocates a `DEVRES_KIND_ACTION` node; returns `-ENOMEM` on OOM.
   - Pushes onto `dev->devres_head` under `dev->devres_lock` and returns `0`.
4. **`devm_add_action_or_reset(dev, action, data)`**:
   - Calls `devm_add_action(dev, action, data)`.
   - If that fails (e.g. `-ENOMEM`), immediately invokes `action(data)` (if `action != NULL`) before returning the error code, guaranteeing the caller's resource does not leak on metadata OOM.
5. **`devm_remove_action(dev, action, data)`**:
   - Returns `-EINVAL` if `dev == NULL || action == NULL`.
   - Searches `dev->devres_head` from most-recently-added (LIFO top) for the first `DEVRES_KIND_ACTION` matching `fn == action && ctx == data`, unlinks and frees it **without** calling `action(data)`, and returns `0`.
   - Returns `-ENOENT` if no matching action is registered.
6. **`devm_request_irq(dev, gsi, handler, ctx, name)`**:
   - Returns `-EINVAL` if `dev == NULL || handler == NULL`.
   - Pre-allocates the `DEVRES_KIND_IRQ` node *before* calling `arch_irq_register_gsi()` (so OOM never leaves an untracked live IRQ).
   - Calls `arch_irq_register_gsi(gsi, handler, ctx, name)`. If that fails, frees the node and returns the error.
   - On success, pushes the node onto `dev->devres_head` under `dev->devres_lock` and returns `0`.
7. **`devm_free_irq(dev, gsi, ctx)`**:
   - No-op if `dev == NULL`.
   - Searches `dev->devres_head` under `dev->devres_lock` for `DEVRES_KIND_IRQ` matching `p->gsi == gsi && p->ctx == ctx`.
   - If found, unlinks `node`, unlocks `dev->devres_lock`, calls `arch_irq_unregister_gsi(gsi)`, and frees `node`.
8. **`devres_release_all(dev)`**:
   - No-op if `dev == NULL`.
   - Fast path: if `!dev->devres_lock_init && dev->devres_head == NULL`, returns immediately (zero lock traffic for devices that never used `devres`).
   - Loops:
     ```c
     for (;;) {
         uint64_t flags = spin_lock_irqsave(&dev->devres_lock);
         struct devres_node *node = dev->devres_head;
         if (node) {
             dev->devres_head = node->next;
             node->next = NULL;
         }
         spin_unlock_irqrestore(&dev->devres_lock, flags);
         if (!node) {
             break;
         }
         if (node->release) {
             node->release(dev, node->data);
         }
         kfree(node);
     }
     ```
   - **Re-entrancy semantics**: Popping one node at a time before unlocking guarantees strict LIFO order, never holds `dev->devres_lock` across `node->release()` or `kfree(node)`, safely supports release callbacks calling `devm_kfree()` / `devm_remove_action()` / `devm_add_action()` (any newly added node is also drained before `devres_release_all()` returns), and is idempotent.

### 2.4 Locking & `KERNEL_LOCKDEP` Ordering

- **`dev->devres_lock` is a strict leaf spinlock**: no other lock is ever acquired while `dev->devres_lock` is held (`kmalloc`, `kfree`, `arch_irq_register_gsi`, `arch_irq_unregister_gsi`, and `node->release` all execute outside `dev->devres_lock`).
- **`s_registry_lock` vs `dev->devres_lock`**: `kernel/device/core.c` MUST NEVER call `devres_release_all(dev)` while holding `s_registry_lock`. Therefore, `s_registry_lock` and `dev->devres_lock` have zero lock-nesting edge between them, eliminating any possibility of ABBA or IRQ-inversion violations under `CONFIG_KERNEL_LOCKDEP=1`.

### 2.5 UDM Core Lifecycle Hook Points (`kernel/device/core.c`)

1. **`device_init(dev, name, parent)`**:
   - After `memset(dev, 0, sizeof(*dev))`, initializes `spin_init(&dev->devres_lock); dev->devres_lock_init = true; dev->devres_head = NULL;`.
2. **`device_bind_driver(dev, drv)`**:
   - When `probe()` returns `rc != 0`, call `devres_release_all(dev)` **after** `probe()` returns and **before** re-acquiring `s_registry_lock` to transition `dev->state` to `DEV_UNBOUND`/`DEV_FAILED` (while `dev` still holds its `device_get(dev)` reference and `s_registry_lock` is unlocked).
3. **`bus_bind_device(dev)`**:
   - Same exact hook: when `probe()` returns `rc != 0`, call `devres_release_all(dev)` right after `probe()` returns (before re-acquiring `s_registry_lock`).
4. **`device_unbind_driver(dev)`**:
   - After `dev->bus->remove(dev)` or `drv->remove(dev)` returns, clear `dev->driver = NULL` and update `dev->state` under `s_registry_lock`, release `s_registry_lock`, and then call `devres_release_all(dev)`.
   - Ordering rationale: running `drv->remove()` before `devres_release_all(dev)` matches Linux's `device_release_driver_internal()` semantics — `remove()` can still read `devm_kmalloc`'d driver state to quiesce hardware, disable interrupts, and flush queues, after which `devres_release_all()` automatically frees IRQs, custom actions, and managed memory in LIFO order.
5. **`device_unregister(dev)`**:
   - If `dev` was `DEV_BOUND`, `device_unbind_driver(dev)` already drained `devres`.
   - Right before `device_put(dev)` (after `s_registry_lock` is unlocked), call `devres_release_all(dev)` as an idempotent safety net for any device that attached `devres` resources without binding a driver (e.g., hot-unplug of an unbound device).
6. **`device_put(dev)`**:
   - Under `#ifdef CONFIG_KERNEL_LOCKDEP`, when `refcount` drops to `0` and right before `if (dev->release) dev->release(dev)`, call `if (dev->devres_lock_init) { lockdep_destroy_lock(&dev->devres_lock); dev->devres_lock_init = false; }`.

### 2.6 `DEVICE_UNSAFE` / Quarantine / `dma_retained` Invariant

OS01's UDM contract (`kernel/include/device/device.h:DEVICE_UNSAFE`) mandates that if a DMA-capable device fails to halt during probe or remove, the kernel quarantines the device (`dev->quarantined = true`, `ctrl->dma_retained = true`) and **must not** free the controller struct or DMA rings while hardware may still perform bus-master DMA.

`devres` preserves this invariant cleanly without special-casing quarantine inside `devres.c`:
- Drivers with DMA-retention invariants (like `xhci_pci.c`) register a custom cleanup action (`devm_add_action_or_reset(&pdev->dev, xhci_pci_devres_release_ctrl, ctrl)`) rather than raw `devm_kmalloc` for `ctrl`.
- Inside `xhci_pci_devres_release_ctrl(void *data)`, the callback checks `if (ctrl->dma_retained || !ctrl->halted_confirmed)` and **skips** `xhci_free_dma(ctrl)` and `kfree(ctrl)` when DMA is retained.

---

## 3. First-Wave Driver Migrations

### 3.1 `kernel/driver/serial_udm.c`

Current behavior: `serial_udm_probe_common()` registers `sdev->port` via `serial_core_register_port()`, binds `DEVICE_CLASS_TTY` via `device_class_bind_node()`, and sets `pdev->dev.driver_data = sdev->port`.

Migration:
- Register `devm_add_action_or_reset(&pdev->dev, serial_udm_devres_clear_drvdata, &pdev->dev)` during `serial_udm_probe_common()` so `pdev->dev.driver_data` is automatically cleared on `device_unbind_driver()` / hot-unplug (removing manual `pdev->dev.driver_data = NULL` from `serial_udm_remove()` while preserving the policy of keeping static `uart_port` alive for panic console logging).

### 3.2 `kernel/driver/xhci_pci.c`

Current behavior: `xhci_probe()` manually repeats `kfree(ctrl); xhci_pci_write_cmd16(pdev, safe_restore);` across 6 error paths, and `xhci_remove()` manually tears down IRQs, DMA, PCI command bits, and `ctrl`.

Migration (with strict non-duplication between `xhci_remove()` and `devres`):
- Allocate a small `struct xhci_pci_devres_ctx *dctx = devm_kzalloc(&pdev->dev, sizeof(*dctx))` holding `{ struct pci_device *pdev; struct xhci_controller *ctrl; uint16_t safe_restore; bool probe_committed; }`.
- Register **Action 1 (runs last in LIFO)**: `devm_add_action_or_reset(&pdev->dev, xhci_pci_devres_restore_cmd, dctx)`:
  - If `dctx->ctrl && (dctx->ctrl->dma_retained || !dctx->ctrl->halted_confirmed)`: do **not** touch PCI command register (hardware is quarantined, BME already disabled via `xhci_pci_disable_bme_confirm`).
  - Else if `!dctx->probe_committed` (probe failure rollback): call `xhci_pci_write_cmd16(dctx->pdev, dctx->safe_restore)`.
  - Else (normal remove after `probe()` succeeded): read current PCI command and clear BME+MEM (`cmd_sts & ~0x0006U`).
- Allocate `ctrl = kmalloc(sizeof(*ctrl))`, immediately set `dctx->ctrl = ctrl;` and `ctrl->halted_confirmed = true;` (controller is halted prior to `xhci_run()`; step 4/5/7 clear `halted_confirmed` or set `dma_retained = true` if hardware fails to halt).
- Register **Action 2 (runs before Action 1 in LIFO)**: `devm_add_action_or_reset(&pdev->dev, xhci_pci_devres_release_ctrl, ctrl)`:
  - If `ctrl->dma_retained || !ctrl->halted_confirmed`: return without freeing DMA or `ctrl` (preserving quarantine!).
  - Otherwise: call `xhci_free_dma(ctrl); kfree(ctrl);`.
- **Remove all duplicate manual cleanups**:
  - In `xhci_probe()` error paths, replace manual `xhci_free_dma(ctrl); kfree(ctrl); xhci_pci_write_cmd16(pdev, safe_restore);` with `devres_release_all(&pdev->dev); return rc;` (setting `ctrl->halted_confirmed = false; ctrl->dma_retained = true;` first on `DEVICE_UNSAFE` paths).
  - Set `dctx->probe_committed = true;` right before `xhci_pci_setup_irq()` / `return 0;`.
  - In `xhci_remove()`, keep hardware quiesce steps (`xhci_hid_detach_controller`, `xhci_unpublish_controller`, `xhci_irq_disable`, `xhci_free_slot` loop, `pdev->driver_data = NULL`), **remove** the manual `xhci_pci_teardown_irq` IRQ-unregister calls, `xhci_free_dma(ctrl)`, PCI command clear, and `kfree(ctrl)`, and call `devres_release_all(&pdev->dev)` at the end of `xhci_remove()` (idempotent when `device_unbind_driver()` calls `devres_release_all()` right after).
- **IRQ management in `xhci_pci_setup_irq()`**:
  - Gate on `#if !defined(OS01_HOST_TEST) || defined(OS01_UDM_SANDBOX_IRQ)`.
  - Tier 1 (MSI/MSI-X): after `pci_alloc_irq_vectors()`, register `devm_add_action_or_reset` for `pci_free_irq_vectors`; after `pci_irq_request()`, register `devm_add_action_or_reset` for `pci_irq_free` + `xhci_irq_disable`.
  - Tier 2 (INTx via GSI): use `devm_request_irq(&pdev->dev, gsi, xhci_pci_irq_cb, ctrl, "xhci")`, then after `pci_set_intx(pdev, true)` register `devm_add_action_or_reset` for `pci_set_intx(pdev, false)` + `xhci_irq_disable`.

### 3.3 `kernel/driver/xhci_platform.c`, `kernel/arch/aarch64/driver/rp1_xhci.c`, `kernel/arch/aarch64/driver/q8b_xhci.c`

- Preserve `pdev->dev.driver_data` ownership (`&s_rp1_plat_ctx[i]` / `profile`) untouched so `shutdown()` hooks continue to work identically.
- In `xhci_platform_prepare()` (when `pdev != NULL`), register a `devm_add_action_or_reset(&pdev->dev, xhci_platform_devres_release_ctrl, ctrl)` action that frees `ctrl` + DMA when `!ctrl->dma_retained && ctrl->halted_confirmed`, eliminating manual leak paths if `xhci_platform_start()` or `rp1_irq_commit()` fails during probe.

---

## 4. UDM Mock PCI/IRQ/DMA Host-Side Driver Sandbox

### 4.1 Files

- `hosttests/mock/udm_sandbox_runtime.h` (clean lockdep-compatible force-include runtime modeled on `hosttests/mock/det_conc_runtime.h`: does **NOT** include `test_platform.h` or `boot_runtime.h`, and does **NOT** hijack `_ARCH_SPINLOCK_H` or `_ARCH_IRQ_H`, so production UDM TUs compile with the **real** `<arch/spinlock.h>`, `<arch/irq.h>`, and `<sync/lockdep_spin.h>` under `-DCONFIG_KERNEL_LOCKDEP=1`)
- `hosttests/mock/udm_sandbox.h`
- `hosttests/mock/udm_sandbox.c`
- `hosttests/cases/test_devres.c`
- `hosttests/cases/test_udm_driver_sandbox.c`

### 4.2 Real `CONFIG_KERNEL_LOCKDEP=1` Compilation Strategy

To avoid `boot_runtime.h` / `test_platform.h` silencing lockdep:
- Define `UDM_SANDBOX_CFLAGS` in `hosttests/mk/drivers.mk`:
  - `-DOS01_HOST_TEST -DCONFIG_KERNEL_LOCKDEP=1 -DOS01_UDM_SANDBOX_IRQ=1`
  - `-I$(TEST_MOCK) -I$(TEST_INC) $(LIBC_INC) $(KERNEL_INC)`
  - `-include $(TEST_MOCK)/udm_sandbox_runtime.h` (NO `test_platform.h`, NO `boot_runtime.h`, NO `-D_ARCH_SPINLOCK_H`, NO `-D__SPINLOCK_H__`).
- Compile dedicated lockdep-instrumented production objects under `$(TEST_BLD)/udm_ld_*.o`:
  - `udm_ld_lockdep.o` (`kernel/sync/lockdep.c`)
  - `udm_ld_device_core.o` (`kernel/device/core.c`)
  - `udm_ld_device_devres.o` (`kernel/device/devres.c`)
  - `udm_ld_device_class.o` (`kernel/device/class.c`)
  - `udm_ld_device_pm.o` (`kernel/device/pm.c`)
  - `udm_ld_pci_bus.o`, `udm_ld_pci_core.o`, `udm_ld_pci_bar.o`, `udm_ld_pci_match.o`, `udm_ld_pci_platform.o`, `udm_ld_platform_bus.o`
  - `udm_ld_serial_udm.o`, `udm_ld_serial_core.o`
  - `udm_ld_xhci.o`, `udm_ld_xhci_dma.o`, `udm_ld_xhci_pci.o`, `udm_ld_xhci_hub.o`, `udm_ld_xhci_hid_desc.o`
  - `udm_sandbox.o` (`hosttests/mock/udm_sandbox.c`)
- Both `test_devres` and `test_udm_driver_sandbox` link against these real-lockdep objects and install a `lockdep_set_violation_cb()` handler that fails the test immediately on any lockdep violation (plus a positive self-check verifying that lockdep is actively tracking `s_registry_lock` and `dev->devres_lock` rather than vacuously disabled!).

### 4.3 Sandbox Architecture (`udm_sandbox.{h,c}`)

1. **Mock Heap & OOM Fault Injection**:
   - Implements `void *kmalloc(size_t size)`, `void *kzalloc(size_t size)`, `size_t kfree(void *ptr)` (matching `<memory/slab.h>` and `mock_kernel.c`), backed by host `malloc`/`calloc`/`free` so ASan catches UAF/OOB/double-free immediately.
   - Tracks `live_allocs`, `total_allocs`, `total_frees`, `live_bytes`.
   - Deterministic OOM injection: `udm_sandbox_fail_kmalloc_after(int n)`.
2. **Mock PCI Bus & Config/BAR MMIO**:
   - Implements `const struct pci_backend *arch_pci_backend(void)` with `read32`, `write32`, `route_gsi`, `map_mmio`, `bus_range`, `can_size_bar`, `prepared_bar_size`, `translate_dma`, `translate_dma_to_cpu`.
   - `udm_sandbox_pci_add_device(...)` creates a virtual PCI function with a 256-byte config space and an ASan-protected heap-allocated BAR0 MMIO window (`bar0_virt`).
3. **Mock IRQ Controller (GSI + MSI/MSI-X)**:
   - Implements `arch_irq_register_gsi()`, `arch_irq_unregister_gsi()`, `pci_alloc_irq_vectors()`, `pci_free_irq_vectors()`, `pci_irq_request()`, `pci_irq_free()`, `pci_irq_vector_info()`, `pci_set_intx()`.
   - Tracks active GSI/MSI registrations, rejects duplicate GSI registration (`-EBUSY`), counts invalid unregistrations, and exposes `udm_sandbox_fire_gsi(uint32_t gsi)` and `udm_sandbox_fire_msi(struct pci_device *pdev, uint32_t vec)` which wrap ISR invocation in `lockdep_irq_enter()` / `lockdep_irq_exit()`.
4. **Mock DMA Region Tracker**:
   - Implements `udm_sandbox_dma_alloc` / `udm_sandbox_dma_free` (and `pmm_alloc_pages` / `pmm_free_pages` stubs for `xhci_dma.c`), tracking `active_dma_pages` and `total_dma_allocs` so tests assert zero DMA leaks on clean unbind/hot-unplug AND verify DMA retention on `DEVICE_UNSAFE` quarantine.
5. **Reset & Leak Oracle**:
   - `udm_sandbox_reset()` resets `device_core_reset_for_test()`, `pci_core_reset_for_test()`, mock PCI/IRQ/DMA/heap state, and `lockdep_reset()`.
   - `udm_sandbox_assert_clean()` asserts `live_allocs == 0`, `active_gsi_count == 0`, `active_msi_count == 0`, `active_dma_pages == 0`, `invalid_irq_unreg_count == 0`, and `lockdep_violation_count() == 0`.

### 4.4 Test Coverage

#### Suite 1: `hosttests/cases/test_devres.c` (`@os01-test`, link: `devres-lockdep`, scenario: `drivers.udm.devres`)
1. `test_devm_kmalloc_kzalloc_lifo`: alignment, zero-fill, `devres_count()`, automatic release on `device_unbind_driver()`, zero leaks.
2. `test_devm_kfree_early_and_invalid`: early `devm_kfree()` unlinks target only; NULL/unknown pointers safely ignored.
3. `test_devm_action_lifo_and_remove`: 4 actions + memory + IRQ, middle action removed via `devm_remove_action()`, exact LIFO unwind verified.
4. `test_devm_action_or_reset_oom`: OOM injection triggers immediate `action(data)` fallback and returns `-ENOMEM`.
5. `test_probe_failure_auto_rollback`: driver acquires `devm_kzalloc`, `devm_request_irq`, and `devm_add_action` in `probe()` then fails; both `device_bind_driver()` and `bus_bind_device()` auto-release in LIFO order.
6. `test_reentrant_release_callback`: release callback calls `devm_kfree()`, `devm_remove_action()`, and `devm_add_action()` during `devres_release_all()`; zero deadlock, zero double-free.
7. `test_hot_unplug_subtree_devres`: parent + 2 children with memory/actions/IRQs; `device_hot_unplug(parent)` releases bottom-up with zero leaks and `lockdep_destroy_lock` hygiene on address reuse.
8. `test_lockdep_active_and_irq_safe`: verifies lockdep is genuinely active (a deliberate self-contained ABBA probe triggers violation callback, then resets) and full probe -> `udm_sandbox_fire_gsi()` -> unbind -> hot-unplug records 0 violations.

#### Suite 2: `hosttests/cases/test_udm_driver_sandbox.c` (`@os01-test`, link: `udm-driver-sandbox`, scenario: `drivers.udm.driver_sandbox`)
1. `test_sandbox_pci_driver_full_lifecycle`: mock PCI device with BAR0 MMIO + GSI IRQ, real UDM PCI driver using `devm_kzalloc` + `devm_request_irq` + `devm_add_action_or_reset`, `udm_sandbox_fire_gsi()`, `device_hot_unplug()`, `udm_sandbox_assert_clean()`.
2. `test_sandbox_pci_probe_oom_sweep`: sweeps `udm_sandbox_fail_kmalloc_after(k)` across `k = 0..8` on a multi-resource PCI driver `probe()`, asserting zero leaks at every OOM point.
3. `test_sandbox_serial_udm_lifecycle_and_rollback`: drives real `kernel/driver/serial_udm.c` (`serial_udm_register_port`, `device_unbind_driver`, `device_hot_unplug`), verifying `driver_data` cleanup via `devres`.
4. `test_sandbox_xhci_pci_probe_irq_and_hotunplug`: drives real `kernel/driver/xhci_pci.c` + `xhci.c` + `xhci_dma.c` with `OS01_UDM_SANDBOX_IRQ=1`:
   - Clean probe (BAR0 xHCI regs + INTx GSI `devm_request_irq` + MSI fallback) -> synthetic IRQ fire -> `device_hot_unplug()` -> zero heap/IRQ/DMA leaks.
   - Mid-probe failures (`xhci_parse_capabilities`, `xhci_reset`) -> automatic `devres` rollback of `ctrl` and PCI command register (`safe_restore`).
   - `DEVICE_UNSAFE` quarantine (simulated stuck HCHalt) -> verifies `DEVICE_UNSAFE` returned, PCI BME disabled, and `ctrl` + DMA are **retained** (not freed while hardware is active).

### 4.5 `HOST_SANITIZE=1` Support

- In `mk/profiles/x86_64-clang.mk` (and `mk/profiles/aarch64-clang.mk`):
  ```makefile
  HOST_TEST_BUILD_DIR := $(BUILD_DIR)/host-test$(if $(filter 1,$(HOST_SANITIZE)),-san)
  ```
  Because the profile is the single source of `HOST_TEST_BUILD_DIR` for both the root `Makefile` (`test-host-case` / `run_hosttests.py`) and `hosttests/Makefile` (`TEST_BLD := $(HOST_TEST_BUILD_DIR)`), both agree on the sanitized object/binary directory automatically.
- In `mk/core/project.mk` (or `OS01_SUBMAKE_ARGS`): forward `$(if $(HOST_SANITIZE),HOST_SANITIZE=$(HOST_SANITIZE))` to sub-makes.
- In `hosttests/mk/common.mk`: when `HOST_SANITIZE=1`, append `-fsanitize=address,undefined -fno-omit-frame-pointer` to `HOST_CFLAGS` and `HOST_LDFLAGS`.

---

## 5. Build System & Existing Hosttest Compatibility

1. **`kernel/Makefile`**: add `device/devres.c` to `NEUTRAL_KERNEL_C_SOURCES`.
2. **`hosttests/mk/drivers.mk` & `hosttests/mk/net.mk`**:
   - Add compilation rule for `$(TEST_BLD)/device_devres_production.o`.
   - Add `$(TEST_BLD)/device_devres_production.o` to all 17 existing link groups that link `device_core_production.o` (14 in `drivers.mk`, 3 in `net.mk`).
   - **Weak `arch_irq_*` fallback for non-IRQ hosttests**: In `kernel/device/devres.c`, under `#ifdef OS01_HOST_TEST`, define `__attribute__((weak))` implementations of `arch_irq_register_gsi` and `arch_irq_unregister_gsi` (placed after `#include <arch/irq.h>` with matching signatures, without redeclaring conflicting attributes) returning `-ENOSYS` when a hosttest does not link an IRQ backend. In real kernel builds (`!OS01_HOST_TEST`) and in `udm_sandbox.c`, strong arch/sandbox definitions are used directly.
   - Update `hosttests/cases/test_udm_suite.c`'s `kmalloc`/`kfree` stubs to match `<memory/slab.h>` (`void *kmalloc(size_t size)` / `size_t kfree(void *ptr)`).
3. **Test Catalog & Scenarios**:
   - Register `drivers.udm.devres` and `drivers.udm.driver_sandbox` in `config/test-scenarios.json`.
   - Run `make regen-test-catalog` and `make check-test-catalog check-scenarios` to keep `config/test-catalog.json` and `mk/generated/test-link-rules.mk` in sync.

---

## 6. Risks & Mitigations

| Risk | Impact | Mitigation |
|------|--------|------------|
| `boot_runtime.h` / `test_platform.h` hijacking `_ARCH_SPINLOCK_H` silently disables lockdep | False-green lockdep runs | Compile `test_devres` and `test_udm_driver_sandbox` with `udm_sandbox_runtime.h` (no `test_platform.h`/`boot_runtime.h`) + `-DCONFIG_KERNEL_LOCKDEP=1` + `lockdep.c`, and include an explicit lockdep liveness self-check. |
| Zero-initialized `struct pci_device` in legacy direct-call tests deadlocking `devres_lock == 0` | Hang in `test_xhci_suite` | `device_init()` initializes `devres_lock` after `memset`; `devres_ensure_lock()` lazily initializes if `!dev->devres_lock_init`. |
| `xhci_pci.c` `DEVICE_UNSAFE` path freeing live DMA buffers or double-freeing in `xhci_remove()` | Hardware DMA UAF / double-free | Remove manual `xhci_free_dma`/`kfree`/PCI-cmd teardown from `xhci_remove()`; set `dctx->ctrl = ctrl` immediately after `kmalloc`; custom `devres` actions explicitly guard on `!ctrl->dma_retained && ctrl->halted_confirmed`. |
| `HOST_SANITIZE=1` path mismatch between root `Makefile` and `hosttests/Makefile` | Missing binary or mixed `.o` files | Redirect `HOST_TEST_BUILD_DIR` inside `mk/profiles/*.mk` before `TEST_BLD :=` and forward `HOST_SANITIZE` in `OS01_SUBMAKE_ARGS`. |

---

## 7. Verification Plan

1. `make PROFILE=x86_64-clang check-test-catalog check-scenarios`
2. `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_devres test_udm_driver_sandbox test_udm_suite test_serial_suite test_xhci_suite test_pci_driver_model test_lockdep"`
3. `make PROFILE=x86_64-clang HOST_SANITIZE=1 test-host-case HOST_TEST_BINARIES="test_devres test_udm_driver_sandbox"` (ASan + UBSan + real `CONFIG_KERNEL_LOCKDEP=1`)
4. Dual-arch kernel compilation check (`x86_64-clang` and `aarch64-clang` for `qemu-virt`, `rpi5`, `dragon-q8b`, verifying `kernel/device/devres.c`, `kernel/device/core.c`, `serial_udm.c`, `xhci_pci.c`, `xhci_platform.c`, `rp1_xhci.c`, `q8b_xhci.c` compile cleanly with zero new warnings).
