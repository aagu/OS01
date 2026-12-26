# DYNLINK-M4 Implementation Plan

## Commit 1: `docs(dynlink): add approved DYNLINK-M4 spec and implementation plan`
- Add `docs/superpowers/specs/2026-12-25-dynlink-m4-tls-runtime-design.md` and this plan after subagent review approval.

## Commit 2: `feat(kernel): hand off dynamic-PIE PT_TLS to ld.so and whitelist TLS relocations`
- `kernel/include/fs/elf.h`: add `R_X86_64_DTPMOD64`, `R_X86_64_DTPOFF64`, `R_X86_64_TPOFF64`, `R_AARCH64_TLS_DTPMOD64`, `R_AARCH64_TLS_DTPREL64`, `R_AARCH64_TLS_TPREL64`, `R_AARCH64_TLSDESC`.
- `kernel/include/fs/elf_pie.h` & `kernel/fs/elf_pie.c`:
  - Add `r_tls_dtpmod64`, `r_tls_dtpoff64`, `r_tls_tpoff64`, `r_tls_desc` to `struct elf_pie_policy`.
  - Allow `PT_TLS` on dynamic PIEs (`lay->interp_ph != NULL`) even when `pol->reject_tls` is true; keep static-PIE rejection intact; reject duplicate or malformed `PT_TLS`.
  - Accept TLS relocations in `pie_check_record()` for `rc->interp_dyn` (16B target width for `r_tls_desc`, `rsym == 0` allowed).
- `kernel/arch/x86_64/fs/elf_pie.c` & `kernel/arch/aarch64/fs/user_elf.c`: populate `r_tls_*` policy fields.
- `kernel/arch/x86_64/fs/elf.c`: zero-initialize `x86_elf_tls_t tls = {0};` and skip kernel `x86_elf_tls_describe()` / `x86_elf_tls_map()` when `has_interp` is true.
- `hosttests/cases/test_elf_load_4k.c`: add M4 kernel validator tests and run under `HOST_SANITIZE=1`.

## Commit 3: `feat(libc): unify dual-arch os01_tcb_t, ABI v3 rtld_ops, and pthread TLS lifecycle`
- `libc/include/pthread/tcb.h`: add `dtv`, `dtv_gen`, `dtv_cap`, `tls_alloc_base`, `tls_alloc_size`; enforce 16-byte struct size alignment (`_Static_assert`).
- `libc/include/libc_arch/x86_64/tls.h` & `libc/include/libc_arch/aarch64/tls.h`: add `libc_arch_tp_to_tcb()` / `libc_arch_tcb_to_tp()` helpers (AArch64 `TP = tcb + sizeof(os01_tcb_t)`).
- `libc/include/rtld/ops.h` & `libc/stdlib/rtld_ops.c`: bump to `OS01_RTLD_OPS_ABI_V3`, add `tls_layout`, `tls_init_thread`, `tls_fini_thread`, `tls_get_addr`, and export `__tls_get_addr`.
- `libc/pthread/thread.c`:
  - Add `abi_head[2]` trailing `g_main_tcb` on AArch64.
  - Adopt `ld.so`-installed unified TCB via `g_main_tcb_ptr` in `__libc_tcb_init_main()` without clobbering `FS_BASE`/`TPIDR_EL0`.
  - Wire `pthread_create()` to `__os01_rtld_tls_layout()` + `__os01_rtld_tls_init_thread()`, and `pthread_join()` / `reap_detached_stacks()` to `__os01_rtld_tls_fini_thread()`.
- Verify `python3 scripts/audit_libc_api.py --audit`.

## Commit 4: `feat(ldso): implement M4 dual-arch TLS layout, relocations, TLSDESC, and per-thread DTV`
- `user/ldso/ldso_elf.h`: add `PT_TLS`, `DF_STATIC_TLS`, and x86_64/AArch64 TLS relocation constants.
- `user/ldso/tlsdesc_aarch64.S`: dedicated `ld.so`-only AArch64 assembly file defining `__ldso_tlsdesc_static` and `__ldso_tlsdesc_dynamic` (keeps shared `interp_entry.S` untouched for standalone probe fixtures).
- `user/Makefile`: link `tlsdesc_aarch64.o` into `$(INTERP_LDSO_ELF)` on `aarch64` only; add `-mgeneral-regs-only` to `ldso.o` on `aarch64` so TLSDESC dynamic trampoline never clobbers SIMD/FP registers; add `tcb.h` dependency.
- `user/ldso/ldso.c`:
  - Add `#define SYS_arch_prctl 79L` and implement `SYS_arch_prctl` (x86_64) / `tpidr_el0` (AArch64) TP install & read helpers.
  - Implement `PT_TLS` extraction, Variant II / Variant I offset calculation, static TLS + surplus allocation, main-thread unified `os01_tcb_t` + static TLS + DTV initialization before relocations/constructors.
  - Implement `DTPMOD64`, `DTPOFF64`/`TLS_DTPREL64`, `TPOFF64`/`TLS_TPREL64`, and `R_AARCH64_TLSDESC` relocation handling + per-DSO TLSDESC descriptor pool.
  - Implement `__tls_get_addr` (lock-free fast path + futex-locked slow path), `ldso_tlsdesc_dynamic_c`, `tls_layout`, `tls_init_thread`, `tls_fini_thread`, and `dlopen`/`dlclose` TLS lifecycle & rollback.
  - Register `OS01_RTLD_OPS_ABI_V3` and expose built-in `"__tls_get_addr"` symbol in `lookup_symbol_ex()`.
- `hosttests/cases/test_ldso_units.c`: add M4 TLS layout, DTV, and lifecycle unit tests; run under `HOST_SANITIZE=1`.

## Commit 5: `test(dynlink): add M4 E2E TLS fixtures and dual-arch systest coverage`
- Add `user/systest/fixtures/dyn_m4_static.c` (`libm4_static.so`), `dyn_m4_dyn.c` (`libm4_dyn.so`), and `dyn_m4.c` (`/bin/dyn_m4` linked with `-lm4_static -ldl`) testing main + startup `.so` + `dlopen` `.so` `__thread` (`.tdata`, `.tbss`, `alignas(64)`) across multiple `pthread_create` threads + `dlclose`/reload + `errno`/`pthread_self`/`dlerror` integrity.
- Wire into `user/Makefile`, `mk/components/user.mk`, `config/rootfs.mk`, `user/systest/test_interp.c` (`exec_dyn_m4`), `qemutests/run_test.py`, `qemutests/aarch64_systest.py`, `config/test-catalog.json`.
- Run full gates: `audit_libc_api.py --audit`, `check-test-catalog`, host ASan+UBSan+LSan, dual-arch `user` + `check_interp_fixture.py`, and full x86_64 + AArch64 QEMU `systest`.
- Export `dynlink-m4.patch` (`feat/dynlink-m3..feat/dynlink-m4`) and verify with `git apply --check`.
