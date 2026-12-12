# Cross-Architecture Framebuffer Console Scroll Optimization Design

- **Date**: 2026-12-11
- **Status**: Approved (Rev 3 — Passed 3-Round Subagent Review)
- **Scope**: Dual-architecture (`x86_64` and `aarch64`) framebuffer copy/clear primitives, Write-Combining (`WC` / `Normal-NC`) memory-type support, batched console scroll coalescing, and cross-arch `FB_SHADOW` packed RAM shadow buffer.
- **Target Platforms**: `aarch64` (`dragon-q8b`, `rpi5`, `qemu-virt`) and `x86_64` (physical UEFI GOP hosts such as Ryzen 9 7845HX, QEMU Standard VGA/BGA & GOP).

---

## 1. Problem Statement & Root-Cause Analysis

On physical AArch64 hardware (specifically Radxa Dragon Q8B with Qualcomm SC8280XP driving an HDMI display via UEFI GOP), framebuffer text scrolling exhibits severe visual stutter where text visibly shifts top-to-bottom line by line. Inspecting OS01's current implementation reveals four compounding bottlenecks—two specific to `aarch64` parity gaps with `x86_64`, and two shared across both architectures:

1. **Byte-by-byte copy & clear on `aarch64`**:
   - `x86_64` implements a 4-byte aligned `volatile uint32_t` wide write in `kernel/include/arch/x86_64/fb_copy.h` (`x86_fb_copy_rgb32`, which reduced real-hardware full-frame copy from ~550 ms to ~9 ms).
   - `aarch64` (`kernel/arch/aarch64/driver/fb_copy.c`) delegates directly to `memcpy()`, which in `kernel/arch/aarch64/runtime/memcpy.c` is a 1-byte `while (n--) *d++ = *s++;` loop.
   - Both architectures clear exposed bottom rows in `fb_scroll_rows()` (`kernel/include/arch/fb_copy.h`) via `memset()`, which on `aarch64` is also byte-wide.
2. **Uncacheable / `Device-nGnRnE` framebuffer mapping**:
   - `aarch64` (`kernel/arch/aarch64/runtime/printk_fb.c`) hardcodes `AARCH64_PT_DEVICE` (`MAIR_EL1` AttrIdx 0 = `0x00`, `Device-nGnRnE`), forbidding write-combining (`nG`), reordering (`nR`), and early write acknowledgement (`nE`), and completely ignoring `fb_cache_policy_get()`.
   - `x86_64` (`kernel/arch/x86_64/runtime/printk_fb.c`, `kernel/include/arch/x86_64/fb_pte.h`) only models `UC` (`PCD=1, PWT=1`) and `WB` (`PCD=0, PWT=0`); UEFI GOP falls back to `UC` because `IA32_PAT` is never programmed with a Write-Combining (`WC`) slot.
3. **Per-character synchronous full-screen scrolling (no scroll coalescing)**:
   - Both `kernel/tty/console.c` (`fb_sink_write` -> `fb_sink_putc_locked`) and `kernel/core/printk.c` (`color_write_fb_locked`) invoke `printk_fb_scroll_view(&view, font->height)` on every single line overflow. Writing $N$ lines triggers $N$ full-screen copies while holding `Pos.lock` with IRQs disabled.
   - Additionally, `fb_sink_write()` acquires and releases `fb_writer_begin/end` on every single character.
4. **Uncached VRAM read-modify-write during in-place scrolling (`FB_SHADOW` disabled and unsafe to enable under `Pos.lock`)**:
   - `kernel/Makefile` defaults `FB_SHADOW ?= 0`. Without a RAM shadow buffer, `fb_scroll_rows()` reads every pixel back from uncached/WC VRAM—on both ARM64 and x86_64, reads from `Normal-NC` / `WC` memory are uncached and orders of magnitude slower than writes.
   - In the current `kernel/core/printk.c`, `printk_fb_shadow_get()` calls `alloc_pages()` while holding `Pos.lock` (and `console_surrender_fb()` calls `printk_fb_shadow_release()` -> `free_pages()` while holding `Pos.lock`). Because `kernel/memory/pmm.c` calls `log_err()` -> `color_printk()` -> `Pos.lock` while holding `pmm_lock` at four sites (`pmm.c:322, 385, 418, 425`), enabling `FB_SHADOW=1` introduces a same-CPU self-deadlock on error and a cross-CPU AB-BA deadlock (`Pos.lock <-> pmm_lock`).

Note on scrolling direction: reversing `fb_scroll_rows()` to iterate bottom-to-top in place is **incorrect** because upward scroll has `dst < src` (overwriting unread source rows and smearing the last line across the entire screen). Even with a separate shadow buffer, bottom-to-top write order does not reduce memory traffic.

---

## 2. Design Goals & Architectural Invariants

### Goals
1. **Phase 1 (Wide Copy & Wide Clear, Both Arches)**: Upgrade `fb_copy_rgb32()` on both `aarch64` and `x86_64` to 64-bit (`uint64_t`) aligned fast paths with 32-bit and byte fallbacks, and introduce `fb_zero_rgb32()` for wide row clearing.
2. **Phase 2 (Write-Combining Cache Policy, Both Arches)**: Extend the semantic `fb_cache_policy_t` / `enum vm_device_cache` boundary with `WRITECOMBINE` (`WC`), backed by `MAIR_EL1` `Normal-NC` (`0x44`) on `aarch64` and `IA32_PAT` `PAT1=WC` (`0x01`) on `x86_64`, with zero memory-type aliasing across GOP, `bochs-display`, RPi 5 mailbox remap, and `/dev/fb` `mmap`.
3. **Phase 3 (Batched Scroll Coalescing, Arch-Neutral)**: Coalesce multi-line bursts in `console.c` and `printk.c` (preserving each caller's exact control-character semantics and using signed row projection so `orig_row < scroll_lines` never misplaces text), and acquire `fb_writer_begin/end` once per `fb_sink_write()`.
4. **Phase 4 (Deadlock-Free Cross-Arch `FB_SHADOW`, Arch-Neutral)**: Refactor `FB_SHADOW` so PMM allocation/freeing **never** occurs under `Pos.lock` or `display_state_lock`, seed the shadow atomically under `fb_writer_begin()` + `Pos.lock` (preventing unleased VRAM reads and lost-write races), optimize RAM-to-RAM shadow scroll with 64-bit word loops, batch shadow-to-VRAM flushes on scrolling writes, and enable `FB_SHADOW ?= 1` by default on both architectures.

### Non-Negotiable Invariants
- **Single Memory-Type Truth (No Aliasing)**: On both architectures, every active mapping of the physical framebuffer pages (initial GOP, `bochs-display` BAR0, Ping-Pong remap slots, early boot alias before revocation, and `/dev/fb` userspace `mmap`) MUST share the same memory type published by `fb_cache_policy_get()`. No physical page may be mapped with conflicting memory types simultaneously.
- **Semantic MM Boundary**: `driver/fb.c` and `driver/fb_state.c` only speak `fb_cache_policy_t` and `enum vm_device_cache`. Hardware encodings live exclusively in `arch/aarch64/{head.S,memory/page_table.c,runtime/printk_fb.c,driver/bga.c}` and `arch/x86_64/{cpu/pat.c,include/arch/x86_64/fb_pte.h,memory/fb_map.c,memory/mmap.c,runtime/printk_fb.c}`.
- **SMP Memory-Type Consistency**: Every CPU (BSP and all APs) MUST load identical `MAIR_EL1` (`aarch64`) or `IA32_PAT` (`x86_64`) **before** executing any kernel code or debug log that can touch framebuffer mappings.
- **Strict Lock Ordering (Zero `Pos.lock <-> pmm_lock` Inversion)**: `alloc_pages()` and `free_pages()` MUST NEVER be called while holding `Pos.lock` or `display_state_lock`. Inside `Pos.lock`, `printk_fb_shadow_get()` is a pure read-only lookup. In addition, `kernel/memory/pmm.c` MUST drop `pmm_lock` before calling `log_err()` at all four sites (`pmm.c:322, 385, 418, 425`).
- **Lease-Protected Seeding**: Any read of `view.fb` (including `printk_fb_shadow_prepare()` seeding) MUST hold an active `fb_writer_begin()` lease, and seeding + swap-in of `g_fb_shadow` MUST happen atomically under `Pos.lock` so concurrent `color_printk()` / `fb_sink_write()` writes are never lost.
- **No Kernel FPU/SIMD**: `fb_copy_rgb32()` and `fb_zero_rgb32()` MUST use integer GPRs only so they remain safe inside `spin_lock_irqsave(&Pos.lock)` and early boot/panic paths.
- **Graceful Degradation**: If PAT is unavailable on `x86_64`, WC degrades to UC. If `FB_SHADOW` is not prepared, OOM, or geometry-mismatched inside `Pos.lock`, scrolling degrades cleanly to `fb_scroll_rows()`.

---

## 3. Detailed Design

### 3.1 Phase 1: Dual-Arch 64-bit Wide Copy & Wide Clear Primitives

#### Shared Facade (`kernel/include/arch/fb_copy.h`)
Keep the strong-symbol per-arch contract and add `fb_zero_rgb32` plus `fb_clear_rows`:

```c
void fb_copy_rgb32(void *dst, const void *src, size_t bytes);
void fb_zero_rgb32(void *dst, size_t bytes);
```

- `fb_scroll_rows()`: replace `memset(v->fb + off, 0, row_bytes)` with `fb_zero_rgb32(v->fb + off, row_bytes)`.
- `fb_clear_rows(const printk_fb_view_t *v)`: validate all row offsets upfront, then call `fb_zero_rgb32(v->fb + off, row_bytes)` for `y = 0..v->height-1`.

#### AArch64 Implementation (`kernel/arch/aarch64/driver/fb_copy.c`)
- `fb_copy_rgb32(void *dst, const void *src, size_t bytes)`:
  1. `if (bytes == 0) return;`
  2. If `(((uintptr_t)dst | (uintptr_t)src | bytes) & 7u) == 0`: copy `bytes / 8` qwords via `volatile uint64_t *out` / `const uint64_t *in`.
  3. Else if `(((uintptr_t)dst | (uintptr_t)src | bytes) & 3u) == 0`: copy `bytes / 4` dwords via `volatile uint32_t *out` / `const uint32_t *in`.
  4. Else: fallback to `memcpy(dst, src, bytes)`.
- `fb_zero_rgb32(void *dst, size_t bytes)`: same 8-byte (`volatile uint64_t` = `0`) -> 4-byte (`volatile uint32_t` = `0`) -> `memset(dst, 0, bytes)` tiering.
- Using `volatile` on `out` prevents Clang from lowering the loop back into a `memcpy`/`memset` call (which on `aarch64` would recurse into byte-wide `runtime/memcpy.c`).
- Update `hosttests/mock/aarch64_color_printk/printk_capture.c` to unconditionally define `fb_zero_rgb32()` alongside `fb_copy_rgb32()`.

#### x86_64 Implementation (`kernel/include/arch/x86_64/fb_copy.h`, `kernel/arch/x86_64/driver/fb_copy.c`)
- Upgrade `x86_fb_copy_rgb32()` to check 8-byte alignment first (`volatile uint64_t`), then 4-byte alignment (`volatile uint32_t`), then `memcpy()`.
- Add `x86_fb_zero_rgb32()` with identical 8-byte -> 4-byte -> `memset()` tiering, and export strong `fb_zero_rgb32()` from `kernel/arch/x86_64/driver/fb_copy.c`.

---

### 3.2 Phase 2: Dual-Arch Write-Combining (`WC` / `Normal-NC`) Mapping

#### Semantic Layer (`kernel/include/driver/fb_cache.h`, `kernel/include/memory/vm_device.h`, `kernel/driver/fb.c`)
1. `fb_cache_policy_t`:
   ```c
   typedef enum {
       FB_CACHE_POLICY_UNCACHEABLE  = 0, /* UC / Device-nGnRnE */
       FB_CACHE_POLICY_WRITEBACK    = 1, /* WB / Normal-WBWA (QEMU BGA RAM) */
       FB_CACHE_POLICY_WRITECOMBINE = 2, /* WC / Normal-NC (UEFI GOP linear FB) */
   } fb_cache_policy_t;
   ```
2. `enum vm_device_cache`:
   ```c
   enum vm_device_cache {
       VM_DEVICE_CACHE_UC = 0,
       VM_DEVICE_CACHE_WB = 1,
       VM_DEVICE_CACHE_WC = 2,
   };
   ```
3. Deduplicate mock headers before adding `#include <memory/vm_device.h>` to `fb_cache.h`:
   - `hosttests/include/fs/vfs.h` and `hosttests/mock/kbd_include/fs/vfs.h` currently duplicate `enum vm_device_cache`. Update both to `#include <memory/vm_device.h>` so no redefinition error occurs when a hosttest includes both `<driver/fb_cache.h>` and `<fs/vfs.h>`.
4. Add `static inline enum vm_device_cache fb_cache_policy_to_vm(fb_cache_policy_t p)` in `kernel/include/driver/fb_cache.h` and use it uniformly in `kernel/driver/fb.c`, `kernel/arch/x86_64/runtime/printk_fb.c`, `kernel/arch/x86_64/memory/fb_map.c`, and `kernel/arch/aarch64/runtime/printk_fb.c`.

#### AArch64 `MAIR_EL1` (`Normal-NC`), Page Tables, and `bochs-display` Alias Elimination
1. **`kernel/arch/aarch64/head.S` (`aarch64_boot_install_translation`)**:
   - Update `MAIR_EL1` from `0xff00` to `0x0044ff00`:
     ```asm
     /* MAIR_EL1 = 0x0000_0000_0044_ff00:
      *   bits[7:0]   = 0x00 (AttrIdx 0 = Device-nGnRnE)
      *   bits[15:8]  = 0xff (AttrIdx 1 = Normal Inner/Outer WBWA)
      *   bits[23:16] = 0x44 (AttrIdx 2 = Normal Inner/Outer Non-Cacheable)
      */
     mov     x0, #0xff00
     movk    x0, #0x0044, lsl #16
     msr     mair_el1, x0
     isb
     ```
   - `secondary_entry.S` calls `aarch64_boot_install_translation`, so BSP and all SMP APs automatically receive identical `MAIR_EL1`.
2. **`kernel/include/arch/aarch64/vmm_backend.h` & `kernel/include/arch/aarch64/page_table.h` & `kernel/arch/aarch64/memory/page_table.c`**:
   - Define `AARCH64_PT_ATTR_NORMAL_NC UINT64_C(0x008)` (`AttrIdx 2 << 2`) in `vmm_backend.h` and `_Static_assert(AARCH64_PT_ATTR_NORMAL_NC == 0x8, ...)` in `page_table.c`.
   - Add `AARCH64_PT_NORMAL_NC = 1u << 6` to `enum aarch64_pt_perm` and `AARCH64_PT_PERM_ALL_BITS`.
   - In `encode_perm()`:
     - Reject `(perm & AARCH64_PT_DEVICE) && (perm & AARCH64_PT_NORMAL_NC)` -> `AARCH64_PT_EINVAL`.
     - Reject `(perm & AARCH64_PT_NORMAL_NC) && (perm & AARCH64_PT_EXEC)` -> `AARCH64_PT_EINVAL`.
     - Encode `NORMAL_NC` with `attr = AARCH64_PT_ATTR_NORMAL_NC`, `sh = AARCH64_PT_DESC_SH_IS`, `pxn = AARCH64_PT_DESC_PXN`, `uxn = AARCH64_PT_DESC_UXN`.
   - In `decode_perm()`:
     - Decode `AARCH64_PT_ATTR_DEVICE` -> `AARCH64_PT_DEVICE`, `AARCH64_PT_ATTR_NORMAL_NC` -> `AARCH64_PT_NORMAL_NC`, `AARCH64_PT_ATTR_NORMAL` -> normal; return `AARCH64_PT_EINVAL` for any other `AttrIdx`.
3. **`kernel/arch/aarch64/runtime/printk_fb.c`**:
   - Add `fb_perm_for_policy(fb_cache_policy_t policy)`:
     - `FB_CACHE_POLICY_WRITECOMBINE` -> `AARCH64_PT_KERNEL_RW | AARCH64_PT_NORMAL_NC`
     - `FB_CACHE_POLICY_WRITEBACK` -> `AARCH64_PT_KERNEL_RW`
     - `FB_CACHE_POLICY_UNCACHEABLE` -> `AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE`
   - In `frame_buffer_init()`, publish `fb_cache_policy_set(FB_CACHE_POLICY_WRITECOMBINE)` before mapping the initial UEFI GOP framebuffer, and use `fb_perm_for_policy(fb_cache_policy_get())` in both `frame_buffer_init()` and `aarch64_fb_remap_prepare()`.
4. **Eliminate `bochs-display` memory-type aliasing & slot-commit hazard (`kernel/arch/aarch64/driver/bga.c`)**:
   - Replace `pci_iomap_range()` for BAR0 VRAM with Ping-Pong slot remapping using the exact lifecycle ordering for both branches:
     - **`has_gop == false`** (no prior GOP mapping; `g_fb_cache_policy` is still `UNCACHEABLE`):
       1. Publish `fb_cache_policy_set(FB_CACHE_POLICY_WRITECOMBINE)` first so `aarch64_fb_remap_prepare()` maps BAR0 as `AARCH64_PT_NORMAL_NC`.
       2. Call `aarch64_fb_remap_prepare(vram_bar->address, vram_capacity, &vram_va, &mapped_size)`.
       3. Clear the initial framebuffer via `fb_zero_rgb32(vram_va, (size_t)init_info.width * (size_t)init_info.height * 4U)` (replacing byte-wide `memset`).
       4. Bootstrap state (`fb_bootstrap_state`, `fb_publish_initial_mapping`) and call `fb_install_backend()`.
       5. On `fb_install_backend()` failure, call `aarch64_fb_remap_abort()`; on success, call `aarch64_fb_remap_commit()` followed by `printk_fb_shadow_prepare()`.
     - **`has_gop == true`** (`s_slots[0]` is live and already mapped `Normal-NC`):
       1. Validate `vram_capacity >= initial_fb_size` first.
       2. Call `fb_transition_begin(true)` **before** remapping so all active console writers on `s_slots[0]` are drained.
       3. Call `aarch64_fb_remap_prepare(vram_bar->address, vram_capacity, &vram_va, &mapped_size)` into `s_slots[1]`.
       4. Call `fb_install_backend()` (which atomically updates `Pos.FB_addr` and `g_fb_mapped_addr` to `s_slots[1]` and ends the transition).
       5. On `fb_install_backend()` failure: call `aarch64_fb_remap_abort()` and `fb_transition_end()` (preserving `s_slots[0]` intact).
       6. On success: call `aarch64_fb_remap_commit()` (safely unmapping old `s_slots[0]` now that `Pos.FB_addr` / `g_fb_mapped_addr` point to `s_slots[1]`), then call `printk_fb_shadow_prepare()` outside all locks so `g_fb_shadow.hw_fb` refreshes to `s_slots[1]`.
5. **Confirmed state of AArch64 `/dev/fb` `mmap`**:
   - Currently `kernel/arch/aarch64/memory/vmm_backend.c:489-511` (`arch_vmm_map_user_io_4k`) restricts PAs to `[0x08000000, 0x0a200000)` with `VM_NOCACHE` (`AARCH64_PT_DEVICE`), and AArch64 does not yet dispatch `ops->mmap` for `/dev/fb`. Therefore no AArch64 userspace `/dev/fb` alias exists today; when AArch64 `/dev/fb` `mmap` is later enabled, it will map `VM_DEVICE_CACHE_WC` to `AARCH64_PT_USER_RW | AARCH64_PT_NORMAL_NC`.

#### x86_64 `IA32_PAT` (`PAT1 = WC`) & Page Table Wiring
1. **Dedicated Kernel-Only PAT Module (`kernel/include/arch/x86_64/pat.h`, `kernel/arch/x86_64/cpu/pat.c`)**:
   - Do **not** place MSR/TLB code in `kernel/arch/x86_64/cpu/features.c` (which is host-compiled into `x86_cpu_features_production.o`).
   - Place `x86_pat_init()` and `x86_pat_wc_supported()` in a dedicated kernel-only TU `kernel/arch/x86_64/cpu/pat.c` (automatically compiled into the `x86_64` kernel via `kernel/Makefile`'s `ARCH_C_SOURCES` wildcard, and excluded from hosttests):
     - Check CPUID leaf `0x1` `EDX[16]` (`PAT`). If unsupported, return without setting the flag.
     - Read `IA32_PAT` (`0x277`), replace byte 1 (`PAT1`, bits `[15:8]`) with `0x01` (`WC`), leaving `PAT0=0x06(WB)`, `PAT2=0x07(UC-)`, `PAT3=0x00(UC)` unchanged.
     - Write `IA32_PAT` and flush TLB (CR3 reload) while interrupts are disabled.
     - Publish `g_x86_pat_wc_ready` atomically (`__atomic_store_n(..., __ATOMIC_RELEASE)`), idempotent across BSP and APs.
   - **Call sites (strict ordering)**:
     - **BSP**: Call `x86_pat_init()` in `x86_64_boot_early()` (`kernel/arch/x86_64/platform/boot.c`) **before** `frame_buffer_early_init()`, and if `x86_pat_wc_supported()`, publish `fb_cache_policy_set(FB_CACHE_POLICY_WRITECOMBINE)` before `frame_buffer_early_init()` so early alias, permanent mapping, and `/dev/fb` `mmap` all use `WC`.
     - **APs**: Call `x86_pat_init()` as the **very first statement** of `arch_smp_ap_cpu_init()` in `kernel/arch/x86_64/smp/smp.c`—strictly **before** `debug_sched(...)` on line 139—so no AP ever executes a framebuffer write under stale reset `PAT1=WT`.
2. **PTE Encoding (`kernel/include/arch/x86_64/fb_pte.h`)**:
   - Define `#define PAGE_FB_CACHE_WC (PAGE_WRITE_THROUGH)` (`PWT=1, PCD=0, PAT=0` -> selects `PAT1 = WC` identically for both 4 KiB PTEs and 2 MiB PDEs).
   - Keep `x86_fb_cache_bits(enum vm_device_cache cache)` pure and stateless:
     - `VM_DEVICE_CACHE_WB` -> `PAGE_FB_CACHE_WB` (`0`)
     - `VM_DEVICE_CACHE_WC` -> `PAGE_FB_CACHE_WC` (`PAGE_WRITE_THROUGH`)
     - `VM_DEVICE_CACHE_UC` -> `PAGE_FB_CACHE_UC` (`PAGE_CACHE_DISABLE | PAGE_WRITE_THROUGH`)
3. **Consumer Updates (`fb_map.c`, `mmap.c`, `printk_fb.c`)**:
   - `kernel/arch/x86_64/memory/mmap.c:416`: accept `VM_DEVICE_CACHE_WC` alongside `UC` and `WB`.
   - `kernel/arch/x86_64/memory/fb_map.c` and `kernel/arch/x86_64/runtime/printk_fb.c`: convert via `fb_cache_policy_to_vm(...)`.
   - QEMU Standard VGA/BGA (`kernel/arch/x86_64/driver/bga.c`) continues to atomically switch policy to `FB_CACHE_POLICY_WRITEBACK` via `fb_x86_map_checked()`.
   - Per Intel SDM Table 11-7, `PAT=WC` overrides MTRR `UC`/`WB`/`WT`/`WP`/`WC` to effective `WC`, ensuring write-combining even when firmware leaves the GOP BAR MTRR as `UC`.

---

### 3.3 Phase 3: Batched Scroll Coalescing & Single-Lease Console Writes

#### Exact Signed-Row Coalescing Algorithm (Fixes `orig_row < scroll_lines`)
Define a pure, host-testable planning helper `fb_console_plan_scroll()` parameterized by control-character mode so `console.c` and `printk.c` each preserve their exact existing cursor semantics:

```c
enum fb_console_ctrl_mode {
    FB_CONSOLE_CTRL_TTY    = 0, /* console.c: \b/0x7F clamp col>0, \t jump, ignore <' ' */
    FB_CONSOLE_CTRL_PRINTK = 1, /* printk.c:  \b wrap-up + ' ', \t draw ' ', other chars printable */
};

struct fb_scroll_plan {
    int scroll_lines; /* total upward scroll lines caused by buf[0..len-1] */
    bool clear_all;   /* true if scroll_lines >= max_rows */
    bool fallback;    /* true if PRINTK \b underflowed col 0 -> use legacy per-char path */
};
```

**Pass 1 (Dry-run cursor simulation, zero framebuffer access)**:
- Start from `(col = orig_col, row = orig_row, scroll_lines = 0)`.
- For each byte in `buf[0..len-1]`, apply the exact transition rules of `mode`:
  - `FB_CONSOLE_CTRL_TTY` (`console.c`): `\n` -> `col = 0; row++`, `\r` -> `col = 0`, `\b`/`0x7F` -> `if (col > 0) col--`, `\t` -> `col = (col + 8) & ~7`, `>= ' '` -> `col++`, other `< ' '` -> no-op.
  - `FB_CONSOLE_CTRL_PRINTK` (`printk.c`): `\n` -> `col = 0; row++`, `\r` -> `col = 0`, `\b` -> if `col == 0` set `out->fallback = true` and return, else `col--`; `\t` -> advance `((col + 8) & ~7) - col` spaces; else -> `col++`.
  - Wrap check: `if (col >= max_cols) { col = 0; row++; }`.
  - Overflow check: `if (row >= max_rows) { scroll_lines++; row = max_rows - 1; }`.
- Set `out->scroll_lines = scroll_lines;` and `out->clear_all = (scroll_lines >= max_rows);`.

**Pass 2 (Single scroll/clear + Signed-Row Render)**:
1. If `plan.fallback`: run the legacy per-char loop.
2. If `plan.scroll_lines == 0`: render `buf[0..len-1]` directly at `(orig_col, orig_row)` (zero scrolling).
3. If `plan.scroll_lines > 0`:
   - If `plan.clear_all`: clear the screen once (`printk_fb_clear_view(&view)`).
   - Else (`1 <= plan.scroll_lines < max_rows`): scroll up once by `plan.scroll_lines * font->height` (`printk_fb_scroll_view(&view, ...)`).
   - Initialize **unclamped signed** `int row = orig_row - plan.scroll_lines;` (which MAY be negative when `orig_row < plan.scroll_lines`) and `int col = orig_col;`.
   - Replay `buf[0..len-1]` with the exact same control-character transitions, rasterizing glyphs **only when `row >= 0 && row < max_rows && col >= 0 && col < max_cols`**.
   - Commit final `(col, row)` back to `term_cursor_col`/`term_cursor_row` (`console.c`) or `Pos.XPosition`/`Pos.YPosition` (`printk.c`).
- **Single lease per `fb_sink_write()`**: Acquire `fb_writer_begin(&lease, 0)` once before Pass 2 and release `fb_writer_end(&lease)` once after Pass 2.

---

### 3.4 Phase 4: Deadlock-Free Cross-Arch `FB_SHADOW`

#### 1. Eliminating the `Pos.lock <-> pmm_lock` Deadlock & Seeding Race
1. **Make `printk_fb_shadow_get()` pure read-only inside `Pos.lock`**:
   - Inside `Pos.lock` (`putchark_snap`, `putchar_at_snap`, `printk_fb_scroll_view`, `printk_fb_clear_view`), `printk_fb_shadow_get(view)` ONLY checks if `g_fb_shadow.virt != NULL` and matches `(hw_fb, width, height, stride, fb_bytes)`. It **never** calls `alloc_pages()` or `free_pages()`. If not prepared or mismatched, it returns `NULL` and falls back to direct VRAM (`fb_scroll_rows`).
2. **Lock-Safe & Lease-Safe Lifecycle APIs (Called Strictly Outside `Pos.lock`, `display_state_lock`, and `fb_control_lock`)**:
   - `void printk_fb_shadow_prepare(void)`:
     1. **Geometry probe**: Acquire `fb_writer_begin(&lease, 0)` (if `< 0`, return), resolve `printk_fb_view_resolve(&lease.snapshot, &probe_view)`, then immediately call `fb_writer_end(&lease)`.
     2. **Unlocked PMM allocation**: With **no locks and no writer lease held**, check PMM headroom (`st.free_bytes > (n_pages + 8) * PAGE_2M_SIZE`) and allocate `new_pages = alloc_pages(ZONE_NORMAL, n_pages, 0)`. If allocation fails, return cleanly (direct VRAM fallback remains active).
     3. **Atomic lease + `Pos.lock` seed & install**:
        - Acquire `fb_writer_begin(&lease, 0)`. If `< 0`, call `free_pages(new_pages, n_pages)` outside all locks and return.
        - Acquire `spin_lock_irqsave(&Pos.lock)`.
        - Re-resolve `printk_fb_view_resolve(&lease.snapshot, &live_view)` and verify `(fb, width, height, stride, fb_bytes)` matches `probe_view` (and that `g_fb_shadow` is not already populated for this exact geometry).
        - If mismatched or already populated: unlock `Pos.lock`, call `fb_writer_end(&lease)`, call `free_pages(new_pages, n_pages)` outside all locks, and return.
        - If matched: **seed `new_shadow` from `live_view.fb` row-by-row using 64-bit `fb_copy_rgb32()` while holding `Pos.lock` + the writer lease** (pure memory copy, zero PMM or `log_*` calls—eliminating both unleased VRAM reads and concurrent lost-write races).
        - Swap `new_shadow` into `g_fb_shadow`, saving any previous `(old_pages, old_n_pages)` into stack locals.
        - Unlock `Pos.lock`, call `fb_writer_end(&lease)`, and call `free_pages(old_pages, old_n_pages)` outside all locks.
   - `void printk_fb_shadow_release(void)`:
     1. Acquire `Pos.lock`, detach `(old_pages, old_n_pages)` from `g_fb_shadow` into stack locals, clear `g_fb_shadow`, unlock `Pos.lock`.
     2. Call `free_pages(old_pages, old_n_pages)` **outside** `Pos.lock`.
   - **Call sites (all strictly outside `Pos.lock`, `display_state_lock`, and `fb_control_lock`)**:
     - `x86_64`: after `frame_buffer_init()` in `x86_64_boot_memory()` and after `fb_transition_end()` / `fb_control_unlock()` on mode switches.
     - `aarch64`: after `aarch64_boot_fb_init()`, after `aarch64_fb_remap_commit()` in `aarch64/driver/bga.c`, and after `fb_transition_end()` / `fb_control_unlock()` on mode switches (e.g., RPi 5 mailbox remap).
     - `console_surrender_fb()` (`kernel/tty/console.c`): drop `Pos.lock` **first**, then call `printk_fb_shadow_release()`.
3. **Complete `pmm_lock -> log_err()` Fix (`kernel/memory/pmm.c`)**:
   - Drop `pmm_lock` (`spin_unlock_irqrestore(&pmm_lock, flags)`) **before** calling `log_err(...)` at **all four** sites:
     - `alloc_pages_bounded()` line 322 (`"zone_select index is invalid"`)
     - `alloc_pages_bounded()` line 385 (`"no page can alloc"`)
     - `free_pages()` line 418 (`"page is invalid"`)
     - `free_pages()` line 425 (`"number is invalid"`)

#### 2. Fast RAM Shadow Scroll (No Byte-Wide `memmove`)
OS01's `libk.a` `memmove()` (`libc/string/memmove.c:3-14`) is a 1-byte loop. Implement `fb_scroll_packed()` in `kernel/include/arch/fb_copy.h` using an inline non-volatile `uint64_t` forward word-copy loop (`dst < src`) with 32-bit/byte tail fallback, followed by an inline `uint64_t` zero loop for the bottom `shift * row_bytes` bytes.

#### 3. Batched Shadow-Only Render + Single Flush
Combine Phase 3 and Phase 4 inside `fb_sink_write()` and `color_write_fb_locked()`:
- When `shadow != NULL` and `plan.scroll_lines > 0` (or `plan.clear_all`):
  1. Scroll or clear `shadow` in RAM only (no VRAM write yet).
  2. Rasterize all visible glyphs (`row >= 0`) of the batch into `shadow` only (skipping per-pixel `view.fb` writes).
  3. Flush `shadow` to `view.fb` **once** via `fb_copy_rows(&view, shadow, row_bytes, view.height)` (64-bit wide writes to `WC`/`Normal-NC` VRAM).
- When `plan.scroll_lines == 0`: keep direct dual-write to `shadow` + `view.fb` so 1-character interactive echo writes only 512 bytes instead of flushing 8 MB.

#### 4. Default Enablement (`kernel/Makefile`)
- Flip `FB_SHADOW ?= 0` to `FB_SHADOW ?= 1` for both `x86_64-clang` and `aarch64-clang` (preserving `FB_SHADOW=0` CLI override for A/B benchmarking).

---

## 4. Risk Analysis & Mitigations

| Risk | Affected Arch | Mitigation |
| :--- | :--- | :--- |
| **Memory-type aliasing** (`bochs-display` BAR0 vs `s_slots[0]`, early alias vs permanent, `/dev/fb` mmap vs kernel) | Both | Route `aarch64/driver/bga.c` through `aarch64_fb_remap_*` with `WC` published on `!has_gop` and `fb_transition_begin` -> `remap_prepare` -> `fb_install_backend` -> `remap_commit` on `has_gop`; publish `WC` before `frame_buffer_early_init()` (x86) / `frame_buffer_init()` (aarch64); convert all paths via `fb_cache_policy_to_vm()`. |
| **SMP `MAIR_EL1` / `IA32_PAT` mismatch** | Both | AArch64 APs share `head.S::aarch64_boot_install_translation`; x86 APs call `x86_pat_init()` at line 1 of `arch_smp_ap_cpu_init()` before `debug_sched()`. |
| **`Pos.lock <-> pmm_lock` deadlock** under `FB_SHADOW=1` | Both | `printk_fb_shadow_get()` is pure read-only under `Pos.lock`; `prepare`/`release` allocate/free strictly outside `Pos.lock` and `display_state_lock`; `pmm.c` drops `pmm_lock` before `log_err()` at all 4 sites (`322, 385, 418, 425`). |
| **Unleased VRAM read or lost-write race** during shadow seeding | Both | `printk_fb_shadow_prepare()` seeds `new_shadow` and swaps `g_fb_shadow` atomically while holding `fb_writer_begin()` + `Pos.lock`, after allocating pages unlocked. |
| **Signed-row misplacement** in batched scroll when `orig_row < scroll_lines` | Both | Never clamp starting row to `0`; use signed `int row = orig_row - plan.scroll_lines` and skip rasterization when `row < 0`. |
| **Byte-wide `memmove` regression** in RAM shadow | Both | Implement `fb_scroll_packed()` with inline non-volatile `uint64_t` forward word copy & zero loops. |
| **Hosttest header/mock breakage** | Hosttests | Deduplicate `enum vm_device_cache` in mock `vfs.h`; keep `x86_pat_init()` in kernel-only `pat.c`; add `fb_zero_rgb32` to `printk_capture.c` and `printk_fb_clear_view` + shadow stubs to `fb_resolution_runtime.c`. |

---

## 5. Verification & Acceptance Criteria

1. **Host Tests (`PROFILE=x86_64-clang`)**:
   - `python3 scripts/audit_libc_api.py --audit` exits 0.
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4` passes 100%, including:
     - `test_fb_write_no_lease`: AArch64 `fb_copy_rgb32` & `fb_zero_rgb32` (8B, 4B, unaligned, 0B).
     - `test_fb_writers`: x86_64 64-bit `fb_copy_rgb32` & `fb_zero_rgb32`, `fb_scroll_packed`, batched scroll coalescing including `orig_row < scroll_lines < max_rows` and `scroll_lines >= max_rows` for both `TTY` and `PRINTK` modes.
     - `test_fb_state`, `test_fb_resolution_hooks`, `test_process_image_lifecycle`: `FB_CACHE_POLICY_WRITECOMBINE` / `VM_DEVICE_CACHE_WC` leaf bits (`PWT=1, PCD=0`) and rollback preservation.
     - `test_aarch64_pt_*`: `AARCH64_PT_NORMAL_NC` encode/decode round-trip, `DEVICE | NORMAL_NC` and `NORMAL_NC | EXEC` rejection (`EINVAL`).
2. **Dual-Arch Kernel & UEFI Builds**:
   - `x86_64-clang`: `lib`, `kernel.bin`, `validate-uefi` (with `FB_SHADOW=1` and `FB_SHADOW=0`).
   - `aarch64-clang`: `aarch64-uefi-kernel` and `BOOTAA64.EFI` for `qemu-virt`, `rpi5`, `dragon-q8b` (with `FB_SHADOW=1` and `FB_SHADOW=0`).
3. **Headless QEMU E2E**:
   - `aarch64_systest.py` passes (including SMP & display boot).
   - `x86_64` QEMU boot & display regressions pass.
4. **Physical Hardware Verification (Q8B HDMI + x86 Physical Host)**:
   - Boot Q8B with HDMI connected; run `dmesg` / `seq 1 200` and verify smooth scrolling without line-by-line stutter, no corrupted glyphs, and clean `/dev/fb` surrender/shadow release.
   - Benchmark `FB_SHADOW=1` vs `FB_SHADOW=0` on Q8B.
