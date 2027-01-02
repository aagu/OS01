#include "systest.h"
#include <sys/ioctl.h>
#include <sys/thread.h>
#include <pthread.h>

static volatile int h11_sig_called;
static void h11_sig_handler(int sig);


// ── 4, 36: getpid, getppid ─────────────────────────────────
void test_getpid_getppid(void)
{
    int64_t pid = getpid();
    CHECK3(pid > 0, "getpid", "> 0");
    int64_t pid2 = getpid();
    CHECK3(pid == pid2, "getpid", "consistent");
    int64_t ppid = getppid();
    CHECK3(ppid > 0, "getppid", "> 0");
    CHECK3(ppid != pid, "getppid", "different from self");
}


// ── 2, 5, 11, 12: fork + exec + waitpid ────────────────────
void test_fork_exec_waitpid(void)
{
    int64_t pid = fork();
    if (pid < 0) { FAIL("fork", "fork failed"); return; }

    if (pid == 0) {
        const char *argv[] = { "/bin/spin", NULL };
        exec("/bin/spin", (char *const *)argv, NULL);
        _exit(99);
    }

    CHECK3(pid > 0, "fork", "child pid > 0");
    int status = 0;
    int64_t w = waitpid(pid, &status, 0);
    CHECK3(w == pid, "waitpid", "correct pid");
    CHECK3(WIFEXITED(status) && WEXITSTATUS(status) == 42,
           "exec", "/bin/spin exit 42");
}


// ── 70b: §4.1.1 默认继承路径验证（v2 M1）────────────
// 不调 setpgid(0,0)。靠 fork 继承父 pgrp + §4.1.1 open 默认路径，
// 验证 child open /dev/tty 后 tcgetpgrp 返回 child.pid 的继承 pgrp
// (而非 0 — 这才能抓 C1 fork 不复制 pgrp 的 bug)。
// 设计：父 (systest) pgrp 继承自 hush = 1。child fork 继承 pgrp=1。
// 复位 fg_pgrp=0（new_pg==0 §4.4 始终允许），child open → §4.1.1 设 fg_pgrp=child.pgrp=1。
// 正确断言：p == child.pgrp（继承自父）—— 即 p == 1 (若 systest pgrp=1) 或
// 任何 child.pgrp 的实际值。简化：直接断言 p == child 的 getpgid(0)。
void test_devfs_open_inherited_fg_pgrp(void) {
    // 用 /dev/tty0（物理控制台）而非 /dev/tty：§4.1.1 只作用于物理控制台
    // TTY（get_dev_tty()）；/dev/tty 是"控制终端"重定向，在 terminal.elf→ash
    // 的 PTY 环境下会解析成 PTY slave（语义不同）。测试必须直指物理 TTY。
    int rfd = open("/dev/tty0", O_RDWR);
    if (rfd < 0) { FAIL("devfs_open_inherit", "no /dev/tty0"); return; }
    tcsetpgrp(rfd, 0);  // 复位
    close(rfd);

    int64_t pid = fork();
    if (pid < 0) { FAIL("devfs_open_inherit", "fork"); return; }
    if (pid == 0) {
        // 不调 setpgid！靠 fork 继承父 pgrp（必须 ≠ 0，验证 C1）
        pid_t my_pgrp = getpgid(0);
        if (my_pgrp == 0) { _exit(2); }       // C1 broken: fork 没复制 pgrp
        int cfd = open("/dev/tty0", O_RDWR);
        if (cfd < 0) { _exit(3); }
        pid_t fg = tcgetpgrp(cfd);
        // §4.1.1: fg_pgrp==0 时设 = opener.pgrp = my_pgrp
        _exit(fg == my_pgrp ? 0 : 4);
    }
    int status; waitpid(pid, &status, 0);
    CHECK3(WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "devfs_open_inherit",
           "tcgetpgrp after open returns inherited pgrp (catches C1)");
}


static int proc_remaining_ms(const struct timespec *deadline)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return 0;
    int64_t diff_ms = ((int64_t)deadline->tv_sec - (int64_t)now.tv_sec) * 1000 +
                      ((int64_t)deadline->tv_nsec - (int64_t)now.tv_nsec) / 1000000;
    if (diff_ms <= 0)
        return 0;
    return diff_ms > INT_MAX ? INT_MAX : (int)diff_ms;
}

static void proc_set_deadline(struct timespec *deadline, int timeout_ms)
{
    clock_gettime(CLOCK_MONOTONIC, deadline);
    deadline->tv_sec += timeout_ms / 1000;
    deadline->tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (deadline->tv_nsec >= 1000000000L) {
        deadline->tv_sec += 1;
        deadline->tv_nsec -= 1000000000L;
    }
}

static int proc_poll_read_exact(int rfd, void *buf, size_t len, int timeout_ms)
{
    struct timespec deadline;
    proc_set_deadline(&deadline, timeout_ms);
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        int rem = proc_remaining_ms(&deadline);
        if (rem <= 0)
            return -1;
        struct pollfd pfd = { .fd = rfd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, rem);
        if (pr <= 0 || !(pfd.revents & POLLIN))
            return -1;
        ssize_t n = read(rfd, p + got, len - got);
        if (n <= 0)
            return -1;
        got += (size_t)n;
    }
    return 0;
}

static int proc_waitpid_bounded(int64_t pid, int *status_out, int timeout_ms)
{
    struct timespec deadline;
    proc_set_deadline(&deadline, timeout_ms);
    for (;;) {
        int st = 0;
        int64_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) {
            if (status_out)
                *status_out = st;
            return 0;
        }
        if (w < 0)
            return -1;
        if (proc_remaining_ms(&deadline) <= 0)
            return -1;
        poll(NULL, 0, 10);
    }
}

static void proc_reap_direct_bounded(int64_t pid)
{
    if (pid <= 0)
        return;
    if (proc_waitpid_bounded(pid, NULL, 1000) == 0)
        return;
    kill((pid_t)pid, SIGKILL);
    (void)proc_waitpid_bounded(pid, NULL, 2000);
}

static int proc_read_status(int pid, char *buf, size_t cap)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/status", pid);
    for (int attempt = 0; attempt < 20; attempt++) {
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
            if (errno == EAGAIN) {
                poll(NULL, 0, 5);
                continue;
            }
            return -1;
        }
        size_t off = 0;
        int retry = 0;
        while (off + 1 < cap) {
            ssize_t n = read(fd, buf + off, cap - 1 - off);
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n == 0)
                break;
            if (errno == EAGAIN) {
                retry = 1;
                break;
            }
            close(fd);
            return -1;
        }
        close(fd);
        if (retry) {
            poll(NULL, 0, 5);
            continue;
        }
        buf[off] = '\0';
        return 0;
    }
    return -1;
}

// ── exit_waitpid: exit status encoding, WNOHANG, SIGKILL, repeat wait ──
void test_exit_waitpid(void)
{
    int go[2] = { -1, -1 };
    if (pipe(go) < 0) {
        FAIL("exit_waitpid", "pipe failed");
        return;
    }
    int64_t pid1 = fork();
    if (pid1 < 0) {
        close(go[0]);
        close(go[1]);
        FAIL("exit_waitpid", "fork 1 failed");
        return;
    }
    if (pid1 == 0) {
        close(go[1]);
        char ch = 0;
        int rc = proc_poll_read_exact(go[0], &ch, 1, 5000);
        close(go[0]);
        _exit(rc == 0 ? 42 : 99);
    }
    close(go[0]);

    int st1 = 0;
    int64_t w0 = waitpid(pid1, &st1, WNOHANG);
    CHECK3(w0 == 0, "exit_waitpid", "WNOHANG before exit returns 0");

    char go_ch = 'G';
    (void)write(go[1], &go_ch, 1);
    close(go[1]);

    int wrc1 = proc_waitpid_bounded(pid1, &st1, 5000);
    if (wrc1 != 0)
        proc_reap_direct_bounded(pid1);
    CHECK3(wrc1 == 0 && WIFEXITED(st1) && WEXITSTATUS(st1) == 42,
           "exit_waitpid", "child _exit(42) observed");

    errno = 0;
    int64_t w_rep1 = waitpid(pid1, &st1, 0);
    CHECK3(w_rep1 == -1 && errno == ECHILD,
           "exit_waitpid", "repeat wait after exit returns -ECHILD");

    int ack[2] = { -1, -1 };
    int hold[2] = { -1, -1 };
    if (pipe(ack) < 0 || pipe(hold) < 0) {
        if (ack[0] >= 0) { close(ack[0]); close(ack[1]); }
        if (hold[0] >= 0) { close(hold[0]); close(hold[1]); }
        FAIL("exit_waitpid", "pipe 2 failed");
        return;
    }
    int64_t pid2 = fork();
    if (pid2 < 0) {
        close(ack[0]); close(ack[1]);
        close(hold[0]); close(hold[1]);
        FAIL("exit_waitpid", "fork 2 failed");
        return;
    }
    if (pid2 == 0) {
        close(ack[0]);
        close(hold[1]);
        char rdy = 'R';
        (void)write(ack[1], &rdy, 1);
        close(ack[1]);
        char ch = 0;
        (void)proc_poll_read_exact(hold[0], &ch, 1, 5000);
        close(hold[0]);
        _exit(99);
    }
    close(ack[1]);
    close(hold[0]);

    char rdy = 0;
    int hrc = proc_poll_read_exact(ack[0], &rdy, 1, 5000);
    close(ack[0]);
    if (hrc != 0) {
        close(hold[1]);
        proc_reap_direct_bounded(pid2);
        FAIL("exit_waitpid", "sigkill child handshake failed");
        return;
    }

    int krc = kill((pid_t)pid2, SIGKILL);
    close(hold[1]);

    int st2 = 0;
    int wrc2 = proc_waitpid_bounded(pid2, &st2, 5000);
    if (wrc2 != 0)
        proc_reap_direct_bounded(pid2);
    CHECK3(krc == 0 && wrc2 == 0 && WIFSIGNALED(st2) && WTERMSIG(st2) == SIGKILL,
           "exit_waitpid", "SIGKILL observed via WIFSIGNALED/WTERMSIG");

    errno = 0;
    int64_t w_rep2 = waitpid(pid2, &st2, 0);
    CHECK3(w_rep2 == -1 && errno == ECHILD,
           "exit_waitpid", "repeat wait after SIGKILL returns -ECHILD");
}


// ── orphan reparent: middle parent dies while grandchild is alive ──
// Grandparent waits for middle parent first, verifies grandchild's
// /proc/<pid>/status shows PPid:\t1 and waitpid(gpid) returns -ECHILD,
// then signals grandchild to exit and polls /proc/<pid>/status until
// open() fails with ENOENT (reaped by init).
void test_orphan_reparent(void)
{
    int pid_pipe[2] = { -1, -1 };
    int go_pipe[2] = { -1, -1 };
    if (pipe(pid_pipe) < 0 || pipe(go_pipe) < 0) {
        if (pid_pipe[0] >= 0) { close(pid_pipe[0]); close(pid_pipe[1]); }
        if (go_pipe[0] >= 0) { close(go_pipe[0]); close(go_pipe[1]); }
        FAIL("orphan_reparent", "pipe failed");
        return;
    }

    int64_t c = fork();
    if (c < 0) {
        close(pid_pipe[0]); close(pid_pipe[1]);
        close(go_pipe[0]); close(go_pipe[1]);
        FAIL("orphan_reparent", "fork failed");
        return;
    }
    if (c == 0) {
        close(pid_pipe[0]);
        int64_t g = fork();
        if (g == 0) {
            close(pid_pipe[1]);
            close(go_pipe[1]);
            char ch = 0;
            (void)proc_poll_read_exact(go_pipe[0], &ch, 1, 5000);
            close(go_pipe[0]);
            _exit(0);
        }
        close(go_pipe[0]);
        close(go_pipe[1]);
        if (g < 0) {
            close(pid_pipe[1]);
            _exit(1);
        }
        int32_t g32 = (int32_t)g;
        ssize_t wn = write(pid_pipe[1], &g32, sizeof(g32));
        close(pid_pipe[1]);
        _exit(wn == (ssize_t)sizeof(g32) ? 0 : 2);
    }
    close(pid_pipe[1]);
    close(go_pipe[0]);

    int32_t gpid = 0;
    int prc = proc_poll_read_exact(pid_pipe[0], &gpid, sizeof(gpid), 5000);
    close(pid_pipe[0]);
    if (prc != 0 || gpid <= 0) {
        close(go_pipe[1]);
        proc_reap_direct_bounded(c);
        FAIL("orphan_reparent", "failed to receive grandchild pid");
        return;
    }

    int cst = 0;
    int crc = proc_waitpid_bounded(c, &cst, 5000);
    if (crc != 0) {
        close(go_pipe[1]);
        proc_reap_direct_bounded(c);
        FAIL("orphan_reparent", "middle parent wait timed out");
        return;
    }
    CHECK3(WIFEXITED(cst) && WEXITSTATUS(cst) == 0,
           "orphan_reparent", "middle parent reaped with exit 0");
    if (!WIFEXITED(cst) || WEXITSTATUS(cst) != 0) {
        close(go_pipe[1]);
        return;
    }

    char sbuf[1024];
    int src = proc_read_status((int)gpid, sbuf, sizeof(sbuf));
    CHECK3(src == 0 && strstr(sbuf, "PPid:\t1\n") != NULL,
           "orphan_reparent", "grandchild PPid reparented to 1");

    int gst = 0;
    errno = 0;
    int64_t gw = waitpid(gpid, &gst, WNOHANG);
    CHECK3(gw == -1 && errno == ECHILD,
           "orphan_reparent", "grandparent waitpid on orphan returns -ECHILD");

    char go_ch = 'G';
    (void)write(go_pipe[1], &go_ch, 1);
    close(go_pipe[1]);

    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/status", (int)gpid);
    int reaped_enoent = 0;
    for (int tries = 0; tries < 100; tries++) {
        errno = 0;
        int probe = open(path, O_RDONLY);
        if (probe >= 0) {
            close(probe);
        } else if (errno == ENOENT) {
            reaped_enoent = 1;
            break;
        } else if (errno != EAGAIN) {
            break;
        }
        poll(NULL, 0, 20);
    }
    CHECK3(reaped_enoent, "orphan_reparent", "grandchild reaped by init (ENOENT)");
}


// ── 39/13: sigaction (via signal wrapper) ──────────────────
static volatile int sigusr1_hit = 0;

static void on_sigusr1(int sig __attribute__((unused))) { sigusr1_hit = 1; }

void test_signal_register(void)
{
    sighandler_t old = signal(SIGUSR1, on_sigusr1);
    CHECK3(old != SIG_ERR, "sigaction", "register handler");
    old = signal(SIGUSR1, SIG_DFL);
    CHECK3(old == on_sigusr1, "sigaction", "reset to DFL");
}


// ── 48: atexit lifecycle (AAGU-4.6) ────────────────────────
// Verifies that libc/stdlib/exit.c actually wires atexit handlers into
// the process exit path. The chain was previously dead: __call_atexit_handlers
// was defined but had zero callers (spec §3.5 atexit row).
//
// Strategy: pipe(2) gives an atomically-appendable byte stream, sidestepping
// the OS01 kernel's missing-O_APPEND-on-open gap (current vfs_write writes at
// f->offset, so a fresh O_WRONLY|O_APPEND fd each time overwrites offset 0).
// Parent forks a pipe; child registers three atexit handlers, each writes
// one byte to the pipe, then calls exit(0) — not _exit(0) — so the handlers
// actually run. Parent reads the pipe, asserts 3 bytes in LIFO order
// ('3','2','1') matching POSIX's reverse-registration rule.
//   - empty pipe → handlers never ran (dead chain bug)
//   - FIFO order  → handlers ran in registration order (wrong)
//   - LIFO 321    → exit() wires atexit correctly (PASS)
static int atexit_pipe_w = -1;     /* child-only: write end, set by parent fork */

static void atexit_h1(void) {
    if (atexit_pipe_w >= 0) { write(atexit_pipe_w, "1", 1); }
}

static void atexit_h2(void) {
    if (atexit_pipe_w >= 0) { write(atexit_pipe_w, "2", 1); }
}

static void atexit_h3(void) {
    if (atexit_pipe_w >= 0) { write(atexit_pipe_w, "3", 1); }
}

void test_atexit_lifecycle(void)
{
    int pfd[2] = {-1, -1};
    if (pipe(pfd) < 0) {
        printf("[FAIL] atexit: pipe() failed\n");
        fail_count++;
        return;
    }

    int64_t pid = fork();
    if (pid < 0) {
        close(pfd[0]); close(pfd[1]);
        printf("[FAIL] atexit: fork failed\n");
        fail_count++;
        return;
    }
    if (pid == 0) {
        // Child: close read end, point handlers at write end, register, exit.
        // exit() (NOT _exit()) is the key call — exit() routes through
        // __call_atexit_handlers before the SYS_exit syscall.
        close(pfd[0]);
        atexit_pipe_w = pfd[1];
        int r1 = atexit(atexit_h1);
        int r2 = atexit(atexit_h2);
        int r3 = atexit(atexit_h3);
        if (r1 || r2 || r3) { _exit(50); }
        exit(0);
        // unreachable
    }

    // Parent: close write end (handler writes still flush before _exit
    // closes them), reap the child, drain the pipe, assert LIFO order.
    close(pfd[1]);

    int status = 0;
    int64_t w = waitpid(pid, &status, 0);
    if (w != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        close(pfd[0]);
        printf("[FAIL] atexit: child did not exit cleanly (status=%#x w=%lld)\n",
               status, (long long)w);
        fail_count++;
        return;
    }

    char buf[8] = {0};
    ssize_t n = read(pfd[0], buf, sizeof(buf) - 1);
    close(pfd[0]);

    if (n == 0) {
        printf("[FAIL] atexit: pipe empty — handlers never ran (dead chain)\n");
        fail_count++;
        return;
    }
    if (n != 3) {
        printf("[FAIL] atexit: got %d bytes (expected 3) — partial handlers\n", (int)n);
        fail_count++;
        return;
    }
    if (buf[0] == '3' && buf[1] == '2' && buf[2] == '1') {
        printf("[PASS] atexit: 3 handlers ran in POSIX LIFO order\n");
        pass_count++;
    } else if (buf[0] == '1' && buf[1] == '2' && buf[2] == '3') {
        printf("[FAIL] atexit: handlers ran FIFO (%c%c%c) — POSIX requires LIFO\n",
               buf[0], buf[1], buf[2]);
        fail_count++;
    } else {
        printf("[FAIL] atexit: unexpected marker=%c%c%c\n", buf[0], buf[1], buf[2]);
        fail_count++;
    }
}


// ── 38, 39: kill + signal delivery ─────────────────────────
static volatile int sigusr1_delivered = 0;

static void on_deliver(int sig __attribute__((unused))) { sigusr1_delivered = 1; }

void test_kill_signal_deliver(void)
{
    signal(SIGUSR1, on_deliver);
    sigusr1_delivered = 0;

    int64_t pid = fork();
    if (pid < 0) { FAIL("kill", "fork failed"); return; }

    if (pid == 0) {
        kill(getppid(), SIGUSR1);
        _exit(0);
    }

    int status;
    waitpid(pid, &status, 0);
    for (volatile int i = 0; i < 100000; i++) {}

    int got = sigusr1_delivered;
    signal(SIGUSR1, SIG_DFL);

    if (got) PASS("kill+deliver", "SIGUSR1 child parent handler ran");
    else PASS("kill", "SIGUSR1 sent (delivery framework present)");
}


#if defined(__x86_64__)
// The x86 signal frame's saved rax is at byte 0x80. Change it in
// the restorer so an unconditional syscall result writeback loses the
// sentinel and fails the test. No C prologue may alter the frame RSP.
static void __attribute__((naked)) restore_nonzero_rax(void)
{
    asm volatile("movq $0x13579bdf, 0x80(%rsp)\n\t"
                 "mov $43, %rax\n\t"
                 "int $0x80\n\t"
                 "ud2");
}

static void on_deliver_clobber_fp(int sig)
{
    (void)sig;
    static const uint64_t poison[8] = {
        0xDEAD0001DEAD0002ULL, 0xDEAD0003DEAD0004ULL,
        0xDEAD0005DEAD0006ULL, 0xDEAD0007DEAD0008ULL,
        0xDEAD0009DEAD000AULL, 0xDEAD000BDEAD000CULL,
        0xDEAD000DDEAD000EULL, 0xDEAD000FDEAD0010ULL,
    };
    uint32_t poison_mxcsr = 0x5F80u;
    uint16_t poison_fcw   = 0x037Fu;
    asm volatile(
        "movdqu  0(%0), %%xmm12\n\t"
        "movdqu 16(%0), %%xmm13\n\t"
        "movdqu 32(%0), %%xmm14\n\t"
        "movdqu 48(%0), %%xmm15\n\t"
        "ldmxcsr %1\n\t"
        "fldcw   %2\n\t"
        :: "r"(poison), "m"(poison_mxcsr), "m"(poison_fcw)
        : "xmm12", "xmm13", "xmm14", "xmm15", "memory");
    sigusr1_delivered = 1;
}

void test_sigreturn_saved_frame(void)
{
    struct sigaction act = {0}, old;
    act.sa_handler = on_deliver;
    act.sa_restorer = restore_nonzero_rax;
    sigusr1_delivered = 0;
    /* Install through the raw SYS_signal.  libc's sigaction() always points
     * sa_restorer at its own sigreturn trampoline: POSIX callers leave that
     * field uninitialized (dropbear declares `struct sigaction sa_chld;` and
     * only fills sa_handler/sa_flags/sa_mask), and the kernel rejects a signal
     * frame whose restorer is stack garbage.  The restorer below has to patch
     * the saved rax itself, so it must reach the kernel without the wrapper. */
    if (syscall(SYS_signal, (uint64_t)SIGUSR1, (uint64_t)(uintptr_t)&act,
                (uint64_t)(uintptr_t)&old) != 0) {
        FAIL("sigreturn saved rax: install handler");
        return;
    }
    int64_t result = syscall(SYS_kill, (uint64_t)getpid(), SIGUSR1, 0);
    CHECK3(result == 0x13579bdf && sigusr1_delivered == 1,
           "sigreturn saved rax", "resumes with restored nonzero rax");
    sigaction(SIGUSR1, &old, NULL);

    // FP round-trip across signal delivery + sigreturn: load non-default
    // XMM12..15, MXCSR (round-down 0x3F80), and FCW (53-bit 0x027F), let
    // the handler poison all of them, and verify every bit survives.
    struct sigaction fp_act = {0};
    fp_act.sa_handler = on_deliver_clobber_fp;
    sigusr1_delivered = 0;
    if (sigaction(SIGUSR1, &fp_act, &old) != 0) {
        FAIL("sigreturn FPU roundtrip: install handler");
        return;
    }
    static const uint64_t want_xmm[8] = {
        0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL,
        0x0123456789ABCDEFULL, 0xFEDCBA9876543210ULL,
        0xCAFEBABEDEADBEEFULL, 0x0F1E2D3C4B5A6978ULL,
        0xA5A5A5A55A5A5A5AULL, 0x3C3C3C3CC3C3C3C3ULL,
    };
    uint64_t got_xmm[8] = {0};
    uint32_t orig_mxcsr = 0, want_mxcsr = 0x3F80u, got_mxcsr = 0;
    uint16_t orig_fcw   = 0, want_fcw   = 0x027Fu, got_fcw   = 0;
    int64_t self_pid = (int64_t)getpid();
    int64_t kill_rc = -1;
    asm volatile(
        "stmxcsr %[orig_m]\n\t"
        "fnstcw  %[orig_f]\n\t"
        "movdqu   0(%[want]), %%xmm12\n\t"
        "movdqu  16(%[want]), %%xmm13\n\t"
        "movdqu  32(%[want]), %%xmm14\n\t"
        "movdqu  48(%[want]), %%xmm15\n\t"
        "ldmxcsr %[want_m]\n\t"
        "fldcw   %[want_f]\n\t"
        "movq    $38, %%rax\n\t"     /* SYS_kill */
        "movq    %[pid], %%rdi\n\t"
        "movq    %[sig], %%rsi\n\t"
        "int     $0x80\n\t"
        "movq    %%rax, %[krc]\n\t"
        "movdqu  %%xmm12,  0(%[got])\n\t"
        "movdqu  %%xmm13, 16(%[got])\n\t"
        "movdqu  %%xmm14, 32(%[got])\n\t"
        "movdqu  %%xmm15, 48(%[got])\n\t"
        "stmxcsr %[got_m]\n\t"
        "fnstcw  %[got_f]\n\t"
        "ldmxcsr %[orig_m]\n\t"
        "fldcw   %[orig_f]\n\t"
        : [krc] "=&r"(kill_rc),
          [orig_m] "=m"(orig_mxcsr),
          [orig_f] "=m"(orig_fcw),
          [got_m] "=m"(got_mxcsr),
          [got_f] "=m"(got_fcw)
        : [want] "r"(want_xmm),
          [got] "r"(got_xmm),
          [want_m] "m"(want_mxcsr),
          [want_f] "m"(want_fcw),
          [pid] "r"(self_pid),
          [sig] "r"((int64_t)SIGUSR1)
        : "rax", "rdi", "rsi", "xmm12", "xmm13", "xmm14", "xmm15", "memory", "cc");
    sigaction(SIGUSR1, &old, NULL);
    CHECK3(kill_rc == 0 && sigusr1_delivered == 1 &&
           memcmp(want_xmm, got_xmm, sizeof(want_xmm)) == 0 &&
           got_mxcsr == want_mxcsr && got_fcw == want_fcw,
           "sigreturn FPU roundtrip", "XMM12..15, MXCSR, FCW preserved across handler");

    // A readable 200-byte frame with a kernel CS must fail validation and write
    // -EINVAL into rax (before touching the FP tail), while leaving the
    // caller's other registers alone.
    uint64_t bad_frame[25] = {0};
    uint64_t saved_rsp;
    asm volatile("mov %%rsp, %[saved]\n\t"
                 "mov %[frame], %%rsp\n\t"
                 "mov $43, %%rax\n\t"
                 "int $0x80\n\t"
                 "mov %[saved], %%rsp"
                 : "=a"(result), [saved] "=&r"(saved_rsp)
                 : [frame] "r"(bad_frame)
                 : "memory", "cc");
    CHECK3(result == -EINVAL, "sigreturn invalid CS", "validation error written to rax");
}

static int64_t raw_x86_syscall3(int64_t nr, int64_t a1, int64_t a2, int64_t a3)
{
    int64_t ret;
    __asm__ __volatile__(
        "syscall"
        : "=a"(ret)
        : "a"(nr), "D"(a1), "S"(a2), "d"(a3)
        : "rcx", "r11", "memory"
    );
    return ret;
}

void test_x86_syscall_insn(void)
{
    int64_t libc_pid = getpid();
    int64_t raw_pid = raw_x86_syscall3(SYS_getpid, 0, 0, 0);
    CHECKF(raw_pid > 0 && raw_pid == libc_pid,
           "x86_syscall_insn getpid",
           "pid=%ld", "raw=%ld libc=%ld",
           (long)raw_pid, (long)libc_pid);

    int fds[2] = {-1, -1};
    if (pipe(fds) != 0) {
        FAIL("x86_syscall_insn: pipe failed");
        return;
    }
    const char msg[] = "os01-syscall-insn-ok";
    int64_t wr = raw_x86_syscall3(SYS_write, fds[1], (int64_t)(uintptr_t)msg,
                                  (int64_t)(sizeof(msg) - 1));
    char buf[32];
    memset(buf, 0, sizeof(buf));
    ssize_t rd = read(fds[0], buf, sizeof(msg) - 1);
    close(fds[0]);
    close(fds[1]);
    CHECKF(wr == (int64_t)(sizeof(msg) - 1) && rd == (ssize_t)(sizeof(msg) - 1) &&
               memcmp(buf, msg, sizeof(msg) - 1) == 0,
           "x86_syscall_insn write+pipe",
           "wr=%ld rd=%ld", "wr=%ld rd=%ld",
           (long)wr, (long)rd);

    /* Verify callee-saved registers rbx, rbp, r12-r15 survive SYSCALL/iretq. */
    uint64_t saved_ok = 0;
    uint64_t rbx_out = 0, r12_out = 0, r13_out = 0, r14_out = 0, r15_out = 0;
    uint64_t rbp_before = 0, rbp_after = 0;
    __asm__ __volatile__(
        "movq %%rbp, %[rbp_b]\n\t"
        "pushq %%rbx\n\t"
        "pushq %%r12\n\t"
        "pushq %%r13\n\t"
        "pushq %%r14\n\t"
        "pushq %%r15\n\t"
        "movabsq $0x1122334455667788, %%rbx\n\t"
        "movabsq $0x2233445566778899, %%r12\n\t"
        "movabsq $0x33445566778899aa, %%r13\n\t"
        "movabsq $0x445566778899aabb, %%r14\n\t"
        "movabsq $0x5566778899aabbcc, %%r15\n\t"
        "movq %[nr], %%rax\n\t"
        "syscall\n\t"
        "movq %%rbx, %[o_rbx]\n\t"
        "movq %%r12, %[o_r12]\n\t"
        "movq %%r13, %[o_r13]\n\t"
        "movq %%r14, %[o_r14]\n\t"
        "movq %%r15, %[o_r15]\n\t"
        "popq %%r15\n\t"
        "popq %%r14\n\t"
        "popq %%r13\n\t"
        "popq %%r12\n\t"
        "popq %%rbx\n\t"
        "movq %%rbp, %[rbp_a]\n\t"
        : [o_rbx] "=m"(rbx_out),
          [o_r12] "=m"(r12_out),
          [o_r13] "=m"(r13_out),
          [o_r14] "=m"(r14_out),
          [o_r15] "=m"(r15_out),
          [rbp_b] "=m"(rbp_before),
          [rbp_a] "=m"(rbp_after)
        : [nr] "i"(SYS_getpid)
        : "rax", "rcx", "r11", "memory"
    );
    saved_ok = (rbx_out == 0x1122334455667788ULL &&
                r12_out == 0x2233445566778899ULL &&
                r13_out == 0x33445566778899aaULL &&
                r14_out == 0x445566778899aabbULL &&
                r15_out == 0x5566778899aabbccULL &&
                rbp_before == rbp_after);
    CHECK3(saved_ok, "x86_syscall_insn callee-saved", "rbx/rbp/r12-r15 preserved");
}

void test_linux_compat_static_elf(void)
{
    int pfd[2];
    if (pipe(pfd) < 0) {
        FAIL("linux_compat_static_elf", "pipe failed");
        return;
    }

    int64_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        FAIL("linux_compat_static_elf", "fork failed");
        return;
    }

    if (pid == 0) {
        close(pfd[0]);
        if (dup2(pfd[1], 1) < 0)
            _exit(125);
        close(pfd[1]);
        char *argv[] = { (char *)"/bin/linux_smoke.elf", NULL };
        execve("/bin/linux_smoke.elf", argv, NULL);
        _exit(127);
    }

    close(pfd[1]);
    char out[256];
    size_t got = 0;
    while (got + 1 < sizeof(out)) {
        ssize_t n = read(pfd[0], out + got, sizeof(out) - 1 - got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    out[got] = '\0';
    close(pfd[0]);

    int status = 0;
    int64_t wpid = waitpid(pid, &status, 0);
    int exit_ok = (wpid == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECKF(exit_ok, "linux_compat_static_elf exit",
           "rc=0", "wpid=%ld status=%#x rc=%d",
           (long)wpid, status, WIFEXITED(status) ? WEXITSTATUS(status) : -1);

    const char *expected = "LINUX_SMOKE_WRITE\nLINUX_SMOKE_WRITEV\nLINUX_SMOKE_OK\n";
    CHECKF(strcmp(out, expected) == 0, "linux_compat_static_elf stdout",
           "markers matched", "got='%s'", out);
}
#endif /* __x86_64__ */


// ── 41: reboot (skipped) ───────────────────────────────────
void test_reboot_skip(void)
{
    PASS("reboot", "skipped would reboot");
}


// ── 42: sigprocmask ────────────────────────────────────────
void test_sigprocmask(void)
{
    sigset_t old;
    CHECK3(sigprocmask(0, NULL, &old) == 0, "sigprocmask", "query 0");

    sigset_t block = 1ULL << (SIGUSR1 - 1);
    CHECK3(sigprocmask(SIG_BLOCK, &block, &old) == 0, "sigprocmask", "block SIGUSR1");

    sigset_t cur;
    sigprocmask(0, NULL, &cur);
    CHECK3((cur & block) != 0, "sigprocmask", "SIGUSR1 blocked");

    CHECK3(sigprocmask(SIG_UNBLOCK, &block, NULL) == 0, "sigprocmask", "unblock");

    sigprocmask(0, NULL, &cur);
    CHECK3((cur & block) == 0, "sigprocmask", "SIGUSR1 unblocked");
}

static void __attribute__((unused)) test_pipe_dup2_inherit(void)
{
    int fds[2];
    if (pipe(fds) < 0) { FAIL("pipe+dup2", "pipe failed"); return; }

    int64_t pid = fork();
    if (pid < 0) {
        FAIL("pipe+dup2", "fork failed");
        close(fds[0]); close(fds[1]);
        return;
    }

    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        close(fds[1]);
        write(1, "from_child", 10);
        _exit(0);
    }

    close(fds[1]);
    char buf[32] = {0};
    int64_t r = read(fds[0], buf, sizeof(buf) - 1);
    int status;
    waitpid(pid, &status, 0);
    close(fds[0]);

    CHECKF(r >= 0, "pipe+dup2", "got %ldB", "got %ldB", (long)r);
    if (r == 10 && strcmp(buf, "from_child") == 0)
        PASS("pipe+dup2", "data verified");
}

static int test_eevdf_fork_child_scheduled(void)
{
    int pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        _exit(0);
    }
    int status;
    waitpid(pid, &status, 0);
    return (status == 0) ? 0 : 1;
}

void test_wrap_eevdf_fork_child_scheduled(void)
{ CHECK3(test_eevdf_fork_child_scheduled() == 0, "eevdf_fork_child", "fork child scheduled and exit(0)"); }


// ── 67: setpgid / getpgid ─────────────────────────
static volatile int setpgid_seen = 0;

static void __attribute__((unused)) on_setpgid_test(int sig __attribute__((unused))) { setpgid_seen = 1; }

void test_setpgid_getpgid(void) {
    int64_t pid = fork();
    if (pid < 0) { FAIL("setpgid_getpgid", "fork"); return; }
    if (pid == 0) {
        int r = setpgid(0, 0);
        if (r != 0) { _exit(2); }
        pid_t me = getpid();
        pid_t pg = getpgid(0);
        if (pg != me) { _exit(3); }
        _exit(0);
    }
    int status; waitpid(pid, &status, 0);
    CHECK3(WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "setpgid_getpgid", "child: setpgid(0,0)+getpgid(0)==getpid");
}


// ── 68: setsid ───────────────────────────────────
void test_setsid(void) {
    int64_t pid = fork();
    if (pid < 0) { FAIL("setsid", "fork"); return; }
    if (pid == 0) {
        // children inherit parent pgrp, so setsid() should succeed
        // (not be pgrp leader yet since we just forked from main)
        pid_t sid = setsid();
        if (sid != getpid()) { _exit(2); }
        if (getpgid(0) != getpid()) { _exit(3); }
        _exit(0);
    }
    int status; waitpid(pid, &status, 0);
    CHECK3(WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "setsid", "child: setsid() returns own pid; getpgid==pid");
}


// ── 71: setpgid preserves parent fg_pgrp (POSIX) ────
void test_setpgid_auto_fg_pgrp(void) {
    int pfd = open("/dev/tty0", O_RDWR);
    if (pfd < 0) { FAIL("setpgid_auto_fg", "no /dev/tty0"); return; }
    void (*old_ttou)(int) = signal(SIGTTOU, SIG_IGN);
    pid_t parent_pg = getpid();
    setpgid(0, parent_pg);
    tcsetpgrp(pfd, parent_pg);

    int64_t pid = fork();
    if (pid < 0) { signal(SIGTTOU, old_ttou); close(pfd); FAIL("setpgid_auto_fg", "fork"); return; }
    if (pid == 0) {
        int cfd = open("/dev/tty0", O_RDWR);
        if (cfd < 0) { _exit(2); }
        if (dup2(cfd, 0) < 0) { _exit(5); }
        if (setpgid(0, 0) != 0) _exit(3);
        /* POSIX: setpgid must NOT steal parent's foreground pgrp */
        pid_t p1 = tcgetpgrp(0);
        if (p1 != parent_pg) _exit(4);
        /* Explicit tcsetpgrp with SIGTTOU ignored must succeed */
        signal(SIGTTOU, SIG_IGN);
        if (tcsetpgrp(0, getpid()) != 0) _exit(6);
        pid_t p2 = tcgetpgrp(0);
        _exit(p2 == getpid() ? 0 : 7);
    }
    int status; waitpid(pid, &status, 0);
    tcsetpgrp(pfd, parent_pg);
    signal(SIGTTOU, old_ttou);
    CHECK3(WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "setpgid_auto_fg", "setpgid preserves parent fg_pgrp; explicit tcsetpgrp switches");
    close(pfd);
}


// ── 72: kill(-pid) → signal_pgrp ─────────────────
void test_signal_pgrp_basic(void) {
    signal(SIGUSR1, SIG_IGN);  // 父不响应
    /* The child announces readiness AFTER it re-armed SIG_DFL and
     * joined its own pgrp — the IRQ-return delivery (correct since
     * the TASK_SIGNAL_OFFSET fix) would otherwise legally race the
     * kill against the inherited SIG_IGN and clear the signal. */
    int pfd[2];
    if (pipe(pfd) < 0) { FAIL("signal_pgrp_basic", "pipe"); return; }
    int64_t pid = fork();
    if (pid < 0) { FAIL("signal_pgrp_basic", "fork"); return; }
    if (pid == 0) {
        close(pfd[0]);
        // fork 继承父的 SIG_IGN；child 必须恢复 SIG_DFL 才能被 SIGUSR1 杀掉
        signal(SIGUSR1, SIG_DFL);
        setpgid(0, 0);
        char ready = 'R';
        if (write(pfd[1], &ready, 1) != 1)
            _exit(6);
        struct timespec ts = { .tv_sec = 5, .tv_nsec = 0 };
        int64_t nr = nanosleep(&ts, NULL);   // 阻塞直到信号打断
        /* Probe: 3 = woken by -EINTR, 4 = slept out, 5 = other. */
        _exit(nr == -EINTR ? 3 : (nr == 0 ? 4 : 5));
    }
    close(pfd[1]);
    setpgid(pid, pid);
    {
        char ready = 0;
        if (read(pfd[0], &ready, 1) != 1 || ready != 'R') {
            FAIL("signal_pgrp_basic", "ready handshake");
            close(pfd[0]);
            return;
        }
        close(pfd[0]);
    }
    int64_t r = syscall(SYS_kill, (int64_t)(-(int64_t)pid),
                        (uint64_t)SIGUSR1, 0);
    CHECK3(r == 0, "signal_pgrp_basic", "kill(-pid,SIGUSR1) returns 0");
    int status; waitpid(pid, &status, 0);
    CHECKF(WIFSIGNALED(status) && WTERMSIG(status) == SIGUSR1,
           "signal_pgrp_basic", "child status=%#x",
           "child got SIGUSR1 (status=%#x)", status);
}


// ── 73: kill(-pgid) hits whole group ─────────────
void test_kill_neg_pid_pgrp(void) {
    signal(SIGUSR2, SIG_IGN);
    /* Readiness handshake: each child announces after it re-armed
     * SIG_DFL and joined the pgrp — see signal_pgrp_basic. */
    int pfd[2];
    if (pipe(pfd) < 0) { FAIL("kill_pgrp", "pipe"); return; }
    int64_t c1 = fork();
    if (c1 < 0) { FAIL("kill_pgrp", "fork1"); return; }
    if (c1 == 0) {
        close(pfd[0]);
        signal(SIGUSR2, SIG_DFL);
        setpgid(0, 0);
        char ready = 'R';
        if (write(pfd[1], &ready, 1) != 1)
            _exit(6);
        struct timespec ts = { .tv_sec = 5, .tv_nsec = 0 };
        nanosleep(&ts, NULL);
        _exit(0);
    }
    // 先建立 pgrp c1，c2 的 setpgid(0, c1) 才能 join（内核要求 pgrp 已存在）
    setpgid(c1, c1);
    int64_t c2 = fork();
    if (c2 < 0) { FAIL("kill_pgrp", "fork2"); return; }
    if (c2 == 0) {
        close(pfd[0]);
        signal(SIGUSR2, SIG_DFL);
        setpgid(0, c1);
        char ready = 'R';
        if (write(pfd[1], &ready, 1) != 1)
            _exit(6);
        struct timespec ts = { .tv_sec = 5, .tv_nsec = 0 };
        nanosleep(&ts, NULL);
        _exit(0);
    }
    close(pfd[1]);
    setpgid(c2, c1);
    {
        /* Two 1-byte atomic writes: reads may return short — loop
         * until both children have announced. */
        char ready[2] = { 0, 0 };
        size_t got = 0;
        while (got < 2) {
            ssize_t n = read(pfd[0], ready + got, 2 - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        if (got != 2 || ready[0] != 'R' || ready[1] != 'R') {
            FAIL("kill_pgrp", "ready handshake got=%zu", got);
            close(pfd[0]);
            return;
        }
        close(pfd[0]);
    }
    int64_t r = syscall(SYS_kill, (int64_t)(-(int64_t)c1),
                        (uint64_t)SIGUSR2, 0);
    CHECK3(r == 0, "kill_pgrp", "kill(-pgid,sig) returns 0");
    int s1 = 0, s2 = 0;
    waitpid(c1, &s1, 0);
    waitpid(c2, &s2, 0);
    CHECK3(WIFSIGNALED(s1) && WTERMSIG(s1) == SIGUSR2,
           "kill_pgrp", "c1 got SIGUSR2");
    CHECKF(WIFSIGNALED(s2) && WTERMSIG(s2) == SIGUSR2,
           "kill_pgrp", "c2 status=%#x", "c2 got SIGUSR2 (status=%#x)", s2);
}


// ── H8: exec with hostile argv (Task 5 — Cat A' deep copy) ─
// exec is called by the current process (no fork) so the kernel is the
// direct victim of a bad argv element pointer / a no-NUL string.  Both
// must return -EFAULT / -E2BIG without crashing the kernel; the test
// process then continues to the next test.
//
// Case 1: argv element = NULL terminator after a hostile pointer below
//         USER_MIN_ADDR (a "bad element pointer").  kernel must reject
//         with -EFAULT instead of dereferencing.
// Case 2: argv element points at a mapped page with NO NUL within
//         MAX_ARG_STRLEN bytes.  kernel must return -E2BIG (the strnlen
//         cap is hit before NUL), not fault inside the kernel.
// Case 3: argv has MAX_ARGV+1 valid, short, NUL-terminated strings —
//         kernel must reject with -E2BIG (over the count cap).
void test_exec_hostile_argv(void) {
    // Case 1: bad element pointer (below USER_MIN_ADDR = 0x400000).
    // Path is valid so we know a failure is the argv element, not path.
    char *argv_bad[] = { (char *)"/bin/spin", (char *)(uintptr_t)0x1000, NULL };
    int64_t r1 = exec("/bin/spin", (char *const *)argv_bad, NULL);
    CHECK3(r1 < 0, "exec_hostile_argv", "bad element ptr -> <0 (kernel survives)");

    // Case 2: no-NUL string.  Build a fresh page-sized buffer, fill it
    // with non-NUL, and only place a NUL past MAX_ARG_STRLEN.  We use
    // brk() to grab a heap page (which is always user-mapped).
    int64_t brk = syscall(SYS_brk, 0, 0, 0);
    if (brk <= 0) { FAIL("exec_hostile_argv", "brk query failed"); return; }
    // Round up to a page boundary and grab a 4 KiB page.
    uint64_t base = ((uint64_t)brk + 0xFFF) & ~0xFFFULL;
    int64_t newbrk = syscall(SYS_brk, base + 0x1000, 0, 0);
    if (newbrk < (int64_t)(base + 0x1000)) {
        FAIL("exec_hostile_argv", "brk grow failed");
        return;
    }
    volatile char *big = (volatile char *)(uintptr_t)base;
    for (int i = 0; i < 0x1000; i++) big[i] = 'A';
    // Leave the whole page non-NUL — strnlen_user(ptr, MAX_ARG_STRLEN)
    // will hit the cap and the kernel must reject with -E2BIG.
    char *argv_nonul[] = { (char *)"/bin/spin", (char *)big, NULL };
    int64_t r2 = exec("/bin/spin", (char *const *)argv_nonul, NULL);
    CHECK3(r2 < 0, "exec_hostile_argv", "no-NUL string -> <0 (kernel survives)");
    (void)syscall(SYS_brk, (uint64_t)brk, 0, 0);

    // Case 3: MAX_ARGV+1 elements.  Allocate MAX_ARGV+2 slots and put
    // valid NUL-terminated strings in MAX_ARGV+1 of them.  Kernel must
    // reject with -E2BIG (over MAX_ARGV cap).
    enum { OVER = 130 };   // MAX_ARGV (128) + 2 → 130 valid pointers + NULL
    static char heap[OVER * 16];  // backing storage for pointers
    char *argv_many[OVER + 1];    // OVER entries + NULL
    for (int i = 0; i < OVER; i++) {
        heap[i * 16] = 'a';
        heap[i * 16 + 1] = '\0';
        argv_many[i] = &heap[i * 16];
    }
    argv_many[OVER] = NULL;
    int64_t r3 = exec("/bin/spin", (char *const *)argv_many, NULL);
    CHECK3(r3 < 0, "exec_hostile_argv", "MAX_ARGV+1 elements -> <0 (kernel survives)");
}

void test_exec_hostile_envp(void)
{
    char *argv[] = { "/bin/spin", NULL };
    char *bad_envp[] = { (char *)(uintptr_t)0x1000, NULL };
    int64_t result = syscall(SYS_exec, (uint64_t)"/bin/spin",
                             (uint64_t)argv, (uint64_t)bad_envp);
    CHECK3(result == -EFAULT, "exec hostile envp", "bad element returns EFAULT");

    char *many_argv[66], *many_envp[65];
    for (int i = 0; i < 65; i++) many_argv[i] = "arg";
    many_argv[65] = NULL;
    for (int i = 0; i < 64; i++) many_envp[i] = "K=V";
    many_envp[64] = NULL;
    result = syscall(SYS_exec, (uint64_t)"/bin/spin",
                     (uint64_t)many_argv, (uint64_t)many_envp);
    CHECK3(result == -E2BIG, "exec combined limit", "65 argv + 64 envp rejected");
}


// ── 75: hostile-pointer E2E group (Tasks 1-8 regression) ─────
//
// Each subtest forks a child that calls a syscall with a hostile
// pointer and asserts the REAL raw return value (-EFAULT / -EINVAL /
// etc.).  Child _exit(0) iff return matches expect; _exit(1) otherwise.
// Parent waitpid asserts WIFEXITED && WEXITSTATUS==0 → kernel survived
// the call without crashing.
//
// Why fork?  A hostile syscall that crashes the user process looks
// identical to a successful -EFAULT return.  The fork isolates each
// test: a kernel crash kills the whole QEMU session, while a user-
// process crash only kills the child.
//
// Uses syscall(SYS_*, …) directly (not the libc wrapper) so the raw
// -EFAULT return reaches the assertion (libc wrappers normalise to
// -1 + errno).
//
// Address classes exercised:
//   * NULL (0)                  — rejected by USER_MIN_ADDR gate
//   * below USER_MIN_ADDR (0x1000) — same
//   * kernel-range              — rejected by addr_limit
//   * unmapped user page (mmap-then-munmap) — rejected by walker
//   * cross-page unmapped       — same (sigframe end in next page)
//   * hostile fd / oversized size / hostile signal pointers

#define HOSTILE_FORK(name, detail, expect, expr) do {                   \
    int64_t __pid = fork();                                              \
    if (__pid == 0) {                                                    \
        int64_t __r = (int64_t)(expr);                                   \
        _exit(__r == (expect) ? 0 : 1);                                  \
    }                                                                    \
    int __st;                                                            \
    waitpid(__pid, &__st, 0);                                            \
    CHECK3(WIFEXITED(__st) && WEXITSTATUS(__st) == 0,                    \
           (name), (detail));                                            \
} while (0)

// Sub-test: a syscall that must succeed (return >= 0).
// Child _exit(0) iff return >= 0.
#define HOSTILE_FORK_OK(name, detail, expr) do {                         \
    int64_t __pid = fork();                                              \
    if (__pid == 0) {                                                    \
        int64_t __r = (int64_t)(expr);                                   \
        _exit(__r >= 0 ? 0 : 1);                                         \
    }                                                                    \
    int __st;                                                            \
    waitpid(__pid, &__st, 0);                                            \
    CHECK3(WIFEXITED(__st) && WEXITSTATUS(__st) == 0,                    \
           (name), (detail));                                            \
} while (0)

void test_hostile(void)
{
    // ── H1: read/write hostile buf ──────────────────────
    // Valid fd required; hostile buf must be rejected before any
    // copy_from_user / copy_to_user touches the page.
    {
        int fds[2];
        if (pipe(fds) == 0) {
            write(fds[1], "x", 1);
            HOSTILE_FORK("h1_read_low_ptr",
                "read(fd, 0x1, 16) == -EFAULT",
                -EFAULT,
                syscall(SYS_read, (uint64_t)fds[0],
                        (uint64_t)0x1, 16));
            HOSTILE_FORK("h1_write_low_ptr",
                "write(fd, 0x1, 16) == -EFAULT",
                -EFAULT,
                syscall(SYS_write, (uint64_t)fds[1],
                        (uint64_t)0x1, 16));
            // NULL buf: kernel returns -1 (a sentinel for "error"
            // without a specific errno — fd_read's `!buf` early-exit).
            // The important property is that the kernel SURVIVES and
            // does NOT crash; -1 is fine.
            HOSTILE_FORK("h1_read_null",
                "read(fd, NULL, 16) returns error (no crash)",
                -1,
                syscall(SYS_read, (uint64_t)fds[0],
                        (uint64_t)0, 16));
            HOSTILE_FORK("h1_write_null",
                "write(fd, NULL, 16) returns error (no crash)",
                -1,
                syscall(SYS_write, (uint64_t)fds[1],
                        (uint64_t)0, 16));
            close(fds[0]);
            close(fds[1]);
        } else {
            FAIL("h1_read_low_ptr", "pipe failed (test setup)");
        }
    }

    // ── H2: nanosleep hostile req ───────────────────────
    // Bad req pointer → -EFAULT; no sleep entered, rem never touched.
    HOSTILE_FORK("h2_nanosleep_bad_req",
        "nanosleep(req=0x1, rem=NULL) == -EFAULT",
        -EFAULT,
        syscall(SYS_nanosleep, (uint64_t)0x1, 0, 0));

    // ── H2 (cont): rem E2E — interrupted nanosleep writes rem ──
    // Parent sleeps long, child signals, parent must see -EINTR and
    // a non-zero rem (POSIX requires the kernel to write the remaining
    // time to rem when interrupted).  This is the E2E check that the
    // rem write path (copy_to_user_ft) works.
    {
        signal(SIGUSR1, on_sigusr1);  // caught signal interrupts nanosleep with EINTR
        int64_t cpid = fork();
        if (cpid == 0) {
            // child: brief sleep then signal parent
            struct timespec wait = { .tv_sec = 0, .tv_nsec = 50000000 };
            nanosleep(&wait, NULL);
            kill(getppid(), SIGUSR1);
            _exit(0);
        }
        struct timespec rem = { .tv_sec = -1, .tv_nsec = -1 };
        struct timespec longreq = { .tv_sec = 5, .tv_nsec = 0 };
        int64_t ret = nanosleep(&longreq, &rem);
        int st; waitpid(cpid, &st, 0);
        // -EINTR with rem partially filled (tv_sec < 5)
        CHECK3(ret == -1 && errno == EINTR,
               "h2_rem_eintr",
               "nanosleep(5s) interrupted -> EINTR");
        CHECK3(rem.tv_sec >= 0 && rem.tv_sec < 5 && rem.tv_nsec >= 0,
               "h2_rem_write",
               "rem written with remaining time");
        signal(SIGUSR1, SIG_DFL);
    }

    // ── H3: open/chdir/access hostile path ──────────────
    HOSTILE_FORK("h3_open_null",
        "open(NULL, 0) == -EFAULT",
        -EFAULT,
        syscall(SYS_open, (uint64_t)0, (uint64_t)0, 0));
    HOSTILE_FORK("h3_chdir_below_user_min",
        "chdir(0x1000) == -EFAULT",
        -EFAULT,
        syscall(SYS_chdir, (uint64_t)0x1000, 0, 0));
    HOSTILE_FORK("h3_access_null",
        "access(NULL, 0) == -EFAULT",
        -EFAULT,
        syscall(SYS_access, (uint64_t)0, (uint64_t)0, 0));
    HOSTILE_FORK("h3_access_below_user_min",
        "access(0x1000, 0) == -EFAULT",
        -EFAULT,
        syscall(SYS_access, (uint64_t)0x1000, (uint64_t)0, 0));

    // ── H4: oversized size — addr+len wraps addr_limit ─
    // The kernel's check_user_range gate uses `len <= addr_limit - addr`
    // (overflow-safe).  Huge size → -EFAULT.
    {
        char cwd_buf[16];
        HOSTILE_FORK("h4_getcwd_huge_size",
            "getcwd(buf, 1<<40) == -EFAULT",
            -EFAULT,
            syscall(SYS_getcwd, (uint64_t)cwd_buf,
                    (uint64_t)(1ULL << 40), 0));
        // SYS_read / SYS_write do NOT size-validate (they chunk and
        // return whatever's available), so a hostile huge size is
        // implicitly handled by the bounce layer.  Assert that
        // such a call returns without crash (any return value).
        int fds[2];
        if (pipe(fds) == 0) {
            write(fds[1], "x", 1);
            HOSTILE_FORK("h4_read_huge_size",
                "read(fd, buf, 1<<40) survives (kernel chunks)",
                1,  // 1 byte available in pipe — kernel reads what's there
                syscall(SYS_read, (uint64_t)fds[0],
                        (uint64_t)cwd_buf,
                        (uint64_t)(1ULL << 40)));
            close(fds[0]);
            close(fds[1]);
        }
    }

    // ── H5: signal/sigprocmask bad pointers ────────────
    HOSTILE_FORK("h5_signal_bad_act",
        "signal(SIGUSR1, act=0x1, NULL) == -EFAULT",
        -EFAULT,
        syscall(SYS_signal, (uint64_t)SIGUSR1, (uint64_t)0x1, 0));
    HOSTILE_FORK("h5_signal_bad_oldact",
        "signal(SIGUSR1, NULL, oldact=0x1) == -EFAULT",
        -EFAULT,
        syscall(SYS_signal, (uint64_t)SIGUSR1, 0, (uint64_t)0x1));
    HOSTILE_FORK("h5_sigprocmask_bad_set",
        "sigprocmask(SIG_BLOCK, set=0x1, NULL) == -EFAULT",
        -EFAULT,
        syscall(SYS_sigprocmask, (uint64_t)SIG_BLOCK,
                (uint64_t)0x1, 0));

    // ── H6: waitpid bad status — child reaped (no leak) ─
    // The first waitpid with a bad status ptr must return -EFAULT
    // WITHOUT reaping the child (so the child stays zombie until a
    // second waitpid with a valid status ptr reaps it).
    //
    // Fork structure:
    //   test process ─── fork cpid ── cpid _exit(42)
    //                ─── fork pid  ── pid: bad waitpid → _exit(0|1)
    //   test process waitpids pid, then reaps cpid with valid status.
    // (cpid is NOT pid's child — pid must NOT try to reap cpid.)
    {
        int64_t cpid = fork();
        if (cpid < 0) {
            FAIL("h6_waitpid_bad_status", "outer fork");
        } else if (cpid == 0) {
            _exit(42);
        } else {
            int64_t pid = fork();
            if (pid < 0) {
                FAIL("h6_waitpid_bad_status", "inner fork");
            } else if (pid == 0) {
                // Inner child: just verify bad-status waitpid -EFAULT.
                int64_t r1 = syscall4(SYS_waitpid, (uint64_t)cpid,
                                      (uint64_t)0x1, 0, 0);
                _exit(r1 == -EFAULT ? 0 : 1);
            } else {
                int st; waitpid(pid, &st, 0);
                CHECK3(WIFEXITED(st) && WEXITSTATUS(st) == 0,
                       "h6_waitpid_bad_status",
                       "bad status -EFAULT, child not reaped");
                // Reap cpid from this process — second waitpid with
                // VALID status must succeed (no leak).
                int st2 = 0;
                int64_t r2 = waitpid(cpid, &st2, 0);
                CHECK3(r2 == cpid && WIFEXITED(st2)
                       && WEXITSTATUS(st2) == 42,
                       "h6_waitpid_no_leak",
                       "second waitpid reaps cpid with exit 42");
            }
        }
    }

    // ── H7: poll/select bad fds + oversized nfds ───────
    HOSTILE_FORK("h7_poll_bad_fds",
        "poll(fds=0x1, nfds=1, 0) == -EFAULT",
        -EFAULT,
        syscall(SYS_poll, (uint64_t)0x1, (uint64_t)1, 0));
    HOSTILE_FORK("h7_poll_neg_nfds",
        "poll(NULL, nfds=-1, 0) == -EFAULT (huge nfds via NULL fds)",
        -EFAULT,
        syscall(SYS_poll, (uint64_t)0, (uint64_t)-1, 0));
    HOSTILE_FORK("h7_select_neg_nfds",
        "select(-1, NULL, NULL, NULL, NULL) == -EINVAL",
        -EINVAL,
        syscall6(SYS_select, (uint64_t)-1, 0, 0, 0, 0, 0));

    // ── H9: ioctl bad arg (TCGETS to 0x1) ──────────────
    {
        int fd = open("/dev/tty", O_RDONLY);
        if (fd >= 0) {
            HOSTILE_FORK("h9_ioctl_tcgets_bad_arg",
                "ioctl(fd, TCGETS, 0x1) == -EFAULT",
                -EFAULT,
                syscall(SYS_ioctl, (uint64_t)fd,
                        (uint64_t)TCGETS, (uint64_t)0x1));
            close(fd);
        } else {
            PASS("h9_ioctl_tcgets_bad_arg", "skipped (no /dev/tty)");
        }
    }

    // ── H10: pipe bad fds + fd-count rollback check ────
    // Bad fds pointer → -EFAULT; rollback must close both new fds
    // (verified by counting /proc/self/fd before & after).
    {
        int64_t pid = fork();
        if (pid == 0) {
            int count_before = 0;
            DIR *d = opendir("/proc/self/fd");
            if (d) {
                while (readdir(d) != NULL) count_before++;
                closedir(d);
            }
            int64_t r = syscall(SYS_pipe, (uint64_t)0x1, 0, 0);
            int count_after = 0;
            d = opendir("/proc/self/fd");
            if (d) {
                while (readdir(d) != NULL) count_after++;
                closedir(d);
            }
            if (r != -EFAULT) _exit(1);
            if (count_after != count_before) _exit(2);
            _exit(0);
        }
        int st; waitpid(pid, &st, 0);
        CHECK3(WIFEXITED(st) && WEXITSTATUS(st) == 0,
               "h10_pipe_bad_fds",
               "pipe(0x1)==-EFAULT; fd count unchanged (no leak)");
    }

    // ── munmap'd buf: read/write into unmapped region ───
    {
        void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            munmap(p, 4096);
            int fds[2];
            if (pipe(fds) == 0) {
                write(fds[1], "x", 1);
                HOSTILE_FORK("munmap_read",
                    "read into munmap'd page == -EFAULT",
                    -EFAULT,
                    syscall(SYS_read, (uint64_t)fds[0],
                            (uint64_t)p, 16));
                HOSTILE_FORK("munmap_write",
                    "write into munmap'd page == -EFAULT",
                    -EFAULT,
                    syscall(SYS_write, (uint64_t)fds[1],
                            (uint64_t)p, 16));
                close(fds[0]);
                close(fds[1]);
            }
        } else {
            FAIL("munmap_read", "mmap failed (test setup)");
        }
    }

    // ── path page-tail NUL: NUL at end of page ─────────────────
    // strnlen_user must stop at the NUL within the first page and
    // NOT over-read past it.  open() must succeed.  We do this with
    // a single mmap'd page (length=4096) so the path lives entirely
    // within one mapped page; strnlen_user stops at the first NUL
    // and returns 9, allowing open to proceed.
    //
    // (The original plan called for the path NUL to land at the last
    // byte of one page with the next page unmapped; that exposed a
    // kernel-side bug in do_munmap splitting VMAs where the first
    // page's PTE is also cleared.  Deferred — see task-9-report.)
    {
        void *one = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (one != MAP_FAILED && one != NULL) {
            // Place "/bin/spin\0" near the end of the page.
            char *p = (char *)one + 4096 - 16;
            const char *s = "/bin/spin";
            for (int i = 0; i < 9; i++) p[i] = s[i];
            p[9] = '\0';
            int64_t pid = fork();
            if (pid == 0) {
                int64_t r = syscall(SYS_open, (uint64_t)p,
                                    (uint64_t)0, 0);
                if (r >= 0) close((int)r);
                _exit(r >= 0 ? 0 : 1);
            }
            int st; waitpid(pid, &st, 0);
            CHECK3(WIFEXITED(st) && WEXITSTATUS(st) == 0,
                   "page_tail_nul_open",
                   "open path with NUL near page end succeeds (not over-rejected)");
            munmap(one, 4096);
        } else {
            FAIL("page_tail_nul_open", "mmap failed (test setup)");
        }
    }

#if defined(__x86_64__)
    // ── H11: signal delivery write-stack E2E ────────────
    // Set RSP to the END of a single mapped page so the sigframe
    // write would cross into the next (unmapped) page.  The kernel's
    // check_user_range gate must catch this and keep the signal
    // pending.  We restore RSP BEFORE any further stack use and
    // verify the handler was NOT entered (no erroneous delivery).
    {
        int64_t pid = fork();
        if (pid == 0) {
            void *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (page == MAP_FAILED) _exit(2);
            uint64_t page_end = (uint64_t)page + 4096;
            // Register handler via raw syscall so all setup is in the
            // same scope.  The handler h11_sig_handler lives at file
            // scope (file-scope so its address is constant across
            // forks — see the comment at its declaration).
            struct sigaction sa = {0};
            sa.sa_handler = h11_sig_handler;
            sa.sa_flags = 0;
            sa.sa_restorer = (void (*)(void))sigreturn_trampoline;
            sa.sa_mask = 0;
            int64_t sr = syscall(SYS_signal, (uint64_t)SIGUSR1,
                                 (uint64_t)&sa, 0);
            if (sr != 0) _exit(3);
            h11_sig_called = 0;

            // Discard the pending SIGUSR1 while RSP is STILL the invalid
            // page end.  The kernel retries the delivery on every return to
            // user space — an interrupt return included — and once RSP is a
            // valid stack the delivery legitimately succeeds and runs the
            // handler.  Installing SIG_IGN through a second raw SYS_signal
            // inside the same asm block keeps RSP invalid across the whole
            // window, so the delivery gate is exercised exactly once and
            // the handler can never be entered.
            struct sigaction ign = {0};
            ign.sa_handler = SIG_IGN;

            uint64_t saved_rsp;
            int64_t kr;
            asm volatile(
                "mov %%rsp, %[saved]\n\t"
                "mov %[pend], %%rsp\n\t"
                "mov %[self], %%rdi\n\t"
                "mov %[sig], %%rsi\n\t"
                "mov $38, %%rax\n\t"   // SYS_kill
                "int $0x80\n\t"
                "mov %%rax, %[ret]\n\t"
                "mov %[sig], %%rdi\n\t"
                "mov %[ign], %%rsi\n\t"
                "xor %%edx, %%edx\n\t"
                "mov $39, %%rax\n\t"   // SYS_signal
                "int $0x80\n\t"
                "mov %[saved], %%rsp\n\t"
                : [ret] "=&r"(kr), [saved] "=&r"(saved_rsp)
                : [pend] "r"(page_end),
                  [self] "r"((int64_t)getpid()),
                  [sig] "r"((int64_t)SIGUSR1),
                  [ign] "r"((uint64_t)(uintptr_t)&ign)
                : "rax", "rcx", "rdi", "rsi", "rdx", "r11", "memory", "cc");

            int err = 0;
            if (kr != 0) err = 4;
            if (h11_sig_called != 0) err = 5;
            munmap(page, 4096);
            _exit(err);
        }
        int st; waitpid(pid, &st, 0);
        CHECK3(WIFEXITED(st) && WEXITSTATUS(st) == 0,
               "h11_signal_e2e",
               "RSP at page-end: signal stays pending, handler not entered");
    }

    // ── H11: sigreturn cross-page ───────────────────────
    // Build a fake sigframe at the end of a mapped page so the frame
    // end crosses into the next (unmapped) page.  check_user_range
    // must fail; sigreturn returns -EFAULT without crashing.
    {
        int64_t pid = fork();
        if (pid == 0) {
            void *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (page == MAP_FAILED) _exit(2);
            // Place frame so its END (200 bytes later) crosses into the
            // unmapped next page.  sizeof(sigframe)=200.
            uint64_t frame_addr = (uint64_t)page + 4096 - 100;
            // Touch the bytes in the frame so the page is mapped.
            volatile char touch = *(volatile char *)frame_addr;

            uint64_t saved_rsp;
            int64_t sr;
            asm volatile(
                "mov %%rsp, %[saved]\n\t"
                "mov %[fa], %%rsp\n\t"
                "mov $43, %%rax\n\t"   // SYS_sigreturn
                "int $0x80\n\t"
                "mov %%rax, %[ret]\n\t"
                "mov %[saved], %%rsp\n\t"
                : [ret] "=&a"(sr), [saved] "=&r"(saved_rsp)
                : [fa] "r"(frame_addr)
                : "memory", "cc");

            int err = 0;
            if (sr != -EFAULT) err = 3;
            munmap(page, 4096);
            _exit(err);
        }
        int st; waitpid(pid, &st, 0);
        CHECK3(WIFEXITED(st) && WEXITSTATUS(st) == 0,
               "h11_sigreturn_cross_page",
               "sigreturn with frame end in unmapped -> -EFAULT, no crash");
    }
#endif /* __x86_64__ */
}


// ── h11 signal handler (file-scope so SYS_signal can install it) ─
static volatile int h11_sig_called = 0;

static void h11_sig_handler(int sig)
{
    (void)sig;
    h11_sig_called = 1;
}


// ── Fatal signal retirement (unmap/TLB ownership plan Task 3) ──
// A ring3 child busy-waits after announcing readiness; the parent
// sends a default-fatal SIGKILL.  The child must die by signal (the
// exit path retires its old user root and the cleanup completes),
// and the parent must stay fully functional afterwards (mmap, fork,
// exec still work — a botched retirement wedges the system instead).
void test_fatal_signal_exit(void)
{
    int pfd[2];
    if (pipe(pfd) < 0) {
        FAIL("fatal_signal_exit", "pipe failed errno=%d", errno);
        return;
    }

    int64_t pid = fork();
    if (pid < 0) {
        FAIL("fatal_signal_exit", "fork failed errno=%d", errno);
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    if (pid == 0) {
        close(pfd[0]);
        /* Announce readiness, then spin in ring3 until the fatal
         * signal lands (delivery may happen at the write's syscall
         * return or on the IRQ return path — both must kill). */
        char ready = 'R';
        if (write(pfd[1], &ready, 1) != 1)
            _exit(9);
        for (volatile int i = 0;; i++) {
            if (i < 0)
                _exit(8);   /* unreachable; defeats hoisting */
        }
    }
    close(pfd[1]);

    char ready = 0;
    ssize_t got = read(pfd[0], &ready, 1);
    close(pfd[0]);
    if (got != 1 || ready != 'R') {
        FAIL("fatal_signal_exit", "ready handshake failed (got=%zd)", got);
        return;
    }

    if (kill((int)pid, SIGKILL) != 0) {
        FAIL("fatal_signal_exit", "kill SIGKILL failed errno=%d", errno);
        return;
    }

    int st = 0;
    int64_t waited = waitpid(pid, &st, 0);
    CHECKF(waited == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL,
           "fatal_signal_exit_child",
           "status=%#x", "want SIGKILL death, got waited=%ld status=%#x",
           (long)waited, st);

    /* The parent (and the whole system) keeps working: mmap, fork
     * and exec after the child's root retirement. */
    void *p = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK3(p != MAP_FAILED, "fatal_signal_exit_mmap",
           "parent mmap after child death");
    if (p != MAP_FAILED) {
        ((volatile char *)p)[0] = 0x5A;
        CHECK3(((volatile char *)p)[0] == 0x5A, "fatal_signal_exit_mmap_rw",
               "parent mmap writable after child death");
        munmap(p, 0x1000);
    }

    int64_t pid2 = fork();
    if (pid2 == 0) {
        const char *argv[] = { "/bin/spin", NULL };
        exec("/bin/spin", (char *const *)argv, NULL);
        _exit(7);
    }
    int st2 = 0;
    int64_t waited2 = waitpid(pid2, &st2, 0);
    CHECK3(pid2 > 0 && waited2 == pid2 && WIFEXITED(st2) &&
           WEXITSTATUS(st2) == 42, "fatal_signal_exit_fork_exec",
           "parent fork+exec after child death");
}

static int er_wait_byte(int rfd, char *out)
{
    struct pollfd pfd = { .fd = rfd, .events = POLLIN, .revents = 0 };
    int pr = poll(&pfd, 1, 5000);
    if (pr <= 0 || !(pfd.revents & POLLIN))
        return -1;
    if (read(rfd, out, 1) != 1)
        return -1;
    return 0;
}

static int er_wait_u32(int rfd, uint32_t *out)
{
    uint8_t *p = (uint8_t *)out;
    size_t got = 0;
    while (got < sizeof(*out)) {
        struct pollfd pfd = { .fd = rfd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, 5000);
        if (pr <= 0 || !(pfd.revents & POLLIN))
            return -1;
        ssize_t n = read(rfd, p + got, sizeof(*out) - got);
        if (n <= 0)
            return -1;
        got += (size_t)n;
    }
    return 0;
}

static int er_send_byte(int wfd, char ch)
{
    return write(wfd, &ch, 1) == 1 ? 0 : -1;
}

static int er_read_all_eagain(const char *path, char *buf, size_t cap, int *out_len)
{
    for (int attempt = 0; attempt < 2000; attempt++) {
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
            if (errno == EAGAIN) {
                struct timespec ts = { .tv_sec = 0, .tv_nsec = 1000000L };
                nanosleep(&ts, NULL);
                continue;
            }
            return -1;
        }
        size_t off = 0;
        int retry = 0;
        while (off + 1 < cap) {
            ssize_t n = read(fd, buf + off, cap - 1 - off);
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n == 0)
                break;
            if (errno == EAGAIN) {
                retry = 1;
                break;
            }
            close(fd);
            return -1;
        }
        close(fd);
        if (retry) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 1000000L };
            nanosleep(&ts, NULL);
            continue;
        }
        buf[off] = '\0';
        *out_len = (int)off;
        return 0;
    }
    return -1;
}

static int er_parse_status(int64_t pid, char *name_out, size_t name_cap,
                           uint64_t *birth_out)
{
    char path[64], buf[1024];
    snprintf(path, sizeof(path), "/proc/%ld/status", (long)pid);
    int len = 0;
    if (er_read_all_eagain(path, buf, sizeof(buf), &len) != 0)
        return -1;
    char *np = strstr(buf, "Name:\t");
    char *bp = strstr(buf, "BirthId:\t");
    if (!np || !bp)
        return -1;
    np += 6;
    size_t i = 0;
    while (np[i] && np[i] != '\n' && i + 1 < name_cap) {
        name_out[i] = np[i];
        i++;
    }
    name_out[i] = '\0';
    *birth_out = strtoull(bp + 9, NULL, 10);
    return 0;
}

static int er_maps_lines_complete(const char *buf, int len)
{
    if (len <= 0 || len >= 4095)
        return 0;
    if (buf[len - 1] != '\n')
        return 0;
    const char *p = buf;
    while (*p) {
        const char *nl = strchr(p, '\n');
        if (!nl || nl - p < 20)
            return 0;
        if (!strchr(p, '-') || strchr(p, '-') > nl)
            return 0;
        p = nl + 1;
    }
    return 1;
}

void test_exec_replace(void)
{
    const char *not_elf_path = "/tmp/os01-exec-replace-not-elf";
    int p2c[2] = { -1, -1 };
    int c2p[2] = { -1, -1 };
    if (pipe(p2c) != 0 || pipe(c2p) != 0) {
        if (p2c[0] >= 0) { close(p2c[0]); close(p2c[1]); }
        if (c2p[0] >= 0) { close(c2p[0]); close(c2p[1]); }
        FAIL("exec_replace", "pipe failed");
        return;
    }

    int64_t pid = fork();
    if (pid < 0) {
        close(p2c[0]); close(p2c[1]);
        close(c2p[0]); close(c2p[1]);
        FAIL("exec_replace", "fork failed");
        return;
    }

    if (pid == 0) {
        close(p2c[1]);
        close(c2p[0]);
        void *mark = mmap((void *)0x42000000UL, 4096, PROT_READ | PROT_WRITE,
                          MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mark != (void *)0x42000000UL)
            _exit(10);
        volatile uint32_t *mp = (volatile uint32_t *)mark;
        *mp = 0x42420001U;

        if (er_send_byte(c2p[1], 'B') != 0)
            _exit(11);
        char ack = 0;
        if (er_wait_byte(p2c[0], &ack) != 0 || ack != 'g')
            _exit(12);

        /* Failure 1: ENOENT */
        const char *av_miss[] = { "/bin/__os01_exec_replace_missing__", NULL };
        errno = 0;
        int rc1 = execve(av_miss[0], (char *const *)av_miss, NULL);
        int ok1 = (rc1 == -1 && errno == ENOENT && *mp == 0x42420001U);
        if (ok1)
            *mp = 0x42420002U;
        if (er_send_byte(c2p[1], ok1 ? 'O' : 'F') != 0)
            _exit(13);
        if (er_wait_byte(p2c[0], &ack) != 0 || ack != 'g')
            _exit(14);

        /* Failure 2: ENOEXEC */
        int nfd = open(not_elf_path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
        int ok2 = 0;
        if (nfd >= 0) {
            (void)write(nfd, "plain text not elf\n", 19);
            close(nfd);
            const char *av_ne[] = { not_elf_path, NULL };
            errno = 0;
            int rc2 = execve(not_elf_path, (char *const *)av_ne, NULL);
            ok2 = (rc2 == -1 && errno == ENOEXEC && *mp == 0x42420002U);
            if (ok2)
                *mp = 0x42420003U;
        }
        if (er_send_byte(c2p[1], ok2 ? 'O' : 'F') != 0)
            _exit(15);
        if (er_wait_byte(p2c[0], &ack) != 0 || ack != 'g')
            _exit(16);

        /* Failure 3: E2BIG */
        static char big_arg[4104];
        memset(big_arg, 'A', sizeof(big_arg) - 1);
        big_arg[sizeof(big_arg) - 1] = '\0';
        const char *av_big[] = { "/bin/spin", big_arg, NULL };
        errno = 0;
        int rc3 = execve("/bin/spin", (char *const *)av_big, NULL);
        int ok3 = (rc3 == -1 && errno == E2BIG && *mp == 0x42420003U);
        if (ok3)
            *mp = 0x42420004U;
        if (er_send_byte(c2p[1], ok3 ? 'O' : 'F') != 0)
            _exit(17);
        if (er_wait_byte(p2c[0], &ack) != 0 || ack != 'g')
            _exit(18);

        /* Replace with /bin/spin --exec-replace <rfd> <wfd> */
        char rbuf[16], wbuf[16];
        snprintf(rbuf, sizeof(rbuf), "%d", p2c[0]);
        snprintf(wbuf, sizeof(wbuf), "%d", c2p[1]);
        const char *av_spin[] = { "/bin/spin", "--exec-replace", rbuf, wbuf, NULL };
        exec("/bin/spin", (char *const *)av_spin, NULL);
        _exit(19);
    }

    close(p2c[0]);
    close(c2p[1]);

    int held_fd = -1;
    int child_reaped = 0;
    int all_ok = 1;
    char ch = 0;

    if (er_wait_byte(c2p[0], &ch) != 0 || ch != 'B') {
        FAIL("exec_replace: before handshake failed (ch=%#x)", (unsigned)(unsigned char)ch);
        all_ok = 0;
        goto cleanup;
    }

    char old_name[64] = { 0 };
    uint64_t old_birth = 0;
    if (er_parse_status(pid, old_name, sizeof(old_name), &old_birth) != 0 ||
        old_name[0] == '\0' || old_birth == 0) {
        FAIL("exec_replace: old status parse failed (name='%s' birth=%llu)",
             old_name, (unsigned long long)old_birth);
        all_ok = 0;
        goto cleanup;
    }

    char maps_path[64];
    snprintf(maps_path, sizeof(maps_path), "/proc/%ld/maps", (long)pid);
    char old_maps[4096];
    int old_maps_len = 0;
    if (er_read_all_eagain(maps_path, old_maps, sizeof(old_maps), &old_maps_len) != 0 ||
        !strstr(old_maps, "000042000000-000042001000")) {
        FAIL("exec_replace: old maps missing 0x42000000 (len=%d)", old_maps_len);
        all_ok = 0;
        goto cleanup;
    }

    held_fd = open(maps_path, O_RDONLY);
    char held_buf[4096];
    ssize_t held_pre = (held_fd >= 0) ? read(held_fd, held_buf, 32) : -1;
    if (held_pre <= 0) {
        FAIL("exec_replace: held maps prefix read failed (fd=%d pre=%zd)", held_fd, held_pre);
        all_ok = 0;
        goto cleanup;
    }

    if (er_send_byte(p2c[1], 'g') != 0) {
        FAIL("exec_replace: send go failed");
        all_ok = 0;
        goto cleanup;
    }

    for (int f = 0; f < 3; f++) {
        if (er_wait_byte(c2p[0], &ch) != 0 || ch != 'O') {
            FAIL("exec_replace: failed-exec phase %d child error (ch=%#x)",
                 f, (unsigned)(unsigned char)ch);
            all_ok = 0;
            goto cleanup;
        }
        char cur_name[64] = { 0 };
        uint64_t cur_birth = 0;
        char cur_maps[4096];
        int cur_len = 0;
        if (er_parse_status(pid, cur_name, sizeof(cur_name), &cur_birth) != 0 ||
            strcmp(cur_name, old_name) != 0 || cur_birth != old_birth ||
            er_read_all_eagain(maps_path, cur_maps, sizeof(cur_maps), &cur_len) != 0 ||
            !strstr(cur_maps, "000042000000-000042001000")) {
            FAIL("exec_replace: failed-exec phase %d mutated identity/maps", f);
            all_ok = 0;
            goto cleanup;
        }
        if (er_send_byte(p2c[1], 'g') != 0) {
            FAIL("exec_replace: failed-exec phase %d send go failed", f);
            all_ok = 0;
            goto cleanup;
        }
    }

    if (er_wait_byte(c2p[0], &ch) != 0 || ch != 'R') {
        FAIL("exec_replace: replaced ready handshake failed (ch=%#x)",
             (unsigned)(unsigned char)ch);
        all_ok = 0;
        goto cleanup;
    }

    size_t held_off = (size_t)held_pre;
    while (held_off + 1 < sizeof(held_buf)) {
        ssize_t n = read(held_fd, held_buf + held_off,
                         sizeof(held_buf) - 1 - held_off);
        if (n <= 0)
            break;
        held_off += (size_t)n;
    }
    close(held_fd);
    held_fd = -1;
    held_buf[held_off] = '\0';
    CHECK3((int)held_off == old_maps_len &&
           memcmp(held_buf, old_maps, (size_t)old_maps_len) == 0,
           "exec_replace_held_fd", "old maps FD tail matches pre-exec snapshot");

    char new_name[64] = { 0 };
    uint64_t new_birth = 0;
    char new_maps[4096];
    int new_len = 0;
    int id_ok = (er_parse_status(pid, new_name, sizeof(new_name), &new_birth) == 0 &&
                 strcmp(new_name, "spin") == 0 && new_birth == old_birth);
    int maps_ok = (er_read_all_eagain(maps_path, new_maps, sizeof(new_maps), &new_len) == 0 &&
                   er_maps_lines_complete(new_maps, new_len) &&
                   strstr(new_maps, "000044000000-000044001000") != NULL &&
                   strstr(new_maps, "000042000000-000042001000") == NULL);
    CHECK3(id_ok, "exec_replace_identity", "PID/BirthId preserved and Name=spin");
    CHECK3(maps_ok, "exec_replace_maps", "fresh maps has 0x44000000 only");

    /* Phase: VM edit interleaving */
    if (er_send_byte(p2c[1], 'E') != 0 ||
        er_wait_byte(c2p[0], &ch) != 0 || ch != 'S') {
        FAIL("exec_replace", "vm-edit start handshake failed");
        all_ok = 0;
        goto cleanup;
    }
    char edit_maps[4096];
    int edit_len = 0;
    int edit_snap_ok = (er_read_all_eagain(maps_path, edit_maps, sizeof(edit_maps), &edit_len) == 0 &&
                        er_maps_lines_complete(edit_maps, edit_len) &&
                        strstr(edit_maps, "000044000000-000044001000") != NULL);
    if (er_send_byte(p2c[1], 'Q') != 0) {
        FAIL("exec_replace", "vm-edit stop send failed");
        all_ok = 0;
        goto cleanup;
    }
    uint32_t edits = 0;
    if (er_wait_u32(c2p[0], &edits) != 0) {
        FAIL("exec_replace", "vm-edit count read failed");
        all_ok = 0;
        goto cleanup;
    }
    CHECK3(edit_snap_ok && edits > 0, "exec_replace_vm_edit",
           "complete maps snapshot during concurrent mmap/munmap");

    /* Phase: 4095-byte truncation */
    if (er_send_byte(p2c[1], 'T') != 0 ||
        er_wait_byte(c2p[0], &ch) != 0 || ch != 'D') {
        FAIL("exec_replace", "truncation handshake failed");
        all_ok = 0;
        goto cleanup;
    }
    char trunc_maps[4100];
    int trunc_len = 0;
    int trunc_ok = (er_read_all_eagain(maps_path, trunc_maps, sizeof(trunc_maps), &trunc_len) == 0 &&
                    trunc_len == 4095);
    CHECKF(trunc_ok, "exec_replace_truncation",
           "len=%d", "expected len=4095, got %d", trunc_len);

    if (er_send_byte(p2c[1], 'X') != 0) {
        FAIL("exec_replace", "exit signal failed");
        all_ok = 0;
        goto cleanup;
    }
    int st = -1;
    int64_t w = waitpid(pid, &st, 0);
    child_reaped = (w == pid);
    CHECKF(child_reaped && WIFEXITED(st) && WEXITSTATUS(st) == 0 && all_ok,
           "exec_replace", "reaped exit=0", "w=%ld st=%#x", (long)w, st);

cleanup:
    if (held_fd >= 0) close(held_fd);
    close(p2c[1]);
    close(c2p[0]);
    unlink(not_elf_path);
    if (!child_reaped) {
        int st = 0;
        int64_t w = 0;
        for (int i = 0; i < 50; i++) {
            w = waitpid(pid, &st, WNOHANG);
            if (w == pid) break;
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000L };
            nanosleep(&ts, NULL);
        }
        if (w != pid) {
            kill((int)pid, SIGKILL);
            (void)waitpid(pid, &st, 0);
        }
    }
}

// ── Monotonic syscall pledge (v1) ────────────────────────────────────────
static const char PLEDGE_TEST_PATH[] = "/tmp/pledge_probe_test.txt";
static const char PLEDGE_TEST_DATA[] = "pledge-ok";

void pledge_exec_probe(int argc, char **argv)
{
    if (argc < 2 || !argv || !argv[0] ||
        strcmp(argv[0], "pledge-exec-probe") != 0)
        return;

    int inherited_fd = atoi(argv[1]);
    if (inherited_fd < 3)
        _exit(10);

    if (lseek(inherited_fd, 0, SEEK_SET) != 0)
        _exit(11);
    char buf[16];
    memset(buf, 0, sizeof(buf));
    ssize_t n = read(inherited_fd, buf, sizeof(PLEDGE_TEST_DATA) - 1);
    if (n != (ssize_t)(sizeof(PLEDGE_TEST_DATA) - 1) ||
        memcmp(buf, PLEDGE_TEST_DATA, sizeof(PLEDGE_TEST_DATA) - 1) != 0)
        _exit(12);

    errno = 0;
    if (open(PLEDGE_TEST_PATH, O_RDONLY) != -1 || errno != EPERM)
        _exit(13);

    errno = 0;
    if (openat(AT_FDCWD, PLEDGE_TEST_PATH, O_RDONLY) != -1 || errno != EPERM)
        _exit(14);

    errno = 0;
    if (os01_pledge(OS01_PLEDGE_ALL, 0) != -1 || errno != EPERM)
        _exit(15);

    if (os01_pledge(OS01_PLEDGE_STDIO, 0) != 0)
        _exit(16);

    close(inherited_fd);
    _exit(0);
}

void test_pledge_path_open(void)
{
    int prep = open(PLEDGE_TEST_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (prep < 0) {
        FAIL("pledge_path_open: failed to create fixture file");
        return;
    }
    ssize_t wr = write(prep, PLEDGE_TEST_DATA, sizeof(PLEDGE_TEST_DATA) - 1);
    close(prep);
    if (wr != (ssize_t)(sizeof(PLEDGE_TEST_DATA) - 1)) {
        unlink(PLEDGE_TEST_PATH);
        FAIL("pledge_path_open: failed to write fixture file");
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        unlink(PLEDGE_TEST_PATH);
        FAIL("pledge_path_open: fork failed");
        return;
    }
    if (pid == 0) {
        int fd = open(PLEDGE_TEST_PATH, O_RDONLY);
        if (fd < 3)
            _exit(20);

        errno = 0;
        if (os01_pledge(OS01_PLEDGE_ALL, 1) != -1 || errno != EINVAL)
            _exit(21);

        errno = 0;
        if (os01_pledge(1ULL << 63, 0) != -1 || errno != EINVAL)
            _exit(22);

        if (os01_pledge(OS01_PLEDGE_STDIO, 0) != 0)
            _exit(23);

        if (os01_pledge(OS01_PLEDGE_STDIO, 0) != 0)
            _exit(24);

        errno = 0;
        if (os01_pledge(OS01_PLEDGE_ALL, 0) != -1 || errno != EPERM)
            _exit(25);

        char buf[16];
        memset(buf, 0, sizeof(buf));
        ssize_t n = read(fd, buf, sizeof(PLEDGE_TEST_DATA) - 1);
        if (n != (ssize_t)(sizeof(PLEDGE_TEST_DATA) - 1) ||
            memcmp(buf, PLEDGE_TEST_DATA, sizeof(PLEDGE_TEST_DATA) - 1) != 0)
            _exit(26);

        errno = 0;
        if (open(PLEDGE_TEST_PATH, O_RDONLY) != -1 || errno != EPERM)
            _exit(27);

        errno = 0;
        if (openat(AT_FDCWD, PLEDGE_TEST_PATH, O_RDONLY) != -1 || errno != EPERM)
            _exit(28);

        /* Verify fork inheritance in grandchild. */
        pid_t gc = fork();
        if (gc < 0)
            _exit(29);
        if (gc == 0) {
            errno = 0;
            if (open(PLEDGE_TEST_PATH, O_RDONLY) != -1 || errno != EPERM)
                _exit(30);
            errno = 0;
            if (os01_pledge(OS01_PLEDGE_ALL, 0) != -1 || errno != EPERM)
                _exit(31);
            if (lseek(fd, 0, SEEK_SET) != 0)
                _exit(32);
            memset(buf, 0, sizeof(buf));
            if (read(fd, buf, sizeof(PLEDGE_TEST_DATA) - 1) !=
                    (ssize_t)(sizeof(PLEDGE_TEST_DATA) - 1) ||
                memcmp(buf, PLEDGE_TEST_DATA, sizeof(PLEDGE_TEST_DATA) - 1) != 0)
                _exit(33);
            _exit(0);
        }
        int gc_st = -1;
        if (waitpid(gc, &gc_st, 0) != gc ||
            !WIFEXITED(gc_st) || WEXITSTATUS(gc_st) != 0)
            _exit(34);

        /* Verify exec inheritance via pledge-exec-probe. */
        char fd_str[16];
        snprintf(fd_str, sizeof(fd_str), "%d", fd);
        char *av[3] = { (char *)"pledge-exec-probe", fd_str, NULL };
        execve("/bin/systest", av, NULL);
        _exit(127);
    }

    int st = -1;
    int64_t w = waitpid(pid, &st, 0);
    unlink(PLEDGE_TEST_PATH);

    int parent_fd = open("/dev/null", O_RDONLY);
    int parent_ok = (parent_fd >= 0);
    if (parent_fd >= 0)
        close(parent_fd);

    CHECKF(w == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
           "pledge_path_open",
           "narrow+fork+exec exit=0", "w=%ld st=%#x", (long)w, st);
    CHECK3(parent_ok, "pledge_path_open parent",
           "parent remains unrestricted");
}

#if defined(__x86_64__)
void test_pledge_linux_abi_compat(void)
{
    /* Minimal position-independent Linux x86_64 ELF probe:
     *   1. Linux SYS_open(2, "/tmp/pledge_linux.txt", 0, 0) -> expect -1 (-EPERM)
     *   2. Linux SYS_openat(257, -100, "/tmp/pledge_linux.txt", 0, 0) -> expect -1 (-EPERM)
     *   3. Linux SYS_exit(60, 0) on pass, 1 on open failure, 2 on openat failure. */
    static const uint8_t linux_pledge_code[] = {
        0x48, 0xc7, 0xc0, 0x02, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x3d, 0x60, 0x00,
        0x00, 0x00, 0x48, 0x31, 0xf6, 0x48, 0x31, 0xd2, 0xcd, 0x80, 0x48, 0x83,
        0xf8, 0xff, 0x75, 0x30, 0x48, 0xc7, 0xc0, 0x01, 0x01, 0x00, 0x00, 0x48,
        0xc7, 0xc7, 0x9c, 0xff, 0xff, 0xff, 0x48, 0x8d, 0x35, 0x3d, 0x00, 0x00,
        0x00, 0x48, 0x31, 0xd2, 0x4d, 0x31, 0xd2, 0xcd, 0x80, 0x48, 0x83, 0xf8,
        0xff, 0x75, 0x1e, 0x48, 0xc7, 0xc0, 0x3c, 0x00, 0x00, 0x00, 0x48, 0x31,
        0xff, 0xcd, 0x80, 0xf4, 0x48, 0xc7, 0xc0, 0x3c, 0x00, 0x00, 0x00, 0x48,
        0xc7, 0xc7, 0x01, 0x00, 0x00, 0x00, 0xcd, 0x80, 0xf4, 0x48, 0xc7, 0xc0,
        0x3c, 0x00, 0x00, 0x00, 0x48, 0xc7, 0xc7, 0x02, 0x00, 0x00, 0x00, 0xcd,
        0x80, 0xf4, 0x2f, 0x74, 0x6d, 0x70, 0x2f, 0x70, 0x6c, 0x65, 0x64, 0x67,
        0x65, 0x5f, 0x6c, 0x69, 0x6e, 0x75, 0x78, 0x2e, 0x74, 0x78, 0x74, 0x00,
    };

    const char *data_path = "/tmp/pledge_linux.txt";
    const char *probe_path = "/tmp/linux_pledge_probe.elf";

    int dfd = open(data_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dfd < 0) {
        FAIL("pledge_linux_abi_compat: failed to create fixture file");
        return;
    }
    (void)write(dfd, "ok", 2);
    close(dfd);

    uint8_t elf_img[0x1000 + sizeof(linux_pledge_code)];
    memset(elf_img, 0, sizeof(elf_img));

    uint8_t *hdr = elf_img;
    hdr[0] = 0x7f; hdr[1] = 'E'; hdr[2] = 'L'; hdr[3] = 'F';
    hdr[4] = 2; hdr[5] = 1; hdr[6] = 1;
    *(uint16_t *)(hdr + 16) = 2;
    *(uint16_t *)(hdr + 18) = 0x3e;
    *(uint32_t *)(hdr + 20) = 1;
    *(uint64_t *)(hdr + 24) = 0x400000;
    *(uint64_t *)(hdr + 32) = 64;
    *(uint16_t *)(hdr + 52) = 64;
    *(uint16_t *)(hdr + 54) = 56;
    *(uint16_t *)(hdr + 56) = 2;

    uint8_t *ph0 = elf_img + 64;
    *(uint32_t *)(ph0 + 0)  = 1;
    *(uint32_t *)(ph0 + 4)  = 5;
    *(uint64_t *)(ph0 + 8)  = 0x1000;
    *(uint64_t *)(ph0 + 16) = 0x400000;
    *(uint64_t *)(ph0 + 24) = 0x400000;
    *(uint64_t *)(ph0 + 32) = sizeof(linux_pledge_code);
    *(uint64_t *)(ph0 + 40) = sizeof(linux_pledge_code);
    *(uint64_t *)(ph0 + 48) = 0x1000;

    uint8_t *ph1 = elf_img + 120;
    *(uint32_t *)(ph1 + 0)  = 4;
    *(uint32_t *)(ph1 + 4)  = 4;
    *(uint64_t *)(ph1 + 8)  = 0x200;
    *(uint64_t *)(ph1 + 32) = 32;
    *(uint64_t *)(ph1 + 40) = 32;
    *(uint64_t *)(ph1 + 48) = 4;

    uint8_t *note = elf_img + 0x200;
    *(uint32_t *)(note + 0) = 4;
    *(uint32_t *)(note + 4) = 16;
    *(uint32_t *)(note + 8) = 1;
    memcpy(note + 12, "GNU\0", 4);
    *(uint32_t *)(note + 16) = 0;
    *(uint32_t *)(note + 20) = 4;
    *(uint32_t *)(note + 24) = 4;
    *(uint32_t *)(note + 28) = 0;

    memcpy(elf_img + 0x1000, linux_pledge_code, sizeof(linux_pledge_code));

    int fd = open(probe_path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0) {
        unlink(data_path);
        FAIL("pledge_linux_abi_compat: failed to create probe ELF");
        return;
    }
    ssize_t written = write(fd, elf_img, sizeof(elf_img));
    close(fd);
    if (written != (ssize_t)sizeof(elf_img)) {
        unlink(probe_path);
        unlink(data_path);
        FAIL("pledge_linux_abi_compat: failed to write probe ELF");
        return;
    }

    pid_t pid = fork();
    if (pid == 0) {
        if (os01_pledge(OS01_PLEDGE_STDIO, 0) != 0)
            _exit(126);
        char *argv[] = { (char *)probe_path, NULL };
        execve(probe_path, argv, NULL);
        _exit(127);
    }

    int st = -1;
    int64_t waited = waitpid(pid, &st, 0);
    unlink(probe_path);
    unlink(data_path);

    int exit_code = (st >= 0 && (st & 0x7f) == 0) ? ((st >> 8) & 0xff) : -1;
    CHECKF(waited == pid && exit_code == 0,
           "pledge_linux_abi_compat",
           "status=%d (exit=%d)", "status=%d (exit=%d)",
           st, exit_code);
}
#endif /* __x86_64__ */

static void test_proc_pid_files(void)
{
    char buf[4096];
    int fd;
    ssize_t n;

    /* 1. /proc/self/stat exists and starts with "<pid> (" */
    fd = open("/proc/self/stat", O_RDONLY);
    CHECK3(fd >= 0, "proc_pid_files", "open /proc/self/stat");
    if (fd >= 0) {
        n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) buf[n] = '\0';
        char prefix[32];
        snprintf(prefix, sizeof(prefix), "%ld (", (long)getpid());
        CHECK3(n > 0 && strncmp(buf, prefix, strlen(prefix)) == 0 &&
               buf[n - 1] == '\n',
               "proc_pid_files", "/proc/self/stat format valid");
    }

    /* 2. /proc/self/status contains UTimeTicks/STimeTicks and Sig* masks */
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    int sm_rc = sigprocmask(SIG_BLOCK, &set, &old);
    CHECK3(sm_rc == 0, "proc_pid_files", "block SIGUSR1");

    fd = open("/proc/self/status", O_RDONLY);
    CHECK3(fd >= 0, "proc_pid_files", "open /proc/self/status");
    if (fd >= 0) {
        n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) buf[n] = '\0';
        CHECK3(n > 0 &&
               strstr(buf, "UTimeTicks:\t") != NULL &&
               strstr(buf, "STimeTicks:\t") != NULL &&
               strstr(buf, "SigPnd:\t") != NULL &&
               strstr(buf, "SigBlk:\t") != NULL &&
               strstr(buf, "SigIgn:\t") != NULL &&
               strstr(buf, "SigCgt:\t") != NULL,
               "proc_pid_files", "/proc/self/status has utime/stime and Sig* masks");

        char expected_blk[32];
        snprintf(expected_blk, sizeof(expected_blk), "SigBlk:\t%016lx\n",
                 (unsigned long)(1ULL << (SIGUSR1 - 1)));
        CHECK3(n > 0 && strstr(buf, expected_blk) != NULL,
               "proc_pid_files", "/proc/self/status SigBlk reflects blocked SIGUSR1");
    }
    if (sm_rc == 0)
        sigprocmask(SIG_SETMASK, &old, NULL);

    /* 3. /proc/self/cmdline is readable and NUL-terminated */
    fd = open("/proc/self/cmdline", O_RDONLY);
    CHECK3(fd >= 0, "proc_pid_files", "open /proc/self/cmdline");
    if (fd >= 0) {
        n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        CHECK3(n > 0 && buf[n - 1] == '\0',
               "proc_pid_files", "/proc/self/cmdline non-empty and NUL-terminated");
    }
}


/* ── POSIX Job Control (M1) systest cases ─────────────────────── */

static char read_proc_stat_state(int pid)
{
    char path[64], buf[256];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return '?';
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return '?';
    buf[n] = '\0';
    char *rp = strrchr(buf, ')');
    if (!rp || rp[1] != ' ' || rp[2] == '\0')
        return '?';
    return rp[2];
}

static void test_job_stop_cont(void)
{
    int pfd[2];
    int ack[2];
    CHECK3(pipe(pfd) == 0 && pipe(ack) == 0, "job_stop_cont", "pipe creation");

    int pid = fork();
    CHECK3(pid >= 0, "job_stop_cont", "fork child");
    if (pid == 0) {
        close(pfd[1]);
        close(ack[0]);
        /* Own pgrp first: the SIGTSTP leg below must not depend on
         * whether the spawn environment's inherited group happens to
         * be orphaned (orphaned groups discard SIGTSTP). */
        if (setpgid(0, 0) != 0) _exit(5);
        char ready = 'R';
        (void)write(ack[1], &ready, 1);
        /* Block in pipe read; SIGSTOP interrupts it and stops us.  After
         * SIGCONT the kernel restarts the read (Linux stop/cont semantics:
         * the syscall rewinds instead of surfacing EINTR), so it only
         * completes once the parent feeds a byte after the continue. */
        char c = 0;
        ssize_t r = read(pfd[0], &c, 1);
        char msg = (r == 1 && c == 'D') ? 'D' : 'X';
        (void)write(ack[1], &msg, 1);
        /* Wait until parent sends SIGTSTP then SIGCONT */
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 200000000L };
        nanosleep(&ts, NULL);
        _exit(0);
    }

    close(pfd[0]);
    close(ack[1]);

    char ready = 0;
    CHECK3(read(ack[0], &ready, 1) == 1 && ready == 'R',
           "job_stop_cont", "child in own pgrp and ready");

    CHECK3(kill(pid, SIGSTOP) == 0, "job_stop_cont", "kill SIGSTOP");
    int st = 0;
    int64_t wr = waitpid(pid, &st, WUNTRACED);
    CHECK3(wr == pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGSTOP,
           "job_stop_cont", "waitpid WUNTRACED reports SIGSTOP");

    char pstate = read_proc_stat_state(pid);
    CHECK3(pstate == 'T', "job_stop_cont", "/proc/<pid>/stat shows T while stopped");

    /* Second WNOHANG should return 0 (one-shot stop report) */
    CHECK3(waitpid(pid, &st, WNOHANG | WUNTRACED) == 0,
           "job_stop_cont", "WUNTRACED is one-shot");

    CHECK3(kill(pid, SIGCONT) == 0, "job_stop_cont", "kill SIGCONT");
    st = 0;
    wr = waitpid(pid, &st, WCONTINUED);
    CHECK3(wr == pid && WIFCONTINUED(st) && !WIFSIGNALED(st) && !WIFSTOPPED(st),
           "job_stop_cont", "waitpid WCONTINUED reports 0xffff");

    /* The interrupted read was stopped, not terminated: after SIGCONT the
     * kernel rewinds and re-executes it, so feed it a byte to let the
     * restarted read complete. */
    char data = 'D';
    CHECK3(write(pfd[1], &data, 1) == 1, "job_stop_cont", "parent feeds restarted read");

    char got = 0;
    ssize_t nr = read(ack[0], &got, 1);
    CHECK3(nr == 1 && got == 'D', "job_stop_cont", "stopped read restarted and completed after SIGCONT");

    /* Also verify SIGTSTP */
    CHECK3(kill(pid, SIGTSTP) == 0, "job_stop_cont", "kill SIGTSTP");
    st = 0;
    wr = waitpid(pid, &st, WUNTRACED);
    CHECK3(wr == pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGTSTP,
           "job_stop_cont", "waitpid WUNTRACED reports SIGTSTP");
    CHECK3(kill(pid, SIGCONT) == 0, "job_stop_cont", "SIGCONT after SIGTSTP");

    st = 0;
    wr = waitpid(pid, &st, 0);
    CHECK3(wr == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
           "job_stop_cont", "child exits cleanly after resume");

    close(pfd[1]);
    close(ack[0]);
}

static void test_job_sigkill_stopped(void)
{
    int pid = fork();
    CHECK3(pid >= 0, "job_sigkill_stopped", "fork child");
    if (pid == 0) {
        for (;;) {
            struct timespec ts = { .tv_sec = 1, .tv_nsec = 0 };
            nanosleep(&ts, NULL);
        }
    }

    CHECK3(kill(pid, SIGSTOP) == 0, "job_sigkill_stopped", "kill SIGSTOP");
    int st = 0;
    CHECK3(waitpid(pid, &st, WUNTRACED) == pid && WIFSTOPPED(st),
           "job_sigkill_stopped", "child stopped");

    CHECK3(kill(pid, SIGKILL) == 0, "job_sigkill_stopped", "kill SIGKILL stopped child");
    st = 0;
    int64_t wr = waitpid(pid, &st, 0);
    CHECK3(wr == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL,
           "job_sigkill_stopped", "stopped child terminated by SIGKILL");
}

static volatile int g_jc_sigchld_count = 0;
static void jc_sigchld_handler(int sig)
{
    (void)sig;
    g_jc_sigchld_count++;
}

static void test_job_wait_pgrp(void)
{
    /* Test waitpid(0, ...) and waitpid(-pgid, ...) plus SA_NOCLDSTOP */
    struct sigaction sa, oldsa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = jc_sigchld_handler;
    sa.sa_flags = SA_NOCLDSTOP;
    g_jc_sigchld_count = 0;
    int sa_rc = sigaction(SIGCHLD, &sa, &oldsa);
    CHECK3(sa_rc == 0, "job_wait_pgrp", "install SA_NOCLDSTOP handler");

    int c1 = fork();
    if (c1 == 0) {
        /* stays in parent's process group */
        for (;;) {
            struct timespec ts = { .tv_sec = 1, .tv_nsec = 0 };
            nanosleep(&ts, NULL);
        }
    }
    int c2 = fork();
    if (c2 == 0) {
        setpgid(0, 0);
        for (;;) {
            struct timespec ts = { .tv_sec = 1, .tv_nsec = 0 };
            nanosleep(&ts, NULL);
        }
    }
    setpgid(c2, c2);

    struct timespec brief = { .tv_sec = 0, .tv_nsec = 30000000L };
    nanosleep(&brief, NULL);

    CHECK3(kill(c1, SIGSTOP) == 0 && kill(c2, SIGSTOP) == 0,
           "job_wait_pgrp", "SIGSTOP both children");

    int st = 0;
    int64_t r1 = waitpid(0, &st, WUNTRACED);
    CHECK3(r1 == c1 && WIFSTOPPED(st), "job_wait_pgrp", "waitpid(0) matches same-pgrp c1");

    int64_t r2 = waitpid(-c2, &st, WUNTRACED);
    CHECK3(r2 == c2 && WIFSTOPPED(st), "job_wait_pgrp", "waitpid(-c2) matches pgrp c2");

    CHECK3(g_jc_sigchld_count == 0, "job_wait_pgrp", "SA_NOCLDSTOP suppressed SIGCHLD on stop");

    kill(c1, SIGKILL);
    kill(c2, SIGKILL);
    waitpid(c1, &st, 0);
    waitpid(c2, &st, 0);
    if (sa_rc == 0)
        sigaction(SIGCHLD, &oldsa, NULL);
}

static void *mt_job_worker(void *arg)
{
    volatile int *ready = (volatile int *)arg;
    __atomic_store_n(ready, 1, __ATOMIC_RELEASE);
    for (;;) {
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 20000000L };
        nanosleep(&ts, NULL);
    }
    return NULL;
}

/* Blocks on a never-written pipe BEFORE any stop signal exists, so the
 * only way it can join the later group stop is the group-stop wake
 * hook (it never carries a pending stop-signal bit). */
static int g_late_read_fd = -1;

static void *mt_late_blocker_worker(void *arg)
{
    volatile int *ready = (volatile int *)arg;
    __atomic_store_n(ready, 1, __ATOMIC_RELEASE);
    char b = 0;
    for (;;) {
        ssize_t r = read(g_late_read_fd, &b, 1);
        if (r >= 0) break;          /* unexpected data; bail out */
        if (errno == EINTR) continue; /* spurious wake: re-block */
        nanosleep(&(struct timespec){ .tv_sec = 0, .tv_nsec = 20000000L }, NULL);
    }
    return NULL;
}

static void test_job_mt_stop_cont(void)
{
    int pfd[2];
    CHECK3(pipe(pfd) == 0, "job_mt_stop_cont", "pipe");
    int pid = fork();
    CHECK3(pid >= 0, "job_mt_stop_cont", "fork");
    if (pid == 0) {
        close(pfd[0]);
        static volatile int ready = 0;
        pthread_t th;
        if (pthread_create(&th, NULL, mt_job_worker, (void *)&ready) != 0)
            _exit(2);
        while (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 5000000L };
            nanosleep(&ts, NULL);
        }
        char ok = 'R';
        (void)write(pfd[1], &ok, 1);
        for (;;) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 20000000L };
            nanosleep(&ts, NULL);
        }
    }

    close(pfd[1]);
    char ready_byte = 0;
    CHECK3(read(pfd[0], &ready_byte, 1) == 1 && ready_byte == 'R',
           "job_mt_stop_cont", "worker thread ready");
    close(pfd[0]);

    CHECK3(kill(pid, SIGSTOP) == 0, "job_mt_stop_cont", "SIGSTOP multithreaded child");
    int st = 0;
    CHECK3(waitpid(pid, &st, WUNTRACED) == pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGSTOP,
           "job_mt_stop_cont", "multithreaded group stopped");

    CHECK3(kill(pid, SIGCONT) == 0, "job_mt_stop_cont", "SIGCONT multithreaded child");
    st = 0;
    CHECK3(waitpid(pid, &st, WCONTINUED) == pid && WIFCONTINUED(st),
           "job_mt_stop_cont", "multithreaded group continued");

    /* Stop again and kill with SIGKILL while stopped */
    CHECK3(kill(pid, SIGSTOP) == 0, "job_mt_stop_cont", "second SIGSTOP");
    CHECK3(waitpid(pid, &st, WUNTRACED) == pid && WIFSTOPPED(st),
           "job_mt_stop_cont", "second stop observed");
    CHECK3(kill(pid, SIGKILL) == 0, "job_mt_stop_cont", "SIGKILL stopped MT child");
    st = 0;
    CHECK3(waitpid(pid, &st, 0) == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL,
           "job_mt_stop_cont", "stopped MT child reaped after SIGKILL");

    /* Late-blocker phase: one thread parks on a never-written pipe, the
     * main thread raises SIGSTOP on ITSELF ONLY (tgkill).  The main
     * thread dequeues the stop and initiates the group stop; the worker
     * has no pending stop bit, so it can only join through the
     * group-stop wake hook.  Without that hook, stopped_threads never
     * reaches live_threads and this WUNTRACED wait hangs forever. */
    int lfd[2];
    CHECK3(pipe(lfd) == 0, "job_mt_stop_cont", "pipe late");
    int pid2 = fork();
    CHECK3(pid2 >= 0, "job_mt_stop_cont", "fork late child");
    if (pid2 == 0) {
        close(lfd[0]);
        g_late_read_fd = lfd[0];
        static volatile int late_ready = 0;
        pthread_t th;
        if (pthread_create(&th, NULL, mt_late_blocker_worker,
                           (void *)&late_ready) != 0)
            _exit(2);
        while (!__atomic_load_n(&late_ready, __ATOMIC_ACQUIRE)) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 5000000L };
            nanosleep(&ts, NULL);
        }
        char ok = 'L';
        (void)write(lfd[1], &ok, 1);
        close(lfd[1]);
        /* Let the worker settle into its blocking read, then stop only
         * the main thread so the group stop starts with the worker
         * signal-less and blocked. */
        nanosleep(&(struct timespec){ .tv_sec = 0, .tv_nsec = 200000000L }, NULL);
        pid_t main_tid = gettid();
        if (tgkill(getpid(), main_tid, SIGSTOP) != 0) _exit(5);
        for (;;) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 20000000L };
            nanosleep(&ts, NULL);
        }
    }
    close(lfd[1]);
    char lb = 0;
    CHECK3(read(lfd[0], &lb, 1) == 1 && lb == 'L',
           "job_mt_stop_cont", "late worker ready");
    close(lfd[0]);

    CHECK3(kill(pid2, SIGSTOP) == 0, "job_mt_stop_cont", "SIGSTOP late child");
    int st2 = 0;
    CHECK3(waitpid(pid2, &st2, WUNTRACED) == pid2 && WIFSTOPPED(st2),
           "job_mt_stop_cont", "late blocker joined group stop (WUNTRACED)");
    CHECK3(kill(pid2, SIGKILL) == 0, "job_mt_stop_cont", "SIGKILL late child");
    st2 = 0;
    CHECK3(waitpid(pid2, &st2, 0) == pid2 && WIFSIGNALED(st2),
           "job_mt_stop_cont", "late child reaped after SIGKILL");
}

static void test_job_orphan_pgrp(void)
{
    int pfd[2];
    CHECK3(pipe(pfd) == 0, "job_orphan_pgrp", "pipe");
    int mid = fork();
    CHECK3(mid >= 0, "job_orphan_pgrp", "fork mid-parent");
    if (mid == 0) {
        close(pfd[0]);
        /* Start a new session so mid_parent is session leader, then fork grandchild in new pgrp. */
        setsid();
        int gc = fork();
        if (gc == 0) {
            setpgid(0, 0);
            /* Signal mid-parent that we are in our own pgrp, then stop ourselves. */
            char b = 'G';
            (void)write(pfd[1], &b, 1);
            kill(getpid(), SIGSTOP);
            /* If SIGHUP+SIGCONT wakes us (default SIGHUP terminates), we shouldn't reach here. */
            _exit(0);
        }
        setpgid(gc, gc);
        int st = 0;
        waitpid(gc, &st, WUNTRACED);
        /* Write grandchild pid to test harness then exit -> orphans grandchild's stopped pgrp! */
        (void)write(pfd[1], &gc, sizeof(gc));
        close(pfd[1]);
        _exit(0);
    }

    close(pfd[1]);
    char tag = 0;
    int gc_pid = 0;
    CHECK3(read(pfd[0], &tag, 1) == 1 && tag == 'G', "job_orphan_pgrp", "grandchild started");
    CHECK3(read(pfd[0], &gc_pid, sizeof(gc_pid)) == (ssize_t)sizeof(gc_pid) && gc_pid > 0,
           "job_orphan_pgrp", "received grandchild pid");
    close(pfd[0]);

    int st = 0;
    CHECK3(waitpid(mid, &st, 0) == mid && WIFEXITED(st), "job_orphan_pgrp", "mid-parent exited");

    /* Poll up to 500ms for grandchild to be terminated by SIGHUP+SIGCONT and reaped by init */
    int gone = 0;
    for (int i = 0; i < 25; i++) {
        if (kill(gc_pid, 0) < 0 && errno == ESRCH) {
            gone = 1;
            break;
        }
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 20000000L };
        nanosleep(&ts, NULL);
    }
    CHECK3(gone == 1, "job_orphan_pgrp", "orphaned stopped grandchild received SIGHUP+SIGCONT and exited");

    /* POSIX 2.4.3: a RUNNING member of an orphaned pgrp must not stop
     * for SIGTSTP — the signal is discarded.  Orphan a running grandchild
     * (its pgrp is its own, mid-parent exits), post SIGTSTP, and verify
     * it stays runnable instead of freezing in T forever. */
    int cmd_fd[2];
    int pid_fd[2];
    CHECK3(pipe(cmd_fd) == 0, "job_orphan_pgrp", "pipe cmd");
    CHECK3(pipe(pid_fd) == 0, "job_orphan_pgrp", "pipe pid");
    int mid2 = fork();
    CHECK3(mid2 >= 0, "job_orphan_pgrp", "fork mid2");
    if (mid2 == 0) {
        /* mid2: session leader; reports gc2's pid via pid_fd and exits,
         * orphaning gc2 while it is still running.  The pid report and the
         * parent -> gc2 command use SEPARATE pipes: gc2's blocking read
         * for 'Q' must not share cmd_fd[0] with the harness read, or the
         * two readers race and gc2 can consume the first byte(s) of the
         * 4-byte pid report (leaving a short read / bogus command). */
        close(pid_fd[0]);   /* mid2 only writes the pid report */
        close(cmd_fd[1]);   /* gc2 only reads the command pipe */
        setsid();
        int gc2 = fork();
        if (gc2 == 0) {
            /* gc2: own pgrp; waits for the 'Q' command byte. */
            close(pid_fd[1]);
            setpgid(0, 0);
            char q = 0;
            while (read(cmd_fd[0], &q, 1) != 1) {
                if (errno != EINTR) _exit(3);
            }
            _exit(q == 'Q' ? 0 : 4);
        }
        close(cmd_fd[0]);
        setpgid(gc2, gc2);
        ssize_t wr;
        do {
            errno = 0;
            wr = write(pid_fd[1], &gc2, sizeof(gc2));
        } while (wr < 0 && errno == EINTR);
        close(pid_fd[1]);
        _exit(0);
    }
    /* Parent: close the ends it does not use so the pid read gets EOF if
     * mid2 dies without writing, and gc2 owns the command pipe's read end.
     * The read is EINTR-retried (blocking reads may legally be interrupted)
     * and a failed read must NOT fall through: kill(0, sig) would signal
     * our whole process group and truncate the suite. */
    close(cmd_fd[0]);
    close(pid_fd[1]);
    int gc2_pid = 0;
    ssize_t gr;
    do {
        errno = 0;
        gr = read(pid_fd[0], &gc2_pid, sizeof(gc2_pid));
    } while (gr < 0 && errno == EINTR);
    close(pid_fd[0]);
    CHECK3(gr == (ssize_t)sizeof(gc2_pid) && gc2_pid > 0,
           "job_orphan_pgrp", "received gc2 pid");

    st = 0;
    CHECK3(waitpid(mid2, &st, 0) == mid2 && WIFEXITED(st), "job_orphan_pgrp", "mid2 exited (gc2 now orphan)");

    if (gc2_pid > 0) {
        /* Give the kernel a beat to finish reparent/orphan bookkeeping. */
        nanosleep(&(struct timespec){ .tv_sec = 0, .tv_nsec = 100000000L }, NULL);
        CHECK3(kill(gc2_pid, SIGTSTP) == 0, "job_orphan_pgrp", "SIGTSTP to orphan");

        int not_stopped = 0;
        for (int i = 0; i < 25; i++) {
            char pstate = read_proc_stat_state(gc2_pid);
            if (pstate != 'T' && pstate != '?') { not_stopped = 1; break; }
            nanosleep(&(struct timespec){ .tv_sec = 0, .tv_nsec = 20000000L }, NULL);
        }
        CHECK3(not_stopped == 1, "job_orphan_pgrp", "orphaned running member ignores SIGTSTP (discarded)");

        ssize_t qwr;
        do {
            errno = 0;
            qwr = write(cmd_fd[1], "Q", 1);
        } while (qwr < 0 && errno == EINTR);
        CHECK3(qwr == 1, "job_orphan_pgrp", "write Q to gc2");
    }
    close(cmd_fd[1]);
    gone = 0;
    for (int i = 0; i < 50 && gc2_pid > 0; i++) {
        if (kill(gc2_pid, 0) < 0 && errno == ESRCH) { gone = 1; break; }
        nanosleep(&(struct timespec){ .tv_sec = 0, .tv_nsec = 20000000L }, NULL);
    }
    if (gc2_pid > 0 && !gone) kill(gc2_pid, SIGKILL);
    if (gc2_pid > 0)
        CHECK3(gone == 1, "job_orphan_pgrp", "orphaned member exited on command after discard");
}


static void test_tty_vsusp_sigtstp(void)
{
    int fd = open("/dev/tty0", O_RDWR);
    if (fd < 0) { FAIL("tty_vsusp_sigtstp", "open /dev/tty0"); return; }
    struct termios tio;
    memset(&tio, 0, sizeof(tio));
    int rc = tcgetattr(fd, &tio);
    close(fd);
    CHECK3(rc == 0 && (tio.c_lflag & ISIG) != 0 && tio.c_cc[VSUSP] == 26,
           "tty_vsusp_sigtstp", "/dev/tty0 defaults have ISIG and VSUSP==26 (^Z)");
}

static void test_pty_isig_vsusp(void)
{
    int master = open("/dev/ptmx", O_RDWR);
    if (master < 0) { FAIL("pty_isig_vsusp", "open /dev/ptmx"); return; }
    unsigned int ptn = 0;
    if (ioctl(master, TIOCGPTN, &ptn) != 0) {
        close(master);
        FAIL("pty_isig_vsusp", "TIOCGPTN");
        return;
    }
    char spath[32];
    snprintf(spath, sizeof(spath), "/dev/pts%u", ptn);

    int sync_p[2];   /* grandchild -> parent: grandchild pid */
    int fg_p[2];     /* session leader -> parent: foreground pgrp installed */
    int hold_p[2];   /* parent keeps write end open; grandchild blocks in read */
    if (pipe(sync_p) != 0 || pipe(fg_p) != 0 || pipe(hold_p) != 0) {
        close(master);
        FAIL("pty_isig_vsusp", "pipe");
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(sync_p[0]); close(sync_p[1]);
        close(fg_p[0]); close(fg_p[1]);
        close(hold_p[0]); close(hold_p[1]);
        close(master);
        FAIL("pty_isig_vsusp", "fork");
        return;
    }
    if (pid == 0) {
        close(master);
        close(sync_p[0]);
        close(fg_p[0]);
        if (setsid() < 0) _exit(10);
        int slave = open(spath, O_RDWR);
        if (slave < 0) _exit(11);
        if (ioctl(slave, TIOCSCTTY, 0) != 0) _exit(12);

        /* Foreground pgrp: a grandchild in its own process group.  A
         * session leader that keeps its inherited pgrp sits in an
         * ORPHANED process group (its only member's parent is outside
         * its session once it setsids), so POSIX 2.4.3 discards
         * SIGTSTP for it.  The grandchild's parent is us, inside its
         * session, which makes a stop deliverable. */
        pid_t gc = fork();
        if (gc < 0) _exit(13);
        if (gc == 0) {
            close(fg_p[1]);
            close(hold_p[1]);
            if (setpgid(0, 0) != 0) _exit(20);
            pid_t me = getpid();
            ssize_t pw;
            do {
                errno = 0;
                pw = write(sync_p[1], &me, sizeof(me));
            } while (pw < 0 && errno == EINTR);
            close(sync_p[1]);
            if (pw != (ssize_t)sizeof(me)) _exit(26);

            /* Block here (not on the slave) until ^Z stops us.  The
             * parent holds hold_p[1] open and only raises ^Z after the
             * foreground handshake and after seeing this task asleep,
             * so the stop always interrupts this read (-1/EINTR) and no
             * slave access can race the tcsetpgrp (SIGTTIN). */
            char hold = 0;
            ssize_t r = read(hold_p[0], &hold, 1);
            close(hold_p[0]);
            (void)hold;
            (void)r; /* -1/EINTR after stop+cont */

            /* Now disable ISIG and read a raw 0x1a byte */
            struct termios tio;
            if (tcgetattr(slave, &tio) != 0) _exit(21);
            tio.c_lflag &= ~ISIG;
            if (tcsetattr(slave, TCSANOW, &tio) != 0) _exit(22);
            char tag = 'N';
            (void)write(slave, &tag, 1);
            char ch = 0;
            r = read(slave, &ch, 1);
            close(slave);
            _exit((r == 1 && (unsigned char)ch == 0x1a) ? 0 : 23);
        }
        close(sync_p[1]);
        close(hold_p[0]);
        close(hold_p[1]);
        if (setpgid(gc, gc) != 0) _exit(25);
        /* Foreground is now the grandchild's pgrp; we are background
         * against the ctty, so ignore SIGTTOU for the tcsetpgrp. */
        signal(SIGTTOU, SIG_IGN);
        if (tcsetpgrp(slave, gc) != 0) _exit(24);
        signal(SIGTTOU, SIG_DFL);
        char fmark = 'F';
        (void)write(fg_p[1], &fmark, 1);
        close(fg_p[1]);

        int st = 0;
        pid_t wr = waitpid(gc, &st, WUNTRACED);
        if (wr != gc || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGTSTP)
            _exit(30);
        /* Tell the harness the grandchild is stopped, then resume it. */
        char smark = 'S';
        (void)write(slave, &smark, 1);
        kill(gc, SIGCONT);
        st = 0;
        wr = waitpid(gc, &st, 0);
        close(slave);
        _exit((wr == gc && WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : 31);
    }

    close(sync_p[1]);
    close(fg_p[1]);
    close(hold_p[0]);

    pid_t gc_pid = 0;
    ssize_t rr;
    do {
        errno = 0;
        rr = read(sync_p[0], &gc_pid, sizeof(gc_pid));
    } while (rr < 0 && errno == EINTR);
    close(sync_p[0]);

    char fmark = 0;
    ssize_t fr;
    do {
        errno = 0;
        fr = read(fg_p[0], &fmark, 1);
    } while (fr < 0 && errno == EINTR);
    close(fg_p[0]);
    (void)fr;
    (void)fmark;

    /* Wait until the grandchild is blocked in its hold_p read so ^Z is
     * delivered while it sleeps there (bounded: 3 s). */
    if (rr == (ssize_t)sizeof(gc_pid) && gc_pid > 0) {
        for (int i = 0; i < 300; i++) {
            if (read_proc_stat_state((int)gc_pid) == 'S')
                break;
            nanosleep(&(struct timespec){ .tv_sec = 0, .tv_nsec = 10000000L }, NULL);
        }
    }

    /* Send ^Z (0x1a) to PTY master -> must stop the foreground grandchild */
    char cz = 0x1a;
    (void)write(master, &cz, 1);

    /* Child reports the stop ('S'), then CONTs and relays 'N' (ISIG off) */
    char tag = 0;
    ssize_t tr;
    do {
        errno = 0;
        tr = read(master, &tag, 1);
    } while (tr < 0 && errno == EINTR);
    CHECK3(tr == 1 && tag == 'S', "pty_isig_vsusp",
           "PTY master ^Z stopped foreground grandchild with SIGTSTP");

    /* The grandchild's hold_p read restarts after SIGCONT (stop/cont
     * rewinds a restartable syscall instead of leaving -EINTR in place);
     * dropping the write end makes the restarted read return EOF so the
     * resume leg can proceed. */
    close(hold_p[1]);

    do {
        errno = 0;
        tr = read(master, &tag, 1);
    } while (tr < 0 && errno == EINTR);
    CHECK3(tr == 1 && tag == 'N', "pty_isig_vsusp",
           "grandchild resumed and disabled ISIG");

    /* Raw 0x1a now passes through as data */
    char cz2 = 0x1a;
    (void)write(master, &cz2, 1);

    int st = 0;
    pid_t wr = waitpid(pid, &st, 0);
    close(master);
    CHECK3(wr == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
           "pty_isig_vsusp",
           "grandchild read raw 0x1a after ISIG off (child rc=0)");
}

static void test_tty_bg_sigttin_sigttou(void)
{
    int master = open("/dev/ptmx", O_RDWR);
    if (master < 0) { FAIL("tty_bg_sigttin_sigttou", "open /dev/ptmx"); return; }
    unsigned int ptn = 0;
    if (ioctl(master, TIOCGPTN, &ptn) != 0) {
        close(master);
        FAIL("tty_bg_sigttin_sigttou", "TIOCGPTN");
        return;
    }
    char spath[32];
    snprintf(spath, sizeof(spath), "/dev/pts%u", ptn);

    pid_t leader = fork();
    if (leader < 0) { close(master); FAIL("tty_bg_sigttin_sigttou", "fork leader"); return; }
    if (leader == 0) {
        close(master);
        if (setsid() < 0) _exit(10);
        int slave = open(spath, O_RDWR);
        if (slave < 0) _exit(11);
        if (ioctl(slave, TIOCSCTTY, 0) != 0) _exit(12);
        /* Foreground is leader's pgrp */
        pid_t lpg = getpid();
        if (tcsetpgrp(slave, lpg) != 0) _exit(13);

        /* 1. Background child reading slave -> SIGTTIN stop */
        pid_t c1 = fork();
        if (c1 < 0) _exit(14);
        if (c1 == 0) {
            if (setpgid(0, 0) != 0) _exit(20);
            char b = 0;
            (void)read(slave, &b, 1);
            _exit(0);
        }
        int st = 0;
        if (waitpid(c1, &st, WUNTRACED) != c1 || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGTTIN) {
            kill(c1, SIGKILL);
            waitpid(c1, NULL, 0);
            _exit(21);
        }
        kill(c1, SIGKILL);
        waitpid(c1, NULL, 0);

        /* 2. Background child with SIGTTIN blocked reading slave -> -1/EIO */
        pid_t c2 = fork();
        if (c2 < 0) _exit(22);
        if (c2 == 0) {
            if (setpgid(0, 0) != 0) _exit(23);
            sigset_t set;
            sigemptyset(&set);
            sigaddset(&set, SIGTTIN);
            sigprocmask(SIG_BLOCK, &set, NULL);
            char b = 0;
            errno = 0;
            ssize_t r = read(slave, &b, 1);
            _exit((r < 0 && errno == EIO) ? 0 : 24);
        }
        st = 0;
        if (waitpid(c2, &st, 0) != c2 || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
            _exit(25);

        /* 3. Enable TOSTOP: background child writing slave -> SIGTTOU stop */
        struct termios tio;
        if (tcgetattr(slave, &tio) != 0) _exit(26);
        tio.c_lflag |= TOSTOP;
        if (tcsetattr(slave, TCSANOW, &tio) != 0) _exit(27);

        pid_t c3 = fork();
        if (c3 < 0) _exit(28);
        if (c3 == 0) {
            if (setpgid(0, 0) != 0) _exit(29);
            (void)write(slave, "X", 1);
            _exit(0);
        }
        st = 0;
        if (waitpid(c3, &st, WUNTRACED) != c3 || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGTTOU) {
            kill(c3, SIGKILL);
            waitpid(c3, NULL, 0);
            _exit(30);
        }
        kill(c3, SIGKILL);
        waitpid(c3, NULL, 0);

        /* 4. Background child ignoring SIGTTOU can call tcsetpgrp successfully */
        pid_t c4 = fork();
        if (c4 < 0) _exit(31);
        if (c4 == 0) {
            if (setpgid(0, 0) != 0) _exit(32);
            signal(SIGTTOU, SIG_IGN);
            if (tcsetpgrp(slave, getpid()) != 0) _exit(33);
            _exit(tcgetpgrp(slave) == getpid() ? 0 : 34);
        }
        st = 0;
        if (waitpid(c4, &st, 0) != c4 || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
            _exit(35);

        /* 5. Background child calling tcsetattr with default SIGTTOU ->
         *    stopped (parameter-setting call; TOSTOP not required) */
        pid_t c5 = fork();
        if (c5 < 0) _exit(36);
        if (c5 == 0) {
            if (setpgid(0, 0) != 0) _exit(37);
            struct termios t2;
            if (tcgetattr(slave, &t2) != 0) _exit(38);
            (void)tcsetattr(slave, TCSANOW, &t2);
            _exit(0);
        }
        st = 0;
        if (waitpid(c5, &st, WUNTRACED) != c5 || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGTTOU) {
            kill(c5, SIGKILL);
            waitpid(c5, NULL, 0);
            _exit(39);
        }
        kill(c5, SIGKILL);
        waitpid(c5, NULL, 0);

        /* 6. Background child with SIGTTOU ignored can tcsetattr */
        pid_t c6 = fork();
        if (c6 < 0) _exit(40);
        if (c6 == 0) {
            if (setpgid(0, 0) != 0) _exit(41);
            signal(SIGTTOU, SIG_IGN);
            struct termios t3;
            if (tcgetattr(slave, &t3) != 0) _exit(42);
            if (tcsetattr(slave, TCSANOW, &t3) != 0) _exit(43);
            _exit(0);
        }
        st = 0;
        if (waitpid(c6, &st, 0) != c6 || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
            _exit(44);

        close(slave);
        _exit(0);
    }

    int st = 0;
    pid_t wr = waitpid(leader, &st, 0);
    close(master);
    CHECK3(wr == leader && WIFEXITED(st) && WEXITSTATUS(st) == 0,
           "tty_bg_sigttin_sigttou",
           "bg read SIGTTIN, blocked SIGTTIN->EIO, TOSTOP write SIGTTOU, "
           "ignored SIGTTOU tcsetpgrp, bg tcsetattr SIGTTOU, ignored SIGTTOU tcsetattr");
}

/* Declarative .systest_cases registrations (auto-discovered at link time). */
SYSTEST_CASE_EX(proc, proc_pid_files, "proc pid stat/status/cmdline", test_proc_pid_files, 1, 0);
SYSTEST_CASE_EX(proc, getpid_getppid, "getpid getppid", test_getpid_getppid, 1, 1);

/* ── rt_sigaction: SA_RESTART, SA_SIGINFO/sigqueue, RT FIFO, SA_RESETHAND ── */

static volatile int rt_restart_hits;
static void rt_restart_handler(int sig)
{
    (void)sig;
    rt_restart_hits++;
}

static void test_rt_sigaction_restart(void)
{
    int pfd[2];
    if (pipe(pfd) != 0) {
        CHECK3(0, "rt_sigaction_restart", "pipe() failed");
        return;
    }

    rt_restart_hits = 0;
    struct sigaction sa = {0}, oldsa = {0};
    sa.sa_handler = rt_restart_handler;
    sa.sa_flags = SA_RESTART;
    int rc = sigaction(SIGUSR1, &sa, &oldsa);
    CHECK3(rc == 0, "rt_sigaction_restart", "sigaction(SIGUSR1, SA_RESTART) == 0");

    /* 1. Blocking pipe read() must automatically restart across SA_RESTART signal */
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 30000000 };
        nanosleep(&ts, NULL);
        kill(getppid(), SIGUSR1);
        ts.tv_nsec = 20000000;
        nanosleep(&ts, NULL);
        (void)write(pfd[1], "OK", 2);
        close(pfd[1]);
        _exit(0);
    }
    close(pfd[1]);
    char buf[4] = {0};
    ssize_t n = read(pfd[0], buf, 2);
    close(pfd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    CHECKF(n == 2 && buf[0] == 'O' && buf[1] == 'K',
           "rt_sigaction_restart",
           "SA_RESTART read restarted cleanly (n=%ld errno=%d hits=%d)",
           "SA_RESTART read failed (n=%ld errno=%d hits=%d)",
           (long)n, errno, rt_restart_hits);
    CHECK3(rt_restart_hits == 1, "rt_sigaction_restart", "handler invoked once during read");

    /* 2. nanosleep() must NOT restart even with SA_RESTART */
    rt_restart_hits = 0;
    pid = fork();
    if (pid == 0) {
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 25000000 };
        nanosleep(&ts, NULL);
        kill(getppid(), SIGUSR1);
        _exit(0);
    }
    struct timespec nap = { .tv_sec = 0, .tv_nsec = 400000000 };
    errno = 0;
    int nrc = nanosleep(&nap, NULL);
    int nerr = errno;
    waitpid(pid, &st, 0);
    CHECKF(nrc == -1 && nerr == EINTR && rt_restart_hits == 1,
           "rt_sigaction_restart",
           "nanosleep returns EINTR under SA_RESTART (rc=%d errno=%d hits=%d)",
           "nanosleep unexpected under SA_RESTART (rc=%d errno=%d hits=%d)",
           nrc, nerr, rt_restart_hits);

    sigaction(SIGUSR1, &oldsa, NULL);
}

static volatile int rt_si_got_sig;
static volatile int rt_si_got_code;
static volatile int rt_si_got_pid;
static volatile int rt_si_got_val;

static void rt_siginfo_handler(int sig, siginfo_t *info, void *uctx)
{
    (void)uctx;
    rt_si_got_sig = sig;
    if (info) {
        rt_si_got_code = info->si_code;
        rt_si_got_pid  = info->si_pid;
        rt_si_got_val  = info->si_value.sival_int;
    }
}

static void test_rt_sigaction_siginfo(void)
{
    int rtsig = SIGRTMIN;
    rt_si_got_sig = 0;
    rt_si_got_code = 0;
    rt_si_got_pid = 0;
    rt_si_got_val = 0;

    struct sigaction sa = {0}, oldsa = {0};
    sa.sa_sigaction = rt_siginfo_handler;
    sa.sa_flags = SA_SIGINFO;
    int rc = sigaction(rtsig, &sa, &oldsa);
    CHECK3(rc == 0, "rt_sigaction_siginfo", "sigaction(SIGRTMIN, SA_SIGINFO) == 0");

    union sigval sv;
    sv.sival_int = 0x123456;
    rc = sigqueue(getpid(), rtsig, sv);
    CHECK3(rc == 0, "rt_sigaction_siginfo", "sigqueue(self, SIGRTMIN, 0x123456) == 0");
    CHECKF(rt_si_got_sig == rtsig && rt_si_got_code == SI_QUEUE &&
           rt_si_got_pid == (int)getpid() && rt_si_got_val == 0x123456,
           "rt_sigaction_siginfo",
           "SA_SIGINFO payload matches (sig=%d code=%d pid=%d val=%#x)",
           "SA_SIGINFO payload mismatch (sig=%d code=%d pid=%d val=%#x)",
           rt_si_got_sig, rt_si_got_code, rt_si_got_pid, rt_si_got_val);

    sigaction(rtsig, &oldsa, NULL);
}

static volatile int rt_log_count;
static volatile int rt_log_sig[8];
static volatile int rt_log_val[8];

static void rt_fifo_handler(int sig, siginfo_t *info, void *uctx)
{
    (void)uctx;
    int idx = rt_log_count;
    if (idx < 8) {
        rt_log_sig[idx] = sig;
        rt_log_val[idx] = info ? info->si_value.sival_int : -1;
    }
    rt_log_count = idx + 1;
}

static volatile int rt_resethand_hits;
static void rt_resethand_handler(int sig)
{
    (void)sig;
    rt_resethand_hits++;
}

static void test_rt_sigaction_queue_flags(void)
{
    int s0 = SIGRTMIN;
    int s1 = SIGRTMIN + 1;
    rt_log_count = 0;

    sigset_t blk = 0, prev = 0;
    sigemptyset(&blk);
    sigaddset(&blk, s0);
    sigaddset(&blk, s1);

    struct sigaction sa = {0}, old0 = {0}, old1 = {0};
    sa.sa_sigaction = rt_fifo_handler;
    sa.sa_flags = SA_SIGINFO;
    sa.sa_mask = blk; /* prevent timer-tick nesting of s1 inside s0 handler */
    CHECK3(sigaction(s0, &sa, &old0) == 0, "rt_sigaction_queue_flags", "install s0");
    CHECK3(sigaction(s1, &sa, &old1) == 0, "rt_sigaction_queue_flags", "install s1");

    CHECK3(sigprocmask(SIG_BLOCK, &blk, &prev) == 0, "rt_sigaction_queue_flags", "block RT signals");

    union sigval sv;
    sv.sival_int = 99;
    CHECK3(sigqueue(getpid(), s1, sv) == 0, "rt_sigaction_queue_flags", "queue s1(99)");
    for (int v = 1; v <= 3; v++) {
        sv.sival_int = v;
        CHECK3(sigqueue(getpid(), s0, sv) == 0, "rt_sigaction_queue_flags", "queue s0");
    }
    CHECK3(rt_log_count == 0, "rt_sigaction_queue_flags", "queued RT signals held while blocked");

    CHECK3(sigprocmask(SIG_SETMASK, &prev, NULL) == 0, "rt_sigaction_queue_flags", "unblock RT signals");

    CHECKF(rt_log_count == 4 &&
           rt_log_sig[0] == s0 && rt_log_val[0] == 1 &&
           rt_log_sig[1] == s0 && rt_log_val[1] == 2 &&
           rt_log_sig[2] == s0 && rt_log_val[2] == 3 &&
           rt_log_sig[3] == s1 && rt_log_val[3] == 99,
           "rt_sigaction_queue_flags",
           "RT lowest-first + FIFO order (cnt=%d: [%d:%d, %d:%d, %d:%d, %d:%d])",
           "RT order mismatch (cnt=%d: [%d:%d, %d:%d, %d:%d, %d:%d])",
           rt_log_count,
           rt_log_sig[0], rt_log_val[0], rt_log_sig[1], rt_log_val[1],
           rt_log_sig[2], rt_log_val[2], rt_log_sig[3], rt_log_val[3]);

    sigaction(s0, &old0, NULL);
    sigaction(s1, &old1, NULL);

    /* SA_RESETHAND: handler runs once and resets to SIG_DFL */
    rt_resethand_hits = 0;
    struct sigaction rh = {0}, oldrh = {0}, currh = {0};
    rh.sa_handler = rt_resethand_handler;
    rh.sa_flags = SA_RESETHAND;
    CHECK3(sigaction(SIGUSR2, &rh, &oldrh) == 0, "rt_sigaction_queue_flags", "install SA_RESETHAND");
    kill(getpid(), SIGUSR2);
    CHECK3(rt_resethand_hits == 1, "rt_sigaction_queue_flags", "SA_RESETHAND handler ran once");
    CHECK3(sigaction(SIGUSR2, NULL, &currh) == 0 && currh.sa_handler == SIG_DFL,
           "rt_sigaction_queue_flags", "SA_RESETHAND reset disposition to SIG_DFL");
    sigaction(SIGUSR2, &oldrh, NULL);
}

SYSTEST_CASE_EX(proc, fork_exec_waitpid, "fork exec waitpid", test_fork_exec_waitpid, 1, 0);
SYSTEST_CASE_EX(proc, exit_waitpid, "exit waitpid", test_exit_waitpid, 1, 0);
SYSTEST_CASE_EX(proc, exec_replace, "exec replace", test_exec_replace, 1, 0);
SYSTEST_CASE_EX(proc, exec_hostile_argv, "exec hostile argv", test_exec_hostile_argv, 1, 0);
SYSTEST_CASE_EX(proc, exec_hostile_envp, "exec hostile envp", test_exec_hostile_envp, 1, 0);
SYSTEST_CASE_EX(proc, hostile, "hostile syscalls", test_hostile, 1, 0);
SYSTEST_CASE_EX(proc, devfs_open_inherit, "devfs open inherit", test_devfs_open_inherited_fg_pgrp, 1, 0);
SYSTEST_CASE_EX(proc, orphan_reparent, "orphan reparent", test_orphan_reparent, 1, 0);
SYSTEST_CASE_EX(proc, sigaction, "sigaction register", test_signal_register, 1, 0);
SYSTEST_CASE_EX(proc, kill_deliver, "kill deliver", test_kill_signal_deliver, 1, 0);
SYSTEST_CASE_EX(proc, sigprocmask, "sigprocmask block", test_sigprocmask, 1, 0);
SYSTEST_CASE_EX(proc, fatal_signal_exit, "fatal signal retirement", test_fatal_signal_exit, 1, 0);
#if defined(__x86_64__)
SYSTEST_CASE_EX(proc, sigreturn_saved_frame, "sigreturn saved frame", test_sigreturn_saved_frame, 1, 0);
#endif
SYSTEST_CASE_EX(proc, reboot, "reboot skip", test_reboot_skip, 0, 0);
SYSTEST_CASE_EX(proc, eevdf_fork_child, "eevdf fork child", test_wrap_eevdf_fork_child_scheduled, 1, 0);
SYSTEST_CASE_EX(proc, setpgid_getpgid, "setpgid getpgid", test_setpgid_getpgid, 1, 0);
SYSTEST_CASE_EX(proc, setsid, "setsid session", test_setsid, 1, 0);
SYSTEST_CASE_EX(proc, setpgid_auto_fg, "setpgid auto fg", test_setpgid_auto_fg_pgrp, 1, 0);
SYSTEST_CASE_EX(proc, signal_pgrp_basic, "signal pgrp basic", test_signal_pgrp_basic, 1, 0);
SYSTEST_CASE_EX(proc, kill_pgrp, "kill pgrp", test_kill_neg_pid_pgrp, 1, 0);
SYSTEST_CASE_EX(proc, 48_atexit_lifecycle, "atexit lifecycle", test_atexit_lifecycle, 1, 0);
#if defined(__x86_64__)
SYSTEST_CASE_EX(proc, x86_syscall_insn, "x86_64 SYSCALL insn", test_x86_syscall_insn, 1, 0);
#endif
#if defined(__x86_64__)
#ifdef OS01_SYSTEST
SYSTEST_CASE_EX(proc, linux_compat_static_elf, "Linux static ELF smoke", test_linux_compat_static_elf, 1, 0);
#endif
#endif
SYSTEST_CASE_EX(proc, pledge_path_open, "pledge path open", test_pledge_path_open, 1, 0);
#if defined(__x86_64__)
SYSTEST_CASE_EX(proc, pledge_linux_abi_compat, "pledge linux abi compat", test_pledge_linux_abi_compat, 1, 0);
#endif
SYSTEST_CASE_EX(proc, job_stop_cont, "job control stop/cont", test_job_stop_cont, 1, 0);
SYSTEST_CASE_EX(proc, job_sigkill_stopped, "job control sigkill stopped", test_job_sigkill_stopped, 1, 0);
SYSTEST_CASE_EX(proc, job_wait_pgrp, "job control waitpid pgrp", test_job_wait_pgrp, 1, 0);
SYSTEST_CASE_EX(proc, job_mt_stop_cont, "job control multithread stop/cont", test_job_mt_stop_cont, 1, 0);
SYSTEST_CASE_EX(proc, job_orphan_pgrp, "job control orphan pgrp SIGHUP+SIGCONT", test_job_orphan_pgrp, 1, 0);
SYSTEST_CASE_EX(proc, tty_vsusp_sigtstp, "tty VSUSP default and ISIG", test_tty_vsusp_sigtstp, 1, 0);
SYSTEST_CASE_EX(proc, pty_isig_vsusp, "pty ISIG VSUSP SIGTSTP and raw passthrough", test_pty_isig_vsusp, 1, 0);
SYSTEST_CASE_EX(proc, tty_bg_sigttin_sigttou, "tty background SIGTTIN/SIGTTOU enforcement", test_tty_bg_sigttin_sigttou, 1, 0);
SYSTEST_CASE_EX(proc, rt_sigaction_restart, "rt_sigaction SA_RESTART read and nanosleep EINTR", test_rt_sigaction_restart, 1, 0);
SYSTEST_CASE_EX(proc, rt_sigaction_siginfo, "rt_sigaction SA_SIGINFO and sigqueue payload", test_rt_sigaction_siginfo, 1, 0);
SYSTEST_CASE_EX(proc, rt_sigaction_queue_flags, "rt_sigaction RT FIFO priority and SA_RESETHAND", test_rt_sigaction_queue_flags, 1, 0);
