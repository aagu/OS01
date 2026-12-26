# DYNLINK-M3 Implementation Plan

> Spec: `docs/superpowers/specs/2026-12-25-dynlink-m3-dlopen-runtime-design.md`  
> Branch: `feat/dynlink-m3` (based on `feat/dynlink-m2`)

## Tasks

1. **Commit 1 — Spec & Plan Docs (`docs(dynlink)`)**
   - Commit `docs/superpowers/specs/2026-12-25-dynlink-m3-dlopen-runtime-design.md` and `docs/superpowers/plans/2026-12-25-dynlink-m3-dlopen-runtime.md`.
2. **Commit 2 — `libc` Public `<dlfcn.h>`, Per-Thread `dlerror`, ABI v2 & `libdl.a` (`feat(libc)`)**
   - Add `libc/include/dlfcn.h` and `libc/dlfcn/dlfcn.c`.
   - Extend `os01_tcb_t` in `libc/include/pthread/tcb.h` with `dlerror_buf[128]` and `dlerror_pending`.
   - Upgrade `libc/include/rtld/ops.h` and `libc/stdlib/rtld_ops.c` to `OS01_RTLD_OPS_ABI_V2`.
   - Wire `dlfcn/*.c` into `LIBC_C_SOURCES` and build/install empty `libdl.a` in `libc/Makefile`.
   - Register `dlfcn.h` and its public symbols in `scripts/audit_libc_api.py`.
3. **Commit 3 — `ld.so` Runtime Dynamic Loading & Host Unit Tests (`feat(ldso)`)**
   - Add recursive futex lock (`SYS_futex` / `SYS_gettid` + `__atomic_*`) to `user/ldso/ldso.c`.
   - Unify resident `g_dso[]` lifecycle state, per-DSO mapped segment windows, generational handles, `g_global_order[]`, non-fatal `load_lib` / relocation rollback, `dlopen`/`dlsym`/`dlclose`/`dladdr`, and `__cxa_finalize` hook on unload.
   - Extend `hosttests/cases/test_ldso_units.c` and verify ASan+UBSan pass.
4. **Commit 4 — Dual-Arch E2E Fixtures, `exec_dyn_m3` & Verification (`test(dynlink)`)**
   - Add `user/systest/fixtures/dyn_m3*.c` (`dyn_m3.elf` linked with `-ldl`, plus `libm3_local.so`, `libm3_global.so`, `libm3_dep.so`, `libm3_wrap.so`, `libm3_bad.so`).
   - Wire fixtures into `user/Makefile`, `mk/components/user.mk`, `config/rootfs.mk`, `mk/components/image.mk`, `user/systest/test_interp.c`, `qemutests/run_test.py`, `qemutests/aarch64_systest.py`, and `config/test-catalog.json`.
   - Run `audit_libc_api.py --audit`, `check-test-catalog`, `check_interp_fixture.py`, host ASan+UBSan, and full dual-arch QEMU `systest`.
   - Export `dynlink-m3.patch` (`feat/dynlink-m2..feat/dynlink-m3`) and verify `git apply --check` on `feat/dynlink-m2`.
