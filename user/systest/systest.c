// OS01 Syscall Test Suite — exercises every syscall at least once.
// Launched by init.elf when built with OS01_SYSTEST=1.
// Prints [PASS] / [FAIL] per test, final summary, exit(fail_count).

#include "systest.h"

int fail_count = 0;
int pass_count = 0;
const char *case_skip_reason = NULL;


// ── Unified startup self-checks (spec 2026-09-13-user-startup-unification) ──
// Weak extern: under the old crt0/csu these resolve to 0, tests FAIL (RED);
// Task 3/4 define them and the same code goes GREEN.
extern uint64_t *__libc_auxv      __attribute__((weak));

extern void     *__libc_stack_end __attribute__((weak));

int g_argc;

char **g_argv;

#define SU_ERR_STACKEND_NULL 0x001
#define SU_ERR_ALIGN         0x002
#define SU_ERR_ARGC_MISMATCH 0x004
#define SU_ERR_ARGV_ADDR     0x008
#define SU_ERR_ENVIRON_ADDR  0x010
#define SU_ERR_ENVIRON_NULL  0x020
#define SU_ERR_AUXV_NULL     0x040
#define SU_ERR_AUXV_ADDR     0x080
#define SU_ERR_AUXV_ATNULL   0x100
#define SU_ERR_AUXV_RANGE    0x200
#define SU_ERR_ENV_WALK      0x400
#define SU_ERR_ARGV_STR      0x800
#define SU_ERR_ENV_STR       0x1000

/* Validate the entry-stack chain of THIS process (spec §6.1). Returns 0 or
 * an OR of SU_ERR_* bits. Never dereferences anything under the old crt0
 * (returns SU_ERR_STACKEND_NULL before touching environ/auxv). */
static int startup_layout_errors(int argc, char **argv)
{
    extern char **environ;
    if (&__libc_stack_end == NULL || __libc_stack_end == NULL)
        return SU_ERR_STACKEND_NULL;

    int errs = 0;
    if ((uintptr_t)__libc_stack_end & 0xF)              errs |= SU_ERR_ALIGN;
    if (*(uint64_t *)__libc_stack_end != (uint64_t)argc) errs |= SU_ERR_ARGC_MISMATCH;
    if (argv != (char **)((uint64_t *)__libc_stack_end + 1)) errs |= SU_ERR_ARGV_ADDR;
    if (argv[argc] != NULL)                              errs |= SU_ERR_ARGV_STR;
    for (int i = 0; i < argc; i++)
        if (argv[i] == NULL || argv[i][0] == '\0')      errs |= SU_ERR_ARGV_STR;

    if (environ == NULL) return errs | SU_ERR_ENVIRON_NULL;
    if (argv + argc + 1 != environ)                      errs |= SU_ERR_ENVIRON_ADDR;

    /* Bounded walk: read environ[0..128]; a 128-entry envp is legal (its
     * terminator sits at index 128), only the absence of a terminator
     * within 0..128 is an error. */
    int envc = 0;
    while (envc <= 128 && environ[envc] != NULL) {
        if (strchr(environ[envc], '=') == NULL)          errs |= SU_ERR_ENV_STR;
        envc++;
    }
    if (envc > 128)                                      errs |= SU_ERR_ENV_WALK;

    if (__libc_auxv == NULL) {
        errs |= SU_ERR_AUXV_NULL;
    } else {
        if ((uint64_t *)(environ + envc + 1) != __libc_auxv) errs |= SU_ERR_AUXV_ADDR;
        /* R9/2.2f: auxv now starts with (AT_PLATFORM, …) so the old
         * "first pair must be AT_NULL" check is wrong. Scan up to 64
         * pairs for the AT_NULL terminator instead. */
        int atnull_i = -1;
        for (int i = 0; i < 64; i++)
            if (__libc_auxv[2 * i] == 0) { atnull_i = i; break; }
        if (atnull_i < 0 || __libc_auxv[2 * atnull_i + 1] != 0)
            errs |= SU_ERR_AUXV_ATNULL;
        if (!((uintptr_t)__libc_auxv > (uintptr_t)__libc_stack_end)) errs |= SU_ERR_AUXV_RANGE;
    }
    return errs;
}


/* Entry probe: re-execed /bin/systest lands here BEFORE the test table.
 * Exit codes: 10 + argc*2 + envc on success (10..15, 138 for the envc=128
 * boundary case), 20 for the --pathcheck execvp case, 21 for the
 * --envinherit case, 22 for the --envclear case, 99 on any failure,
 * 127 if execve itself returned. Never runs the test suite or forks. */
static void startup_probe(int argc, char **argv)
{
    int is_probe = (argc == 0) ||
                   (argc >= 1 && argc <= 2 && argv != NULL && argv[0] != NULL &&
                    strcmp(argv[0], "startup-probe") == 0);
    if (!is_probe) return;

    int pathcheck = (argc == 2 && argv[1] != NULL &&
                     strcmp(argv[1], "--pathcheck") == 0);
    int envinherit = (argc == 2 && argv[1] != NULL &&
                      strcmp(argv[1], "--envinherit") == 0);
    int envclear = (argc == 2 && argv[1] != NULL &&
                    strcmp(argv[1], "--envclear") == 0);
    int errs = startup_layout_errors(argc, argv);
    if (argc == 2 && !pathcheck && !envinherit && !envclear &&
        (argv[1] == NULL || strcmp(argv[1], "--envcheck") != 0))
        errs |= SU_ERR_ARGV_STR;
    if (errs) exit(99);

    extern char **environ;
    int envc = 0;
    while (environ[envc] != NULL) envc++;
    if (pathcheck) {
        /* execvp PATH acceptance: the ONLY way this probe was found is
         * execvp parsing our non-default PATH (spec §6.2, plan review #3).
         * Exact env shape: PATH=/pathtest and nothing else. */
        const char *v;
        if (envc != 1 || strcmp(environ[0], "PATH=/pathtest") != 0) exit(99);
        v = getenv("PATH");
        if (v == NULL || strcmp(v, "/pathtest") != 0) exit(99);
        exit(20);
    }
    if (envinherit) {
        /* The parent mutated its environment and handed the result to
         * execve(): the child must see exactly the value the parent
         * expects (this covers both the inherited and the overwritten
         * value, because the parent sets OS01_ENV_EXPECT to the value it
         * just wrote). */
        const char *got = getenv("OS01_ENV_CHILD");
        const char *want = getenv("OS01_ENV_EXPECT");
        if (got == NULL || want == NULL) exit(99);
        if (strcmp(got, want) != 0) exit(99);
        exit(21);
    }
    if (envclear) {
        /* clearenv() empties the environment, but the block the kernel
         * handed to crt0 belongs to the process image: it may not be
         * freed.  The entry is read again AFTER clearenv() to prove the
         * memory is still intact. */
        char *first = environ[0];
        int readable = 0;
        if (first == NULL) exit(99);
        clearenv();
        if (getenv("OS01_ENV_CHILD") != NULL) exit(99);
        if (environ != NULL && environ[0] != NULL) exit(99);
        for (int i = 0; i < 64 && first[i] != '\0'; i++)
            if (first[i] == '=') { readable = 1; break; }
        if (!readable) exit(99);
        exit(22);
    }
    /* getenv must reflect the real envp (spec §6.2): exact value when
     * envc==1, NULL when empty. For envc>1 the '='-shape check in
     * startup_layout_errors covers correctness. */
    if (envc == 1) {
        const char *v = getenv("OS01_TEST_K");
        if (v == NULL || strcmp(v, "veRy42") != 0) exit(99);
    }
    if (envc == 0) {
        if (getenv("OS01_TEST_K") != NULL) exit(99);
    }
    exit(10 + argc * 2 + envc);
}

/* Re-exec ASLR probe: maps 1 anonymous RW page, verifies demand fault,
 * prints "MMAP %016lx\n", and exits 0 without running the test table. */
static void aslr_probe(int argc, char **argv)
{
    if (argc < 1 || !argv || !argv[0] || strcmp(argv[0], "aslr-probe") != 0)
        return;

    volatile unsigned char *p = (volatile unsigned char *)mmap(
        NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        _exit(99);
    p[0] = 0xA5;
    if (p[0] != 0xA5)
        _exit(99);
    volatile unsigned long stack_marker = 0x5A5AUL;
    printf("MMAP %016lx\nSTACK %016lx\n",
           (unsigned long)(uintptr_t)p,
           (unsigned long)(uintptr_t)&stack_marker);
    fflush(stdout);
    _exit(0);
}


/* Parent side: fork + execve actual install path + waitpid.
 * status is the raw waitpid status (exit code << 8). */
int run_startup_probe_case(char **argv, char **envp, int expect_code)
{
    pid_t pid = fork();
    if (pid < 0) return 0;              /* fork failed */
    if (pid == 0) {
        execve("/bin/systest", argv, envp);
        exit(127);                      /* execve returned: failure */
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) return 0;   /* waitpid failed */
    return (status & 0x7f) == 0 && ((status >> 8) & 0xff) == expect_code;
}

void test_startup_layout(void)
{
    int errs = startup_layout_errors(g_argc, g_argv);
    CHECK3(errs == 0, "startup layout", errs ? "entry chain broken" : "entry chain ok");
}


/* spec §6.2 six-case parity matrix + §6.3 NULL-pointer forms */
void test_startup_matrix(void)
{
    char *argv0[1] = {NULL};
    char *argv1[2] = {(char *)"startup-probe", NULL};
    char *argv2[3] = {(char *)"startup-probe", (char *)"--envcheck", NULL};
    char *env1[2]  = {(char *)"OS01_TEST_K=veRy42", NULL};
    struct { char **av; char **ep; int code; const char *name; } cases[] = {
        {argv0, NULL, 10, "argc=0 envc=0 (even/pad8)"},
        {argv0, env1, 11, "argc=0 envc=1 (odd/pad0)"},
        {argv1, NULL, 12, "argc=1 envc=0 (odd/pad0)"},
        {argv1, env1, 13, "argc=1 envc=1 (even/pad8)"},
        {argv2, NULL, 14, "argc=2 envc=0 (even/pad8)"},
        {argv2, env1, 15, "argc=2 envc=1 (odd/pad0)"},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        CHECK3(run_startup_probe_case(cases[i].av, cases[i].ep, cases[i].code),
               "startup matrix", cases[i].name);
    CHECK3(run_startup_probe_case(NULL, NULL, 10), "startup NULL argv", "argv=NULL envp=NULL");
    CHECK3(run_startup_probe_case(NULL, env1, 11), "startup NULL argv", "argv=NULL envp=1");

    /* Boundary: argc=0 + envc=128 == combined cap exactly. The libc envp
     * walk must ACCEPT a 128-entry envp (terminator at index 128) and
     * still find auxv — this is the regression test for the off-by-one
     * bound (plan review #3). */
    static char env128_buf[128][16];
    static char *env128[129];
    for (int i = 0; i < 128; i++) {
        sprintf(env128_buf[i], "E%03d=V%03d", i, i);
        env128[i] = env128_buf[i];
    }
    env128[128] = NULL;
    CHECK3(run_startup_probe_case(argv0, env128, 138), "startup boundary", "argc=0 envc=128 (combined cap)");
}


/* execvp PATH acceptance (plan review #3): proving libc execvp actually
 * PARSES the passed PATH — plant a probe symlink in a non-/bin directory,
 * point PATH at it, execvp by bare name. Exit 20 means the probe was
 * found THROUGH our PATH; anything else (incl. the /bin fallback, which
 * has no startup-probe) fails. */
void test_startup_execvp(void)
{
    extern char **environ;
    mkdir("/pathtest", 0755);
    symlink("/bin/systest", "/pathtest/startup-probe");
    char *av[3] = {(char *)"startup-probe", (char *)"--pathcheck", NULL};
    static char *env[2] = {(char *)"PATH=/pathtest", NULL};
    pid_t pid = fork();
    int ok = 0;
    if (pid == 0) {
        environ = env;              /* execvp passes environ to execve */
        execvp("startup-probe", av);
        exit(127);                  /* not found via PATH: failure */
    }
    if (pid > 0) {
        int status = 0;
        ok = waitpid(pid, &status, 0) == pid &&
             (status & 0x7f) == 0 && ((status >> 8) & 0xff) == 20;
    }
    CHECK3(ok, "startup execvp PATH", ok ? "resolved via non-default PATH" : "fallback or not found");
    unlink("/pathtest/startup-probe");
    rmdir("/pathtest");
}


/* Environment mutation (libc completion T3): a variable the parent sets
 * must reach the child through fork+execve, an overwrite must be visible
 * too, and clearenv() must empty the environment WITHOUT freeing the
 * block the kernel handed to crt0.
 *
 * The child runs the startup probe in --envinherit mode (exit 21: the
 * value the child sees equals the value the parent expects) and in
 * --envclear mode (exit 22: the environment is empty and the inherited
 * entry is still readable after clearenv()). */
static int env_probe_exit(char **av, int expect_code)
{
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        extern char **environ;
        execve("/bin/systest", av, environ);
        exit(127);                     /* execve returned: failure */
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) return 0;
    return (status & 0x7f) == 0 && ((status >> 8) & 0xff) == expect_code;
}

void test_environ_mutation(void)
{
    extern char **environ;
    char *inherited = NULL;
    int envc = 0;
    const char *v;

    while (environ[envc] != NULL) envc++;
    if (envc > 0) inherited = environ[0];

    /* setenv is visible immediately */
    CHECK3(setenv("OS01_ENV_CHILD", "inherited", 1) == 0,
           "environ setenv", "accepted");
    v = getenv("OS01_ENV_CHILD");
    CHECK3(v != NULL && strcmp(v, "inherited") == 0,
           "environ setenv", "value visible");
    CHECK3(setenv("OS01_ENV_EXPECT", "inherited", 1) == 0,
           "environ setenv", "expectation set");

    /* fork + execve: the child inherits the parent's environment */
    char *av_inherit[3] = {(char *)"startup-probe", (char *)"--envinherit", NULL};
    int ok = env_probe_exit(av_inherit, 21);
    CHECK3(ok, "environ fork/exec",
           ok ? "child inherited the parent's environment" : "child did not see it");

    /* an overwrite reaches the next child as well */
    CHECK3(setenv("OS01_ENV_CHILD", "overridden", 1) == 0,
           "environ overwrite", "accepted");
    v = getenv("OS01_ENV_CHILD");
    CHECK3(v != NULL && strcmp(v, "overridden") == 0,
           "environ overwrite", "new value visible");
    CHECK3(setenv("OS01_ENV_EXPECT", "overridden", 1) == 0,
           "environ overwrite", "expectation set");
    ok = env_probe_exit(av_inherit, 21);
    CHECK3(ok, "environ overwrite",
           ok ? "child saw the overwritten value" : "child saw the old value");

    /* the child clears the environment it inherited from the kernel */
    char *av_clear[3] = {(char *)"startup-probe", (char *)"--envclear", NULL};
    ok = env_probe_exit(av_clear, 22);
    CHECK3(ok, "environ clearenv",
           ok ? "child cleared without freeing the inherited block"
              : "child failed to clear the environment");

    /* clearenv empties the parent's environment, and the entry the
     * kernel handed to crt0 is still readable (it was never freed) */
    CHECK3(clearenv() == 0, "environ clearenv", "accepted");
    CHECK3(getenv("OS01_ENV_CHILD") == NULL,
           "environ clearenv", "environment empty");
    if (inherited != NULL) {
        int readable = 0;
        for (int i = 0; i < 64 && inherited[i] != '\0'; i++)
            if (inherited[i] == '=') { readable = 1; break; }
        CHECK3(readable, "environ clearenv", "inherited block still readable");
    }
}


/* Declarative .systest_cases registrations (auto-discovered at link time). */
SYSTEST_CASE_EX(startup, startup_layout, "startup layout", test_startup_layout, 1, 0);
SYSTEST_CASE_EX(startup, startup_matrix, "startup matrix", test_startup_matrix, 1, 0);
SYSTEST_CASE_EX(startup, startup_execvp, "startup execvp", test_startup_execvp, 1, 0);
SYSTEST_CASE_EX(startup, environ_mutation, "environ mutation", test_environ_mutation, 1, 0);

#define SYSTEST_MAX_CASES 512

static const systest_case_desc_t *tests[SYSTEST_MAX_CASES];
static int tests_count = -1;

static int systest_case_rank(const systest_case_desc_t *c)
{
    if (strcmp(c->id, "startup_layout") == 0) return 0;
    if (strcmp(c->suite, "startup") == 0 && strcmp(c->id, "environ_mutation") != 0) return 1;
    if (strcmp(c->id, "environ_mutation") == 0) return 2;
    return 3;
}

static int systest_case_cmp(const systest_case_desc_t *a,
                            const systest_case_desc_t *b)
{
    int ra = systest_case_rank(a);
    int rb = systest_case_rank(b);
    if (ra != rb) return ra - rb;
    return strcmp(a->id, b->id);
}

/* Collect all link-time .systest_cases descriptors into tests[] in a
 * deterministic order (startup_layout before environ_mutation, then
 * lexicographical by id) so --list and execution order are identical. */
static int collect_cases(void)
{
    if (tests_count >= 0) return tests_count;
    int n = 0;
    for (const systest_case_desc_t *p = __systest_cases_start;
         p < __systest_cases_end && n < SYSTEST_MAX_CASES;
         p++) {
        if (!p->id || !p->fn) continue;
        tests[n++] = p;
    }
    for (int i = 1; i < n; i++) {
        const systest_case_desc_t *key = tests[i];
        int j = i - 1;
        while (j >= 0 && systest_case_cmp(tests[j], key) > 0) {
            tests[j + 1] = tests[j];
            j--;
        }
        tests[j + 1] = key;
    }
    tests_count = n;
    return n;
}

// ── CLI: --list ────────────────────────────────────────────
// Print every collected descriptor (id + flags) in canonical order.
// --list is the machine-readable mirror of the execution order: both
// iterate tests[] by index, so list/execution parity is structural.
static int print_case_list(void)
{
    int n = collect_cases();
    printf("[SYS TEST] %d case(s)\n", n);
    for (int i = 0; i < n; i++) {
        printf("%s\t%s\trequired=%d quick=%d\n",
               tests[i]->id, tests[i]->name, tests[i]->required, tests[i]->quick);
    }
    return 0;
}


static int systest_tc_open(void)
{
    return open("/dev/testchan", O_WRONLY | O_CLOEXEC);
}

static void systest_tc_emit(int fd, const char *json)
{
    if (fd < 0 || !json) return;
    size_t len = strlen(json);
    if (len > 0) (void)write(fd, json, len);
}

int main(int argc, char **argv, char **envp)
{
    startup_probe(argc, argv);
    unix_socketpair_exec_probe(argc, argv);
    aslr_probe(argc, argv);
    aslr_pie_probe(argc, argv);
    itimer_exec_probe(argc, argv);
    stack_payload_probe(argc, argv, envp);
    pledge_exec_probe(argc, argv);
    g_argc = argc;
    g_argv = argv;

    // Argument parsing: --list / --case <id> / --quick / --full.
    // Default is the full table.
    const char *want_case = NULL;
    int want_quick = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--list") == 0) {
            return print_case_list();
        } else if (strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            want_case = argv[++i];
        } else if (strcmp(argv[i], "--quick") == 0) {
            want_quick = 1;
        } else if (strcmp(argv[i], "--full") == 0) {
            want_quick = 0;
        }
    }

    printf("[SYS TEST] OS01 Syscall Test Suite\n");
    printf("[SYS TEST] ----------------------------------------\n");

    int n = collect_cases();

    // Build the selection as indices into tests[] (keeps execution and
    // SELECT emission reading from the same table entry).
    static int sel[SYSTEST_MAX_CASES];
    int nsel = 0;
    if (want_case != NULL) {
        int found = -1;
        for (int i = 0; i < n; i++) {
            if (strcmp(tests[i]->id, want_case) == 0) { found = i; break; }
        }
        if (found < 0) {
            // Unknown case: publish no v1 trace, so the host sees a
            // protocol failure (missing START/END) and archives FAIL.
            printf("[SYS TEST] ERROR: unknown case '%s' (use --list)\n",
                   want_case);
            return 2;
        }
        sel[nsel++] = found;
    } else if (want_quick) {
        for (int i = 0; i < n; i++)
            if (tests[i]->quick) sel[nsel++] = i;
    } else {
        for (int i = 0; i < n; i++) sel[nsel++] = i;
    }

    int tc_fd = systest_tc_open();
    if (tc_fd >= 0) {
        char jbuf[192];
        snprintf(jbuf, sizeof(jbuf),
                 "{\"ev\":\"suite_start\",\"suite\":\"systest\",\"expected\":%d}", nsel);
        systest_tc_emit(tc_fd, jbuf);
    }

    // Protocol v1 (spec §6.1): declare the whole selection before any
    // case runs, then one BEGIN + terminal per case.
    printf("[TEST] START v=1 suite=systest expected=%d\n", nsel);
    for (int k = 0; k < nsel; k++) {
        printf("[TEST] SELECT %s required=%d\n",
               tests[sel[k]]->id, tests[sel[k]]->required);
    }

    int case_passed = 0, case_failed = 0, case_skipped = 0;
    for (int k = 0; k < nsel; k++) {
        const systest_case_desc_t *tc = tests[sel[k]];
        printf("\n--- %s ---\n", tc->name);
        // [TEST] BEGIN marks the case *start*, so it is emitted before
        // the body runs — parse_v1 anchors the terminal to this open
        // BEGIN, so a body that never returns still yields no terminal.
        printf("[TEST] BEGIN %s\n", tc->id);
        if (tc_fd >= 0) {
            char jbuf[192];
            snprintf(jbuf, sizeof(jbuf),
                     "{\"ev\":\"case_start\",\"suite\":\"systest\",\"id\":\"%s\"}",
                     tc->id);
            systest_tc_emit(tc_fd, jbuf);
        }
        // Per-case status derives from the assertion-failure delta
        // across the case body (no child isolation).  A body that
        // cannot run at all (its prerequisite is absent in this boot
        // environment — e.g. no NIC, so socket() fails) calls
        // skip_case() and publishes a SKIP terminal instead of FAIL:
        // parse_v1 counts a SKIP separately, and only required=1
        // cases make a SKIP fatal downstream.
        case_skip_reason = NULL;
        int before = fail_count;
        tc->fn();
        int delta = fail_count - before;
        if (case_skip_reason != NULL) {
            case_skipped++;
            printf("[TEST] SKIP %s reason=%s\n", tc->id, case_skip_reason);
            if (tc_fd >= 0) {
                char jbuf[192];
                snprintf(jbuf, sizeof(jbuf),
                         "{\"ev\":\"case_end\",\"suite\":\"systest\",\"id\":\"%s\",\"status\":\"skip\"}",
                         tc->id);
                systest_tc_emit(tc_fd, jbuf);
            }
        } else if (delta == 0) {
            case_passed++;
            printf("[TEST] PASS %s\n", tc->id);
            if (tc_fd >= 0) {
                char jbuf[192];
                snprintf(jbuf, sizeof(jbuf),
                         "{\"ev\":\"case_end\",\"suite\":\"systest\",\"id\":\"%s\",\"status\":\"pass\"}",
                         tc->id);
                systest_tc_emit(tc_fd, jbuf);
            }
        } else {
            case_failed++;
            printf("[TEST] FAIL %s reason=assertion_failures_%d\n",
                   tc->id, delta);
            if (tc_fd >= 0) {
                char jbuf[192];
                snprintf(jbuf, sizeof(jbuf),
                         "{\"ev\":\"case_end\",\"suite\":\"systest\",\"id\":\"%s\",\"status\":\"fail\"}",
                         tc->id);
                systest_tc_emit(tc_fd, jbuf);
            }
        }
    }

    // Legacy summary line kept for transition; no longer the gate.
    printf("\n[SYS TEST] RESULT: %d passed, %d failed\n", pass_count, fail_count);
    printf("[TEST] END suite=systest total=%d passed=%d failed=%d skipped=%d\n",
           nsel, case_passed, case_failed, case_skipped);
    if (tc_fd >= 0) {
        char jbuf[192];
        snprintf(jbuf, sizeof(jbuf),
                 "{\"ev\":\"suite_end\",\"suite\":\"systest\",\"total\":%d,\"passed\":%d,\"failed\":%d,\"skipped\":%d}",
                 nsel, case_passed, case_failed, case_skipped);
        systest_tc_emit(tc_fd, jbuf);
        close(tc_fd);
    }

    return fail_count > 255 ? 255 : (int)fail_count;
}
