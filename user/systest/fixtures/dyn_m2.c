#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern void m2_log_append(const char *s);
extern const char *m2_get_init_log(void);
extern void m2_set_fini_fd(int fd);
extern void m2_fini_write(const char *s);

extern int *m2_b_copy_var_addr(void);
extern int m2_b_read_copy_var(void);
extern int m2_b_data_arr[4];

extern int m2_weak_overridden(void);
extern int *m2_c_pos_ptr;
extern char *m2_c_neg_ptr;

extern int m2_a_call_conflict(void);
extern int m2_a_ifunc_add(int a, int b);
extern void *m2_a_get_relro_addr(void);
extern int m2_a_touch_c(void);

extern int m2_read_copy_var(void);
extern void m2_write_copy_var(int v);
extern int *m2_addr_copy_var(void);

extern int __cxa_atexit(void (*func)(void *), void *arg, void *dso_handle);

/* Unresolved weak symbol -> must resolve to NULL */
extern int m2_weak_undef_fn(void) __attribute__((weak));

/* Hidden symbol defined in libm2_c.so -> must NOT be visible globally */
extern int m2_hidden_fn(void) __attribute__((weak));

/* Main overrides m2_sym_conflict (200), but -Bsymbolic libm2_a.so binds 300 */
int m2_sym_conflict(void)
{
    return 200;
}

/* PT_GNU_RELRO target in main executable */
static int m2_main_relro_target(void)
{
    return 88;
}

int (*const m2_main_relro_fnptr)(void) = m2_main_relro_target;

static void m2_preinit(void)
{
    m2_log_append("PRE,");
}

__attribute__((section(".preinit_array"), used))
static void (*m2_preinit_entry)(void) = m2_preinit;

__attribute__((constructor))
static void m2_main_init(void)
{
    m2_log_append("M,");
}

__attribute__((destructor))
static void m2_main_fini(void)
{
    m2_fini_write("M_FINI,");
}

static void atexit_cb1(void)
{
    m2_fini_write("AT1,");
}

static void cxa_cb2(void *arg)
{
    m2_fini_write((const char *)arg);
}

static int verify_relro_fault(void *addr, const char *label)
{
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        volatile uint64_t *p = (volatile uint64_t *)addr;
        *p = 0xdeadbeefULL;
        _exit(0);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) != pid)
        return -2;
#if defined(__x86_64__)
    int fault_ok = (WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
#else
    /* AArch64 unrecovered EL0 sync faults terminate via
     * aarch64_user_task_exit(-EFAULT) (raw wait status -14 / 0xfffffff2). */
    int fault_ok = (st == -14) ||
                   (WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
#endif
    if (!fault_ok) {
        printf("[DYNM2-FAIL] relro %s: expected fault, got st=0x%x\n",
               label, st);
        return -3;
    }
    printf("[DYNM2-OK]\n");
    return 0;
}

int main(void)
{
    /* 1. Diamond DFS init order: PRE -> B -> C -> A -> M */
    const char *ilog = m2_get_init_log();
    if (strcmp(ilog, "PRE,B,C,A,M,") != 0) {
        printf("[DYNM2-FAIL] init order: got '%s'\n", ilog);
        return 1;
    }

    /* 2. R_*_COPY: value copied + global interposition unified address */
    if (m2_read_copy_var() != 0x12345678) {
        printf("[DYNM2-FAIL] COPY initial value: 0x%x\n", m2_read_copy_var());
        return 2;
    }
    if (m2_addr_copy_var() != m2_b_copy_var_addr()) {
        printf("[DYNM2-FAIL] COPY address mismatch: main=%p libb=%p\n",
               (void *)m2_addr_copy_var(), (void *)m2_b_copy_var_addr());
        return 3;
    }
    m2_write_copy_var(0x55AA1234);
    if (m2_b_read_copy_var() != 0x55AA1234) {
        printf("[DYNM2-FAIL] COPY write visibility: 0x%x\n", m2_b_read_copy_var());
        return 4;
    }

    /* 3. R_*_IRELATIVE (IFUNC) */
    if (m2_a_ifunc_add(4, 2) != 42) {
        printf("[DYNM2-FAIL] IRELATIVE: got %d\n", m2_a_ifunc_add(4, 2));
        return 5;
    }

    /* 4. Signed non-zero addend R_*_ABS64 */
    if (*m2_c_pos_ptr != 30) {
        printf("[DYNM2-FAIL] ABS64 pos: got %d\n", *m2_c_pos_ptr);
        return 6;
    }
    if (m2_c_neg_ptr != (char *)m2_b_data_arr - 4) {
        printf("[DYNM2-FAIL] ABS64 neg: got %p want %p\n",
               (void *)m2_c_neg_ptr, (void *)((char *)m2_b_data_arr - 4));
        return 7;
    }

    /* 5. STB_WEAK: unresolved weak -> NULL; strong overrides weak */
    if (m2_weak_undef_fn != NULL) {
        printf("[DYNM2-FAIL] weak undef non-NULL: %p\n", (void *)m2_weak_undef_fn);
        return 8;
    }
    if (m2_weak_overridden() != 20) {
        printf("[DYNM2-FAIL] strong-over-weak: got %d\n", m2_weak_overridden());
        return 9;
    }

    /* 6. STV_HIDDEN: internal call works, external weak lookup is NULL */
    if (m2_a_touch_c() != 301) {
        printf("[DYNM2-FAIL] hidden internal: got %d\n", m2_a_touch_c());
        return 10;
    }
    if (m2_hidden_fn != NULL) {
        printf("[DYNM2-FAIL] hidden leaked globally: %p\n", (void *)m2_hidden_fn);
        return 11;
    }

    /* 7. DT_SYMBOLIC (-Bsymbolic on libm2_a.so) */
    if (m2_sym_conflict() != 200 || m2_a_call_conflict() != 300) {
        printf("[DYNM2-FAIL] symbolic: main=%d liba=%d\n",
               m2_sym_conflict(), m2_a_call_conflict());
        return 12;
    }

    /* 8. PT_GNU_RELRO: read works, write faults with SIGSEGV */
    if (m2_main_relro_fnptr() != 88) {
        printf("[DYNM2-FAIL] main relro call\n");
        return 13;
    }
    if (verify_relro_fault((void *)&m2_main_relro_fnptr, "main") != 0)
        return 14;
    if (verify_relro_fault(m2_a_get_relro_addr(), "libm2_a") != 0)
        return 15;

    /* 9. atexit / __cxa_atexit LIFO + reverse diamond DT_FINI_ARRAY */
    int pfd[2];
    if (pipe(pfd) != 0)
        return 16;
    pid_t pid = fork();
    if (pid < 0)
        return 17;
    if (pid == 0) {
        close(pfd[0]);
        m2_set_fini_fd(pfd[1]);
        if (atexit(atexit_cb1) != 0)
            _exit(31);
        static int dummy_dso_handle = 0;
        if (__cxa_atexit(cxa_cb2, (void *)"CXA2,", &dummy_dso_handle) != 0)
            _exit(32);
        exit(0);
    }
    close(pfd[1]);
    char fbuf[128];
    size_t flen = 0;
    for (;;) {
        ssize_t n = read(pfd[0], fbuf + flen, sizeof(fbuf) - 1 - flen);
        if (n <= 0)
            break;
        flen += (size_t)n;
    }
    close(pfd[0]);
    fbuf[flen] = '\0';
    int st = 0;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        printf("[DYNM2-FAIL] fini child exit st=0x%x\n", st);
        return 18;
    }
    if (strcmp(fbuf, "CXA2,AT1,M_FINI,A_FINI,C_FINI,B_FINI,") != 0) {
        printf("[DYNM2-FAIL] fini order: got '%s'\n", fbuf);
        return 19;
    }

    printf("[DYNM2-OK]\n");
    return 0;
}
