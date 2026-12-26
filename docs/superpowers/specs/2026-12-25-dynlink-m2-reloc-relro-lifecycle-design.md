# DYNLINK-M2 Design Spec: Relocations, PT_GNU_RELRO, and Init/Fini Lifecycle

> Date: 2026-12-25  
> Status: Approved (Rev 2 — independent review passed)  
> Scope: OS01 dynamic linker Milestone 2 (`DYNLINK-M2`) on `x86_64-clang` and `aarch64-clang`

## 1. Goals & Scope

M2 extends OS01's dynamic linker (`ld.so`), kernel PIE validator (`kernel/fs/elf_pie.c`), and `libc` startup/exit runtime (`libc/csu/csu.c`, `libc/stdlib/atexit.c`, `libc/stdlib/exit.c`) to support:

1. **Relocations & Symbol Resolution**:
   - `R_X86_64_COPY` (5) / `R_AARCH64_COPY` (1024)
   - `R_X86_64_IRELATIVE` (37) / `R_AARCH64_IRELATIVE` (1032) in both `DT_RELA` and `DT_JMPREL`
   - Signed non-zero addend `R_X86_64_64` / `R_AARCH64_ABS64`
   - `STB_WEAK` (strong overrides weak; undefined weak resolves to `0` — `0 + A` for `ABS64`, `0` for `GLOB_DAT`/`JUMP_SLOT`, no-op skip for `COPY`)
   - `STV_HIDDEN` / `STV_INTERNAL` (non-exported, never matched across DSOs)
   - `DT_SYMBOLIC` / `DF_SYMBOLIC` (requester-first symbol lookup before global scope)
2. **RELRO Protection**:
   - `PT_GNU_RELRO` validation in kernel PIE validator and `ld.so`
   - Post-relocation page-rounded read-only hardening via `mprotect(ALIGN_DOWN(start, 4096), ALIGN_DOWN(end, 4096) - ALIGN_DOWN(start, 4096), PROT_READ)`
3. **Init / Fini Lifecycle**:
   - `DT_PREINIT_ARRAY` (main executable only), `DT_INIT`, `DT_INIT_ARRAY`, `DT_FINI_ARRAY`, `DT_FINI`
   - Dependency-first DFS topological init order across the loaded DSO graph (`dep_idx[]` recorded on every load/dedup edge), reverse order on `exit()`
   - Resident `os01_rtld_ops` handoff from `ld.so` to `libc.so` (`__os01_rtld_register`)
   - 128-slot `__cxa_atexit` / `__cxa_finalize` / `atexit` in `libc` with re-entrancy safety

## 2. Kernel PIE Validator (`kernel/fs/elf_pie.c` & `kernel/include/fs/elf*.h`)

### 2.1 Relocation & Tag Constants
- Add `R_X86_64_COPY` (5), `R_X86_64_IRELATIVE` (37), `R_AARCH64_COPY` (1024), `R_AARCH64_IRELATIVE` (1032) to `kernel/include/fs/elf.h`.
- Add `r_copy` and `r_irelative` to `struct elf_pie_policy` (`kernel/include/fs/elf_pie.h`) and populate them in `kernel/arch/x86_64/fs/elf_pie.c` and `kernel/arch/aarch64/fs/user_elf.c`.
- Add dynamic tag constants `DT_INIT`, `DT_FINI`, `DT_SYMBOLIC`, `DT_INIT_ARRAY`, `DT_FINI_ARRAY`, `DT_INIT_ARRAYSZ`, `DT_FINI_ARRAYSZ`, `DT_PREINIT_ARRAY`, `DT_PREINIT_ARRAYSZ`, `DT_VERSYM`, `DT_VERDEF`, `DT_VERDEFNUM`, `DT_VERNEED`, `DT_VERNEEDNUM`, and `DF_SYMBOLIC` to `kernel/include/fs/elf.h`.

### 2.2 `PT_GNU_RELRO` Validation
- At most one `PT_GNU_RELRO` per image.
- Rejected for static-PIE (`!lay->interp_ph`), because no dynamic linker is present to apply `mprotect`.
- Must have `p_memsz > 0`, `p_filesz <= p_memsz`, no overflow in `p_vaddr + p_filesz` or `p_vaddr + p_memsz`, and lie within a single RW/NX `PT_LOAD` segment's mapped page extent:
  - `relro->p_vaddr >= load->p_vaddr`
  - `relro->p_vaddr + relro->p_filesz <= load->p_vaddr + load->p_memsz`
  - `relro->p_vaddr + relro->p_memsz <= ALIGN_UP(load->p_vaddr + load->p_memsz, 4096)` (LLD pads `PT_GNU_RELRO.p_memsz` to the 4 KiB page boundary of the backing RW `PT_LOAD`).

### 2.3 64-bit `DYN_*` Bitmask & Frame Budget
- Widen `DYN_*` bit constants to `1ULL << n` (`0..32`), `struct pie_dyn.seen` to `uint64_t`, and `pie_dyn_tag()` local `bit` to `uint64_t`.
- Do not add unneeded `uint64_t` address fields for lifecycle/version tags to `struct pie_dyn` to stay well under `-Wframe-larger-than=512`.
- All new lifecycle/symbolic/version tags are interpreter-only (`DYN_INTERP_ONLY_MASK`); static-PIE continues to reject them.

### 2.4 Relocation Record Rules (`pie_check_record`)
- `R_*_64` / `R_*_ABS64` (interp only): `rsym != 0`, any signed `r_addend` allowed, 8-byte aligned target in RW/NX `PT_LOAD`.
- `R_*_COPY` (interp only): `rsym != 0`, `r_addend == 0`, 1-byte alignment allowed (`need_align8 = false`, `target_len = 1`), target in RW/NX `PT_LOAD`.
- `R_*_IRELATIVE` (interp only): `rsym == 0`, `0 <= r_addend <= page_end`, 8-byte aligned target in RW/NX `PT_LOAD`.
- `DT_RELACOUNT` prefix rule preserved: first `rela_count` records must be `R_*_RELATIVE`.

## 3. Libc Private RTLD Handoff & Lifecycle (`libc/`)

### 3.1 Private Contract (`libc/include/rtld/ops.h`)
- Internal header (never exported in public POSIX headers; excluded from `libk`).
- Defines `OS01_RTLD_OPS_ABI_V1 = 1` and `struct os01_rtld_ops { uint32_t abi_version; uint32_t reserved; void (*run_init)(int argc, char **argv, char **envp); void (*run_fini)(void); };`.
- `libc/stdlib/rtld_ops.c` provides `__os01_rtld_register(const struct os01_rtld_ops *ops)` and internal getters `__os01_rtld_run_init` / `__os01_rtld_run_fini`.

### 3.2 CSU, `atexit`, and `exit`
- `libc/csu/csu.c`: after `__libc_tcb_init_main()`, `__stack_chk_guard`, `environ`, and stdio initialization, `__libc_start_main` calls `__os01_rtld_run_init(argc, argv, envp)` (when registered) before `main(argc, argv, envp)`.
- `libc/stdlib/atexit.c`: 128-slot LIFO table supporting `__cxa_atexit(void (*fn)(void *), void *arg, void *dso_handle)`, `__cxa_finalize(void *dso_handle)`, and `atexit(void (*fn)(void))` (delegating to `__cxa_atexit` with `dso_handle = NULL`). Re-entrant registration during `__cxa_finalize` is drained in LIFO order.
- `libc/stdlib/exit.c`: `exit(status)` calls `__cxa_finalize(NULL)` -> `__os01_rtld_run_fini()` -> `fflush(NULL)` -> `_exit(status)`.
- `scripts/audit_libc_api.py`: allowlist `__os01_rtld_register`, `__cxa_atexit`, `__cxa_finalize` as intentional runtime ABI symbols.

## 4. Dynamic Linker (`user/ldso/ldso.c` & `user/ldso/ldso_elf.h`)

### 4.1 4-Pass Relocation & RELRO
For the loaded graph `g_dso[0..g_ndso-1]`:
1. **Pass 1 (Base & Symbolic)**: Apply `R_*_RELATIVE` (skipped for `g_dso[0]` which kernel already relocated), `R_*_64`/`R_*_ABS64`, `R_*_GLOB_DAT`, `R_*_JUMP_SLOT` across both `DT_RELA` and `DT_JMPREL` (`jmprel_mode` strictly allows only `JUMP_SLOT` | `IRELATIVE`).
2. **Pass 2 (`R_*_COPY`)**: On `g_dso[0]` (and any object with `COPY`), resolve symbol with `skip_main = true`, returning `out_sym` and `out_dso_idx`. If weak-undefined (`sval == 0`), skip copy. Otherwise verify `src_sym->st_size >= dst_sym->st_size`, verify `[src_sym->st_value, +dst_size)` is in a readable `PT_LOAD` of `g_dso[src_dso_idx]`, verify `[r_offset, +dst_size)` is in a writable `PT_LOAD` of the requester, and copy `dst_size` bytes.
3. **Pass 3 (`R_*_IRELATIVE`)**: Walk both `DT_RELA` and `DT_JMPREL` across `g_dso[0..g_ndso-1]`; verify resolver VA `r_addend` lies in a `PF_X` `PT_LOAD` of the owning DSO, invoke `resolver()` (compiled `-fno-stack-protector`, self-contained since Pass 3 precedes `__libc_start_main`), and write result to `bias + r_offset`.
4. **Pass 4 (`PT_GNU_RELRO`)**: For each DSO with valid `PT_GNU_RELRO` (`extract_relro_phdr()` enforcing single header, `p_memsz > 0`, `p_filesz <= p_memsz`, RW/NX `PT_LOAD` page-extent containment), compute `[align_down4k(bias + relro_vaddr), align_down4k(bias + relro_vaddr + relro_memsz))`; if non-empty, call `mprotect(start, len, PROT_READ)`.

### 4.2 Symbol Lookup Rules
- Skip `STV_HIDDEN` and `STV_INTERNAL` (`ELF64_ST_VISIBILITY(st_other)`) during dynamic symbol export matching.
- `STB_WEAK`: first strong (`STB_GLOBAL`) wins; otherwise first weak (`STB_WEAK`) wins; if still unresolved and requester's ref is `STB_WEAK`, resolve to `0`.
- `DT_SYMBOLIC` / `DF_SYMBOLIC`: search requester first (unless `skip_main` excludes `g_dso[0]`), then global load order `g_dso[0..g_ndso-1]`.

### 4.3 Dependency Graph, Lifecycle & Resident Scratch
- Record directed `dep_idx[]` edges (`dso_add_dep`, deduplicated, bounded by `LDSO_NEEDED_MAX`) across all four paths: `queue_needed` already-loaded hit, `(req_idx, name)` pending dedup, `t2_run` already-loaded hit, and `load_lib` dedup/new load.
- Validate `DT_PREINIT_ARRAY` (main only), `DT_INIT_ARRAY`, `DT_FINI_ARRAY` (8-byte aligned size, count <= `LDSO_INIT_ARRAY_MAX`, readable `PT_LOAD`) and `DT_INIT` / `DT_FINI` (executable `PT_LOAD`).
- Register resident `os01_rtld_ops` via `libc.so`'s `__os01_rtld_register` when present. Keep `g_dso` (compact lifecycle metadata) resident ONLY when registered with `libc.so`, while releasing transient `g_pending` and `g_phdr_pool` (and releasing `g_dso` as well when `libc.so` is absent, preserving `exec_dyn_hole`).
- `run_init`: run `g_dso[0]` `DT_PREINIT_ARRAY`, then post-order DFS of dependencies (visiting `dep_idx[]` before parent) running `DT_INIT` then `DT_INIT_ARRAY`, then `g_dso[0]` `DT_INIT` and `DT_INIT_ARRAY`.
- `run_fini`: iterate initialized DSOs in strict reverse init order, running `DT_FINI_ARRAY` in reverse index order then `DT_FINI`.

## 5. Verification Strategy

- **Host ASan+UBSan**: `test_elf_load_4k` (M2 tags, RELRO valid/LLD page-rounded/static-PIE reject/overflow, signed ABS64, unaligned COPY, IRELATIVE) and `test_ldso_units` (weak/strong/hidden/symbolic lookup, COPY bounds, RELRO window, diamond DFS init/fini order).
- **Structural Gate**: `tools/tests/check_interp_fixture.py` verifies `dyn_m2.elf` has `R_*_COPY`, full-page `PT_GNU_RELRO`, and `libm2_a.so` has `R_*_IRELATIVE` + `DT_SYMBOLIC`/`DF_SYMBOLIC`.
- **Dual-Arch QEMU E2E (`exec_dyn_m2`)**: `dyn_m2.elf` + `libm2_a.so` + `libm2_b.so` + `libm2_c.so` (diamond `main -> A, B; A -> C; C -> B`) verifies:
  1. Diamond init order (`B -> C -> A -> M`) and `environ`/stdio readiness in constructors,
  2. `R_*_COPY` value & address identity across main and `libm2_b.so`,
  3. `R_*_IRELATIVE` dispatch in `libm2_a.so`,
  4. Signed non-zero addend `R_*_ABS64` in `libm2_c.so`,
  5. `STB_WEAK` undefined = NULL, strong overrides weak, `STV_HIDDEN` isolation, `DT_SYMBOLIC` local binding,
  6. `PT_GNU_RELRO` enforcement (forked child writing RELRO page dies with `SIGSEGV`),
  7. `atexit`/`__cxa_atexit` LIFO before DSO reverse fini order (`M -> A -> C -> B`) captured over a pipe.
