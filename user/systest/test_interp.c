// ── x86_64 PT_INTERP exec acceptance ─────────────────────────────
//
// T1 of the dynamic-linker roadmap item: an ET_DYN main image that
// carries PT_INTERP must exec into the kernel-loaded interpreter
// (/lib/ld.so skeleton), which hands control to the main entry.
// The guest-visible chain is exercised by /bin/dyn_exec (fixtures
// interp_probe.c); this case only drives exec and reads the exit
// code — the ld.so marker on the serial log is the handoff evidence,
// the exit code (0/91..93) is the contract.

#include "systest.h"

#if defined(__x86_64__) || defined(__aarch64__)

static int run_user_image(const char *path)
{
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = { (char *)path, NULL };
        exec(path, argv, NULL);
        _exit(127);
    }
    if (pid < 0)
        return -1;
    int st = -1;
    if (waitpid(pid, &st, 0) != pid)
        return -1;
    printf("[interp-diag] %s pid=%d raw st=0x%x\n", path, (int)pid, st);
    if ((st & 0x7f) != 0)
        return -2;                       /* killed by a signal */
    return (st >> 8) & 0xff;
}

/* Child-side exec result mapping for the ABI-gate case: exec()
 * returns the negative errno on failure, so the child can tell the
 * REAL rejection (-ENOEXEC) apart from any other exec failure (127)
 * — a bare 127 would be a vacuous pass for any failure reason. */
static int run_user_image_execrc(const char *path)
{
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = { (char *)path, NULL };
        int64_t r = exec(path, argv, NULL);
        _exit(r == -ENOEXEC ? 126 : 127);
    }
    if (pid < 0)
        return -1;
    int st = -1;
    if (waitpid(pid, &st, 0) != pid)
        return -1;
    printf("[interp-diag] %s pid=%d raw st=0x%x\n", path, (int)pid, st);
    if ((st & 0x7f) != 0)
        return -2;                       /* killed by a signal */
    return (st >> 8) & 0xff;
}

void test_exec_interp(void)
{
    /* The full chain: exec dyn_exec -> kernel loads /lib/ld.so ->
     * ld.so prints its marker and jumps to AT_ENTRY -> the main
     * image verifies AT_BASE/AT_PHDR and exits 0. */
    int rc = run_user_image("/bin/dyn_exec");
    CHECKF(rc == 0, "exec_interp PT_INTERP chain",
           "ldso handoff + auxv checks (rc=%d)",
           "ldso handoff + auxv checks (rc=%d)", rc);

    /* A main image whose interpreter is missing must not exec:
     * the child reports the rejection through exit 127.  dyn_exec
     * ships with an interpreter present, so point exec at a copy
     * whose PT_INTERP cannot resolve — simplest is to exec the
     * interpreter itself, which carries no PT_INTERP and must run
     * directly (sanity for the no-interp fast path). */
    rc = run_user_image("/lib/ld.so");
    CHECK3(rc == 91, "exec_interp no-interp direct run",
           "ldso without PT_INTERP exits 91");

    rc = run_user_image("/bin/interp_missing");
    CHECK3(rc == 127, "exec_interp missing image rejection",
           "missing image exits 127");
}


// ── T3: the shared-libc chain ────────────────────────────────
//
// /bin/dyn_libc links DT_NEEDED=/lib/libc.so; the loader maps libc
// file-backed (MAP_PRIVATE per segment) and resolves every eager
// JUMP_SLOT/GLOB_DAT through the SYSV tables.  The parent execs with
// an EXPLICIT environment carrying OS01_DYNLIBC — a NULL-envp exec
// builds an empty-but-non-NULL environ, which would make the
// fixture's getenv assertion vacuous (review round 1, P2).  The
// fixture's own [DYNLIBC-*] markers (stdio/malloc/getenv/maps
// evidence) land in this case's serial window; the window gate in
// run_test.py pins their order.
static char dyn_libc_envbuf[] = "OS01_DYNLIBC=dynlibc-e2e-20261128";
static char *dyn_libc_env[] = { dyn_libc_envbuf, NULL };

static int run_dyn_libc(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = { (char *)"/bin/dyn_libc", NULL };
        exec("/bin/dyn_libc", argv, dyn_libc_env);
        _exit(127);
    }
    if (pid < 0)
        return -1;
    int st = -1;
    if (waitpid(pid, &st, 0) != pid)
        return -1;
    if ((st & 0x7f) != 0)
        return -2;
    return (st >> 8) & 0xff;
}

void test_exec_dyn_libc(void)
{
    int rc = run_dyn_libc();
    CHECKF(rc == 0, "exec_dyn_libc chain",
           "ld.so file-backed libc.so + shared libc runtime (rc=%d)",
           "ld.so file-backed libc.so + shared libc runtime (rc=%d)",
           rc);
}

void test_exec_dyn_hole(void)
{
    int rc = run_user_image("/bin/dyn_hole");
    CHECKF(rc == 0, "exec_dyn_hole chain",
           "scripted page holes unmapped after file-backed load (rc=%d)",
           "scripted page holes unmapped after file-backed load (rc=%d)",
           rc);
}


// ── T3 knob payload: dynamic date ────────────────────────────
//
// /bin/date is the REAL program (user/date.c) linked against
// libc.so — the "dynamic build switch" is a product build path, not a
// fixture.  The systest image carries it too (the runtime group is
// built under SYSTEST ∨ DYNLIBC); this case execs it with a +FORMAT
// argument and asserts exit 0.  The year on the serial line is the
// output evidence; the window gate regex-matches it.
static char date_arg[] = "+%Y";
static char date_argv0[] = "date";

void test_exec_date_dyn(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = { date_argv0, date_arg, NULL };
        exec("/bin/date", argv, NULL);
        _exit(127);
    }
    if (pid < 0) { FAIL("exec_date_dyn", "fork failed"); return; }
    int st = -1;
    int64_t w = waitpid(pid, &st, 0);
    int ok = (w == pid) && ((st & 0x7f) == 0) && (((st >> 8) & 0xff) == 0);
    CHECK3(ok, "exec_date_dyn chain",
           "dynamic date (+%Y) exited 0 through /lib/ld.so + libc.so");
}
// ── T2: the dynamic-link chain proper ────────────────────────
//
// dyn_link carries PT_INTERP + DT_NEEDED=/lib/libt2.so: the kernel
// loads /lib/ld.so, ld.so maps libt2, resolves t2_add/t2_value
// through the SYSV hash tables and applies GLOB_DAT/JUMP_SLOT; the
// main verifies the computed value (84) and exits 0.  The negative
// variants pin the failure paths: a missing library exits 95, a
// Linux-ABI main is rejected at the exec layer (-ENOEXEC → child
// 126), and a library whose declared dynamic range lacks DT_NULL
// exits 98 through the bounded-scan path.  Serial-window gates in
// qemutests/run_test.py additionally pin WHERE each ld.so failure
// came from.

void test_exec_dyn_link(void)
{
    int rc = run_user_image("/bin/dyn_link");
    CHECKF(rc == 0, "exec_dyn_link chain",
           "ld.so loaded libt2 and resolved symbols (rc=%d)",
           "ld.so loaded libt2 and resolved symbols (rc=%d)", rc);

    /* The export-only shape: the main carries DT_NEEDED but no
     * symbolic relocations of its own — the library imports a
     * MAIN-defined symbol, so reaching exit 0 proves the lookup
     * scope includes the executable (spec §6) even when it imports
     * nothing. */
    rc = run_user_image("/bin/dyn_link_export");
    CHECKF(rc == 0, "exec_dyn_link export-only scope",
           "lib import of main-defined symbol resolved (rc=%d)",
           "lib import of main-defined symbol resolved (rc=%d)", rc);
}

void test_exec_dyn_link_missing(void)
{
    int rc = run_user_image("/bin/dyn_link_missing");
    CHECK3(rc == 95, "exec_dyn_link missing library",
           "missing DT_NEEDED target exits 95");
}

void test_exec_dyn_link_gnuabi(void)
{
    /* The assertion is the REAL exec error (126), not the generic
     * 127: note-absence (exec succeeds → 0) and wrong-reason failures
     * (any other errno → 127) are distinguishable. */
    int rc = run_user_image_execrc("/bin/dyn_link_gnuabi");
    CHECK3(rc == 126, "exec_dyn_link gnuabi rejection",
           "Linux-ABI interp main rejected -ENOEXEC at exec");
}

void test_exec_dyn_link_baddyn(void)
{
    int rc = run_user_image("/bin/dyn_link_baddyn");
    CHECK3(rc == 98, "exec_dyn_link bad dynamic table",
           "dynamic range without DT_NULL exits 98");
}

static char dyn_m1_envbuf[] = "LD_LIBRARY_PATH=/opt/test/m1env";
static char *dyn_m1_env[] = { dyn_m1_envbuf, NULL };

static int run_dyn_m1(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = { (char *)"/bin/dyn_m1", NULL };
        exec("/bin/dyn_m1", argv, dyn_m1_env);
        _exit(127);
    }
    if (pid < 0)
        return -1;
    int st = -1;
    if (waitpid(pid, &st, 0) != pid)
        return -1;
    printf("[interp-diag] /bin/dyn_m1 pid=%d raw st=0x%x\n", (int)pid, st);
    if ((st & 0x7f) != 0)
        return -2;
    return (st >> 8) & 0xff;
}

void test_exec_dyn_m1(void)
{
    int rc = run_dyn_m1();
    CHECKF(rc == 0, "exec_dyn_m1 search/gnuhash/10-libs",
           "M1 relative DT_NEEDED + GNU_HASH + $ORIGIN + LD_LIBRARY_PATH + dedup (rc=%d)",
           "M1 relative DT_NEEDED + GNU_HASH + $ORIGIN + LD_LIBRARY_PATH + dedup (rc=%d)", rc);
}

void test_exec_dyn_m2(void)
{
    int rc = run_user_image("/bin/dyn_m2");
    CHECKF(rc == 0, "exec_dyn_m2 reloc/relro/lifecycle",
           "M2 COPY + IRELATIVE + ABS64 + WEAK/HIDDEN/SYMBOLIC + RELRO + diamond init/fini (rc=%d)",
           "M2 COPY + IRELATIVE + ABS64 + WEAK/HIDDEN/SYMBOLIC + RELRO + diamond init/fini (rc=%d)", rc);
}

void test_exec_dyn_m3(void)
{
    int rc = run_user_image("/bin/dyn_m3");
    CHECKF(rc == 0, "exec_dyn_m3 dlopen/dlsym/dlclose/dladdr",
           "M3 dlopen/dlsym/dlclose/dladdr + LOCAL/GLOBAL/NOLOAD/NEXT/NODELETE + rollback + 4T (rc=%d)",
           "M3 dlopen/dlsym/dlclose/dladdr + LOCAL/GLOBAL/NOLOAD/NEXT/NODELETE + rollback + 4T (rc=%d)", rc);
}

void test_exec_dyn_m4(void)
{
    int rc = run_user_image("/bin/dyn_m4");
    CHECKF(rc == 0, "exec_dyn_m4 TLS/DTV/TLSDESC/pthread",
           "M4 unified os01_tcb_t + static/dlopen TLS + 64B align + 4T joinable + 2T detached + reload (rc=%d)",
           "M4 unified os01_tcb_t + static/dlopen TLS + 64B align + 4T joinable + 2T detached + reload (rc=%d)", rc);
}

#endif /* __x86_64__ || __aarch64__ */

/* Declarative .systest_cases registrations (auto-discovered at link time). */
#if defined(__x86_64__)
#ifdef OS01_SYSTEST
SYSTEST_CASE_EX(interp, exec_dyn_link_gnuabi, "dyn link Linux-ABI rej", test_exec_dyn_link_gnuabi, 1, 0);
#endif
#endif
#if defined(__x86_64__) || defined(__aarch64__)
SYSTEST_CASE_EX(interp, exec_date_dyn, "dyn date +FORMAT rc=0", test_exec_date_dyn, 1, 0);
#endif
#if defined(__x86_64__) || defined(__aarch64__)
#ifdef OS01_SYSTEST
SYSTEST_CASE_EX(interp, exec_interp, "PT_INTERP exec handoff", test_exec_interp, 1, 0);
SYSTEST_CASE_EX(interp, exec_dyn_link, "dyn link chain rc=0", test_exec_dyn_link, 1, 0);
SYSTEST_CASE_EX(interp, exec_dyn_libc, "dyn libc.so chain rc=0", test_exec_dyn_libc, 1, 0);
SYSTEST_CASE_EX(interp, exec_dyn_hole, "dyn hole unmapped rc=0", test_exec_dyn_hole, 1, 0);
SYSTEST_CASE_EX(interp, exec_dyn_link_missing, "dyn link missing lib 95", test_exec_dyn_link_missing, 1, 0);
SYSTEST_CASE_EX(interp, exec_dyn_link_baddyn, "dyn link bad dyn 98", test_exec_dyn_link_baddyn, 1, 0);
SYSTEST_CASE_EX(interp, exec_dyn_m1, "dyn M1 search/gnuhash/10-libs rc=0", test_exec_dyn_m1, 1, 0);
SYSTEST_CASE_EX(interp, exec_dyn_m2, "dyn M2 reloc/relro/lifecycle rc=0", test_exec_dyn_m2, 1, 0);
SYSTEST_CASE_EX(interp, exec_dyn_m3, "dyn M3 dlopen/dlsym/dlclose/dladdr rc=0", test_exec_dyn_m3, 1, 0);
SYSTEST_CASE_EX(interp, exec_dyn_m4, "dyn M4 unified TLS/DTV/pthread rc=0", test_exec_dyn_m4, 1, 0);
#endif
#endif
