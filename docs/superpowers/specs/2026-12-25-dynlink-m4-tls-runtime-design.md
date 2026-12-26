# DYNLINK-M4: Unified Dual-Arch ELF TLS & `os01_tcb_t` Runtime Design

## 1. Goal & Scope
Implement full ELF Thread-Local Storage (TLS) across `x86_64-clang` (Variant II) and `aarch64-clang` (Variant I) for dynamically linked processes (`/lib/ld.so` + `/lib/libc.so`), covering:
- Unified `os01_tcb_t` layout shared between `ld.so`, `libc.so`, `errno`, `dlerror`, `pthread_*`, and `__thread` variables.
- Kernel handoff of dynamic-PIE (`PT_INTERP`) `PT_TLS` to `ld.so` on both architectures, while preserving static-PIE behavior (`x86_64` static `PT_TLS` unchanged; `aarch64` static-PIE `PT_TLS` rejection unchanged).
- Static TLS layout + surplus (`LDSO_STATIC_TLS_SURPLUS = 1024` bytes) and per-thread Dynamic Thread Vector (DTV) with lazy dynamic block allocation for `dlopen`'d shared objects.
- TLS relocations:
  - `x86_64`: `R_X86_64_DTPMOD64` (16), `R_X86_64_DTPOFF64` (17), `R_X86_64_TPOFF64` (18).
  - `aarch64`: `R_AARCH64_TLS_DTPMOD64` (1028), `R_AARCH64_TLS_DTPREL64` (1029), `R_AARCH64_TLS_TPREL64` (1030), `R_AARCH64_TLSDESC` (1031).
- `__tls_get_addr` runtime resolution and AArch64 TLSDESC resolvers (`__ldso_tlsdesc_static`, `__ldso_tlsdesc_dynamic`).
- `os01_rtld_ops` ABI v3 integration with `pthread_create`, `pthread_join`, and detached thread reaping (`tls_layout`, `tls_init_thread`, `tls_fini_thread`, `tls_get_addr`).

Out of scope: `dl_iterate_phdr` / C++ exception unwinding tables (`PT_GNU_EH_FRAME` / `PT_ARM_EXIDX`), `static-PIE` AArch64 `PT_TLS`.

---

## 2. Kernel `PT_TLS` Handoff & Relocation Whitelist

### 2.1 Shared PIE Validator (`kernel/include/fs/elf.h`, `kernel/include/fs/elf_pie.h`, `kernel/fs/elf_pie.c`)
- Add TLS relocation constants to `kernel/include/fs/elf.h` and fields to `struct elf_pie_policy`:
  `r_tls_dtpmod64`, `r_tls_dtpoff64`, `r_tls_tpoff64`, `r_tls_desc`.
- `PT_TLS` policy:
  - Reject duplicate `PT_TLS` headers in any ET_DYN image.
  - When `pol->reject_tls` is true (AArch64 production loader), reject `PT_TLS` **only** if `lay->interp_ph == NULL` (static PIE). Dynamic PIEs (`lay->interp_ph != NULL`) delegate `PT_TLS` validation and instantiation to `ld.so`.
  - Basic structural check when `PT_TLS` is present on a dynamic PIE: `p_filesz <= p_memsz`, `p_align == 0 || (p_align & (p_align - 1)) == 0`.
- `pie_check_record()` for `rc->interp_dyn`:
  - Accept `r_tls_dtpmod64` (`rsym >= 0`, `r_addend == 0`, 8-byte aligned RW target).
  - Accept `r_tls_dtpoff64` and `r_tls_tpoff64` (`rsym >= 0`, signed `r_addend`, 8-byte aligned RW target).
  - Accept `r_tls_desc` (`rsym >= 0`, signed `r_addend`, **16-byte** RW target, 8-byte aligned).
  - Note: `rsym == 0` is valid for local-module TLS relocations; mark `rc->symbolic = true` only when `rsym != 0` so a main image with only local TLS relocations does not falsely require `DT_HASH`/`DT_SYMTAB` if it has no symbolic relocs.

### 2.2 Architecture Loaders
- **`kernel/arch/x86_64/fs/elf.c`**: In `elf_load_at()`, zero-initialize `x86_elf_tls_t tls = {0};` and when `has_interp` is true, skip `x86_elf_tls_describe()` / `x86_elf_tls_map()` (leaving `tls.fs_base = 0` and `out_image->fs_base = 0`). Static-PIE / ET_EXEC paths remain untouched.
- **`kernel/arch/x86_64/fs/elf_pie.c`** & **`kernel/arch/aarch64/fs/user_elf.c`**: Populate the four `r_tls_*` policy fields (`r_tls_desc = 0` on x86_64, `R_AARCH64_TLSDESC` on AArch64).

---

## 3. Unified `os01_tcb_t` & Dual-Arch Thread Pointer Geometry

### 3.1 `os01_tcb_t` (`libc/include/pthread/tcb.h`)
Keep `offset 0: self` and `offset 8: magic` (`OS01_TCB_MAGIC`), and add TLS/DTV metadata fields:
- `void *dtv` (offset 16): pointer to `ldso_dtv_slot_t[]`
- `uint64_t dtv_gen` (offset 24): generation tag
- `size_t dtv_cap` (offset 32): allocated DTV capacity (in entries, indexed `1..dtv_cap-1`)
- `void *tls_alloc_base` / `size_t tls_alloc_size`: optional mmap span for `ld.so`-allocated main-thread TCB+TLS
- Pad `os01_tcb_t` so `sizeof(os01_tcb_t) % 16 == 0` (enforced via `_Static_assert`).

### 3.2 Memory Geometry
- **x86_64 (Variant II, `TLS_BELOW_TP`)**:
  ```
  [ pad ] [ static TLS blocks (mod 1..K) + surplus ] [ os01_tcb_t ]
                                                     ^ TP (%fs:0 == tcb->self == tcb)
  ```
  - `TP` aligned to `max(16, tls_max_align)`.
  - For each static module `i` (`memsz`, `align = A`, `r = p_vaddr % A`):
    - `offset += memsz`
    - `d = align_up(offset + r, A) - r`
    - `tpoff = -((int64_t)d)`, template copied to `TP - d`, `offset = d`.
  - `libc_arch_tp_to_tcb(tp) = (os01_tcb_t *)tp`, `libc_arch_tcb_to_tp(tcb) = (void *)tcb`.

- **AArch64 (Variant I, `TLS_ABOVE_TP`)**:
  ```
  [ pad ] [ os01_tcb_t (size % 16 == 0) ] [ 16B ABI head (dtv, priv) | static TLS blocks (mod 1..K) + surplus ]
          ^ tcb                           ^ TP (TPIDR_EL0, aligned to max(16, tls_max_align))
  ```
  - `TP = (uintptr_t)tcb + sizeof(os01_tcb_t)`.
  - `((uintptr_t *)TP)[0] = (uintptr_t)tcb->dtv`, `((uintptr_t *)TP)[1] = 0`.
  - Starting from `offset = 16`:
    - `rem = offset & (A - 1)`, `d = offset + ((r - rem) & (A - 1))`
    - `tpoff = +(int64_t)d`, template copied to `TP + d`, `offset = d + memsz`.
  - `libc_arch_tp_to_tcb(tp) = (os01_tcb_t *)((uintptr_t)tp - sizeof(os01_tcb_t))`, `libc_arch_tcb_to_tp(tcb) = (void *)((uintptr_t)tcb + sizeof(os01_tcb_t))`.
  - `g_main_tcb_storage` in `libc/pthread/thread.c` reserves a trailing `uint64_t abi_head[2]` on AArch64 so static PIEs and dynamic PIEs share the exact same `TP <-> tcb` conversion.

### 3.3 Main-Thread Handoff (`ld.so` -> `libc.so`)
- In `t2_run()` (after loading startup DSOs and collecting all `PT_TLS` phdrs, **before** running relocations and `DT_INIT`/`DT_INIT_ARRAY`):
  1. Assign module IDs `1..K` to startup DSOs with `PT_TLS` (`g_dso[0]` gets modid `1` if it has `PT_TLS`).
  2. Compute static TLS layout (`g_tls_static_size`, `g_tls_static_align`, per-module `tpoff`).
  3. Allocate the main thread's unified `os01_tcb_t + static TLS` block via `mmap`, initialize `os01_tcb_t` (`self`, `magic = OS01_TCB_MAGIC`, `is_main = 1`, `exited_futex = 1`, `dtv`), copy static TLS templates, and install `FS_BASE` (`SYS_arch_prctl` = `79`, `ARCH_SET_FS = 0x1002`) on x86_64 or `msr tpidr_el0, tp` on AArch64.
     - Note: Only when `libc.so` is present (i.e. `__os01_rtld_register` exists) OR any loaded DSO has `PT_TLS`; freestanding T1/T2 fixtures without `libc.so` and without `PT_TLS` remain untouched (`exec_dyn_hole` etc. keep zero extra mappings).
- In `libc/pthread/thread.c`:
  - Introduce `static os01_tcb_t *g_main_tcb_ptr = &g_main_tcb;`.
  - `__libc_tcb_init_main()` checks `libc_arch_tls_get_base()`; if non-NULL and `tp_to_tcb(tp)->magic == OS01_TCB_MAGIC`, adopts it as `g_main_tcb_ptr` and populates `tid` without overwriting `FS_BASE`/`TPIDR_EL0`.
  - `__libc_tcb_current()` returns `g_main_tcb_ptr` when single-threaded (never reverting to `&g_main_tcb`), and `pthread_create()` preserves `g_main_tcb_ptr` when setting `__libc_multithreaded = 1`.

---

## 4. `ld.so` TLS Runtime, Relocations & DTV Management

### 4.1 Module Registry & Dynamic `dlopen`/`dlclose`
- `g_tls_mods[LDSO_MAX_LIBS + 1]` tracks active TLS modules (`active`, `gen`, `in_static`, `tpoff`, `template_addr`, `filesz`, `memsz`, `align`, `vaddr_mod_align`).
- `g_tls_gen` increments monotonically on every module slot allocation/free.
- On `dlopen`:
  - If the newly loaded DSO has `PT_TLS`, allocate a free `modid` in `1..LDSO_MAX_LIBS` with `gen = ++g_tls_gen`.
  - If the DSO requires static TLS (`DF_STATIC_TLS` or encounters `TPOFF64` / `TLS_TPREL64` relocation), try to carve a slot from the static TLS surplus (`LDSO_STATIC_TLS_SURPLUS = 1024` bytes); fail & rollback `dlopen` with descriptive `dlerror` if surplus is exhausted.
  - Otherwise, mark `in_static = false`; each thread lazily allocates its own aligned block on first `__tls_get_addr` / `__ldso_tlsdesc_dynamic` call.
  - On `dlopen` rollback or `dlclose`: release the module's `g_tls_mods[modid]` slot (bump `gen`, clear `active`) and free any allocated TLSDESC descriptors owned by that DSO. (Note: static surplus slots are not reclaimed on `dlclose` and any `in_static` `dlopen` DSO is marked `nodelete` so live threads' static offsets remain valid.)

### 4.2 Relocation Semantics
- `R_X86_64_DTPMOD64` / `R_AARCH64_TLS_DTPMOD64`: write `target->tls_modid` (if `rsym == 0`, `target = current DSO`).
- `R_X86_64_DTPOFF64` / `R_AARCH64_TLS_DTPREL64`: write `S + A` (where `S = (rsym != 0) ? sym->st_value : 0`).
- `R_X86_64_TPOFF64` / `R_AARCH64_TLS_TPREL64`: require `target->tls_in_static` (or allocate from surplus during `dlopen`); write `(uint64_t)((int64_t)target->tls_tpoff + (int64_t)S + A)`.
- `R_AARCH64_TLSDESC`:
  - Target is a 16-byte GOT pair `uint64_t got[2]`.
  - If `target->tls_in_static`:
    - `got[0] = (uint64_t)&__ldso_tlsdesc_static`
    - `got[1] = (uint64_t)((int64_t)target->tls_tpoff + (int64_t)S + A)`
  - Else (dynamic TLS):
    - Allocate a `ldso_tls_index_t { uint64_t ti_module; uint64_t ti_offset; }` in the DSO's descriptor pool (`ti_module = target->tls_modid`, `ti_offset = S + A`).
    - `got[0] = (uint64_t)&__ldso_tlsdesc_dynamic`
    - `got[1] = (uint64_t)desc_ptr`
  - Assembly trampolines in a dedicated `ld.so`-only file `user/ldso/tlsdesc_aarch64.S` (linked **only** into `$(INTERP_LDSO_ELF)` on `aarch64`, NOT into `interp_entry.S` which is shared with standalone probe fixtures):
    - `__ldso_tlsdesc_static`: `ldr x0, [x0, #8]; ret`
    - `__ldso_tlsdesc_dynamic`: save `x1..x18, x29, x30`, call `ldso_tlsdesc_dynamic_c(x0)`, restore `x1..x18, x29, x30`, `ret`. (`ldso.o` on AArch64 compiled with `-mgeneral-regs-only` so SIMD/FP registers `q0..q31` are guaranteed untouched.)

### 4.3 Per-Thread DTV & `__tls_get_addr`
- `typedef struct { void *ptr; void *raw_base; size_t raw_size; uint64_t gen; } ldso_dtv_slot_t;`
- Fast path (lock-free): read current `os01_tcb_t *tcb`; if `modid < tcb->dtv_cap && dtv[modid].ptr != NULL && dtv[modid].gen == __atomic_load_n(&g_tls_mods[modid].gen, __ATOMIC_ACQUIRE)`, return `(char *)dtv[modid].ptr + ti_offset`.
- Slow path (under `ldso_lock()`): grow `tcb->dtv` via `mmap` if needed, reclaim stale `raw_base` if `gen` changed, populate static pointer or `mmap`+align+copy+zero dynamic block, update `dtv[modid]`, release lock, return `(char *)ptr + ti_offset`.
- Built-in symbol resolution: `lookup_symbol_ex()` resolves `"__tls_get_addr"` to `&ldso_tls_get_addr`; `libc.so` also exports `__tls_get_addr` forwarding to `__os01_rtld_tls_get_addr` for link-time `-lc` resolution.

### 4.4 `os01_rtld_ops` ABI v3 & `pthread` Integration
- Bump `OS01_RTLD_OPS_ABI_V2` -> `OS01_RTLD_OPS_ABI_V3` in `libc/include/rtld/ops.h`.
- Add 4 callbacks: `tls_layout`, `tls_init_thread`, `tls_fini_thread`, `tls_get_addr`.
- `pthread_create()`: when `__os01_rtld_is_registered()`, reserve `tls_bytes + tls_align` at top of worker stack mmap, call `__os01_rtld_tls_init_thread()` to initialize `os01_tcb_t` + static TLS + initial DTV, pass `tcb` in `kargs.arg` and `tp` in `kargs.tls_base`.
- `pthread_join()` & `reap_detached_stacks()`: after `exited_futex == 0` and before `munmap(stack_base, stack_size)`, call `__os01_rtld_tls_fini_thread(tcb)` to unmap all dynamic TLS blocks and `tcb->dtv`.

---

## 5. Verification Plan
1. `python3 scripts/audit_libc_api.py --audit` -> `[audit] OK`.
2. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog` -> `scan_tests: OK`.
3. Host ASan+UBSan+LSan:
   - `test_elf_load_4k`: verify dynamic PIE `PT_TLS` acceptance, TLS relocation validation (including 16B `R_AARCH64_TLSDESC`), and static-PIE AArch64 `PT_TLS` rejection preserved.
   - `test_ldso_units`: unit tests for Variant II / Variant I offset math (including non-zero `p_vaddr % p_align`, high alignment 64B), static surplus exhaustion, DTV lazy allocation + `dlclose`/reload generation invalidation, and `tls_fini_thread` reclamation (verified leak-free under LSan).
4. Dual-arch `user` + `check_interp_fixture.py` (`x86_64-clang` & `aarch64-clang`, 0 new warnings).
5. Dual-arch QEMU `systest` (`exec_dyn_m4`):
   - Main executable `__thread` (`.tdata` + `.tbss` + `alignas(64)`).
   - Startup `DT_NEEDED` `.so` (`libm4_static.so`) `__thread` (`.tdata` + `.tbss` + cross-module IE/GD).
   - Runtime `dlopen`'d `.so` (`libm4_dyn.so`) `__thread` (`.tdata` + `.tbss` + `alignas(64)`), accessed across multiple `pthread_create` worker threads concurrently, joined & reaped, plus `dlclose` + reload cycle verifying fresh `.tdata`/`.tbss` state and zero corruption of `errno` / `pthread_self()` / `dlerror()`.
