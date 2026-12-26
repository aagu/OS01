# DYNLINK-M2 Implementation Plan

> Date: 2026-12-25  
> Status: Approved (Rev 2)  
> Design Spec: `docs/superpowers/specs/2026-12-25-dynlink-m2-reloc-relro-lifecycle-design.md`

## Commit Breakdown (5 Commits on `feat/dynlink-m2` over `feat/dynlink-m1`)

1. **`docs(dynlink): add approved DYNLINK-M2 spec and implementation plan`**
   - Add `docs/superpowers/specs/2026-12-25-dynlink-m2-reloc-relro-lifecycle-design.md`
   - Add `docs/superpowers/plans/2026-12-25-dynlink-m2-reloc-relro-lifecycle.md`

2. **`feat(kernel/elf): extend PIE validator for M2 relocations, RELRO, and lifecycle tags`**
   - `kernel/include/fs/elf.h`: add `R_*_COPY`, `R_*_IRELATIVE`, `DT_INIT*`, `DT_FINI*`, `DT_PREINIT_ARRAY*`, `DT_SYMBOLIC`, `DF_SYMBOLIC`, `DT_VER*`.
   - `kernel/include/fs/elf_pie.h`, `kernel/arch/x86_64/fs/elf_pie.c`, `kernel/arch/aarch64/fs/user_elf.c`: add `r_copy`, `r_irelative` policy fields.
   - `kernel/fs/elf_pie.c`: 64-bit `DYN_*` / `seen` / `bit`, `PT_GNU_RELRO` validation (including LLD 4 KiB page-rounded `p_memsz`), signed `ABS64`, unaligned `COPY`, `IRELATIVE`.
   - `hosttests/cases/test_elf_load_4k.c`: unit tests covering all new accept/reject rules.

3. **`feat(libc): add private rtld ops handoff and 128-slot __cxa_atexit/__cxa_finalize`**
   - `libc/include/rtld/ops.h`, `libc/stdlib/rtld_ops.c`: private `os01_rtld_ops` ABI and `__os01_rtld_register`.
   - `libc/stdlib/atexit.c`: 128-slot `__cxa_atexit` / `__cxa_finalize` / `atexit`.
   - `libc/csu/csu.c`, `libc/stdlib/exit.c`: invoke `__os01_rtld_run_init` before `main` and `__cxa_finalize(NULL)` -> `__os01_rtld_run_fini` on `exit`.
   - `scripts/audit_libc_api.py`: allowlist `__os01_rtld_register`, `__cxa_atexit`, `__cxa_finalize`.

4. **`feat(ldso): implement M2 relocations, PT_GNU_RELRO, and diamond init/fini lifecycle`**
   - `user/Makefile`: add `-I$(OS01_ROOT)/libc/include` and `ops.h` dependency to `$(INTERP_LDSO_OBJ)`.
   - `user/ldso/ldso_elf.h`: add M2 relocation/tag/visibility constants and `PROT_READ` / `mprotect` helpers.
   - `user/ldso/ldso.c`: 4-pass relocation (`RELATIVE`/symbolic -> `COPY` -> `IRELATIVE` -> `PT_GNU_RELRO` `mprotect`), `STB_WEAK`/`STV_HIDDEN`/`DT_SYMBOLIC` lookup, 4-path `dep_idx` recording, DFS init/fini + resident `os01_rtld_ops` handoff.
   - `hosttests/cases/test_ldso_units.c`: host unit tests for M2 resolution, COPY bounds, RELRO window, and diamond DFS init/fini order.

5. **`test(dynlink): add M2 E2E fixtures and dual-arch systest coverage`**
   - `user/systest/fixtures/dyn_m2_{a,b,c,copy}.c`, `user/systest/fixtures/dyn_m2.c`: diamond fixture (`main -> A, B; A -> C; C -> B`) with `-fno-pic -fno-pie` COPY TU, `-fno-stack-protector` IFUNC resolver, `-z relro -z now`, `-Bsymbolic`.
   - `tools/tests/check_interp_fixture.py`: extend `DT_WHITELIST` and assert `R_*_COPY`, `R_*_IRELATIVE`, and full-page `PT_GNU_RELRO`.
   - `user/Makefile`, `mk/components/user.mk`, `config/rootfs.mk`, `user/systest/test_interp.c`, `qemutests/run_test.py`, `qemutests/aarch64_systest.py`, `config/test-catalog.json`: wire `exec_dyn_m2` end-to-end on both `x86_64-clang` and `aarch64-clang`.

## Verification Gates
- `python3 scripts/audit_libc_api.py --audit`
- `make PROFILE=x86_64-clang check-test-catalog`
- `make PROFILE=x86_64-clang HOST_SANITIZE=1 test-host-case HOST_TEST_BINARIES="test_elf_load_4k test_ldso_units"`
- `make PROFILE=x86_64-clang OS01_SYSTEST=1 image` + `test-qemu SUITE=systest`
- `make PROFILE=aarch64-clang DRIVER_MODEL_FAULT=none OS01_SYSTEST=1 image` + `test-aarch64 MODE=systest`
