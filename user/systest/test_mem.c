#include "systest.h"
#include <sys/auxv.h>

typedef struct {
    unsigned char e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} sys_elf64_ehdr_t;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} sys_elf64_phdr_t;

static uint64_t pie_image_base_from_auxv(const sys_elf64_ehdr_t **out_ehdr)
{
    unsigned long phdr_addr = getauxval(AT_PHDR);
    if (!phdr_addr)
        return 0;
    uint64_t base = (uint64_t)phdr_addr & ~0xFFFUL;
    const sys_elf64_ehdr_t *eh = (const sys_elf64_ehdr_t *)(uintptr_t)base;
    if (eh->e_ident[0] != 0x7f || eh->e_ident[1] != 'E' ||
        eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F')
        return 0;
    if (eh->e_phoff != (uint64_t)phdr_addr - base)
        return 0;
    if (out_ehdr)
        *out_ehdr = eh;
    return base;
}


// ── 3: brk ─────────────────────────────────────────────────
void test_brk(void)
{
    int64_t cur = syscall(SYS_brk, 0, 0, 0);
    CHECK3(cur > 0x400000 && (uint64_t)cur < 0xFFFF800000000000ULL, "brk", "query current");
    int64_t cur2 = syscall(SYS_brk, 0, 0, 0);
    CHECK3(cur == cur2, "brk", "idempotent query");
}


// ── 49: brk → read into freshly-committed page (Task 4) ────
// Brief step 4 (user/systest): grow break by one 4 KiB page, then
// pass that page directly as the destination buffer of a read()
// syscall into a file with known content.  Validates the spec §5.2
// contract: "newly committed page is immediately usable as a
// kernel-write target".  Under the OLD brk semantics, the page
// is unmapped until first touch (demand-mapped by the read's
// PF path).  Under the NEW brk semantics (Task 4), the page is
// pre-mapped before the new end_brk is published.
//
// Either way, the read should return the expected bytes — this
// case is a regression test for the new contract, not a strict
// RED mechanism.  The strict RED for the spec contract lives
// in hosttests/cases/test_brk_suite.c (production-linked against
// the real vma.c + observable PTE state).
void test_brk_read_fresh_page(void)
{
    /* Step 1: create a file with known content on a writable FS. */
    const char *path = "/tmp/t_brk_read";
    const char *want = "OS01_BRKBUF_PAYLOAD_2026";   /* 25 bytes */
    int n_want = 0;
    for (int i = 0; want[i]; i++) n_want++;

    unlink(path);
    int fd = open(path, O_CREAT | O_WRONLY, 0644);
    if (fd < 0) { FAIL("brk_read_fresh_page", "create file failed"); return; }
    int64_t wn = write(fd, want, n_want);
    int werr = (wn < 0) ? errno : 0;
    close(fd);
    if (wn != n_want) {
        FAIL("brk_read_fresh_page", "write file failed rc=%ld errno=%d",
             (long)wn, werr);
        unlink(path);
        return;
    }

    /* Step 2: grow break by exactly one 4 KiB page. */
    int64_t cur = syscall(SYS_brk, 0, 0, 0);
    if (cur <= 0) {
        FAIL("brk_read_fresh_page", "brk query failed rc=%ld", (long)cur);
        unlink(path);
        return;
    }
    uint64_t base = ((uint64_t)cur + 0xFFF) & ~(uint64_t)0xFFF;
    int64_t newbrk = syscall(SYS_brk, base + 0x1000, 0, 0);
    if (newbrk < (int64_t)(base + 0x1000)) {
        FAIL("brk_read_fresh_page", "brk grow failed rc=%ld", (long)newbrk);
        unlink(path);
        return;
    }

    /* Step 3: read the file into the freshly-committed heap page.
     * Do NOT touch the page first (the test is only valid if the
     * page is committed by brk alone, not by a pre-read mapping). */
    char *buf = (char *)(uintptr_t)base;
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        FAIL("brk_read_fresh_page", "re-open file failed errno=%d", errno);
        unlink(path);
        (void)syscall(SYS_brk, (uint64_t)cur, 0, 0);
        return;
    }
    int64_t rn = read(fd, buf, n_want);
    int rerr = (rn < 0) ? errno : 0;
    close(fd);
    unlink(path);

    CHECK3(rn == n_want, "brk_read_fresh_page",
           "read returned n_want bytes");
    if (rn == n_want) {
        CHECK3(memcmp(buf, want, n_want) == 0, "brk_read_fresh_page",
               "freshly-committed page holds file content");
    } else {
        FAIL("brk_read_fresh_page", "read failed rc=%ld errno=%d",
             (long)rn, rerr);
    }
    (void)syscall(SYS_brk, (uint64_t)cur, 0, 0);
}


// ── 43-53: 用户态栈 canary / AT_RANDOM（spec 2026-09-17-user-stack-canary）──

/* hex nibble（canary_dump 的 "GUARD %016lx" 是严格的定宽十六进制字段，
 * 用手写解析可以同时检查"恰好 16 位"这个格式约束） */
static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}


/* fork → dup2(pipe写端,1) → exec(path, argv, NULL) → 父读全部输出 → waitpid。
 * 返回读到的字节数（<0 失败）；*out_status 收原始 waitpid status。 */
static int exec_capture_argv(const char *path, char *const argv[],
                             char *out, size_t outsz, int *out_status)
{
    int fds[2];
    if (pipe(fds) < 0) return -1;
    int64_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        close(fds[1]);
        exec(path, (char *const *)argv, NULL);
        _exit(126);                          /* exec 返回即失败 */
    }
    close(fds[1]);
    size_t n = 0;
    while (n + 1 < outsz) {
        int64_t r = read(fds[0], out + n, outsz - 1 - n);
        if (r <= 0) break;                   /* EOF 或 -1 都终止 */
        n += (size_t)r;
    }
    out[n] = '\0';
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (out_status) *out_status = st;
    return (int)n;
}

static int exec_capture(const char *path, char *out, size_t outsz, int *out_status)
{
    char *argv[] = { (char *)path, NULL };
    return exec_capture_argv(path, argv, out, outsz, out_status);
}


/* systest.c 自身被 -fstack-protector-strong 编译后的内联溢出帧 */
__attribute__((noinline))
static void ssp_smash_frame(void)
{
    volatile char buf[16];
    volatile char *volatile p = buf;
    for (int i = 0; i < 64; i++)
        p[i] = 'S';
}

void test_ssp_trip_sigabrt_exec(void)
{
    int64_t pid = fork();
    if (pid == 0) {
        char *argv[] = { (char *)"/bin/canary_smash", NULL };
        exec("/bin/canary_smash", argv, NULL);
        _exit(126);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    CHECKF(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT,
           "45_ssp_trip_sigabrt_exec", "status=%#x",
           "want WIFSIGNALED&&SIGABRT(6), status=%#x", st);
}

void test_ssp_trip_sigabrt_fork(void)
{
    int64_t pid = fork();
    if (pid == 0) {
        /* fork 不经 exec：guard 继承自父（spec R9 已知弱点），
         * 但 trip 检测必须仍然工作。 */
        ssp_smash_frame();
        _exit(0);                            /* SSP 下不可达 */
    }
    int st = 0;
    waitpid(pid, &st, 0);
    CHECKF(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT,
           "46_ssp_trip_sigabrt_fork", "status=%#x",
           "want WIFSIGNALED&&SIGABRT(6), status=%#x", st);
}

void test_ssp_no_false_trip(void)
{
    int64_t pid = fork();
    if (pid == 0) {
        volatile char buf[64];               /* SSP 覆盖的正常局部数组 */
        int sum = 0;
        for (int i = 0; i < 64; i++) { buf[i] = (char)i; sum += buf[i]; }
        _exit(42 + (sum & 0));               /* 42，且 buf 不可被优化掉 */
    }
    int st = 0;
    waitpid(pid, &st, 0);
    CHECKF(WIFEXITED(st) && WEXITSTATUS(st) == 42,
           "47_ssp_no_false_trip", "status=%#x",
           "want WIFEXITED&&42, status=%#x", st);
}


/* ── 54b/54c/54d/54e: 用户态异常路径 waitpid 信号终止语义 ─────────
 * 四种 user-mode fault 各应被父 waitpid 识别为 WIFSIGNALED && 对应 WTERMSIG：
 *   54b. #DE（除零） → SIGFPE (8)
 *   54c. #PF（写只读页） → SIGSEGV (11)
 *   54d. #UD（ud2） → SIGILL (4)
 *   54e. #GP（用户态执行 cli） → SIGSEGV (11)
 * 若 fix 未生效，child 会被 waitpid 看到 status=0（WIFEXITED 假象），
 * 整套测试 FAIL，root cause 是 kernel/arch/x86_64/intr/trap.c 之前把
 * do_exit(0) 硬编码成退出码（exit_code 高字节），shell/init/busybox
 * wait/trap 全部失真（roadmap parked 项，2026-10-11）。
 * 54e 同时是 intr-dispatch phase 1 的用户 #GP 回归：#GP 现在经过
 * do_general_protection 薄入口 → arch_intr_dispatch() → x86 后端。
 */
static void __attribute__((noinline)) trap_divzero(void)
{
    volatile int a = 1, b = 0;
    volatile int c = a / b;                  /* #DE */
    (void)c;
    _exit(123);                              /* 不可达 */
}

static void __attribute__((noinline)) trap_write_ro(void)
{
    /* Keep a large lazy RO VMA: exit must walk its absent leaves. This
     * exposes timer preemption during teardown without consuming 128 MiB
     * of physical memory. Only the first page is demand-faulted. */
    void *p = mmap(NULL, 128UL * 1024 * 1024, PROT_READ,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == (void *)-1) _exit(99);
    *(volatile int *)p = 42;                 /* #PF, write to RO → SIGSEGV */
    _exit(124);                              /* 不可达 */
}

static void __attribute__((noinline)) trap_ud2(void)
{
    /* Invalid opcode -> SIGILL. */
#if defined(__x86_64__)
    __asm__ __volatile__("ud2");
#elif defined(__aarch64__)
    __asm__ __volatile__(".inst 0x00000000");
#endif
    _exit(125);                              /* 不可达 */
}

static void __attribute__((noinline)) trap_gp_cli(void)
{
    /* Privileged instruction at ring 3 / EL0. */
#if defined(__x86_64__)
    __asm__ __volatile__("cli");
#elif defined(__aarch64__)
    __asm__ __volatile__("msr daifset, #2");
#endif
    _exit(126);                              /* 不可达 */
}

void test_user_fault_divzero(void)
{
    int64_t pid = fork();
    if (pid < 0) { FAIL("fork_divzero", "fork failed"); return; }
    if (pid == 0) trap_divzero();
    int st = 0;
    waitpid(pid, &st, 0);
    CHECKF(WIFSIGNALED(st) && WTERMSIG(st) == SIGFPE,
           "54b_fault_divzero", "status=%#x",
           "want WIFSIGNALED&&SIGFPE(8), status=%#x", st);
}

void test_user_fault_write_ro(void)
{
    // Repeat to cover teardown straddling a timer tick on both UP and SMP.
    for (int attempt = 0; attempt < 8; ++attempt) {
        int64_t pid = fork();
        if (pid < 0) { FAIL("fork_wp", "fork failed"); return; }
        if (pid == 0) trap_write_ro();
        int st = 0;
        int64_t waited = waitpid(pid, &st, 0);
        CHECKF(waited == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV,
               "54c_fault_write_ro", "pid=%ld waited=%ld errno=%d status=%#x",
               "want waited==pid && WIFSIGNALED&&SIGSEGV(11), pid=%ld waited=%ld errno=%d status=%#x",
               (long)pid, (long)waited, waited < 0 ? errno : 0, st);
    }
}

void test_user_fault_ud2(void)
{
    int64_t pid = fork();
    if (pid < 0) { FAIL("fork_ud2", "fork failed"); return; }
    if (pid == 0) trap_ud2();
    int st = 0;
    waitpid(pid, &st, 0);
    CHECKF(WIFSIGNALED(st) && WTERMSIG(st) == SIGILL,
           "54d_fault_ud2", "status=%#x",
           "want WIFSIGNALED&&SIGILL(4), status=%#x", st);
}

void test_user_fault_gp(void)
{
    int64_t pid = fork();
    if (pid < 0) { FAIL("fork_gp", "fork failed"); return; }
    if (pid == 0) trap_gp_cli();
    int st = 0;
    int64_t waited = waitpid(pid, &st, 0);
    CHECKF(waited == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV,
           "54e_fault_gp", "pid=%ld waited=%ld status=%#x",
           "want waited==pid && WIFSIGNALED&&SIGSEGV(11), pid=%ld waited=%ld status=%#x",
           (long)pid, (long)waited, st);
    /* 父进程继续执行：再跑一次受控 fork/wait 往返，证明 #GP 终止
     * 子任务后调度与 waitpid 依然可用。 */
    int64_t pid2 = fork();
    if (pid2 < 0) { FAIL("fork_gp_after", "fork failed"); return; }
    if (pid2 == 0) _exit(7);
    int st2 = 0;
    int64_t waited2 = waitpid(pid2, &st2, 0);
    CHECKF(waited2 == pid2 && WIFEXITED(st2) && WEXITSTATUS(st2) == 7,
           "54e_parent_continues", "pid=%ld waited=%ld status=%#x",
           "want waited==pid && WIFEXITED&&7, pid=%ld waited=%ld status=%#x",
           (long)pid2, (long)waited2, st2);
}


/* 扫描 "TAG <16hex>[\n|\0]"（canary_dump 的输出格式 "GUARD %016lx\n"）。
 * 返回 0 OK，-1 格式不符——不修改 *out。 */
static int parse_hex16_line(const char *buf, const char *tag, uint64_t *out)
{
    size_t taglen = 0;
    while (tag[taglen]) taglen++;
    if (strncmp(buf, tag, taglen) != 0) return -1;
    const char *p = buf + taglen;
    if (*p != ' ') return -1;
    p++;
    uint64_t v = 0;
    for (int i = 0; i < 16; i++) {
        int h = hexval((unsigned char)p[i]);
        if (h < 0) return -1;
        v = (v << 4) | (uint64_t)h;
    }
    if (p[16] != '\n' && p[16] != '\0') return -1;
    *out = v;
    return 0;
}

void test_ssp_guard_seeded(void)
{
    CHECKF(__stack_chk_guard != 0, "43_ssp_guard_seeded",
           "guard=%016lx", "guard must be nonzero, got %016lx",
           (unsigned long)__stack_chk_guard);
}

void test_ssp_guard_distinct_across_exec(void)
{
    uint64_t seen[10];
    int dup = 0;
    for (int i = 0; i < 10; i++) {
        char buf[64];
        int st = 0;
        int n = exec_capture("/bin/canary_dump", buf, sizeof(buf), &st);
        uint64_t g = 0;
        if (n <= 0 || parse_hex16_line(buf, "GUARD", &g) != 0
                || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            CHECKF(0, "44_ssp_guard_distinct_across_exec",
                   "run %d ok", "run %d: bad canary_dump output/status", i);
            return;
        }
        for (int j = 0; j < i; j++)
            if (seen[j] == g) dup++;
        seen[i] = g;
    }
    CHECKF(dup == 0, "44_ssp_guard_distinct_across_exec",
           "dups=0", "10 execs, duplicate guard values (dups=%d)", dup);
}


// ── 50: protected ranges (Task 5, heap/ELF isolation plan) ─



// The kernel reserves [0x400000, 0x20600000) for the ELF image
// (envelope incl. segment gaps), the heap (committed + reserve),
// the 0x203ff000 guard page and the 2 MiB user stack.  No mapping
// API may hand out or mutate any part of that window:
//   * MAP_FIXED into the envelope / heap reserve / guard → -EINVAL,
//     and a preexisting mapping must survive untouched;
//   * munmap / mprotect on the guard → -EINVAL;
//   * plain mmap must return an address outside the window;
//   * after all the rejections the heap VMA (brk still grows) and
//     the ELF envelope (/proc/self/maps still lists the image) are
//     intact.
void test_protected_ranges(void)
{
    /* 1. A preexisting mapping that must survive every rejection. */
    void *keep = mmap(NULL, 0x2000, PROT_READ | PROT_WRITE,
                      MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (keep == MAP_FAILED) {
        FAIL("prot_ranges", "setup mmap failed");
        return;
    }
    volatile unsigned char *kp = (volatile unsigned char *)keep;
    kp[0] = 0x5A;
    kp[0x1fff] = 0xA5;

    /* 2. MAP_FIXED into the guard page, partly reaching into the
     * heap reserve and the stack — rejected, existing mapping
     * untouched. */
    errno = 0;
    void *bad = mmap((void *)0x203fe000UL, 0x2000,
                     PROT_READ | PROT_WRITE,
                     MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED, -1, 0);
    int ok_guard = (bad == MAP_FAILED) && (errno == EINVAL);

    /* 3. MAP_FIXED into the heap reserve (uncommitted part). */
    uint64_t image_base = pie_image_base_from_auxv(NULL);
    if (!image_base) image_base = 0x400000UL;
    int64_t brk_probe = syscall(SYS_brk, 0, 0, 0);
    uint64_t uncomm_heap = (((uint64_t)brk_probe + 0xFFFUL) & ~0xFFFUL) + 0x1000UL;
    errno = 0;
    bad = mmap((void *)uncomm_heap, 0x1000, PROT_READ | PROT_WRITE,
               MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED, -1, 0);
    int ok_heap = (bad == MAP_FAILED) && (errno == EINVAL);

    /* 4. MAP_FIXED into the ELF envelope (image base page). */
    errno = 0;
    bad = mmap((void *)image_base, 0x1000, PROT_READ | PROT_WRITE,
               MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED, -1, 0);
    int ok_elf = (bad == MAP_FAILED) && (errno == EINVAL);

    /* 5. The preexisting mapping kept its bytes and is still
     * writable (no munmap, no PTE change happened). */
    int ok_keep = (kp[0] == 0x5A) && (kp[0x1fff] == 0xA5);
    kp[0] = 0x33;
    ok_keep = ok_keep && (kp[0] == 0x33);
    kp[0] = 0x5A;

    CHECK3(ok_guard, "map_fixed_guard_rejected",
           "MAP_FIXED [203fe000,20400000) → -EINVAL");
    CHECK3(ok_heap, "map_fixed_heap_rejected",
           "MAP_FIXED into heap reserve → -EINVAL");
    CHECK3(ok_elf, "map_fixed_elf_rejected",
           "MAP_FIXED into ELF envelope → -EINVAL");
    CHECK3(ok_keep, "map_fixed_reject_keeps_mapping",
           "preexisting mapping intact after rejects");

    /* 6. munmap / mprotect on the guard page rejected. */
    errno = 0;
    int r = munmap((void *)0x203ff000UL, 0x1000);
    int ok_mun = (r == -1) && (errno == EINVAL);
    errno = 0;
    r = mprotect((void *)0x203ff000UL, 0x1000, PROT_READ);
    int ok_mprot = (r == -1) && (errno == EINVAL);
    CHECK3(ok_mun, "munmap_guard_rejected",
           "munmap guard page → -EINVAL");
    CHECK3(ok_mprot, "mprotect_guard_rejected",
           "mprotect guard page → -EINVAL");

    /* 7. Plain mmap (no hint) must stay outside the whole
     * reserved window [0x400000, 0x20600000). */
    void *p = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                   MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    int ok_auto = (p != MAP_FAILED) &&
                  ((uint64_t)p >= 0x20600000UL) &&
                  ((uint64_t)p < 0xffff800000000000UL);
    CHECK3(ok_auto, "auto_mmap_outside_reserve",
           ok_auto ? "regular mmap landed above the reserve"
                   : "regular mmap inside reserve or failed");

    /* 8. Heap VMA still intact: brk grows, the new page is
     * writable, and it shrinks back. */
    int64_t cur = syscall(SYS_brk, 0, 0, 0);
    uint64_t base = ((uint64_t)cur + 0xFFF) & ~(uint64_t)0xFFF;
    int64_t grown = syscall(SYS_brk, base + 0x1000, 0, 0);
    int ok_heapvma = (grown == (int64_t)(base + 0x1000));
    if (ok_heapvma) {
        volatile unsigned char *hp = (volatile unsigned char *)base;
        hp[0x100] = 0xC3;
        ok_heapvma = (hp[0x100] == 0xC3);
    }
    syscall(SYS_brk, cur, 0, 0);
    CHECK3(ok_heapvma, "heap_vma_intact",
           "brk grow/write/read/shrink after rejected mmaps");

    /* 9. ELF envelope still intact: /proc/self/maps still lists
     * the image at 0x400000 and (with brk grown) a [heap] row. */
    int64_t cur2 = syscall(SYS_brk, 0, 0, 0);
    uint64_t base2 = ((uint64_t)cur2 + 0xFFF) & ~(uint64_t)0xFFF;
    syscall(SYS_brk, base2 + 0x1000, 0, 0);

    char buf[4096];
    int fd = open("/proc/self/maps", O_RDONLY);
    int ok_maps = 0;
    if (fd >= 0) {
        int n = (int)read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            int has_image = 0, has_heap = 0;
            char *q = buf;
            while (*q) {
                char *line = q;
                char *nl = strchr(q, '\n');
                if (nl) { *nl = '\0'; q = nl + 1; }
                else    { q = line + strlen(line); }
                unsigned long s64, e64;
                if (sscanf(line, "%lx-%lx", &s64, &e64) >= 1) {
                    if (s64 == image_base) has_image = 1;
                }
                if (strstr(line, "[heap]")) has_heap = 1;
            }
#if defined(__aarch64__)
            (void)has_image;
            ok_maps = has_heap;
#else
            ok_maps = has_image && has_heap;
#endif
        }
    }
    syscall(SYS_brk, cur2, 0, 0);
    CHECK3(ok_maps, "envelope_and_heap_in_maps",
           "/proc/self/maps lists image at 0x400000 + [heap]");
}


// ── 51: fork brk-grown page isolation (Task 6) ───────────────
// Parent grows brk by 2 pages, writes its own magic bytes to each,
// forks.  Child writes DIFFERENT bytes to the SAME addresses (which
// must COW-privatize), then writes back the parent bytes via a
// pipe and exits.  Parent reads the pipe and verifies its OWN bytes
// were unchanged (no shared phys between parent and child after
// the COW write).  Asserts:
//   - Parent's heap bytes are unchanged after child COW writes
//   - Child sees a different heap (writes don't leak into parent)
//   - The two processes have independent mappings
void test_fork_brk_isolation(void)
{
    /* Stage 1: grow brk by 2 pages and put parent-magic bytes in them. */
    int64_t cur_brk = syscall(SYS_brk, 0, 0, 0);
    if (cur_brk <= 0) {
        FAIL("fork_brk_isolation", "brk query failed rc=%ld", (long)cur_brk);
        return;
    }
    uint64_t base = ((uint64_t)cur_brk + 0xFFF) & ~(uint64_t)0xFFF;
    int64_t grown = syscall(SYS_brk, base + 0x2000, 0, 0);
    if (grown != (int64_t)(base + 0x2000)) {
        FAIL("fork_brk_isolation", "brk grow failed rc=%ld", (long)grown);
        return;
    }
    volatile unsigned char *p0 = (volatile unsigned char *)(uintptr_t)base;
    volatile unsigned char *p1 = (volatile unsigned char *)(uintptr_t)(base + 0x1000);
    p0[0] = 0xA0; p0[1] = 0xA1; p0[0xFF] = 0xAF;
    p1[0] = 0xB0; p1[1] = 0xB1; p1[0xFF] = 0xBF;

    /* Stage 2: a pipe so the child can signal its COW-write result
     * back to the parent without the child needing to printk. */
    int pipefd[2];
    if (pipe(pipefd) < 0) {
        FAIL("fork_brk_isolation", "pipe failed errno=%d", errno);
        syscall(SYS_brk, cur_brk, 0, 0);
        return;
    }

    int64_t pid = fork();
    if (pid < 0) {
        FAIL("fork_brk_isolation", "fork failed");
        close(pipefd[0]); close(pipefd[1]);
        syscall(SYS_brk, cur_brk, 0, 0);
        return;
    }

    if (pid == 0) {
        /* Child: close read end, write the COW-privatized bytes
         * (must be ours now — child wrote its own magic), and exit. */
        close(pipefd[0]);
        /* COW writes — these must trigger the COW fault on VMA-present
         * writable pages.  Brief: "writable VMA leaves use COW as today"
         * — the child's write must NOT corrupt the parent's bytes. */
        p0[0] = 0xC0; p0[0xFF] = 0xCF;
        p1[0] = 0xD0; p1[0xFF] = 0xDF;
        /* Sanity: child sees its own writes. */
        unsigned char csig[4];
        csig[0] = p0[0]; csig[1] = p0[0xFF];
        csig[2] = p1[0]; csig[3] = p1[0xFF];
        write(pipefd[1], csig, 4);
        close(pipefd[1]);
        _exit(0);
    }

    /* Parent: read the child's 4 signature bytes. */
    close(pipefd[1]);
    unsigned char csig[4] = {0, 0, 0, 0};
    int64_t got_n = read(pipefd[0], csig, 4);
    close(pipefd[0]);
    int status = 0;
    int64_t w = waitpid(pid, &status, 0);

    int ok_child = (w == pid) && (status == 0) && (got_n == 4)
                && (csig[0] == 0xC0) && (csig[1] == 0xCF)
                && (csig[2] == 0xD0) && (csig[3] == 0xDF);
    int ok_parent = (p0[0] == 0xA0) && (p0[1] == 0xA1) && (p0[0xFF] == 0xAF)
                 && (p1[0] == 0xB0) && (p1[1] == 0xB1) && (p1[0xFF] == 0xBF);
    CHECK3(ok_child, "fork_brk_child_writes",
           "child's COW writes produced its own bytes");
    CHECK3(ok_parent, "fork_brk_parent_unchanged",
           "parent's heap bytes intact after child COW writes");

    syscall(SYS_brk, cur_brk, 0, 0);
}


// ── 52: fork of writable mmaps preserves COW isolation (Task 6) ─
// Parent mmaps two writable pages, writes its own bytes, forks.
// Child COW-writes its own bytes.  Parent's bytes must be unchanged
// after the child exits.  Validates the "writable VMA leaves use
// COW" contract on the mmap path (not just the heap path).
void test_fork_mmap_cow_isolation(void)
{
    /* Stage 1: two writable mmaps. */
    void *m0 = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                    MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    void *m1 = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                    MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (m0 == MAP_FAILED || m1 == MAP_FAILED) {
        FAIL("fork_mmap_cow", "mmap failed");
        if (m0 != MAP_FAILED) munmap(m0, 0x1000);
        if (m1 != MAP_FAILED) munmap(m1, 0x1000);
        return;
    }
    volatile unsigned char *p0 = (volatile unsigned char *)m0;
    volatile unsigned char *p1 = (volatile unsigned char *)m1;
    p0[0] = 0x10; p0[0xFF] = 0x1F;
    p1[0] = 0x20; p1[0xFF] = 0x2F;

    int pipefd[2];
    if (pipe(pipefd) < 0) {
        FAIL("fork_mmap_cow", "pipe failed errno=%d", errno);
        munmap(m0, 0x1000); munmap(m1, 0x1000);
        return;
    }

    int64_t pid = fork();
    if (pid < 0) {
        FAIL("fork_mmap_cow", "fork failed");
        close(pipefd[0]); close(pipefd[1]);
        munmap(m0, 0x1000); munmap(m1, 0x1000);
        return;
    }

    if (pid == 0) {
        close(pipefd[0]);
        /* COW-privatize via write. */
        p0[0] = 0x30; p0[0xFF] = 0x3F;
        p1[0] = 0x40; p1[0xFF] = 0x4F;
        unsigned char csig[4];
        csig[0] = p0[0]; csig[1] = p0[0xFF];
        csig[2] = p1[0]; csig[3] = p1[0xFF];
        write(pipefd[1], csig, 4);
        close(pipefd[1]);
        _exit(0);
    }

    close(pipefd[1]);
    unsigned char csig[4] = {0, 0, 0, 0};
    int64_t got_n = read(pipefd[0], csig, 4);
    close(pipefd[0]);
    int status = 0;
    int64_t w = waitpid(pid, &status, 0);

    int ok_child = (w == pid) && (status == 0) && (got_n == 4)
                && (csig[0] == 0x30) && (csig[1] == 0x3F)
                && (csig[2] == 0x40) && (csig[3] == 0x4F);
    int ok_parent = (p0[0] == 0x10) && (p0[0xFF] == 0x1F)
                 && (p1[0] == 0x20) && (p1[0xFF] == 0x2F);
    CHECK3(ok_child, "fork_mmap_child_writes",
           "child's COW writes on mmap pages produced its own bytes");
    CHECK3(ok_parent, "fork_mmap_parent_unchanged",
           "parent's mmap bytes intact after child COW writes");

    munmap(m0, 0x1000);
    munmap(m1, 0x1000);
}

// ── mprotect 子区间 + COW 保留（2026-11-13 plan 任务 2）─────
// 三页 RW 匿名映射只预触中页。fork 后子进程把中页设为只读：
//   * getrandom 走内核代写路径，必须按 VMA 逻辑权限拒绝（EFAULT）；
//   * 左右两页（fork 时仍未驻留）的首次写入仍成功 —— 证明拆分没有
//     把邻居 VMA 一起改成只读；
//   * 中页 NONE -> RW 后再写，父进程仍看到 fork 前的字节 —— 证明
//     mprotect 保留 COW 引用，私有化延迟到第一次真正写入。
// 随后用四页文件映射验证拆分后的文件段偏移：保护第 2 页造成右段
// 起点前移，右段首次缺页读必须按页首 VA 计算文件偏移（页内 +37
// 读到原文件对应字节，而不是整体错位 37 字节）。
void test_mprotect_subrange_cow(void)
{
    /* ── A. 匿名三页：中页 COW 语义 ── */
    unsigned char *p = mmap(NULL, 0x3000, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        FAIL("mprotect_subrange", "setup mmap failed errno=%d", errno);
        return;
    }
    p[0x1000] = 0x5A;           /* 只预触中页 */

    int64_t pid = fork();
    if (pid < 0) {
        FAIL("mprotect_subrange", "fork failed errno=%d", errno);
        munmap(p, 0x3000);
        return;
    }
    if (pid == 0) {
        /* 子进程：错误路径直接 _exit，父进程只等状态，不读管道。 */
        if (mprotect(p + 0x1000, 0x1000, PROT_READ) != 0)
            _exit(10);
        errno = 0;
        ssize_t g = getrandom(p + 0x1000, 1, 0);
        if (g != -1 || errno != EFAULT)
            _exit(11);
        /* 左右页在 fork 时未驻留；首次写入必须仍然成功。 */
        p[0] = 0x4C;
        p[0x2000] = 0x52;
        if (p[0] != 0x4C || p[0x2000] != 0x52)
            _exit(12);
        /* 中页 NONE -> RW 后写入：COW 必须在首次写时私有化。 */
        if (mprotect(p + 0x1000, 0x1000, PROT_NONE) != 0)
            _exit(13);
        if (mprotect(p + 0x1000, 0x1000,
                     PROT_READ | PROT_WRITE) != 0)
            _exit(14);
        p[0x1000] = 0xC7;
        if (p[0x1000] != 0xC7)
            _exit(15);
        _exit(0);
    }

    int st = 0;
    int64_t waited = waitpid(pid, &st, 0);
    CHECKF(waited == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
           "mprotect_subrange_child", "pid=%ld waited=%ld status=%#x",
           "want waited==pid && WIFEXITED&&0, pid=%ld waited=%ld status=%#x",
           (long)pid, (long)waited, st);

    /* 父进程保持映射，等子进程退出后再读。 */
    CHECKF(p[0x1000] == 0x5A, "mprotect_subrange_parent_mid",
           "parent middle byte=%#x", "want 0x5a, got %#x", p[0x1000]);
    /* 左右页父进程从未写过：应为按需零页，而不是子进程的字节。 */
    CHECKF(p[0] == 0 && p[0x2000] == 0,
           "mprotect_subrange_parent_absent",
           "parent absent pages zero", "got left=%#x right=%#x",
           p[0], p[0x2000]);
    CHECK3(munmap(p, 0x3000) == 0, "mprotect_subrange_release",
           "anon range released");

    /* ── B. 四页文件：拆分后右段首次读 +37 ── */
    const char *path = "/tmp/t_mprot_range";
    unlink(path);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) {
        FAIL("mprotect_file", "create file failed errno=%d", errno);
        return;
    }
    unsigned char page[4096];
    int wrote = 1;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4096; j++)
            page[j] = (unsigned char)(i * 64 + (j & 0x3F));
        if (write(fd, page, 4096) != 4096) {
            wrote = 0;
            break;
        }
    }
    close(fd);
    if (!wrote) {
        FAIL("mprotect_file", "write file failed");
        unlink(path);
        return;
    }

    fd = open(path, O_RDONLY);
    if (fd < 0) {
        FAIL("mprotect_file", "re-open file failed errno=%d", errno);
        unlink(path);
        return;
    }
    unsigned char *f = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE, fd, 0);
    close(fd);
    if (f == MAP_FAILED) {
        FAIL("mprotect_file", "file mmap failed errno=%d", errno);
        unlink(path);
        return;
    }

    /* 保护第 2 页：左段 [p0,p1) 保持 pgoff 0，右段 [p2,p4) 变 pgoff 2。 */
    int ok_split = (mprotect(f + 0x1000, 0x1000, PROT_READ) == 0);
    CHECK3(ok_split, "mprotect_file_split",
           "middle page split off and set read-only");

    /* 右段首次读：页 3、页内 +37。拆分后 vm_start=p2，pgoff=2；
     * 只有在缺页路径按页首 VA 计算偏移时才读到原文件 0x3000+37。 */
    unsigned char got_right = f[0x3000 + 37];
    unsigned char want_right = (unsigned char)(3 * 64 + (37 & 0x3F));
    CHECKF(got_right == want_right, "mprotect_file_right_offset",
           "right segment byte=%#x", "want %#x, got %#x (page shifted?)",
           want_right, got_right);

    /* 左段同样保持原偏移。 */
    unsigned char got_left = f[37];
    unsigned char want_left = (unsigned char)(37 & 0x3F);
    CHECKF(got_left == want_left, "mprotect_file_left_offset",
           "left segment byte=%#x", "want %#x, got %#x",
           want_left, got_left);

    CHECK3(munmap(f, 0x4000) == 0, "mprotect_file_release",
           "file range released");
    unlink(path);
}

// ── munmap hole + MAP_FIXED replace（2026-11-13 munmap plan 任务 1）──
// 四页文件映射中间挖洞后，右段必须从原文件页继续读取（拆分后的
// vm_pgoff 递增）。随后用匿名 MAP_FIXED 替换中页：返回请求地址、
// 新页可用、左右两段原文件数据不变。
void test_fixed_file_replace(void)
{
    const char *path = "/tmp/t_fixed_replace";
    unlink(path);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) {
        FAIL("fixed_file_replace", "create file failed errno=%d", errno);
        return;
    }
    unsigned char page[4096];
    int wrote = 1;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4096; j++)
            page[j] = (unsigned char)(i * 64 + (j & 0x3F));
        if (write(fd, page, 4096) != 4096) {
            wrote = 0;
            break;
        }
    }
    close(fd);
    if (!wrote) {
        FAIL("fixed_file_replace", "write file failed");
        unlink(path);
        return;
    }

    fd = open(path, O_RDONLY);
    if (fd < 0) {
        FAIL("fixed_file_replace", "re-open file failed errno=%d", errno);
        unlink(path);
        return;
    }
    unsigned char *f = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE, fd, 0);
    close(fd);
    if (f == MAP_FAILED) {
        FAIL("fixed_file_replace", "file mmap failed errno=%d", errno);
        unlink(path);
        return;
    }

    /* 中间挖洞：右段起点前移，pgoff 必须跟着递增。 */
    errno = 0;
    int ok_unmap = (munmap(f + 0x1000, 0x1000) == 0);
    CHECKF(ok_unmap, "fixed_file_hole", "hole at page 1",
           "munmap failed errno=%d", errno);

    /* 右段首次读：页 3、页内 +37。 */
    unsigned char got_right = f[0x3000 + 37];
    unsigned char want_right = (unsigned char)(3 * 64 + (37 & 0x3F));
    CHECKF(got_right == want_right, "fixed_file_right_after_hole",
           "right segment byte=%#x", "want %#x, got %#x (stale pgoff?)",
           want_right, got_right);
    unsigned char got_left = f[37];
    unsigned char want_left = (unsigned char)(37 & 0x3F);
    CHECKF(got_left == want_left, "fixed_file_left_after_hole",
           "left segment byte=%#x", "want %#x, got %#x",
           want_left, got_left);

    /* MAP_FIXED 匿名中页替换：必须返回请求地址并可用。 */
    errno = 0;
    void *r = mmap(f + 0x1000, 0x1000, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    CHECKF(r == (void *)(f + 0x1000), "fixed_file_replace_va",
           "MAP_FIXED returned requested VA",
           "want %p, got %p errno=%d", (void *)(f + 0x1000), r, errno);
    if (r == (void *)(f + 0x1000)) {
        unsigned char *m = (unsigned char *)r;
        m[0] = 0xAB;
        m[4095] = 0xCD;
        CHECKF(m[0] == 0xAB && m[4095] == 0xCD,
               "fixed_file_replace_writable",
               "replacement page writable",
               "sentinel readback %#x/%#x", m[0], m[4095]);
    }

    /* 两端的原文件数据保持不变。 */
    CHECKF(f[37] == want_left && f[0x3000 + 37] == want_right,
           "fixed_file_neighbours_intact",
           "left/right file data intact",
           "left=%#x right=%#x", f[37], f[0x3000 + 37]);

    CHECK3(munmap(f, 0x4000) == 0, "fixed_file_release",
           "file range released (hole + replacement VMA)");
    unlink(path);
}

// ── framebuffer MAP_FIXED 替换（2026-11-13 munmap plan 任务 2）──
// 哨兵匿名区间的中页先被只读设备映射替换：私有映射必须被拒绝且
// 三个哨兵保持；共享只读替换返回请求 VA、设备页可读、两端哨兵
// 保持。设备部分在 fork 子进程中执行，父进程只检查退出状态。
void test_fb_fixed_replace(void)
{
    unsigned char *p = mmap(NULL, 0x3000, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        FAIL("fb_fixed_replace", "setup mmap failed errno=%d", errno);
        return;
    }
    p[0] = 0x11;
    p[0x1000] = 0x22;
    p[0x2000] = 0x33;

    int64_t pid = fork();
    if (pid == 0) {
        int fd = open("/dev/fb", O_RDONLY);
        if (fd < 0)
            _exit(20);

        /* Private MAP_FIXED must be rejected and leave all sentinels. */
        errno = 0;
        void *bad = mmap(p + 0x1000, 0x1000, PROT_READ,
                         MAP_FIXED | MAP_PRIVATE, fd, 0);
        if (bad != MAP_FAILED || errno != EINVAL)
            _exit(21);
        if (p[0] != 0x11 || p[0x1000] != 0x22 || p[0x2000] != 0x33)
            _exit(22);

        /* Shared read-only replacement of the middle page. */
        errno = 0;
        void *m = mmap(p + 0x1000, 0x1000, PROT_READ,
                       MAP_FIXED | MAP_SHARED, fd, 0);
        if (m != (void *)(p + 0x1000))
            _exit(23);
        volatile unsigned char dev_byte =
            ((volatile unsigned char *)m)[0];
        (void)dev_byte;
        if (p[0] != 0x11 || p[0x2000] != 0x33)
            _exit(24);

        if (munmap(p + 0x1000, 0x1000) != 0)
            _exit(25);
        close(fd);
        _exit(0);
    }
    if (pid < 0) {
        FAIL("fb_fixed_replace", "fork failed errno=%d", errno);
        munmap(p, 0x3000);
        return;
    }

    int st = 0;
    int64_t waited = waitpid(pid, &st, 0);
    CHECKF(waited == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
           "fb_fixed_replace_child", "pid=%ld waited=%ld status=%#x",
           "want awaited==pid && WIFEXITED&&0, pid=%ld waited=%ld status=%#x",
           (long)pid, (long)waited, st);
    CHECK3(munmap(p, 0x3000) == 0, "fb_fixed_replace_release",
           "sentinel range released");
}

static unsigned char cow_elf_output[4096] __attribute__((aligned(4096)));


// Read exactly `want` bytes from `fd` into `buf`, looping over short reads.
//
// A single read() may deliver fewer bytes than requested even when the
// sender will deliver more: a TTY hands over whatever has arrived so far,
// and the kernel pushes the four handshake bytes into the TTY one at a
// time (the producer wakes the reader per byte), so a reader running on
// another CPU can observe the input ring after the first push only.
//
// Consuming part of a payload is not merely a short read — the remainder
// stays in the input buffer and shifts EVERY later payload by the
// leftover count, so the reader must consume exactly `want` bytes.
//
// The first byte still lands in `buf` through the FIRST read, so the
// "kernel output is the first write to the child's COW buffer" invariant
// this case pins is unchanged.
//
// Returns the number of bytes consumed and stores the number of read()
// calls in *reads_out (NULL to skip).
static ssize_t cow_read_full(int fd, unsigned char *buf, size_t want, int *reads_out)
{
    size_t got = 0;
    int calls = 0;
    while (got < want) {
        ssize_t n = read(fd, buf + got, want - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        calls++;
        if (n == 0) break;          // EOF: fewer bytes than wanted
        got += (size_t)n;
    }
    if (reads_out) *reads_out = calls;
    return (ssize_t)got;
}


// Kernel output must be the first write to the child's shared COW buffer.
// Cover heap, anonymous/file mmap and ELF globals through all output paths.
void test_cow_kernel_outputs(void)
{
    const unsigned char payload[4] = {'C', 'O', 'W', '!'};
    const unsigned char elf_magic[4] = {0x7f, 'E', 'L', 'F'};
    for (int region = 0; region < 4; ++region) {
        for (int path = 0; path < 5; ++path) {
            int fd = -1, mapfd = -1, pipes[2] = {-1, -1}, gate[2] = {-1, -1};
            unsigned char *buf = NULL;
            if (region == 0) buf = malloc(4096);
            else if (region == 3) buf = cow_elf_output;
            else {
                if (region == 2) mapfd = open("/bin/spin", O_RDONLY);
                buf = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | (region == 1 ? MAP_ANONYMOUS : 0),
                           mapfd, 0);
                if (buf == MAP_FAILED) buf = NULL;
            }
            if (!buf) { FAIL("cow_output", "buffer allocation failed"); return; }
            memset(buf, 0x55, 64); // populate the page before fork
            if (path == 0) fd = open("/bin/spin", O_RDONLY);
            if (path == 1) {
                if (pipe(pipes) == 0 && write(pipes[1], payload, 4) == 4)
                    fd = pipes[0];
            }
            if (path == 2) {
                fd = open("/dev/tty0", O_RDONLY);
                struct termios raw = {0};
                if (fd >= 0) {
                    (void)ioctl(fd, TCGETS, &raw);
                    raw.c_lflag = ISIG;
                    if (ioctl(fd, TCSETS, &raw) < 0) {
                        close(fd); fd = -1;
                    }
                }
            }
            if (path == 4) {
                // Piecewise delivery: the parent writes the first byte
                // before the fork and the remaining three only after the
                // child announced that it is about to read.  The payload
                // therefore spans more than one read() — the deterministic
                // twin of the TTY short-read race, and the regression
                // that fails if cow_read_full stops looping.
                if (pipe(pipes) == 0 && pipe(gate) == 0 &&
                    write(pipes[1], payload, 1) == 1)
                    fd = pipes[0];
            }
            int64_t pid = (path == 3 || fd >= 0) ? fork() : -1;
            if (pid == 0) {
                ssize_t n;
                int reads = 0;
                if (path == 3) n = getrandom(buf, 64, 0);
                else {
                    if (path == 2) {
                        /* Let parent's fork() return log flush on SMP before
                         * emitting the serial handshake token. */
                        struct timespec ts = {0, 10000000};
                        nanosleep(&ts, NULL);
                        char ready[40];
                        int len = snprintf(ready, sizeof(ready),
                                           "[COW TTY READY %d]\n", region);
                        write(1, ready, (size_t)len);
                    }
                    if (path == 4) {
                        // Tell the parent we are about to read, so it can
                        // deliver the rest of the payload only after our
                        // first read has already taken the first byte.
                        write(gate[1], "g", 1);
                    }
                    n = cow_read_full(fd, buf, 4, &reads);
                }
                if (n != (path == 3 ? 64 : 4)) {
                    printf("[COW OUTPUT] region=%d path=%d read=%ld errno=%d reads=%d\n",
                           region, path, (long)n, errno, reads);
                    _exit(2);
                }
                if (path != 3 && memcmp(buf, path == 0 ? elf_magic : payload, 4))
                    _exit(3);
                if (path == 3) {
                    int changed = 0;
                    for (int i = 0; i < 64; ++i) changed |= buf[i] != 0x55;
                    if (!changed) _exit(4);
                }
                _exit(0);
            }
            if (pid > 0 && path == 4) {
                // Wait (bounded) for the child's "about to read" signal,
                // then deliver the remaining three bytes.  The short
                // delay keeps the pipe at one byte while the child's
                // first read runs, so the payload arrives in two pieces.
                // The bounded wait means a lost signal cannot hang the
                // case: the bytes are delivered either way.
                struct pollfd pfd = {gate[0], POLLIN, 0};
                if (poll(&pfd, 1, 1000) > 0) {
                    char g;
                    read(gate[0], &g, 1);
                    struct timespec ts = {0, 20 * 1000 * 1000};  // 20 ms
                    nanosleep(&ts, NULL);
                }
                write(pipes[1], payload + 1, 3);
            }
            int status = -1;
            int64_t waited = pid > 0 ? waitpid(pid, &status, 0) : -1;
            int intact = 1;
            for (int i = 0; i < 64; ++i) intact &= buf[i] == 0x55;
            char name[64];
            snprintf(name, sizeof(name), "cow_output_r%d_p%d_child", region, path);
            CHECK3(pid > 0 && waited == pid && status == 0, name,
                   "kernel output privatized child's untouched COW buffer");
            snprintf(name, sizeof(name), "cow_output_r%d_p%d_parent", region, path);
            CHECK3(intact, name, "parent's entire buffer remains unchanged");
            if (pipes[0] >= 0) { close(pipes[0]); close(pipes[1]); }
            else if (fd >= 0) close(fd);
            if (gate[0] >= 0) { close(gate[0]); close(gate[1]); }
            if (mapfd >= 0) close(mapfd);
            if (region == 0) free(buf);
            else if (region != 3) munmap(buf, 4096);
        }
    }
}


// ── mmap execute protection (PTE permissions plan Task 2) ──
// x86 leaf permissions must match the logical VMA permissions:
//   RW pages are NX (fetch → SIGSEGV), RX pages reject writes
//   (first write → SIGSEGV), explicit RWX stays executable.
// Both resident leaves and first-fault (demand) paths are covered:
// the file-backed cases fault on a leaf that was never touched, so
// the #PF handler must reject the unauthorized access BEFORE it
// allocates.  The stack case pins the real 2 MiB stack leaf NX.
static const unsigned char exec_probe_code[] = {
    0xB8, 0x2A, 0x00, 0x00, 0x00,       /* mov $42, %eax */
    0xC3,                               /* ret           */
};
#define EXEC_PROBE_RET 42

typedef int (*exec_probe_fn)(void);

/* Fork a child that runs `probe` and _exits with its return value.
 * The parent checks the child's wait status.  If the access is
 * rejected the child dies of SIGSEGV; if it executes, the child
 * exits with EXEC_PROBE_RET (or whatever the bytes evaluate to). */
static void exec_probe_fork_wait(exec_probe_fn probe, const char *name,
                                 int want_signal)
{
    int64_t pid = fork();
    if (pid < 0) {
        FAIL("%s: fork failed errno=%d", name, errno);
        return;
    }
    if (pid == 0)
        _exit(probe());

    int st = 0;
    int64_t waited = waitpid(pid, &st, 0);
    if (waited != pid) {
        FAIL("%s: waitpid=%ld", name, (long)waited);
        return;
    }
    if (want_signal) {
        CHECKF(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV, name,
               "status=%#x", "want SIGSEGV, got status=%#x (exit=%d)",
               st, WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    } else {
        CHECKF(WIFEXITED(st) && WEXITSTATUS(st) == EXEC_PROBE_RET, name,
               "status=%#x", "want exit 42, got status=%#x", st);
    }
}

void test_mmap_execute_protection(void)
{
    /* ── A. Resident RW anon leaf: fetch must be NX → SIGSEGV ── */
    unsigned char *p = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        FAIL("mmap_exec_protection", "anon mmap failed errno=%d", errno);
        return;
    }
    memcpy(p, exec_probe_code, sizeof(exec_probe_code));
    exec_probe_fork_wait((exec_probe_fn)p, "mmap_exec_rw_fetch_sigsegv", 1);

    /* ── B. Same leaf switched to RX: parent executes → 42,
     *       child writes the same page → SIGSEGV ── */
    if (mprotect(p, 0x1000, PROT_READ | PROT_EXEC) != 0) {
        FAIL("mmap_exec_protection", "mprotect RX failed errno=%d", errno);
        munmap(p, 0x1000);
        return;
    }
    int ret = ((exec_probe_fn)p)();
    CHECK3(ret == EXEC_PROBE_RET, "mmap_exec_rx_parent_exec",
           "parent executed RX page");
    /* The child WRITES the RX page — a write fault, not a fetch. */
    {
        int64_t pid = fork();
        if (pid == 0) {
            p[0] = 0x90;                /* first write to the RX leaf */
            _exit(0);
        }
        int st = 0;
        int64_t waited = waitpid(pid, &st, 0);
        CHECKF(waited == pid && WIFSIGNALED(st) &&
               WTERMSIG(st) == SIGSEGV, "mmap_exec_rx_write_sigsegv",
               "status=%#x", "want SIGSEGV on RX write, got status=%#x "
               "(exit=%d)", st, WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    }

    /* ── C. Explicit RWX stays executable ── */
    if (mprotect(p, 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        FAIL("mmap_exec_protection", "mprotect RWX failed errno=%d", errno);
        munmap(p, 0x1000);
        return;
    }
    ret = ((exec_probe_fn)p)();
    CHECK3(ret == EXEC_PROBE_RET, "mmap_exec_rwx_parent_exec",
           "parent executed RWX page");
    CHECK3(munmap(p, 0x1000) == 0, "mmap_exec_release", "anon released");

    /* ── D. File-backed RX, never-resident leaf: first write →
     *       SIGSEGV before the page is even allocated ── */
    const char *path = "/tmp/t_exec_probe";
    unlink(path);
    int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (fd < 0) {
        FAIL("mmap_exec_protection", "create probe file failed");
        return;
    }
    if (write(fd, exec_probe_code, sizeof(exec_probe_code))
        != (int64_t)sizeof(exec_probe_code)) {
        FAIL("mmap_exec_protection", "write probe file failed");
        close(fd);
        unlink(path);
        return;
    }

    unsigned char *rx = mmap(NULL, 0x1000, PROT_READ | PROT_EXEC,
                             MAP_PRIVATE, fd, 0);
    if (rx == MAP_FAILED) {
        FAIL("mmap_exec_protection", "file RX mmap failed errno=%d", errno);
        close(fd);
        unlink(path);
        return;
    }
    /* RX file page first write: the child write-faults on an absent
     * leaf — the handler must refuse before allocation. */
    {
        int64_t pid = fork();
        if (pid == 0) {
            rx[0] = 0x90;               /* first write, leaf not resident */
            _exit(0);
        }
        int st = 0;
        int64_t waited = waitpid(pid, &st, 0);
        CHECKF(waited == pid && WIFSIGNALED(st) &&
               WTERMSIG(st) == SIGSEGV, "mmap_exec_file_rx_first_write",
               "status=%#x", "want SIGSEGV on first RX write, got %#x", st);
    }

    /* ── E. File-backed RW, never-resident leaf: first fetch →
     *       SIGSEGV.  The page content is real code, so only the
     *       NX policy (not the bytes) decides the outcome. ── */
    unsigned char *rw = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE, fd, 0);
    if (rw == MAP_FAILED) {
        FAIL("mmap_exec_protection", "file RW mmap failed errno=%d", errno);
        munmap(rx, 0x1000);
        close(fd);
        unlink(path);
        return;
    }
    exec_probe_fork_wait((exec_probe_fn)rw, "mmap_exec_file_rw_fetch_sigsegv",
                         1);

    munmap(rx, 0x1000);
    munmap(rw, 0x1000);
    close(fd);
    unlink(path);

    /* ── F. Real 2 MiB stack leaf: code on the stack never executes ── */
    unsigned char stack_code[16];
    memcpy(stack_code, exec_probe_code, sizeof(exec_probe_code));
    exec_probe_fork_wait((exec_probe_fn)stack_code,
                         "mmap_exec_stack_fetch_sigsegv", 1);
}

#define ASLR_RND_BASE 0x0000400000000000UL
#define ASLR_RND_END  0x0000410000000000UL
#if defined(__aarch64__)
/* AArch64 randomizes the stack base at 4 KiB granularity over a 256 MiB
 * window (16 bits << 12): 65536 slots.  Measuring uniqueness at 2 MiB
 * would collapse 512 slots into one bucket and leave only 128 buckets,
 * making the 10-probe >= 8 unique assertion flaky. */
#define ASLR_STACK_RND_BASE 0x20400000UL
#define ASLR_STACK_RND_END  0x30400000UL
#define ASLR_STACK_ALIGN    0x1000UL
#else
/* x86_64 randomizes 2 MiB PMD-aligned stack bases over a 128 GiB window
 * (16 bits << 21): 65536 slots. */
#define ASLR_STACK_RND_BASE 0x20400000UL
#define ASLR_STACK_RND_END  0x2020400000UL
#define ASLR_STACK_ALIGN    0x200000UL
#endif

static int aslr_in_window(uint64_t addr)
{
    return (addr & 0xFFFUL) == 0 && addr >= ASLR_RND_BASE && addr < ASLR_RND_END;
}

static int aslr_stack_in_window(uint64_t sp)
{
    uint64_t base = sp & ~(ASLR_STACK_ALIGN - 1UL);
#if defined(__aarch64__)
    /* The AArch64 product stack grows UP from the randomized base for
     * 2 MiB, so an SP near the top of a stack whose base sits in the last
     * 2 MiB of the randomization window legitimately lies above
     * ASLR_STACK_RND_END. */
    return base >= ASLR_STACK_RND_BASE &&
           base < ASLR_STACK_RND_END + 0x200000UL;
#else
    return base >= ASLR_STACK_RND_BASE && base < ASLR_STACK_RND_END;
#endif
}

void test_aslr_mmap_exec_randomized(void)
{
    uint64_t addrs[10];
    int unique = 0;
    char *argv[] = { (char *)"aslr-probe", NULL };

    for (int i = 0; i < 10; i++) {
        char buf[128];
        int st = 0;
        int n = exec_capture_argv("/bin/systest", argv, buf, sizeof(buf), &st);
        uint64_t addr = 0;
        if (n <= 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0 ||
            parse_hex16_line(buf, "MMAP", &addr) != 0) {
            FAIL("aslr_mmap_exec_randomized",
                 "iter %d probe failed n=%d st=%#x buf='%s'", i, n, st, buf);
            return;
        }
        if (!aslr_in_window(addr) || addr == 0x40000000UL) {
            FAIL("aslr_mmap_exec_randomized",
                 "iter %d addr %016lx out of ASLR window", i, (unsigned long)addr);
            return;
        }
        addrs[i] = addr;
        int seen = 0;
        for (int j = 0; j < i; j++) {
            if (addrs[j] == addr) {
                seen = 1;
                break;
            }
        }
        if (!seen)
            unique++;
    }

    CHECKF(unique >= 9, "aslr_mmap_exec_randomized",
           "unique=%d/10", "expected >=9 unique addresses, got %d/10", unique);
}

void test_aslr_mmap_fork_inherit(void)
{
    volatile unsigned char *p0 = (volatile unsigned char *)mmap(
        NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p0 == MAP_FAILED || !aslr_in_window((uint64_t)(uintptr_t)p0)) {
        FAIL("aslr_mmap_fork_inherit", "initial mmap failed or out of window: %p", (void *)p0);
        if (p0 != MAP_FAILED) munmap((void *)p0, 4096);
        return;
    }
    p0[0] = 0x5A;

    int fds[2];
    if (pipe(fds) < 0) {
        FAIL("aslr_mmap_fork_inherit", "pipe failed errno=%d", errno);
        munmap((void *)p0, 4096);
        return;
    }

    int64_t pid = fork();
    if (pid < 0) {
        FAIL("aslr_mmap_fork_inherit", "fork failed errno=%d", errno);
        close(fds[0]);
        close(fds[1]);
        munmap((void *)p0, 4096);
        return;
    }

    if (pid == 0) {
        close(fds[0]);
        if (p0[0] != 0x5A) {
            close(fds[1]);
            _exit(2);
        }
        p0[0] = 0xC3; /* COW write */
        void *c1 = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        uint64_t c1_val = (c1 == MAP_FAILED) ? 0 : (uint64_t)(uintptr_t)c1;
        write(fds[1], &c1_val, sizeof(c1_val));
        close(fds[1]);
        _exit(c1 == MAP_FAILED ? 3 : 0);
    }

    close(fds[1]);
    void *p1 = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint64_t c1_val = 0;
    ssize_t r = read(fds[0], &c1_val, sizeof(c1_val));
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);

    int ok_fork = (r == (ssize_t)sizeof(c1_val)) && WIFEXITED(st) &&
                  WEXITSTATUS(st) == 0 && p1 != MAP_FAILED &&
                  p0[0] == 0x5A && c1_val == (uint64_t)(uintptr_t)p1;
    CHECKF(ok_fork, "aslr_mmap_fork_inherit_layout",
           "c1=p1=%016lx", "fork inherit mismatch c1=%016lx p1=%p p0[0]=%02x st=%#x",
           (unsigned long)c1_val, p1, p0[0], st);

    char buf[128];
    int est = 0;
    char *argv[] = { (char *)"aslr-probe", NULL };
    int en = exec_capture_argv("/bin/systest", argv, buf, sizeof(buf), &est);
    uint64_t e1 = 0;
    int ok_exec = (en > 0) && WIFEXITED(est) && WEXITSTATUS(est) == 0 &&
                  parse_hex16_line(buf, "MMAP", &e1) == 0 &&
                  aslr_in_window(e1) &&
                  e1 != (uint64_t)(uintptr_t)p0 &&
                  e1 != (uint64_t)(uintptr_t)p1;
    CHECKF(ok_exec, "aslr_mmap_fork_then_exec_rerandomized",
           "e1=%016lx", "post-fork exec probe failed e1=%016lx st=%#x",
           (unsigned long)e1, est);

    if (p1 != MAP_FAILED) munmap(p1, 4096);
    munmap((void *)p0, 4096);
}

void test_aslr_mmap_fixed_and_bounds(void)
{
    /* 1. MAP_FIXED at 0x40000000 */
    volatile unsigned char *low = (volatile unsigned char *)mmap(
        (void *)0x40000000UL, 4096, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    int ok_low = (low == (volatile unsigned char *)0x40000000UL);
    if (ok_low) {
        low[0] = 0x77;
        ok_low = (low[0] == 0x77) &&
                 (mprotect((void *)low, 4096, PROT_READ) == 0) &&
                 (munmap((void *)low, 4096) == 0);
    }
    CHECK3(ok_low, "aslr_fixed_low_40000000", "ok");

    /* 2. MAP_FIXED at 0x0 -> EINVAL */
    errno = 0;
    void *z = mmap((void *)0x0UL, 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    CHECKF(z == MAP_FAILED && errno == EINVAL, "aslr_fixed_zero_rejected",
           "EINVAL", "got z=%p errno=%d", z, errno);

    /* 3. Top valid canonical page 0x00007FFFFFFFE000 */
    void *top_va = (void *)0x00007FFFFFFFE000UL;
    volatile unsigned char *top = (volatile unsigned char *)mmap(
        top_va, 4096, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    int ok_top = (top == (volatile unsigned char *)top_va);
    if (ok_top) {
        top[0] = 0x55;
        ok_top = (top[0] == 0x55) &&
                 (mprotect(top_va, 4096, PROT_READ) == 0) &&
                 (munmap(top_va, 4096) == 0);
    }
    CHECK3(ok_top, "aslr_fixed_top_valid_page", "ok");

    /* 4. Top guard and non-canonical/out-of-range ceiling */
    void *bad_addrs[2] = {
#if defined(__aarch64__)
        (void *)0x0001000000000000UL,
        (void *)0x0001000000001000UL
#else
        (void *)0x00007FFFFFFFF000UL,
        (void *)0x0000800000000000UL
#endif
    };
    for (int i = 0; i < 2; i++) {
        errno = 0;
        void *r = mmap(bad_addrs[i], 4096, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
#if defined(__aarch64__)
        int ok_m = (r == MAP_FAILED && (errno == ENOMEM || errno == EINVAL));
#else
        int ok_m = (r == MAP_FAILED && errno == ENOMEM);
#endif
        errno = 0;
        int u = munmap(bad_addrs[i], 4096);
        int ok_u = (u == -1 && errno == EINVAL);
        errno = 0;
        int mp = mprotect(bad_addrs[i], 4096, PROT_READ);
        int ok_p = (mp == -1 && errno == EINVAL);
        CHECKF(ok_m && ok_u && ok_p, "aslr_ceiling_rejected",
               "idx=%d", "idx=%d mmap=%p/%d munmap=%d mprotect=%d",
               i, r, errno, u, mp);
    }

    /* 5. High 3-page mapping, /proc/self/maps check before split, then middle MAP_FIXED replace */
    unsigned char *q = (unsigned char *)mmap(
        NULL, 0x3000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (q == MAP_FAILED || !aslr_in_window((uint64_t)(uintptr_t)q)) {
        FAIL("aslr_high_3page_and_proc_maps", "3-page mmap failed: %p", (void *)q);
        if (q != MAP_FAILED) munmap(q, 0x3000);
        return;
    }

    char expected_range[48];
    snprintf(expected_range, sizeof(expected_range), "%012lx-%012lx",
             (unsigned long)(uintptr_t)q,
             (unsigned long)((uintptr_t)q + 0x3000UL));
    int maps_fd = open("/proc/self/maps", O_RDONLY);
    int found_maps = 0;
    if (maps_fd >= 0) {
        char maps_buf[4096];
        ssize_t mn = read(maps_fd, maps_buf, sizeof(maps_buf) - 1);
        close(maps_fd);
        if (mn > 0) {
            maps_buf[mn] = '\0';
            if (strstr(maps_buf, expected_range) != NULL)
                found_maps = 1;
        }
    }
    CHECKF(found_maps, "aslr_proc_self_maps_12hex",
           "%s", "missing '%s' in /proc/self/maps", expected_range);

    q[0] = 0x11;
    q[0x1000] = 0x22;
    q[0x2000] = 0x33;
    void *mid = mmap(q + 0x1000, 0x1000, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    int ok_split = (mid == q + 0x1000) && (q[0] == 0x11) &&
                   (q[0x1000] == 0x00) && (q[0x2000] == 0x33);
    CHECK3(ok_split, "aslr_high_fixed_subpage_replace", "ok");
    munmap(q, 0x3000);

    /* 6. Non-fixed huge request exceeding user VA limit returns MAP_FAILED / ENOMEM */
    errno = 0;
#if defined(__aarch64__)
    void *huge = mmap(NULL, 0x0000C80000000000UL, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#else
    void *huge = mmap(NULL, 0x0000400000000000UL, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    CHECKF(huge == MAP_FAILED && errno == ENOMEM, "aslr_64t_exhaustion_no_wrap",
           "ENOMEM", "got huge=%p errno=%d", huge, errno);
}

void test_aslr_stack_randomized(void)
{
    uint64_t bases[10];
    int unique = 0;
    char *argv[] = { (char *)"aslr-probe", NULL };

    for (int i = 0; i < 10; i++) {
        char buf[256];
        int st = 0;
        int n = exec_capture_argv("/bin/systest", argv, buf, sizeof(buf), &st);
        uint64_t sp = 0;
        const char *stack_line = (n > 0) ? strstr(buf, "STACK ") : NULL;
        if (n <= 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0 ||
            !stack_line || parse_hex16_line(stack_line, "STACK", &sp) != 0) {
            FAIL("aslr_stack_randomized",
                 "iter %d probe failed n=%d st=%#x buf='%s'", i, n, st, buf);
            return;
        }
        if (!aslr_stack_in_window(sp)) {
            FAIL("aslr_stack_randomized",
                 "iter %d sp=%016lx out of stack ASLR window", i, (unsigned long)sp);
            return;
        }
        uint64_t base = sp & ~(ASLR_STACK_ALIGN - 1UL);
        bases[i] = base;
        int seen = 0;
        for (int j = 0; j < i; j++) {
            if (bases[j] == base) {
                seen = 1;
                break;
            }
        }
        if (!seen)
            unique++;
    }

    CHECKF(unique >= 8, "aslr_stack_randomized",
           "unique=%d/10", "expected >=8 unique 2MiB stack bases, got %d/10", unique);

    /* fork() preserves parent's randomized stack base */
    volatile uint64_t parent_marker = 0;
    uint64_t parent_base = (uint64_t)(uintptr_t)&parent_marker & ~(ASLR_STACK_ALIGN - 1UL);
    int fds[2];
    if (pipe(fds) == 0) {
        int64_t pid = fork();
        if (pid == 0) {
            close(fds[0]);
            volatile uint64_t child_marker = 0;
            uint64_t child_base = (uint64_t)(uintptr_t)&child_marker & ~(ASLR_STACK_ALIGN - 1UL);
            write(fds[1], &child_base, sizeof(child_base));
            close(fds[1]);
            _exit(0);
        } else if (pid > 0) {
            close(fds[1]);
            uint64_t child_base = 0;
            ssize_t r = read(fds[0], &child_base, sizeof(child_base));
            close(fds[0]);
            int st = 0;
            waitpid(pid, &st, 0);
            CHECKF(r == (ssize_t)sizeof(child_base) && child_base == parent_base &&
                   aslr_stack_in_window(parent_base),
                   "aslr_stack_fork_inherit",
                   "parent=%016lx child=%016lx",
                   "mismatch parent=%016lx child=%016lx",
                   (unsigned long)parent_base, (unsigned long)child_base);
        }
    }
}

/* ── ASLR-B: Static PIE probe & acceptance ─────────────────── */
extern char _start[];

static int g_pie_obj_val = 0x13572468;
static int g_pie_cow_val = 0x11223344;
static int pie_reloc_fn(int x) { return x ^ 0x5A; }

static int *volatile g_pie_obj_ptr = &g_pie_obj_val;
static int (*volatile g_pie_fn_ptr)(int) = pie_reloc_fn;

void aslr_pie_probe(int argc, char **argv)
{
    if (argc < 1 || !argv || !argv[0] || strcmp(argv[0], "pie-probe") != 0)
        return;

    /* 1. Relocation checks: volatile object & function pointers */
    int reloc_ok = (g_pie_obj_ptr == &g_pie_obj_val) &&
                   (*g_pie_obj_ptr == 0x13572468) &&
                   (g_pie_fn_ptr(0x33) == (0x33 ^ 0x5A));
    *g_pie_obj_ptr = 0x24681357;
    reloc_ok = reloc_ok && (g_pie_obj_val == 0x24681357);

    /* 2. ELF header & PHDR checks at runtime image_base */
    const sys_elf64_ehdr_t *eh = NULL;
    uint64_t image_base = pie_image_base_from_auxv(&eh);
    int elf_ok = (image_base != 0) && (eh != NULL) &&
                 (eh->e_type == 3) &&
                 ((image_base & 0xFFFUL) == 0) &&
                 (image_base >= 0x00400000UL && image_base < 0x10400000UL);

    /* 3. auxv checks */
    int auxv_ok = 0;
    if (elf_ok) {
        unsigned long at_entry = getauxval(AT_ENTRY);
        unsigned long at_phent = getauxval(AT_PHENT);
        unsigned long at_phnum = getauxval(AT_PHNUM);
        unsigned long at_pagesz = getauxval(AT_PAGESZ);
        unsigned long at_plat = getauxval(AT_PLATFORM);
        unsigned long at_rand = getauxval(AT_RANDOM);
        unsigned long at_null = getauxval(AT_NULL);
        errno = 0;
        unsigned long at_base = getauxval(AT_BASE);
        int base_errno = errno;

        int rand_ok = 0;
        if (at_rand != 0) {
            const volatile uint8_t *rp = (const volatile uint8_t *)(uintptr_t)at_rand;
            uint8_t acc = 0;
            for (int i = 0; i < 16; i++)
                acc |= rp[i];
            rand_ok = (acc != 0);
        }

        auxv_ok = (at_entry == (unsigned long)(uintptr_t)_start) &&
                  (at_phent == sizeof(sys_elf64_phdr_t)) &&
                  (at_phnum == eh->e_phnum) &&
                  (at_pagesz == 4096UL) &&
                  (at_plat != 0 && strcmp((const char *)(uintptr_t)at_plat, "x86_64") == 0) &&
                  rand_ok &&
                  (at_null == 0) &&
                  (at_base == 0 && base_errno == 0);
    }

    /* 4. fork() image address parity & COW data isolation */
    int fork_ok = 0;
    int fds[2];
    if (pipe(fds) == 0) {
        int64_t pid = fork();
        if (pid == 0) {
            close(fds[0]);
            uint64_t c_base = pie_image_base_from_auxv(NULL);
            int ok_c = (c_base == image_base) &&
                       (g_pie_obj_ptr == &g_pie_obj_val) &&
                       (g_pie_cow_val == 0x11223344);
            g_pie_cow_val = (int)0xAABBCCDD;
            write(fds[1], &ok_c, sizeof(ok_c));
            close(fds[1]);
            _exit(ok_c ? 0 : 2);
        } else if (pid > 0) {
            close(fds[1]);
            int ok_c = 0;
            ssize_t r = read(fds[0], &ok_c, sizeof(ok_c));
            close(fds[0]);
            int st = 0;
            waitpid(pid, &st, 0);
            fork_ok = (r == (ssize_t)sizeof(ok_c)) && ok_c &&
                      WIFEXITED(st) && WEXITSTATUS(st) == 0 &&
                      (g_pie_cow_val == 0x11223344);
        } else {
            close(fds[0]);
            close(fds[1]);
        }
    }

    printf("PIE bias=%016lx entry=%016lx data=%016lx fn=%016lx ok=%d,%d,%d,%d\n",
           (unsigned long)image_base,
           (unsigned long)(uintptr_t)_start,
           (unsigned long)(uintptr_t)g_pie_obj_ptr,
           (unsigned long)(uintptr_t)g_pie_fn_ptr,
           reloc_ok, elf_ok, auxv_ok, fork_ok);
    fflush(stdout);
    _exit((reloc_ok && elf_ok && auxv_ok && fork_ok) ? 0 : 1);
}

void test_aslr_pie(void)
{
    uint64_t biases[8];
    int unique = 0;
    char *argv[] = { (char *)"pie-probe", NULL };

    for (int i = 0; i < 8; i++) {
        char buf[256];
        int st = 0;
        int n = exec_capture_argv("/bin/systest", argv, buf, sizeof(buf), &st);
        unsigned long bias = 0, entry = 0, data_p = 0, fn_p = 0;
        int r_ok = 0, e_ok = 0, a_ok = 0, f_ok = 0;
        const char *line = strstr(buf, "PIE ");
        if (n <= 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0 || !line ||
            sscanf(line, "PIE bias=%lx entry=%lx data=%lx fn=%lx ok=%d,%d,%d,%d",
                   &bias, &entry, &data_p, &fn_p, &r_ok, &e_ok, &a_ok, &f_ok) != 8 ||
            !r_ok || !e_ok || !a_ok || !f_ok ||
            (bias & 0xFFFUL) != 0 ||
            bias < 0x00400000UL || bias >= 0x10400000UL) {
            printf("aslr_pie_probe diag: iter=%d n=%d st=%#x buf='%s'\n", i, n, st, buf);
            FAIL("aslr_pie_probe",
                 "iter %d failed n=%d st=%#x buf='%s'", i, n, st, buf);
            return;
        }
        biases[i] = (uint64_t)bias;
        int seen = 0;
        for (int j = 0; j < i; j++) {
            if (biases[j] == biases[i]) {
                seen = 1;
                break;
            }
        }
        if (!seen)
            unique++;
    }

    CHECKF(unique >= 7, "aslr_pie_randomized",
           "unique=%d/8", "expected >=7 unique PIE biases, got %d/8", unique);

    /* Standalone ET_EXEC compatibility fixture (/bin/aslr_b_exec) */
    sys_elf64_ehdr_t eh;
    int efd = open("/bin/aslr_b_exec", O_RDONLY);
    int is_et_exec = 0;
    if (efd >= 0) {
        if (read(efd, &eh, sizeof(eh)) == (ssize_t)sizeof(eh)) {
            is_et_exec = (eh.e_ident[0] == 0x7f && eh.e_ident[1] == 'E' &&
                          eh.e_ident[2] == 'L' && eh.e_ident[3] == 'F' &&
                          eh.e_type == 2);
        }
        close(efd);
    }
    CHECK3(is_et_exec, "aslr_pie_exec_fixture_et_exec",
           "/bin/aslr_b_exec is ET_EXEC");

    int64_t pid = fork();
    int exec_rc = -1;
    if (pid == 0) {
        char *av[] = { (char *)"/bin/aslr_b_exec", NULL };
        execve("/bin/aslr_b_exec", av, NULL);
        _exit(127);
    } else if (pid > 0) {
        int st = 0;
        if (waitpid(pid, &st, 0) == pid && WIFEXITED(st))
            exec_rc = WEXITSTATUS(st);
    }
    CHECKF(exec_rc == 73, "aslr_pie_exec_compat",
           "rc=73", "expected rc=73 from /bin/aslr_b_exec, got %d", exec_rc);
}

// ── MAP_PRIVATE file-backed acceptance (T3, spec
//    2026-11-28-dyn-libc-x86 §内核侧): the demand-fill path exists in
//    trap.c but had no direct coverage.  These five cases pin the
//    contract; any RED is a kernel behaviour gap (fix + case, per spec).
// ─────────────────────────────────────────────────────────────

// Deterministic 4 KiB page pattern shared by the fixtures below.
static void fill_file_pattern(unsigned char *buf, size_t pages, size_t tail)
{
    for (size_t i = 0; i < pages; i++)
        for (size_t j = 0; j < 4096; j++)
            buf[i * 4096 + j] = (unsigned char)(i * 64 + (j & 0x3F));
    for (size_t j = 0; j < tail; j++)
        buf[pages * 4096 + j] = (unsigned char)(pages * 64 + (j & 0x3F));
}

// 1. EOF short read zero-fills the tail of the last page: a file of
//    0x1800+0x37 bytes maps to a 0x2000 window; bytes [0x1837, 0x2000)
//    must read as 0, file bytes compare exactly.
void test_mmap_private_file_eof_tail(void)
{
    const char *path = "/tmp/t_priv_eof";
    unlink(path);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) { FAIL("priv_eof_tail", "create failed errno=%d", errno); return; }
    enum { FILE_LEN = 0x1800 + 0x37 };
    unsigned char ref[FILE_LEN];
    fill_file_pattern(ref, 0x1800 / 4096, 0x37);
    if (write(fd, ref, FILE_LEN) != FILE_LEN) {
        FAIL("priv_eof_tail", "write failed errno=%d", errno);
        close(fd); unlink(path); return;
    }
    close(fd);

    fd = open(path, O_RDONLY);
    if (fd < 0) { FAIL("priv_eof_tail", "reopen failed errno=%d", errno); unlink(path); return; }
    unsigned char *m = mmap(NULL, 0x2000, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) { FAIL("priv_eof_tail", "mmap failed errno=%d", errno); unlink(path); return; }

    volatile unsigned char *p = (volatile unsigned char *)m;
    int ok = 1;
    for (uint64_t off = 0; off < 0x2000 && ok; off++) {
        unsigned char want = (off < FILE_LEN) ? ref[off] : 0;
        if (p[off] != want) {
            FAIL("priv_eof_tail", "byte %#lx: got %#x want %#x",
                 (unsigned long)off, p[off], want);
            ok = 0;
        }
    }
    CHECK3(ok, "priv_eof_tail_zero_fill",
           "EOF short read zero-fills the last page tail");
    munmap(m, 0x2000);
    unlink(path);
}

// 2. Writes to a private file mapping never reach the file, and a fresh
//    remap re-fills the original bytes (dirty pages are process-private).
void test_mmap_private_file_write_isolated(void)
{
    const char *path = "/tmp/t_priv_write";
    unlink(path);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) { FAIL("priv_write_isolated", "create failed errno=%d", errno); return; }
    unsigned char ref[0x2000];
    fill_file_pattern(ref, 2, 0);
    if (write(fd, ref, sizeof(ref)) != (ssize_t)sizeof(ref)) {
        FAIL("priv_write_isolated", "write failed errno=%d", errno);
        close(fd); unlink(path); return;
    }
    close(fd);

    fd = open(path, O_RDONLY);
    if (fd < 0) { FAIL("priv_write_isolated", "reopen failed errno=%d", errno); unlink(path); return; }
    unsigned char *m = mmap(NULL, 0x2000, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) { FAIL("priv_write_isolated", "mmap failed errno=%d", errno); unlink(path); return; }
    volatile unsigned char *p = (volatile unsigned char *)m;
    p[0] = 0xEE; p[0x1234] = 0xDD; p[0x1FFF] = 0xCC;

    int ok_file = 1;
    fd = open(path, O_RDONLY);
    unsigned char back[0x2000];
    if (fd < 0 || read(fd, back, sizeof(back)) != (ssize_t)sizeof(back))
        ok_file = 0;
    if (fd >= 0) close(fd);
    for (size_t i = 0; i < sizeof(ref) && ok_file; i++)
        if (back[i] != ref[i]) ok_file = 0;
    CHECK3(ok_file, "priv_write_file_untouched",
           "mapped writes do not modify the file");

    munmap(m, 0x2000);
    fd = open(path, O_RDONLY);
    if (fd < 0) { FAIL("priv_write_isolated", "reopen2 failed errno=%d", errno); unlink(path); return; }
    unsigned char *m2 = mmap(NULL, 0x2000, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m2 == MAP_FAILED) { FAIL("priv_write_isolated", "remap failed errno=%d", errno); unlink(path); return; }
    volatile unsigned char *q = (volatile unsigned char *)m2;
    int ok_fresh = q[0] == ref[0] && q[0x1234] == ref[0x1234]
                && q[0x1FFF] == ref[0x1FFF];
    CHECK3(ok_fresh, "priv_write_remap_original",
           "fresh remap re-fills original bytes (dirty page was private)");
    munmap(m2, 0x2000);
    unlink(path);
}

// 3. fork isolation with the review-pinned choreography: shared baseline
//    BEFORE fork, parent writes A and notifies, child must still see the
//    baseline (a shared page would show A here), child writes B and
//    notifies, parent re-checks A.  Both sides then re-open the file
//    through INDEPENDENT descriptors (a forked fd shares the file_t
//    offset; reading through the inherited descriptor would race the
//    shared offset) and assert the original content.
void test_mmap_private_file_fork_isolation(void)
{
    const char *path = "/tmp/t_priv_fork";
    unlink(path);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) { FAIL("priv_fork_isolation", "create failed errno=%d", errno); return; }
    unsigned char ref[0x2000];
    fill_file_pattern(ref, 2, 0);
    if (write(fd, ref, sizeof(ref)) != (ssize_t)sizeof(ref)) {
        FAIL("priv_fork_isolation", "write failed errno=%d", errno);
        close(fd); unlink(path); return;
    }
    close(fd);

    fd = open(path, O_RDONLY);
    if (fd < 0) { FAIL("priv_fork_isolation", "reopen failed errno=%d", errno); unlink(path); return; }
    unsigned char *m = mmap(NULL, 0x2000, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) { FAIL("priv_fork_isolation", "mmap failed errno=%d", errno); unlink(path); return; }
    volatile unsigned char *p = (volatile unsigned char *)m;
    p[0] = 0x11; p[0x1005] = 0x22;              /* shared baseline */

    int pc[2], cp[2];
    if (pipe(pc) < 0 || pipe(cp) < 0) {
        FAIL("priv_fork_isolation", "pipe failed errno=%d", errno);
        munmap(m, 0x2000); unlink(path); return;
    }

    int64_t pid = fork();
    if (pid < 0) {
        FAIL("priv_fork_isolation", "fork failed errno=%d", errno);
        close(pc[0]); close(pc[1]); close(cp[0]); close(cp[1]);
        munmap(m, 0x2000); unlink(path); return;
    }

    if (pid == 0) {
        close(pc[1]); close(cp[0]);
        char sig;
        if (read(pc[0], &sig, 1) != 1) _exit(10);   /* parent wrote A */
        /* Step 2: the page must still show the fork-time baseline —
         * if parent's A is visible here, the page was wrongly shared. */
        if (p[0] != 0x11 || p[0x1005] != 0x22) _exit(11);
        p[0] = 0x33; p[0x1005] = 0x44;              /* child writes B */
        if (write(cp[1], "b", 1) != 1) _exit(12);
        /* Independent reopen: original content, baseline never written. */
        int f2 = open(path, O_RDONLY);
        unsigned char back[0x2000];
        if (f2 < 0 || read(f2, back, sizeof(back)) != (ssize_t)sizeof(back))
            _exit(13);
        close(f2);
        for (size_t i = 0; i < sizeof(ref); i++)
            if (back[i] != ref[i]) _exit(14);
        _exit(0);
    }

    close(pc[0]); close(cp[1]);
    p[0] = 0xAA; p[0x1005] = 0xBB;                  /* Step 1: A */
    if (write(pc[1], "a", 1) != 1) FAIL("priv_fork_isolation", "signal A failed");
    char sig;
    int64_t got = read(cp[0], &sig, 1);             /* wait for B */
    close(pc[1]); close(cp[0]);
    CHECKF(got == 1, "priv_fork_child_sync",
           "child reported B", "child sync read rc=%ld errno=%d",
           (long)got, got < 0 ? errno : 0);
    int ok_parent = (p[0] == 0xAA) && (p[0x1005] == 0xBB);
    CHECK3(ok_parent, "priv_fork_parent_sees_A_only",
           "parent sees A after child's B (no page sharing)");

    int status = 0;
    int64_t w = waitpid(pid, &status, 0);
    CHECKF(w == pid && status == 0,
           "priv_fork_child_baseline_and_file",
           "child rc=0", "child saw A pre-fork or file dirty: waited=%ld status=%#x",
           (long)w, status);

    /* Parent-side independent reopen (offset race avoided). */
    int f2 = open(path, O_RDONLY);
    unsigned char back[0x2000];
    int ok_file = f2 >= 0
               && read(f2, back, sizeof(back)) == (ssize_t)sizeof(back);
    if (f2 >= 0) close(f2);
    for (size_t i = 0; i < sizeof(ref) && ok_file; i++)
        if (back[i] != ref[i]) ok_file = 0;
    CHECK3(ok_file, "priv_fork_file_original",
           "baseline/A/B never reached the file");
    munmap(m, 0x2000);
    unlink(path);
}

// 4. mprotect R->W on a resident private-file page rewrites the PTE:
//    an in-place write must succeed after the upgrade and stay private.
void test_mmap_private_file_mprotect_rw_upgrade(void)
{
    const char *path = "/tmp/t_priv_upgrade";
    unlink(path);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) { FAIL("priv_rw_upgrade", "create failed errno=%d", errno); return; }
    unsigned char ref[0x1000];
    fill_file_pattern(ref, 1, 0);
    if (write(fd, ref, sizeof(ref)) != (ssize_t)sizeof(ref)) {
        FAIL("priv_rw_upgrade", "write failed errno=%d", errno);
        close(fd); unlink(path); return;
    }
    close(fd);

    fd = open(path, O_RDONLY);
    if (fd < 0) { FAIL("priv_rw_upgrade", "reopen failed errno=%d", errno); unlink(path); return; }
    unsigned char *m = mmap(NULL, 0x1000, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) { FAIL("priv_rw_upgrade", "mmap failed errno=%d", errno); unlink(path); return; }
    volatile unsigned char *p = (volatile unsigned char *)m;
    unsigned char touched = p[0x800];               /* resident, RO PTE */

    if (mprotect(m, 0x1000, PROT_READ | PROT_WRITE) != 0) {
        FAIL("priv_rw_upgrade", "mprotect failed errno=%d", errno);
        munmap(m, 0x1000); unlink(path); return;
    }
    p[0x800] = 0xEE;                                /* in-place write */
    int ok_write = p[0x800] == 0xEE && touched == ref[0x800];
    CHECK3(ok_write, "priv_rw_upgrade_inplace_write",
           "resident RO page accepts writes after R->W upgrade");

    int ok_file = 1;
    int f2 = open(path, O_RDONLY);
    unsigned char back[0x1000];
    if (f2 < 0 || read(f2, back, sizeof(back)) != (ssize_t)sizeof(back))
        ok_file = 0;
    if (f2 >= 0) close(f2);
    for (size_t i = 0; i < sizeof(ref) && ok_file; i++)
        if (back[i] != ref[i]) ok_file = 0;
    CHECK3(ok_file, "priv_rw_upgrade_file_untouched",
           "upgraded private write stays off the file");
    munmap(m, 0x1000);
    unlink(path);
}

// 5. A whole-window PROT_NONE private file mapping kills any access
//    with SIGSEGV (same retry shape as the write-ro fault case).
static void trap_priv_prot_none(void)
{
    const char *path = "/tmp/t_priv_none";
    int fd = open(path, O_RDONLY);
    if (fd < 0) _exit(20);
    unsigned char *m = mmap(NULL, 0x1000, PROT_NONE, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) _exit(21);
    volatile unsigned char *p = (volatile unsigned char *)m;
    unsigned char c = p[0x400];                     /* must SIGSEGV */
    (void)c;
    _exit(0);
}

void test_mmap_private_file_prot_none_guard(void)
{
    const char *path = "/tmp/t_priv_none";
    unlink(path);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) { FAIL("priv_prot_none", "create failed errno=%d", errno); return; }
    unsigned char ref[0x1000];
    fill_file_pattern(ref, 1, 0);
    if (write(fd, ref, sizeof(ref)) != (ssize_t)sizeof(ref)) {
        FAIL("priv_prot_none", "write failed errno=%d", errno);
        close(fd); unlink(path); return;
    }
    close(fd);

    for (int attempt = 0; attempt < 8; ++attempt) {
        int64_t pid = fork();
        if (pid < 0) { FAIL("priv_prot_none", "fork failed"); unlink(path); return; }
        if (pid == 0) trap_priv_prot_none();
        int st = 0;
        int64_t waited = waitpid(pid, &st, 0);
        CHECKF(waited == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV,
               "priv_prot_none_sigsegv", "pid=%ld status=%#x",
               "want waited==pid && SIGSEGV, pid=%ld waited=%ld status=%#x",
               (long)pid, (long)waited, st);
    }
    unlink(path);
}

void test_user_vm_mapping_policy(void)
{
    const char *name = "user_vm_mapping_policy";
    unsigned char *p = (unsigned char *)mmap(NULL, 3 * 4096,
                                             PROT_READ | PROT_WRITE,
                                             MAP_PRIVATE | MAP_ANONYMOUS,
                                             -1, 0);
    if (p == MAP_FAILED) {
        FAIL("user_vm_mapping_policy", "mmap failed errno=%d", errno);
        return;
    }

    p[0] = 0x11;
    p[4096] = 0x22;
    p[8192] = 0x33;

    if (mprotect(p + 4096, 4096, PROT_NONE) != 0) {
        FAIL("user_vm_mapping_policy", "mprotect NONE failed");
        munmap(p, 3 * 4096);
        return;
    }

    pid_t pid = fork();
    if (pid == 0) {
        volatile unsigned char v = p[4096];
        (void)v;
        _exit(0);
    }
    int st = 0;
    int64_t waited = waitpid(pid, &st, 0);
    CHECK3(waited == pid && (WIFSIGNALED(st) || WEXITSTATUS(st) != 0),
           name, "PROT_NONE middle page read refused");

    if (mprotect(p + 4096, 4096, PROT_READ | PROT_WRITE) != 0) {
        FAIL("user_vm_mapping_policy", "mprotect RW restore failed");
        munmap(p, 3 * 4096);
        return;
    }
    CHECK3(p[4096] == 0x22, name, "restored middle page keeps sentinel");

    pid_t c2 = fork();
    if (c2 == 0) {
        p[0] = 0xAA;
        _exit(p[0] == 0xAA ? 0 : 1);
    }
    st = 0;
    waited = waitpid(c2, &st, 0);
    CHECK3(waited == c2 && WIFEXITED(st) && WEXITSTATUS(st) == 0 && p[0] == 0x11,
           name, "fork private write keeps parent value");

    if (munmap(p + 4096, 4096) != 0) {
        FAIL("user_vm_mapping_policy", "partial munmap failed");
        munmap(p, 3 * 4096);
        return;
    }
    CHECK3(p[0] == 0x11 && p[8192] == 0x33, name, "partial munmap keeps neighbors");
    munmap(p, 4096);
    munmap(p + 8192, 4096);

    int64_t orig_brk = syscall(SYS_brk, 0, 0, 0);
    int64_t grown = syscall(SYS_brk, orig_brk + 8192, 0, 0);
    if (grown != orig_brk + 8192) {
        FAIL("user_vm_mapping_policy", "brk grow failed");
        return;
    }
    unsigned char *hp = (unsigned char *)(uintptr_t)orig_brk;
    hp[100] = 0x5A;
    hp[4096 + 100] = 0x5A;

    int64_t shrunk = syscall(SYS_brk, orig_brk + 64, 0, 0);
    int64_t regrown = syscall(SYS_brk, orig_brk + 8192, 0, 0);
    int zero_ok = (shrunk == orig_brk + 64 && regrown == orig_brk + 8192 &&
                   hp[100] == 0 && hp[4096 + 100] == 0);
    (void)syscall(SYS_brk, orig_brk, 0, 0);
    CHECK3(zero_ok, name, "brk shrink and regrow zeroes tail");
}

void test_user_vm_shared_independent(void)
{
    const char *name = "user_vm_shared_independent";
    const char *path = "/tmp/uvm_shared_indep";
    unlink(path);
    int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (fd < 0) {
        FAIL("user_vm_shared_independent", "create failed errno=%d", errno);
        return;
    }
    unsigned char z[4096];
    memset(z, 0, sizeof(z));
    if (write(fd, z, sizeof(z)) != (ssize_t)sizeof(z)) {
        close(fd);
        unlink(path);
        FAIL("user_vm_shared_independent", "write failed");
        return;
    }
    close(fd);

    int c2p[2], p2c[2];
    if (pipe(c2p) != 0 || pipe(p2c) != 0) {
        unlink(path);
        FAIL("user_vm_shared_independent", "pipe failed");
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(c2p[0]); close(c2p[1]);
        close(p2c[0]); close(p2c[1]);
        unlink(path);
        FAIL("user_vm_shared_independent", "fork failed");
        return;
    }

    if (pid == 0) {
        close(c2p[0]);
        close(p2c[1]);
        int cfd = open(path, O_RDWR);
        if (cfd < 0) _exit(2);
        volatile uint64_t *cm = (volatile uint64_t *)mmap(
            NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, cfd, 0);
        close(cfd);
        if (cm == MAP_FAILED) _exit(3);
        cm[0] = 0xDEADBEEFCAFEBABEULL;
        char b = 'R';
        if (write(c2p[1], &b, 1) != 1) _exit(4);
        if (read(p2c[0], &b, 1) != 1) _exit(5);
        int ok = (cm[1] == 0x123456789ABCDEF0ULL);
        munmap((void *)(uintptr_t)cm, 4096);
        close(c2p[1]);
        close(p2c[0]);
        _exit(ok ? 0 : 6);
    }

    close(c2p[1]);
    close(p2c[0]);
    int pfd = open(path, O_RDWR);
    if (pfd < 0) {
        close(c2p[0]); close(p2c[1]);
        waitpid(pid, NULL, 0);
        unlink(path);
        FAIL("user_vm_shared_independent", "parent open failed");
        return;
    }
    volatile uint64_t *pm = (volatile uint64_t *)mmap(
        NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, pfd, 0);
    close(pfd);

    char b = 0;
    int got_ready = (read(c2p[0], &b, 1) == 1);
    int saw_child = (pm != MAP_FAILED && got_ready &&
                     pm[0] == 0xDEADBEEFCAFEBABEULL);
    if (pm != MAP_FAILED)
        pm[1] = 0x123456789ABCDEF0ULL;
    b = 'G';
    (void)write(p2c[1], &b, 1);

    int st = 0;
    int64_t waited = waitpid(pid, &st, 0);
    if (pm != MAP_FAILED)
        munmap((void *)(uintptr_t)pm, 4096);
    close(c2p[0]);
    close(p2c[1]);
    unlink(path);

    CHECK3(saw_child && waited == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
           name, "independent open MAP_SHARED visible across processes");
}

/* ── 用户 VM 3 · 产品栈：容量、guard、COW 与 exec 启动帧 ────────────
 *
 * 两架构的产品主栈都是 2 MiB = 512 个 eager 4 KiB 私有 RW/NX 叶子，
 * 栈下紧跟一张 4 KiB guard。  这三个用例从用户态把该契约钉死：
 *
 *   user_stack_bounds_cow   —— /proc/self/maps 报告的范围、首尾可访问、
 *                              下 guard 拒绝访问、保护调用不能编辑栈，
 *                              以及 fork 后 child 的用户写隔离；
 *   user_stack_exec_payload —— 约 64 KiB 的 argv/envp 真的从 exec 启动帧
 *                              逐串读回；
 *   user_stack_signal_cow   —— （仅 x86_64）信号 frame 跨两张 COW 栈页
 *                              写入，child 恢复执行而父侧原值保持。
 */

/* 读整份 /proc/self/maps；返回字节数（<0 失败）。 */
static int usp_read_self_maps(char *buf, size_t cap)
{
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return -1;
    size_t n = 0;
    while (n + 1 < cap) {
        ssize_t r = read(fd, buf + n, cap - 1 - n);
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fd);
    buf[n] = '\0';
    return (int)n;
}

/* 取包含 sp 的唯一 [stack] 行。
 * 返回 0 且填好 start/end/count；没有命中返回 -1（count 仍被填好）。 */
static int usp_find_stack_line(uint64_t sp, uint64_t *start_out,
                               uint64_t *end_out, int *count_out)
{
    static char buf[65536];
    if (usp_read_self_maps(buf, sizeof(buf)) <= 0) return -1;

    int count = 0, hit = 0;
    uint64_t s = 0, e = 0;
    char *p = buf;
    while (*p) {
        char *line = p;
        char *nl = strchr(p, '\n');
        if (nl) { *nl = '\0'; p = nl + 1; }
        else    { p = line + strlen(line); }
        if (strstr(line, "[stack]") == NULL) continue;
        unsigned long a = 0, b = 0;
        if (sscanf(line, "%lx-%lx", &a, &b) != 2) continue;
        count++;
        if ((uint64_t)a <= sp && sp < (uint64_t)b) {
            s = (uint64_t)a;
            e = (uint64_t)b;
            hit = 1;
        }
    }
    *count_out = count;
    if (!hit) return -1;
    *start_out = s;
    *end_out = e;
    return 0;
}

void test_user_stack_bounds_cow(void)
{
    const char *name = "user_stack_bounds_cow";
    volatile unsigned char probe = 0;
    uint64_t sp = (uint64_t)(uintptr_t)&probe;

    uint64_t start = 0, end = 0;
    int count = 0;
    int rc = usp_find_stack_line(sp, &start, &end, &count);
    CHECKF(rc == 0 && count == 1, name, "unique [stack] line contains SP",
           "want exactly one [stack] line containing SP=%#lx, got count=%d rc=%d",
           (unsigned long)sp, count, rc);
    if (rc != 0) return;

    CHECKF(end - start == 2097152UL, name, "length=2097152",
           "stack length %#lx != 2097152",
           (unsigned long)(end - start));
    CHECKF((start & 0xFFFUL) == 0 && (end & 0xFFFUL) == 0, name,
           "4 KiB aligned ends",
           "unaligned stack range %#lx-%#lx",
           (unsigned long)start, (unsigned long)end);

    /* 首尾可访问：栈底首字节，以及栈顶保留区里的最后一字节。 */
    volatile unsigned char *lo = (volatile unsigned char *)(uintptr_t)start;
    volatile unsigned char *hi = (volatile unsigned char *)(uintptr_t)(end - 1);
    unsigned char save_lo = lo[0], save_hi = hi[0];
    lo[0] = 0xC3;
    hi[0] = 0x5A;
    int ends_ok = (lo[0] == 0xC3) && (hi[0] == 0x5A);
    lo[0] = save_lo;
    hi[0] = save_hi;
    CHECK3(ends_ok, name, "first and last stack byte are accessible");

    /* 栈下 guard：隔离子进程触碰，必须拿到现有的故障结果。 */
    uint64_t guard = start - 0x1000UL;
    int64_t gpid = fork();
    if (gpid < 0) {
        FAIL("%s: fork for guard probe failed", name);
        return;
    }
    if (gpid == 0) {
        volatile unsigned char *g = (volatile unsigned char *)(uintptr_t)guard;
        unsigned char c = g[0];
        (void)c;
        _exit(0);                       /* 不可达：guard 必须拒绝访问 */
    }
    int gst = 0;
    int64_t gwaited = waitpid(gpid, &gst, 0);
#if defined(__x86_64__)
    /* x86_64 的现有故障结果：未映射 guard 的读取经 #PF 变成 SIGSEGV。 */
    int guard_ok = (gwaited == gpid && WIFSIGNALED(gst) &&
                    WTERMSIG(gst) == SIGSEGV);
#else
    /* aarch64 的现有故障结果不同：未恢复的 EL0 同步故障走
     * aarch64_user_task_exit(-EFAULT)，waitpid 拿到的就是原始
     * exit_code，既不是 SIGSEGV 也不是干净的退出码。 契约是
     * "guard 拒绝访问"，所以这里只钉"子进程没有以 0 正常退出"。 */
    int guard_ok = (gwaited == gpid &&
                    (WIFSIGNALED(gst) ||
                     (WIFEXITED(gst) && WEXITSTATUS(gst) != 0)));
#endif
    CHECKF(guard_ok, name, "guard below the stack refuses the access",
           "want waited==pid && refused, waited=%ld status=%#x",
           (long)gwaited, gst);

    /* 保护调用不能编辑栈：MAP_FIXED / mprotect / munmap 全部被拒，
     * 且栈上的哨兵字节不变。 */
    uint64_t mid_va = start + 0x1000UL;
    volatile unsigned char *mid = (volatile unsigned char *)(uintptr_t)mid_va;
    mid[0] = 0x7E;
    void *m = mmap((void *)(uintptr_t)mid_va, 0x1000,
                   PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    int ok_fixed = (m == MAP_FAILED);
    int ok_mprot = (mprotect((void *)(uintptr_t)mid_va, 0x1000,
                             PROT_READ) != 0);
    int ok_mun = (munmap((void *)(uintptr_t)mid_va, 0x1000) != 0);
    int ok_keep = (mid[0] == 0x7E);
    CHECKF(ok_fixed && ok_mprot && ok_mun && ok_keep, name,
           "MAP_FIXED/mprotect/munmap on the stack rejected, sentinel intact",
           "fixed=%d mprotect=%d munmap=%d keep=%d",
           ok_fixed, ok_mprot, ok_mun, ok_keep);

    /* fork：低页哨兵验证 child 用户写隔离；另一张低页由 child 首次写入
     * 管道字节（COW 首次写），父侧原值必须保持。 */
    enum { SENT_A = 0x51, SENT_B = 0x62, SENT_B1 = 0xB1, SENT_B2 = 0xB2,
           SENT_B3 = 0xB3 };
    volatile unsigned char *low0 = (volatile unsigned char *)(uintptr_t)start;
    volatile unsigned char *low1 = (volatile unsigned char *)(uintptr_t)mid_va;
    low0[0] = SENT_A;
    low1[0] = SENT_B;
    low1[1] = SENT_B1;
    low1[2] = SENT_B2;
    low1[3] = SENT_B3;

    int p2c[2];
    if (pipe(p2c) < 0) {
        FAIL("%s: pipe failed errno=%d", name, errno);
        return;
    }
    int64_t cpid = fork();
    if (cpid < 0) {
        FAIL("%s: fork failed errno=%d", name, errno);
        close(p2c[0]);
        close(p2c[1]);
        return;
    }
    if (cpid == 0) {
        close(p2c[1]);
        if (low0[0] != SENT_A) _exit(10);
        low0[0] = 0xEE;                 /* child 用户写 → 私有化 */
        if (low0[0] != 0xEE) _exit(11);
        unsigned char got[4];
        if (read(p2c[0], got, sizeof(got)) != (ssize_t)sizeof(got)) _exit(12);
        if (low1[0] != SENT_B) _exit(13);   /* 只读：仍是父的值 */
        low1[0] = got[0];                   /* 该页在 child 的首次写入 */
        low1[1] = got[1];
        low1[2] = got[2];
        low1[3] = got[3];
        if (low1[0] != got[0] || low1[3] != got[3]) _exit(14);
        close(p2c[0]);
        _exit(0);
    }
    close(p2c[0]);
    static const unsigned char payload[4] = { 'P', 'I', 'P', 'E' };
    ssize_t wn = write(p2c[1], payload, sizeof(payload));
    close(p2c[1]);
    int cst = 0;
    int64_t cwaited = waitpid(cpid, &cst, 0);
    int parent_ok = (low0[0] == SENT_A) && (low1[0] == SENT_B) &&
                    (low1[1] == SENT_B1) && (low1[2] == SENT_B2) &&
                    (low1[3] == SENT_B3);
    CHECKF(cwaited == cpid && WIFEXITED(cst) && WEXITSTATUS(cst) == 0 &&
           wn == (ssize_t)sizeof(payload) && parent_ok,
           name, "child COW writes never reach the parent stack",
           "waited=%ld status=%#x wn=%ld parent_ok=%d low0=%#x low1=%#x,%#x,%#x,%#x",
           (long)cwaited, cst, (long)wn, parent_ok,
           low0[0], low1[0], low1[1], low1[2], low1[3]);
}


/* ── user_stack_exec_payload ───────────────────────────────────────
 *
 * 期望布局（父与探针共用同一套生成器）：
 *   argv[0]      = 探针角色名（20 字节含 NUL）
 *   argv[1..8]   = 各 4095 字符（4096 字节含 NUL）
 *   envp[0..6]   = 各 4095 字符（4096 字节含 NUL）
 *   envp[7]      = 4075 字符（4076 字节含 NUL）
 * 合计 20 + 8*4096 + 7*4096 + 4076 = 65536 字节，正好等于 MAX_ARG_TOTAL。
 * envp[7] 的 4076 字节不是 4096 的整数倍，所以这批字符串不可能全部恰好
 * 落在各自的页内——至少一串必然跨 4 KiB 边界。 */
#define USP_PROBE_NAME "stack-payload-probe"
#define USP_ARGC       9
#define USP_ENVC       8
#define USP_FILL_LEN   4095
#define USP_LAST_LEN   4075
#define USP_TOTAL      65536

static unsigned char usp_fill(int seed, size_t off)
{
    return (unsigned char)('A' + ((seed * 7 + (int)(off % 26)) % 26));
}

static size_t usp_arg_len(int i)
{
    return (i == 0) ? (sizeof(USP_PROBE_NAME) - 1) : (size_t)USP_FILL_LEN;
}

static size_t usp_env_len(int j)
{
    return (j == USP_ENVC - 1) ? (size_t)USP_LAST_LEN : (size_t)USP_FILL_LEN;
}

static void usp_arg_byte(int i, size_t off, unsigned char *out)
{
    if (i == 0) {
        *out = (unsigned char)USP_PROBE_NAME[off];
        return;
    }
    *out = usp_fill(i, off);
}

static void usp_env_byte(int j, size_t off, unsigned char *out)
{
    char head[8];
    int hl = sprintf(head, "E%02d=", j);
    if (off < (size_t)hl) {
        *out = (unsigned char)head[off];
        return;
    }
    *out = usp_fill(64 + j, off - (size_t)hl);
}

/* 在堆上构造一整块 argv 或 envp（字符串连续存放 + NULL 结尾的指针表）。 */
static char *usp_build(int is_env, char ***vec_out)
{
    int n = is_env ? USP_ENVC : USP_ARGC;
    size_t bytes = 0;
    for (int i = 0; i < n; i++)
        bytes += (is_env ? usp_env_len(i) : usp_arg_len(i)) + 1;

    char *buf = (char *)malloc(bytes);
    char **vec = (char **)malloc(((size_t)n + 1) * sizeof(char *));
    if (!buf || !vec) {
        free(buf);
        free(vec);
        return NULL;
    }
    size_t off = 0;
    for (int i = 0; i < n; i++) {
        size_t len = is_env ? usp_env_len(i) : usp_arg_len(i);
        vec[i] = buf + off;
        for (size_t k = 0; k < len; k++) {
            unsigned char c;
            if (is_env) usp_env_byte(i, k, &c);
            else        usp_arg_byte(i, k, &c);
            buf[off + k] = (char)c;
        }
        off += len;
        buf[off++] = '\0';
    }
    vec[n] = NULL;
    *vec_out = vec;
    return buf;
}

/* exec 早期探针：re-exec 后的 /bin/systest 在测试表之前落到这里。
 * 逐串核对内容、NULL 终止、auxv 可用性与跨页事实，再用退出码交差。 */
void stack_payload_probe(int argc, char **argv, char **envp)
{
    if (argc != USP_ARGC || argv == NULL || argv[0] == NULL ||
        strcmp(argv[0], USP_PROBE_NAME) != 0)
        return;

    if (argv[argc] != NULL) _exit(31);
    if (envp == NULL) _exit(32);
    int envc = 0;
    while (envp[envc] != NULL) envc++;
    if (envc != USP_ENVC) _exit(33);
    if (envp[envc] != NULL) _exit(34);

    size_t total = 0;
    int crosses = 0;
    for (int i = 0; i < USP_ARGC; i++) {
        if (argv[i] == NULL) _exit(35);
        size_t len = strlen(argv[i]);
        if (len != usp_arg_len(i)) _exit(36);
        for (size_t k = 0; k < len; k++) {
            unsigned char want;
            usp_arg_byte(i, k, &want);
            if ((unsigned char)argv[i][k] != want) _exit(37);
        }
        if (((uintptr_t)argv[i] & 0xFFFUL) + len + 1 > 0x1000UL) crosses = 1;
        total += len + 1;
    }
    for (int j = 0; j < USP_ENVC; j++) {
        if (envp[j] == NULL) _exit(38);
        size_t len = strlen(envp[j]);
        if (len != usp_env_len(j)) _exit(39);
        for (size_t k = 0; k < len; k++) {
            unsigned char want;
            usp_env_byte(j, k, &want);
            if ((unsigned char)envp[j][k] != want) _exit(40);
        }
        if (((uintptr_t)envp[j] & 0xFFFUL) + len + 1 > 0x1000UL) crosses = 1;
        total += len + 1;
    }
    if (total != (size_t)USP_TOTAL) _exit(41);
    if (!crosses) _exit(42);

    /* auxv 必须可用。 两架构共同发布的项是页大小、程序头、程序头数量
     * 和 AT_RANDOM；AT_ENTRY 只由 x86_64 的 PIE/PT_INTERP 映像发布，
     * aarch64 沿用既有 auxv 内容（user_image.c 的 pairs[]），所以
     * 入口项只在 x86_64 上核对。 */
    if (getauxval(AT_PAGESZ) != 4096UL) _exit(43);
    if (getauxval(AT_PHDR) == 0) _exit(44);
    if (getauxval(AT_PHNUM) == 0) _exit(45);
    if (getauxval(AT_RANDOM) == 0) _exit(46);
#if defined(__x86_64__)
    if (getauxval(AT_ENTRY) == 0) _exit(47);
#endif
    _exit(0);
}

void test_user_stack_exec_payload(void)
{
    const char *name = "user_stack_exec_payload";
    char **av = NULL, **ev = NULL;
    char *abuf = usp_build(0, &av);
    char *ebuf = usp_build(1, &ev);
    if (!abuf || !ebuf) {
        FAIL("%s: heap build failed", name);
        free(abuf);
        free(ebuf);
        free(av);
        free(ev);
        return;
    }

    int64_t pid = fork();
    if (pid < 0) {
        FAIL("%s: fork failed errno=%d", name, errno);
        goto out;
    }
    if (pid == 0) {
        execve("/bin/systest", av, ev);
        _exit(127);                     /* execve 返回即失败 */
    }
    int st = 0;
    int64_t waited = waitpid(pid, &st, 0);
    CHECKF(waited == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0, name,
           "64 KiB argv/envp read back byte-exact from the exec frame",
           "want waited==pid && exit 0, waited=%ld status=%#x",
           (long)waited, st);
out:
    free(abuf);
    free(ebuf);
    free(av);
    free(ev);
}


#if defined(__x86_64__)
/* ── user_stack_signal_cow（仅 x86_64）───────────────────────────────
 *
 * 父进程在两张远离真实 RSP 的低页上预填哨兵，取两页边界 B。  child 用
 * 不写目标页的汇编把 RSP 置成 B+0x70，再用原始 SYS_kill 触发信号：
 * 内核把 8 B restorer 写在 [B-616, B-608)、720 B frame 写在
 * [B-608, B+112)，两侧的哨兵 [B-96, B+104) 因此都被 frame 改写。  handler 记录收到
 * 信号，已有 sigreturn_trampoline 完成 sigreturn，汇编恢复正常 RSP。
 * child 恢复执行，而父侧两张页仍是原值——frame 写入落在了 child 的
 * 私有副本上。 */
static volatile int g_usc_sig_seen;

static void usc_sig_handler(int sig)
{
    (void)sig;
    g_usc_sig_seen = 1;
}

void test_user_stack_signal_cow(void)
{
    const char *name = "user_stack_signal_cow";
    volatile unsigned char probe = 0;
    uint64_t sp = (uint64_t)(uintptr_t)&probe;

    uint64_t start = 0, end = 0;
    int count = 0;
    if (usp_find_stack_line(sp, &start, &end, &count) != 0 || count != 1) {
        FAIL("%s: no unique [stack] line containing SP", name);
        return;
    }

    const uint64_t B = start + 0x1000UL;
    enum { SENT_LO = 0x51, SENT_HI = 0x62 };
    enum { FRAME_LO = 96, FRAME_HI = 104 };

    volatile unsigned char *below = (volatile unsigned char *)(uintptr_t)(B - FRAME_LO);
    volatile unsigned char *above = (volatile unsigned char *)(uintptr_t)B;
    for (int i = 0; i < FRAME_LO; i++) below[i] = SENT_LO;
    for (int i = 0; i < FRAME_HI; i++) above[i] = SENT_HI;

    int64_t pid = fork();
    if (pid < 0) {
        FAIL("%s: fork failed errno=%d", name, errno);
        return;
    }
    if (pid == 0) {
        struct sigaction sa = {0};
        sa.sa_handler = usc_sig_handler;
        sa.sa_flags = 0;
        sa.sa_restorer = (void (*)(void))sigreturn_trampoline;
        sa.sa_mask = 0;
        if (syscall(SYS_signal, (uint64_t)SIGUSR1, (uint64_t)&sa, 0) != 0)
            _exit(3);
        g_usc_sig_seen = 0;

        uint64_t saved_rsp;
        int64_t kr;
        asm volatile(
            "mov %%rsp, %[saved]\n\t"
            "mov %[pend], %%rsp\n\t"
            "mov %[self], %%rdi\n\t"
            "mov %[sig], %%rsi\n\t"
            "mov $38, %%rax\n\t"      /* SYS_kill */
            "int $0x80\n\t"
            "mov %%rax, %[ret]\n\t"
            "mov %[saved], %%rsp\n\t"
            : [ret] "=&a"(kr), [saved] "=&r"(saved_rsp)
            : [pend] "r"(B + 0x70UL),
              [self] "r"((int64_t)getpid()),
              [sig] "r"((int64_t)SIGUSR1)
            : "rdi", "rsi", "memory", "cc");

        int err = 0;
        if (kr != 0) err = 4;
        if (g_usc_sig_seen != 1) err = 5;
        /* frame 覆盖 [B-96, B+104)：两侧哨兵都必须已被改写。 */
        int lo_intact = 1, hi_intact = 1;
        for (int i = 0; i < FRAME_LO; i++)
            if (below[i] != SENT_LO) { lo_intact = 0; break; }
        for (int i = 0; i < FRAME_HI; i++)
            if (above[i] != SENT_HI) { hi_intact = 0; break; }
        if (lo_intact) err = 6;
        if (hi_intact) err = 7;
        _exit(err);
    }

    int st = 0;
    int64_t waited = waitpid(pid, &st, 0);
    int parent_ok = 1;
    for (int i = 0; i < FRAME_LO; i++)
        if (below[i] != SENT_LO) { parent_ok = 0; break; }
    for (int i = 0; i < FRAME_HI; i++)
        if (above[i] != SENT_HI) { parent_ok = 0; break; }
    CHECKF(waited == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0 && parent_ok,
           name,
           "child resumed after sigreturn; frame rewrote both sides; parent intact",
           "want waited==pid && exit 0 && parent intact, waited=%ld status=%#x parent_ok=%d",
           (long)waited, st, parent_ok);
}
#endif /* __x86_64__ */


/* ── RSS 1: /proc/<pid>/status VmRSS accounting E2E ────────────── */
static int read_proc_vmrss_kb(const char *path, uint64_t *out_kb)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    char buf[2048];
    ssize_t total = 0;
    for (;;) {
        ssize_t n = read(fd, buf + total, sizeof(buf) - 1 - (size_t)total);
        if (n <= 0)
            break;
        total += n;
        if ((size_t)total >= sizeof(buf) - 1)
            break;
    }
    close(fd);
    buf[total] = '\0';

    const char *p = strstr(buf, "VmRSS:\t");
    if (!p)
        return -2;
    p += 7;
    uint64_t val = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') {
        val = val * 10 + (uint64_t)(*p - '0');
        p++;
        digits = 1;
    }
    if (!digits || strncmp(p, " kB\n", 4) != 0)
        return -3;
    *out_kb = val;
    return 0;
}

/* Exec /bin/spin --rss-probe in a child; it reports its own post-exec
 * VmRSS through the pipe.  Lets the test prove exec drops the parent's
 * address-space pages instead of carrying their count into the new mm. */
static int exec_rss_probe_kb(uint64_t *out_kb)
{
    int p[2] = { -1, -1 };
    if (pipe(p) != 0)
        return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
    if (pid == 0) {
        close(p[0]);
        char wbuf[16];
        snprintf(wbuf, sizeof(wbuf), "%d", p[1]);
        const char *av[] = { "/bin/spin", "--rss-probe", wbuf, NULL };
        execve("/bin/spin", (char *const *)av, NULL);
        _exit(9);
    }
    close(p[1]);
    uint64_t kb = 0;
    ssize_t n = read(p[0], &kb, sizeof(kb));
    close(p[0]);
    int st = 0;
    int64_t w = waitpid(pid, &st, 0);
    if (n != (ssize_t)sizeof(kb) || w != pid || !WIFEXITED(st) ||
        WEXITSTATUS(st) != 0)
        return -1;
    *out_kb = kb;
    return 0;
}

void test_proc_status_vmrss(void)
{
    const char *name = "proc_status_vmrss";
    uint64_t base_kb = 0;
    int rc = read_proc_vmrss_kb("/proc/self/status", &base_kb);
    CHECKF(rc == 0 && base_kb > 0, name,
           "/proc/self/status reports positive VmRSS",
           "read_proc_vmrss_kb failed rc=%d base_kb=%lu",
           rc, (unsigned long)base_kb);
    if (rc != 0)
        return;

    /* Baseline RSS of a freshly exec'd image.  Both arches map a fixed
     * stack and the same ELF, so a later probe from this same test must
     * report the same number even though this process has extra pages. */
    uint64_t exec_base_kb = 0;
    rc = exec_rss_probe_kb(&exec_base_kb);
    CHECKF(rc == 0 && exec_base_kb > 0, name,
           "exec'd image reports its own VmRSS",
           "exec_rss_probe_kb rc=%d kb=%lu",
           rc, (unsigned long)exec_base_kb);
    if (rc != 0)
        return;

    /* 1. Demand mmap: untouched +0 kB, touched +16 kB, PROT_NONE +0 kB, munmap -16 kB */
    size_t len = 4 * 4096;
    char *mem = (char *)mmap(NULL, len, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        CHECKF(0, name, "mmap 4 pages succeeded", "mmap failed");
        return;
    }

    uint64_t after_mmap = 0;
    rc = read_proc_vmrss_kb("/proc/self/status", &after_mmap);
    CHECKF(rc == 0 && after_mmap == base_kb, name,
           "untouched demand mmap leaves VmRSS unchanged",
           "want=%lu got=%lu rc=%d",
           (unsigned long)base_kb, (unsigned long)after_mmap, rc);

    for (size_t off = 0; off < len; off += 4096)
        mem[off] = (char)(0x41 + (off >> 12));

    uint64_t after_touch = 0;
    rc = read_proc_vmrss_kb("/proc/self/status", &after_touch);
    CHECKF(rc == 0 && after_touch == base_kb + 16, name,
           "touching 4 anon pages increases VmRSS by 16 kB",
           "want=%lu got=%lu rc=%d",
           (unsigned long)(base_kb + 16), (unsigned long)after_touch, rc);

    int mprc = mprotect(mem, 2 * 4096, PROT_NONE);
    uint64_t after_none = 0;
    rc = read_proc_vmrss_kb("/proc/self/status", &after_none);
    CHECKF(mprc == 0 && rc == 0 && after_none == base_kb + 16, name,
           "mprotect(PROT_NONE) on resident pages preserves VmRSS",
           "mprc=%d rc=%d want=%lu got=%lu",
           mprc, rc, (unsigned long)(base_kb + 16), (unsigned long)after_none);

    /* 2. Fork + COW + zombie exit: child counts COW pages; COW write keeps RSS;
     * zombie (detached mm) reports 0 kB. */
    int p2c[2] = { -1, -1 };
    int c2p[2] = { -1, -1 };
    if (pipe(p2c) != 0 || pipe(c2p) != 0) {
        if (p2c[0] >= 0) { close(p2c[0]); close(p2c[1]); }
        if (c2p[0] >= 0) { close(c2p[0]); close(c2p[1]); }
        CHECKF(0, name, "pipes for the fork check", "pipe failed errno=%d", errno);
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(p2c[0]); close(p2c[1]); close(c2p[0]); close(c2p[1]);
        CHECKF(0, name, "fork for the COW check", "fork failed errno=%d", errno);
        return;
    }
    if (pid == 0) {
        close(p2c[1]);
        close(c2p[0]);
        uint64_t child_before_cow = 0;
        uint64_t child_after_cow = 0;
        int r1 = read_proc_vmrss_kb("/proc/self/status", &child_before_cow);
        /* Trigger COW on the 2 writable pages (pages 2 and 3) */
        mem[2 * 4096] = 'X';
        mem[3 * 4096] = 'Y';
        int r2 = read_proc_vmrss_kb("/proc/self/status", &child_after_cow);
        int ok = (r1 == 0 && r2 == 0 &&
                  child_before_cow == child_after_cow &&
                  child_before_cow >= 16);
        char msg = ok ? '1' : '0';
        (void)write(c2p[1], &msg, 1);
        char go = 0;
        (void)read(p2c[0], &go, 1);
        close(p2c[0]);
        close(c2p[1]);
        _exit(ok ? 0 : 1);
    }

    close(p2c[0]);
    close(c2p[1]);
    char msg = 0;
    ssize_t nr = read(c2p[0], &msg, 1);
    uint64_t parent_after_cow = 0;
    int prc = read_proc_vmrss_kb("/proc/self/status", &parent_after_cow);
    CHECKF(nr == 1 && msg == '1' && prc == 0 &&
           parent_after_cow == base_kb + 16,
           name,
           "fork + COW write preserves parent & child VmRSS",
           "nr=%ld msg=%c prc=%d want=%lu got=%lu",
           (long)nr, msg ? msg : '?', prc,
           (unsigned long)(base_kb + 16),
           (unsigned long)parent_after_cow);

    char go = 'G';
    (void)write(p2c[1], &go, 1);
    close(p2c[1]);
    close(c2p[0]);

    /* Wait briefly for child to become a zombie, then check VmRSS == 0 */
    char cpath[64];
    snprintf(cpath, sizeof(cpath), "/proc/%d/status", (int)pid);
    uint64_t zombie_kb = 9999;
    int zrc = -1;
    for (int tries = 0; tries < 50; tries++) {
        int fd = open(cpath, O_RDONLY);
        if (fd >= 0) {
            char sbuf[1024];
            ssize_t sn = read(fd, sbuf, sizeof(sbuf) - 1);
            close(fd);
            if (sn > 0) {
                sbuf[sn] = '\0';
                if (strstr(sbuf, "State:\tZ\n") != NULL) {
                    zrc = read_proc_vmrss_kb(cpath, &zombie_kb);
                    break;
                }
            }
        }
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000L };
        nanosleep(&ts, NULL);
    }
    int st = 0;
    (void)waitpid(pid, &st, 0);
    CHECKF(zrc == 0 && zombie_kb == 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0,
           name,
           "zombie process reports VmRSS 0 kB",
           "zrc=%d zombie_kb=%lu st=%#x",
           zrc, (unsigned long)zombie_kb, st);

    /* 3. Shared-backing page: one file page is one resident 4 KiB leaf in
     * each address space, so the parent and the child each report +4 kB. */
    const char *shpath = "/tmp/os01_rss_shared";
    unlink(shpath);
    int sfd = open(shpath, O_CREAT | O_RDWR | O_TRUNC, 0644);
    void *shm = MAP_FAILED;
    if (sfd >= 0) {
        char zero[4096];
        memset(zero, 0, sizeof(zero));
        if (write(sfd, zero, sizeof(zero)) == (ssize_t)sizeof(zero))
            shm = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
        close(sfd);
    }
    if (shm == MAP_FAILED) {
        CHECKF(0, name, "shared file page mapped",
               "open/write/mmap failed errno=%d", errno);
        unlink(shpath);
        return;
    }
    ((volatile char *)shm)[0] = 1;

    uint64_t parent_shared = 0;
    rc = read_proc_vmrss_kb("/proc/self/status", &parent_shared);
    CHECKF(rc == 0 && parent_shared == base_kb + 20, name,
           "shared file page counts once in the parent",
           "rc=%d want=%lu got=%lu", rc,
           (unsigned long)(base_kb + 20), (unsigned long)parent_shared);

    int cp[2] = { -1, -1 };
    if (pipe(cp) != 0) {
        CHECKF(0, name, "pipe for the shared-page check",
               "pipe failed errno=%d", errno);
        return;
    }
    pid = fork();
    if (pid < 0) {
        close(cp[0]); close(cp[1]);
        CHECKF(0, name, "fork for the shared-page check",
               "fork failed errno=%d", errno);
        return;
    }
    if (pid == 0) {
        close(cp[0]);
        uint64_t mine = UINT64_MAX;
        if (read_proc_vmrss_kb("/proc/self/status", &mine) != 0)
            mine = UINT64_MAX;
        (void)write(cp[1], &mine, sizeof(mine));
        close(cp[1]);
        _exit(mine == base_kb + 20 ? 0 : 1);
    }
    close(cp[1]);
    uint64_t child_shared = 0;
    ssize_t cn = read(cp[0], &child_shared, sizeof(child_shared));
    close(cp[0]);
    int wst = 0;
    int64_t cw = waitpid(pid, &wst, 0);
    CHECKF(cn == (ssize_t)sizeof(child_shared) && cw == pid &&
           WIFEXITED(wst) && WEXITSTATUS(wst) == 0,
           name,
           "shared file page counts once in the child",
           "n=%ld want=%lu got=%lu st=%#x", (long)cn,
           (unsigned long)(base_kb + 20), (unsigned long)child_shared, wst);

    /* 4. exec: the new image inherits none of this process's pages, so the
     * probe reports the same RSS as the baseline taken before any mapping. */
    uint64_t exec_after_kb = 0;
    rc = exec_rss_probe_kb(&exec_after_kb);
    CHECKF(rc == 0 && exec_after_kb == exec_base_kb, name,
           "exec resets VmRSS to the new image",
           "rc=%d want=%lu got=%lu", rc,
           (unsigned long)exec_base_kb, (unsigned long)exec_after_kb);

    int shr = munmap(shm, 4096);
    unlink(shpath);
    uint64_t after_shared_unmap = 0;
    rc = read_proc_vmrss_kb("/proc/self/status", &after_shared_unmap);
    CHECKF(shr == 0 && rc == 0 && after_shared_unmap == base_kb + 16, name,
           "munmap of the shared page drops VmRSS by 4 kB",
           "shr=%d rc=%d want=%lu got=%lu",
           shr, rc, (unsigned long)(base_kb + 16),
           (unsigned long)after_shared_unmap);

    int urc = munmap(mem, len);
    uint64_t after_unmap = 0;
    rc = read_proc_vmrss_kb("/proc/self/status", &after_unmap);
    CHECKF(urc == 0 && rc == 0 && after_unmap == base_kb, name,
           "munmap restores VmRSS to baseline",
           "urc=%d rc=%d want=%lu got=%lu",
           urc, rc, (unsigned long)base_kb, (unsigned long)after_unmap);
}

/* Declarative .systest_cases registrations (auto-discovered at link time). */
SYSTEST_CASE_EX(mem, brk, "brk heap", test_brk, 1, 0);
SYSTEST_CASE_EX(mem, user_vm_mapping_policy, "user vm mapping policy", test_user_vm_mapping_policy, 1, 0);
SYSTEST_CASE_EX(mem, proc_status_vmrss, "procfs status VmRSS accounting", test_proc_status_vmrss, 1, 0);
SYSTEST_CASE_EX(mem, user_vm_shared_independent, "user vm shared independent", test_user_vm_shared_independent, 1, 0);
SYSTEST_CASE_EX(mem, user_stack_bounds_cow, "user stack bounds cow", test_user_stack_bounds_cow, 1, 0);
SYSTEST_CASE_EX(mem, user_stack_exec_payload, "user stack exec payload", test_user_stack_exec_payload, 1, 0);
#if defined(__x86_64__)
SYSTEST_CASE_EX(mem, user_stack_signal_cow, "user stack signal cow", test_user_stack_signal_cow, 1, 0);
#endif
SYSTEST_CASE_EX(mem, 43_ssp_guard_seeded, "ssp guard seeded", test_ssp_guard_seeded, 1, 0);
SYSTEST_CASE_EX(mem, 44_ssp_guard_distinct_across_exec, "ssp guard distinct across exec", test_ssp_guard_distinct_across_exec, 1, 0);
SYSTEST_CASE_EX(mem, 45_ssp_trip_sigabrt_exec, "ssp trip sigabrt exec", test_ssp_trip_sigabrt_exec, 1, 0);
SYSTEST_CASE_EX(mem, 46_ssp_trip_sigabrt_fork, "ssp trip sigabrt fork", test_ssp_trip_sigabrt_fork, 1, 0);
SYSTEST_CASE_EX(mem, 47_ssp_no_false_trip, "ssp no false trip", test_ssp_no_false_trip, 1, 0);
SYSTEST_CASE_EX(mem, 49_brk_read_fresh_page, "brk read fresh page", test_brk_read_fresh_page, 1, 0);
SYSTEST_CASE_EX(mem, 50_protected_ranges, "protected ranges", test_protected_ranges, 1, 0);
SYSTEST_CASE_EX(mem, 51_fork_brk_isolation, "fork brk isolation", test_fork_brk_isolation, 1, 0);
SYSTEST_CASE_EX(mem, 52_fork_mmap_cow_isolation, "fork mmap cow isolation", test_fork_mmap_cow_isolation, 1, 0);
SYSTEST_CASE_EX(mem, 53_cow_kernel_outputs, "cow kernel outputs", test_cow_kernel_outputs, 1, 0);
#if defined(__x86_64__)
SYSTEST_CASE_EX(mem, 54b_user_fault_divzero, "user fault divzero → SIGFPE", test_user_fault_divzero, 1, 0);
SYSTEST_CASE_EX(mem, 54c_user_fault_write_ro, "user fault write ro → SIGSEGV", test_user_fault_write_ro, 1, 0);
SYSTEST_CASE_EX(mem, 54d_user_fault_ud2, "user fault ud2 → SIGILL", test_user_fault_ud2, 1, 0);
SYSTEST_CASE_EX(mem, 54e_user_fault_gp, "user fault cli #GP → SIGSEGV", test_user_fault_gp, 1, 0);
#endif
SYSTEST_CASE_EX(mem, mprotect_subrange_cow, "mprotect subrange cow", test_mprotect_subrange_cow, 1, 0);
#if defined(__x86_64__)
SYSTEST_CASE_EX(mem, mmap_exec_protection, "mmap execute protection", test_mmap_execute_protection, 1, 0);
#endif
SYSTEST_CASE_EX(mem, fixed_file_replace, "munmap hole + MAP_FIXED file", test_fixed_file_replace, 1, 0);
#if defined(__x86_64__)
SYSTEST_CASE_EX(mem, mmap_private_file_eof_tail, "MAP_PRIVATE file EOF tail", test_mmap_private_file_eof_tail, 1, 0);
SYSTEST_CASE_EX(mem, mmap_private_file_write_iso, "MAP_PRIVATE file write isolation", test_mmap_private_file_write_isolated, 1, 0);
SYSTEST_CASE_EX(mem, mmap_private_file_fork_iso, "MAP_PRIVATE file fork isolation", test_mmap_private_file_fork_isolation, 1, 0);
SYSTEST_CASE_EX(mem, mmap_private_file_rw_upgrade, "MAP_PRIVATE file mprotect R->W", test_mmap_private_file_mprotect_rw_upgrade, 1, 0);
SYSTEST_CASE_EX(mem, mmap_private_file_prot_none, "MAP_PRIVATE file PROT_NONE", test_mmap_private_file_prot_none_guard, 1, 0);
SYSTEST_CASE_EX(mem, fb_fixed_replace, "framebuffer MAP_FIXED replace", test_fb_fixed_replace, 1, 0);
#endif
SYSTEST_CASE_EX(mem, aslr_mmap_exec_randomized, "aslr mmap exec randomized", test_aslr_mmap_exec_randomized, 1, 0);
SYSTEST_CASE_EX(mem, aslr_mmap_fork_inherit, "aslr mmap fork inherit", test_aslr_mmap_fork_inherit, 1, 0);
SYSTEST_CASE_EX(mem, aslr_mmap_fixed_and_bounds, "aslr mmap fixed and bounds", test_aslr_mmap_fixed_and_bounds, 1, 0);
SYSTEST_CASE_EX(mem, aslr_stack_randomized, "aslr stack randomized", test_aslr_stack_randomized, 1, 0);
#if defined(__x86_64__)
#ifdef OS01_SYSTEST
SYSTEST_CASE_EX(mem, aslr_pie, "aslr static pie", test_aslr_pie, 1, 0);
#endif
#endif
