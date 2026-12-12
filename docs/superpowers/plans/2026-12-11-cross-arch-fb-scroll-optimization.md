# Cross-Architecture Framebuffer Console Scroll Optimization Implementation Plan

- **Date**: 2026-12-11
- **Spec**: `docs/superpowers/specs/2026-12-11-cross-arch-fb-scroll-optimization-design.md`
- **Status**: Approved (Rev 3 — Passed 3-Round Subagent Review)

---

## Execution Order & Commit Strategy

Implement in 4 self-contained phases (6 logical commits), verifying `test-host` and dual-arch kernel builds after every phase:

1. **Commit 1 (Docs)**: Spec + Plan documents under `docs/superpowers/{specs,plans}/`.
2. **Commit 2 (Phase 1)**: Dual-arch 64-bit `fb_copy_rgb32` + `fb_zero_rgb32` + `fb_clear_rows` and hosttests.
3. **Commit 3 (Phase 2A)**: Shared `FB_CACHE_POLICY_WRITECOMBINE` / `VM_DEVICE_CACHE_WC` + mock `vfs.h` dedup + AArch64 `MAIR_EL1` `Normal-NC`, `page_table`, `printk_fb.c`, `bga.c` remap/alias fix + hosttests.
4. **Commit 4 (Phase 2B)**: x86_64 `pat.c` (`PAT1=WC`) BSP/AP init + `fb_pte.h` / `fb_map.c` / `mmap.c` / `printk_fb.c` + hosttests.
5. **Commit 5 (Phase 3)**: Parameterized signed-row scroll coalescing & single-lease writes in `console.c` and `printk.c` + mock stubs + hosttests.
6. **Commit 6 (Phase 4)**: Deadlock-free & lease-safe cross-arch `FB_SHADOW` (`prepare`/`release` outside locks, atomic lease+`Pos.lock` seeding, `pmm.c` lock-drop at all 4 `log_err` sites), 64-bit `fb_scroll_packed`, batched shadow flush, `FB_SHADOW ?= 1`, and dual-arch verification.

---

## Phase 1: Dual-Arch 64-bit Wide Copy & Wide Clear

### Task 1.1: Extend Arch-Neutral Facade
- **Files**:
  - `kernel/include/arch/fb_copy.h`
- **Changes**:
  - Declare strong symbol `void fb_zero_rgb32(void *dst, size_t bytes);`.
  - Update `fb_scroll_rows()` to call `fb_zero_rgb32(v->fb + off, row_bytes);` instead of `memset(v->fb + off, 0, row_bytes);`.
  - Add `fb_clear_rows(const printk_fb_view_t *v)` helper (validates all row offsets upfront, then calls `fb_zero_rgb32` per row).

### Task 1.2: Implement AArch64 64-bit/32-bit Wide Copy & Clear
- **Files**:
  - `kernel/arch/aarch64/driver/fb_copy.c`
  - `hosttests/mock/aarch64_color_printk/printk_capture.c`
- **Changes**:
  - Replace `memcpy()` body of `fb_copy_rgb32()` with 8-byte (`volatile uint64_t`) -> 4-byte (`volatile uint32_t`) -> `memcpy()` tiering.
  - Implement `fb_zero_rgb32()` with identical 8-byte -> 4-byte -> `memset()` tiering.
  - Unconditionally define `fb_zero_rgb32()` alongside `fb_copy_rgb32()` in `hosttests/mock/aarch64_color_printk/printk_capture.c`.

### Task 1.3: Upgrade x86_64 to 64-bit Wide Copy & Clear
- **Files**:
  - `kernel/include/arch/x86_64/fb_copy.h`
  - `kernel/arch/x86_64/driver/fb_copy.c`
- **Changes**:
  - Add 8-byte aligned `volatile uint64_t` fast path ahead of the existing 4-byte `volatile uint32_t` loop in `x86_fb_copy_rgb32()`.
  - Add `x86_fb_zero_rgb32()` in `fb_copy.h` and export strong `fb_zero_rgb32()` in `fb_copy.c`.

### Task 1.4: Phase 1 Tests
- **Files**:
  - `hosttests/cases/test_fb_write_no_lease.c`
  - `hosttests/cases/test_fb_writers.c`
- **Changes**:
  - Test `fb_copy_rgb32` and `fb_zero_rgb32` on both arches for: 0 bytes, 8-byte aligned, 4-byte aligned (not 8-byte aligned), and unaligned odd byte lengths, checking canary guard bytes on both sides of `dst`.
- **Verification**:
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_fb_write_no_lease
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_fb_writers
  ```

---

## Phase 2: Dual-Arch Write-Combining (`WC` / `Normal-NC`) Mapping

### Task 2.1: Extend Semantic Cache Policy Layer & Deduplicate Mock `vfs.h`
- **Files**:
  - `kernel/include/memory/vm_device.h`
  - `kernel/include/driver/fb_cache.h`
  - `kernel/driver/fb.c`
  - `hosttests/include/fs/vfs.h`
  - `hosttests/mock/kbd_include/fs/vfs.h`
- **Changes**:
  - Replace duplicate `enum vm_device_cache` definitions in `hosttests/include/fs/vfs.h` and `hosttests/mock/kbd_include/fs/vfs.h` with `#include <memory/vm_device.h>`.
  - Add `VM_DEVICE_CACHE_WC = 2` to `kernel/include/memory/vm_device.h`.
  - Add `FB_CACHE_POLICY_WRITECOMBINE = 2` and `static inline enum vm_device_cache fb_cache_policy_to_vm(fb_cache_policy_t policy)` to `kernel/include/driver/fb_cache.h` (including `<memory/vm_device.h>`).
  - Update `kernel/driver/fb.c` `fb_mmap()` to call `fb_cache_policy_to_vm(fb_cache_policy_get())`.

### Task 2.2: AArch64 `MAIR_EL1` (`Normal-NC`) & Page Table Support
- **Files**:
  - `kernel/arch/aarch64/head.S`
  - `kernel/include/arch/aarch64/vmm_backend.h`
  - `kernel/include/arch/aarch64/page_table.h`
  - `kernel/arch/aarch64/memory/page_table.c`
- **Changes**:
  - In `head.S` (`aarch64_boot_install_translation`), set `MAIR_EL1 = 0x0000_0000_0044_ff00` (AttrIdx 0 = `Device-nGnRnE`, AttrIdx 1 = `Normal WBWA`, AttrIdx 2 = `Normal-NC`). `secondary_entry.S` shares this routine, keeping BSP and all APs identical.
  - Define `AARCH64_PT_ATTR_NORMAL_NC UINT64_C(0x008)` in `vmm_backend.h` and `_Static_assert` it in `page_table.c`.
  - Add `AARCH64_PT_NORMAL_NC = 1u << 6` to `enum aarch64_pt_perm` and `AARCH64_PT_PERM_ALL_BITS`.
  - Update `encode_perm()` to reject `DEVICE | NORMAL_NC` and `NORMAL_NC | EXEC` (`AARCH64_PT_EINVAL`), and encode `NORMAL_NC` with `AARCH64_PT_ATTR_NORMAL_NC | AARCH64_PT_DESC_SH_IS | PXN | UXN`.
  - Update `decode_perm()` to round-trip `AARCH64_PT_ATTR_NORMAL_NC` and reject unknown `AttrIdx` values.

### Task 2.3: Wire AArch64 Framebuffer Mapping & Fix `bochs-display` Aliasing / Remap Order
- **Files**:
  - `kernel/arch/aarch64/runtime/printk_fb.c`
  - `kernel/arch/aarch64/driver/bga.c`
- **Changes**:
  - In `printk_fb.c`, add `fb_perm_for_policy(fb_cache_policy_t policy)` (`WRITECOMBINE -> KERNEL_RW | NORMAL_NC`, `WRITEBACK -> KERNEL_RW`, `UNCACHEABLE -> KERNEL_RW | DEVICE`).
  - In `frame_buffer_init()`, publish `fb_cache_policy_set(FB_CACHE_POLICY_WRITECOMBINE)` before `fb_map_range_4k()`, and use `fb_perm_for_policy(fb_cache_policy_get())` in both `frame_buffer_init()` and `aarch64_fb_remap_prepare()`.
  - In `kernel/arch/aarch64/driver/bga.c` (`bochs_probe()`), replace `pci_iomap_range()` for BAR0 VRAM with Ping-Pong slot remapping:
    - **`has_gop == false`**: publish `fb_cache_policy_set(FB_CACHE_POLICY_WRITECOMBINE)` -> `aarch64_fb_remap_prepare()` -> clear initial FB with `fb_zero_rgb32()` (replacing `memset` at line 162) -> `fb_bootstrap_state()` / `fb_publish_initial_mapping()` -> `fb_install_backend()`. On failure call `aarch64_fb_remap_abort()`; on success call `aarch64_fb_remap_commit()` (and in Phase 4, `printk_fb_shadow_prepare()`).
    - **`has_gop == true`**: check `vram_capacity >= initial_fb_size` -> `fb_transition_begin(true)` -> `aarch64_fb_remap_prepare()` -> `fb_install_backend()`. On failure call `aarch64_fb_remap_abort()` + `fb_transition_end()`; on success call `aarch64_fb_remap_commit()` (unmapping old `s_slots[0]` only after `fb_install_backend()` switched `Pos.FB_addr`/`g_fb_mapped_addr` to `s_slots[1]`), and in Phase 4 call `printk_fb_shadow_prepare()` to re-bind `g_fb_shadow` to `s_slots[1]`.
  - Note: AArch64 `/dev/fb` `mmap` is not yet wired (`arch_vmm_map_user_io_4k` in `vmm_backend.c:489-511` currently restricts PAs to `[0x08000000, 0x0a200000)` `VM_NOCACHE`); leave a clear comment referencing `AARCH64_PT_NORMAL_NC` for future AArch64 `/dev/fb` `mmap` enablement.

### Task 2.4: x86_64 Dedicated `pat.c` (BSP + APs) & WC PTE Wiring
- **Files**:
  - `kernel/include/arch/x86_64/pat.h` (new)
  - `kernel/arch/x86_64/cpu/pat.c` (new, kernel-only; auto-discovered by `kernel/Makefile` `ARCH_C_SOURCES` wildcard, excluded from hosttests)
  - `kernel/arch/x86_64/platform/boot.c`
  - `kernel/arch/x86_64/smp/smp.c`
  - `kernel/include/arch/x86_64/fb_pte.h`
  - `kernel/arch/x86_64/memory/fb_map.c`
  - `kernel/arch/x86_64/memory/mmap.c`
  - `kernel/arch/x86_64/runtime/printk_fb.c`
- **Changes**:
  - Implement `x86_pat_init()` and `x86_pat_wc_supported()` in `kernel/arch/x86_64/cpu/pat.c` (do not touch `features.c` so `x86_cpu_features_production.o` hosttest builds stay unaffected).
  - `x86_pat_init()`: check CPUID `0x1` `EDX[16]`; read MSR `0x277`, set `PAT1` (byte 1) to `0x01` (WC), write MSR `0x277`, reload CR3 to flush TLB, and atomically store `g_x86_pat_wc_ready = true`.
  - Call `x86_pat_init()` in `x86_64_boot_early()` (`platform/boot.c`) **before** `frame_buffer_early_init()`; if `x86_pat_wc_supported()`, call `fb_cache_policy_set(FB_CACHE_POLICY_WRITECOMBINE)` before `frame_buffer_early_init()`.
  - Call `x86_pat_init()` as the **first call** in `arch_smp_ap_cpu_init()` (`kernel/arch/x86_64/smp/smp.c`), strictly before `debug_sched(...)`.
  - In `fb_pte.h`: add `#define PAGE_FB_CACHE_WC (PAGE_WRITE_THROUGH)` and map `VM_DEVICE_CACHE_WC -> PAGE_FB_CACHE_WC` in pure stateless `x86_fb_cache_bits()`.
  - In `fb_map.c` and `printk_fb.c`: use `fb_cache_policy_to_vm(...)`.
  - In `mmap.c:416`: allow `VM_DEVICE_CACHE_WC` alongside `UC` and `WB`.

### Task 2.5: Phase 2 Tests
- **Files**:
  - `hosttests/cases/test_aarch64_pt_software_bits.c` (or dedicated `test_aarch64_pt_normal_nc` cases in existing `test_aarch64_pt_*.c`)
  - `hosttests/cases/test_fb_state.c`
  - `hosttests/cases/test_fb_resolution_hooks.c`
  - `hosttests/cases/test_fb_writers.c`
  - `hosttests/cases/test_process_image_lifecycle.c` (add `VM_DEVICE_CACHE_WC` row around line 1518 for `mmap_dev_commit()`)
- **Changes**:
  - Verify `AARCH64_PT_NORMAL_NC` encode/decode round-trip and `DEVICE | NORMAL_NC` / `NORMAL_NC | EXEC` rejection.
  - Verify `FB_CACHE_POLICY_WRITECOMBINE` / `VM_DEVICE_CACHE_WC` leaf bits (`PWT=1, PCD=0`), rollback preservation, and `/dev/fb` mmap consistency.

---

## Phase 3: Parameterized Signed-Row Scroll Coalescing & Single-Lease Writes

### Task 3.1: Cursor Overflow Pre-Scan Helper
- **Files**:
  - `kernel/include/core/printk.h` (declare `printk_fb_clear_view()`, `enum fb_console_ctrl_mode`, `struct fb_scroll_plan`, `fb_console_plan_scroll()`)
  - `kernel/core/printk.c`
- **Changes**:
  - Implement `fb_console_plan_scroll(int orig_col, int orig_row, int max_cols, int max_rows, enum fb_console_ctrl_mode mode, const char *buf, size_t len, struct fb_scroll_plan *out)` with distinct `FB_CONSOLE_CTRL_TTY` (`console.c`) and `FB_CONSOLE_CTRL_PRINTK` (`printk.c`) control-character rules.
  - Implement `printk_fb_clear_view(const printk_fb_view_t *view)` using `fb_clear_rows(view)` (or shadow zero + flush in Phase 4).

### Task 3.2: Refactor `fb_sink_write()` and `color_write_fb_locked()` + Mock Stubs
- **Files**:
  - `kernel/tty/console.c`
  - `kernel/core/printk.c`
  - `hosttests/mock/fb_resolution_runtime.c`
- **Changes**:
  - In `fb_sink_write()`:
    - Acquire `fb_writer_begin(&lease, 0)` **once** for the entire `write()`.
    - Run `fb_console_plan_scroll(..., FB_CONSOLE_CTRL_TTY, ...)`.
    - If `plan.scroll_lines > 0`: perform one `printk_fb_clear_view(&view)` (when `plan.clear_all`) or one `printk_fb_scroll_view(&view, plan.scroll_lines * font->height)`, set unclamped signed `int row = orig_row - plan.scroll_lines`, replay `buf[0..len-1]` skipping glyph rasterization when `row < 0`, and write final `(col, row)` to `term_cursor_col`/`term_cursor_row`.
    - Release `fb_writer_end(&lease)` once.
  - Apply the same signed-row coalescing logic with `FB_CONSOLE_CTRL_PRINTK` in `color_write_fb_locked()` (falling back cleanly to per-char path if `plan.fallback` is set).
  - Add matching `printk_fb_clear_view()` and `fb_console_plan_scroll()` stubs/implementations in `hosttests/mock/fb_resolution_runtime.c` so `test_fb_writers.elf` links cleanly.

### Task 3.3: Phase 3 Tests
- **Files**:
  - `hosttests/cases/test_fb_writers.c`
- **Changes**:
  - Verify a 20-line write at the bottom of a 25-row screen calls `printk_fb_scroll_view()` **once** with `shift_rows == 20 * font->height`.
  - Verify `orig_row = 2`, `max_rows = 25`, 26-line write (`orig_row < scroll_lines < max_rows`) skips the 2 scrolled-off prefix lines, places line 2 at row 0, and leaves final cursor row at 24 (never out of bounds).
  - Verify a 50-line write on a 25-row screen clears once and renders only the final 25 lines.
  - Verify both `FB_CONSOLE_CTRL_TTY` and `FB_CONSOLE_CTRL_PRINTK` control-char edge cases (`\r`, `\b`, `0x7F`, `\t`, wrap).

---

## Phase 4: Deadlock-Free Cross-Arch `FB_SHADOW` & Batched Shadow Flush

### Task 4.1: Fix All 4 `pmm_lock -> log_err()` Sites & Refactor `FB_SHADOW` Lifecycle
- **Files**:
  - `kernel/memory/pmm.c`
  - `kernel/core/printk.c`
  - `kernel/include/core/printk.h`
  - `kernel/include/arch/fb_copy.h`
  - `kernel/tty/console.c`
  - `kernel/arch/x86_64/memory/boot.c` (and mode-switch commit path)
  - `kernel/arch/aarch64/boot/main.c`
  - `kernel/arch/aarch64/driver/bga.c` (call `printk_fb_shadow_prepare()` after `aarch64_fb_remap_commit()`)
  - `hosttests/mock/fb_resolution_runtime.c`
  - `kernel/Makefile`
- **Changes**:
  - **`kernel/memory/pmm.c`**: Release `pmm_lock` (`spin_unlock_irqrestore(&pmm_lock, flags)`) **before** calling `log_err(...)` at all four sites: `alloc_pages_bounded()` lines 322 & 385, and `free_pages()` lines 418 & 425.
  - **`kernel/core/printk.c`**:
    - Make `printk_fb_shadow_get(view)` a **pure read-only lookup** under `Pos.lock` (never calls `alloc_pages()` or `free_pages()`).
    - Implement `void printk_fb_shadow_prepare(void)`:
      1. Short `fb_writer_begin(&lease, 0)` -> `printk_fb_view_resolve()` -> `fb_writer_end(&lease)` to snapshot `probe_view`.
      2. Check PMM headroom & `alloc_pages(ZONE_NORMAL, n_pages, 0)` with **no locks and no lease held**.
      3. Acquire `fb_writer_begin(&lease, 0)` -> acquire `Pos.lock` -> re-verify geometry matches `probe_view`:
         - On mismatch or lease failure: unlock `Pos.lock` (if held), `fb_writer_end(&lease)` (if held), `free_pages(new_pages, n_pages)` outside all locks, return.
         - On match: **seed `new_shadow` from `live_view.fb` via 64-bit `fb_copy_rgb32()` while holding `Pos.lock` + the writer lease**, swap into `g_fb_shadow`, save `(old_pages, old_n_pages)` to locals, unlock `Pos.lock`, `fb_writer_end(&lease)`, then `free_pages(old_pages, old_n_pages)` outside all locks.
    - Refactor `void printk_fb_shadow_release(void)`: acquire `Pos.lock`, detach `pages`/`n_pages` to locals, clear `g_fb_shadow`, release `Pos.lock`, then call `free_pages()` outside `Pos.lock`.
    - Add batched shadow-only helpers (`printk_fb_scroll_shadow_only`, `printk_fb_clear_shadow_only`, `printk_fb_flush_shadow`, `putchar_at_shadow_only`) used by Phase 3's scrolling batches so `fb_sink_write()` / `color_write_fb_locked()` scroll + rasterize in RAM and flush to VRAM **once** via `fb_copy_rows()`.
  - **`kernel/tty/console.c`**: In `console_surrender_fb()`, call `printk_fb_shadow_release()` **after** `spin_unlock_irqrestore(&Pos.lock, flags)`.
  - **`kernel/include/arch/fb_copy.h`**: Implement `fb_scroll_packed()` with an inline non-volatile `uint64_t` forward word-copy loop (`dst < src`) + 32-bit/byte tail and `uint64_t` zero loop (do **not** call byte-wide `libk` `memmove()`).
  - **Boot & remap call sites**: Call `printk_fb_shadow_prepare()` strictly outside `Pos.lock`, `display_state_lock`, and `fb_control_lock` after `frame_buffer_init()` (both arches), after `aarch64_fb_remap_commit()` in `aarch64/driver/bga.c`, and after `fb_transition_end()` / `fb_control_unlock()` on mode switches.
  - **`hosttests/mock/fb_resolution_runtime.c`**: Add stubs for `printk_fb_shadow_prepare`, `printk_fb_shadow_release`, and batched shadow helpers if referenced by `console.c`.
  - **`kernel/Makefile`**: Change `FB_SHADOW ?= 0` to `FB_SHADOW ?= 1`.

### Task 4.2: Full Verification Matrix
- **Audits & Host Tests**:
  ```bash
  python3 scripts/audit_libc_api.py --audit
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
  ```
- **Dual-Arch Kernel & UEFI Builds (`FB_SHADOW=1` and `FB_SHADOW=0`)**:
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang FB_SHADOW=0 kernel.bin
  for p in qemu-virt rpi5 dragon-q8b; do
    TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel
    TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p build/aarch64-clang/uefi/BOOTAA64.EFI
  done
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b FB_SHADOW=0 aarch64-uefi-kernel
  ```
- **Headless QEMU E2E**:
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang OS01_SYSTEST=1 aarch64-uefi
  python3 qemutests/aarch64_systest.py \
    --image build/aarch64-clang/image/aarch64-uefi.img \
    --firmware build/aarch64-clang/firmware/QEMU_EFI.fd
  ```
- **Physical Hardware Acceptance (Q8B HDMI + x86 Physical Host)**:
  - Verify Q8B HDMI boot & `seq 1 200` / `dmesg` scroll speed with `FB_SHADOW=1` vs `FB_SHADOW=0`.
  - Verify `/dev/fb` userspace rendering and `FBIOSURRENDER` shadow release without deadlock.
