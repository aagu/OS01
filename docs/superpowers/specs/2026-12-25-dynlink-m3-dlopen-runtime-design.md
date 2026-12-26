# DYNLINK-M3 Design Spec: Runtime Dynamic Loading (`dlopen` / `dlsym` / `dlclose` / `dlerror` / `dladdr`)

> Date: 2026-12-25  
> Status: Approved  
> Scope: OS01 dynamic linker Milestone 3 (`DYNLINK-M3`) on `x86_64-clang` and `aarch64-clang`

## 1. Goals & Scope

M3 adds runtime dynamic loading to OS01's dynamic linker (`user/ldso/ldso.c`) and `libc` (`libc/include/dlfcn.h`, `libc/dlfcn/dlfcn.c`, `libc/stdlib/rtld_ops.c`), preserving full dual-arch parity (`x86_64-clang` and `aarch64-clang`) and zero regression on static-PIE and freestanding `ld.so` fixtures (`exec_dyn_hole`, `exec_dyn_m1`, `exec_dyn_m2`):

1. **Public `<dlfcn.h>` API (exported by `libc.so` and `libc.a`, plus empty `libdl.a` stub)**:
   - `void *dlopen(const char *filename, int flags);`
   - `void *dlsym(void *restrict handle, const char *restrict symbol);`
   - `int   dlclose(void *handle);`
   - `char *dlerror(void);`
   - `int   dladdr(const void *addr, Dl_info *info);`
   - Flags: `RTLD_LAZY` (`0x0001`, eager binding mapped to `RTLD_NOW`), `RTLD_NOW` (`0x0002`), `RTLD_NOLOAD` (`0x0004`), `RTLD_GLOBAL` (`0x0100`), `RTLD_LOCAL` (`0x0000`), `RTLD_NODELETE` (`0x1000`).
   - Pseudo-handles: `RTLD_DEFAULT` (`(void *)0`), `RTLD_NEXT` (`(void *)-1`).
2. **Resident Runtime Handoff (`os01_rtld_ops` ABI v2)**:
   - Upgrade `OS01_RTLD_OPS_ABI_V2 = 2U` in `libc/include/rtld/ops.h`.
   - Extend `struct os01_rtld_ops` with `dlopen`, `dlsym`, `dlclose`, and `dladdr` callbacks.
   - `libc` passes `__builtin_return_address(0)` as `caller_addr` (for `RTLD_NEXT` caller DSO identification) and a per-thread error buffer `(errbuf, errlen)` backed by `os01_tcb_t`.
3. **Resident DSO Graph, Generational Handles & Memory Reclamation**:
   - When `libc.so` is absent (freestanding fixtures like `exec_dyn_hole`), `t2_run()` continues to unmap all loader tables (`ldso_tables_release()`).
   - When `libc.so` is present, `g_dso[]` remains resident as the single source of truth for both startup and `dlopen`'d objects; each `dso_img_t` stores its mapped segment windows (`segs[]`) so `g_pending` and `g_phdr_pool` stay transient and are unmapped after every load batch.
   - Each `g_dso[]` slot carries `active`, `gen`, `open_count`, `pinned`, `global`, `init_called`, `fini_called`.
   - Opaque handles encode `(((gen & 0x7FFFU) | 0x8000U) << 16) | (slot_idx + 1U)` so handles never collide with `RTLD_DEFAULT` or `RTLD_NEXT`, and stale/closed handles are rejected in $O(1)$.
4. **Symbol Scopes, Non-Fatal Rollback, Reachability Unload & Concurrency**:
   - Global scope list `g_global_order[]` holds startup DSOs plus `RTLD_GLOBAL` / promoted objects in load order.
   - Relocation search for a `dlopen` batch checks `DT_SYMBOLIC` self -> `g_global_order[]` -> batch BFS local closure (strong overrides weak; `STV_HIDDEN`/`STV_INTERNAL` excluded).
   - `dlopen` failures never terminate the process; all newly mapped segments and slots in the failed batch are unmapped and rolled back before returning `NULL` with a descriptive error in `errbuf`.
   - `dlclose` decrements `open_count`, runs reachability from all roots (`pinned || open_count > 0`) along `dep_idx[]`, and tears down unreachable objects in reverse init order (`__cxa_finalize` -> `DT_FINI_ARRAY` -> `DT_FINI` -> remove from global/init lists -> per-segment `munmap` -> bump `gen` and free slot).
   - `ld.so` guards all runtime operations (`dlopen`, `dlsym`, `dlclose`, `dladdr`, `ldso_run_fini`) with an internal recursive futex lock (`__atomic_*` + `SYS_futex` + `SYS_gettid`), allowing safe re-entrancy from constructors/destructors while serializing concurrent threads.

## 2. Verification Strategy

- **Host ASan+UBSan**: `test_ldso_units` covers handle encode/decode & stale rejection, `RTLD_LOCAL` vs `RTLD_GLOBAL`, `RTLD_NOLOAD` promotion, `RTLD_DEFAULT`/`RTLD_NEXT`, reachability `dlclose` (diamond shared dep + cycle + `RTLD_NODELETE`), and non-fatal rollback.
- **API & Catalog Audits**: `python3 scripts/audit_libc_api.py --audit`, `check-test-catalog`, and dual-arch `check_interp_fixture.py`.
- **Dual-Arch QEMU `systest` (`exec_dyn_m3`)**: `dyn_m3.elf` (linked with `-ldl`) + plugins (`libm3_local.so`, `libm3_global.so`, `libm3_dep.so`, `libm3_wrap.so`, `libm3_bad.so`) verify `LOCAL`/`GLOBAL` isolation, `RTLD_NOLOAD` promotion, `RTLD_NEXT`, `dladdr`, failure rollback + one-shot `dlerror()`, `dlclose` fini + reload re-init, and 4-thread concurrent `dlopen`/`dlsym`/`dlclose`.
