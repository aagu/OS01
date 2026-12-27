/*
 * user/test_job_control_pty.c — userspace PTY E2E test for /bin/os01-sh job control.
 *
 * Drives an interactive /bin/os01-sh session over /dev/ptmx + /dev/ptsN and
 * verifies:
 *   1. Background launch (`&`) reports `[1] <pid>` and returns prompt.
 *   2. `jobs` lists `[1]` as `Running`.
 *   3. Foreground launch + ^Z (0x1a) stops the job (`[2]+ Stopped`), returns
 *      prompt, and `/proc/<pid2>/stat` shows state `T`.
 *   4. `bg %2` resumes the stopped job and `/proc/<pid2>/stat` leaves state `T`.
 *   5. `fg %2` + ^C (0x03) terminates job 2 while keeping shell and job 1 alive.
 *   6. `exit` cleanly exits /bin/os01-sh with status 0.
 *
 * Prints "[JOB_CONTROL_PTY] PASS" and exits 0 on success.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void sleep_ms(int ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static int run_sleeper(void)
{
    uint64_t deadline = now_ms() + 60000ULL;
    while (now_ms() < deadline)
        sleep_ms(50);
    return 0;
}

static int write_all(int fd, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int read_until(int fd, char *buf, size_t cap, const char *needle, int timeout_ms)
{
    if (cap == 0)
        return -1;
    size_t len = 0;
    buf[0] = '\0';
    uint64_t deadline = now_ms() + (uint64_t)timeout_ms;

    for (;;) {
        if (strstr(buf, needle) != NULL)
            return 0;
        uint64_t cur = now_ms();
        if (cur >= deadline)
            return -1;
        int rem = (int)(deadline - cur);
        if (rem > 200)
            rem = 200;

        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, rem);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (pr == 0)
            continue;
        if (pfd.revents & POLLIN) {
            if (len + 1 >= cap) {
                /* Keep trailing half so needle can still match */
                size_t keep = cap / 2;
                memmove(buf, buf + (len - keep), keep);
                len = keep;
                buf[len] = '\0';
            }
            ssize_t n = read(fd, buf + len, cap - 1 - len);
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN)
                    continue;
                return -1;
            }
            if (n == 0)
                return -1;
            len += (size_t)n;
            buf[len] = '\0';
        } else if (pfd.revents & (POLLHUP | POLLERR)) {
            return -1;
        }
    }
}

static char read_proc_state(pid_t pid)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    char buf[256];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    char *rparen = strrchr(buf, ')');
    if (!rparen)
        return 0;
    char *p = rparen + 1;
    while (*p == ' ' || *p == '\t')
        p++;
    return *p;
}

static int wait_proc_state(pid_t pid, char want, int invert, int timeout_ms)
{
    uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
    while (now_ms() < deadline) {
        char st = read_proc_state(pid);
        if (!invert) {
            if (st == want)
                return 0;
        } else {
            if (st != 0 && st != want)
                return 0;
        }
        sleep_ms(20);
    }
    return -1;
}

static pid_t wait_fg_pgrp(int master, pid_t sh_pid, pid_t exact_pid, int timeout_ms)
{
    uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
    while (now_ms() < deadline) {
        pid_t pgrp = -1;
        if (ioctl(master, TIOCGPGRP, &pgrp) == 0) {
            if (exact_pid > 0) {
                if (pgrp == exact_pid)
                    return pgrp;
            } else {
                if (pgrp > 0 && pgrp != sh_pid)
                    return pgrp;
            }
        }
        sleep_ms(20);
    }
    return -1;
}

static int fail(const char *stage, const char *detail, pid_t sh_pid, pid_t pid1, pid_t pid2, int master)
{
    printf("[JOB_CONTROL_PTY] FAIL %s: %s\n", stage, detail ? detail : "");
    fflush(stdout);
    if (pid1 > 0)
        kill(pid1, SIGKILL);
    if (pid2 > 0)
        kill(pid2, SIGKILL);
    if (sh_pid > 0) {
        kill(sh_pid, SIGKILL);
        waitpid(sh_pid, NULL, 0);
    }
    if (master >= 0)
        close(master);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--sleep") == 0)
        return run_sleeper();

    int master = open("/dev/ptmx", O_RDWR);
    if (master < 0)
        return fail("open_ptmx", "open /dev/ptmx failed", -1, -1, -1, -1);

    unsigned int ptn = 0;
    if (ioctl(master, TIOCGPTN, &ptn) != 0)
        return fail("tiocgptn", "TIOCGPTN failed", -1, -1, -1, master);

    char spath[32];
    snprintf(spath, sizeof(spath), "/dev/pts%u", ptn);

    pid_t sh_pid = fork();
    if (sh_pid < 0)
        return fail("fork", "fork failed", -1, -1, -1, master);

    if (sh_pid == 0) {
        close(master);
        if (setsid() < 0)
            _exit(10);
        int slave = open(spath, O_RDWR);
        if (slave < 0)
            _exit(11);
        if (ioctl(slave, TIOCSCTTY, 0) != 0)
            _exit(12);
        if (dup2(slave, 0) < 0 || dup2(slave, 1) < 0 || dup2(slave, 2) < 0)
            _exit(13);
        if (slave > 2)
            close(slave);
        char *const sh_argv[] = { (char *)"/bin/os01-sh", NULL };
        char *const sh_envp[] = { (char *)"PATH=/bin", (char *)"HOME=/", NULL };
        execve("/bin/os01-sh", sh_argv, sh_envp);
        _exit(14);
    }

    char buf[2048];
    pid_t pid1 = -1;
    pid_t pid2 = -1;

    /* 1. Wait for initial prompt */
    if (read_until(master, buf, sizeof(buf), "$ ", 5000) != 0)
        return fail("prompt_init", buf, sh_pid, pid1, pid2, master);

    /* 2. Launch background job */
    const char *bg_cmd = "/bin/test_job_control_pty --sleep &\n";
    if (write_all(master, bg_cmd, strlen(bg_cmd)) != 0)
        return fail("bg_write", "write failed", sh_pid, pid1, pid2, master);
    if (read_until(master, buf, sizeof(buf), "$ ", 5000) != 0)
        return fail("bg_prompt", buf, sh_pid, pid1, pid2, master);

    char *tag1 = strstr(buf, "[1] ");
    if (!tag1)
        return fail("bg_tag", buf, sh_pid, pid1, pid2, master);
    pid1 = (pid_t)atoi(tag1 + 4);
    if (pid1 <= 0)
        return fail("bg_pid", buf, sh_pid, pid1, pid2, master);

    /* 3. Verify `jobs` reports [1] Running */
    const char *jobs_cmd = "jobs\n";
    if (write_all(master, jobs_cmd, strlen(jobs_cmd)) != 0)
        return fail("jobs_write", "write failed", sh_pid, pid1, pid2, master);
    if (read_until(master, buf, sizeof(buf), "$ ", 5000) != 0)
        return fail("jobs_prompt", buf, sh_pid, pid1, pid2, master);
    if (!strstr(buf, "[1]") || !strstr(buf, "Running") || !strstr(buf, "--sleep"))
        return fail("jobs_output", buf, sh_pid, pid1, pid2, master);

    /* 4. Launch foreground job, then suspend with ^Z (0x1a) */
    const char *fg_cmd = "/bin/test_job_control_pty --sleep\n";
    if (write_all(master, fg_cmd, strlen(fg_cmd)) != 0)
        return fail("fg_write", "write failed", sh_pid, pid1, pid2, master);

    pid2 = wait_fg_pgrp(master, sh_pid, 0, 5000);
    if (pid2 <= 0)
        return fail("fg_pgrp", "foreground pgrp never switched", sh_pid, pid1, pid2, master);

    /* Give child a moment to finish execve before ^Z */
    sleep_ms(100);
    char ctrl_z = 0x1a;
    if (write_all(master, &ctrl_z, 1) != 0)
        return fail("ctrl_z_write", "write ^Z failed", sh_pid, pid1, pid2, master);
    if (read_until(master, buf, sizeof(buf), "$ ", 5000) != 0)
        return fail("ctrl_z_prompt", buf, sh_pid, pid1, pid2, master);
    if (!strstr(buf, "[2]+ Stopped"))
        return fail("ctrl_z_stopped_msg", buf, sh_pid, pid1, pid2, master);
    if (wait_proc_state(pid2, 'T', 0, 2000) != 0)
        return fail("proc_state_stopped", "pid2 not in state T", sh_pid, pid1, pid2, master);

    /* 5. Resume job 2 in background with `bg %2` */
    const char *bg2_cmd = "bg %2\n";
    if (write_all(master, bg2_cmd, strlen(bg2_cmd)) != 0)
        return fail("bg2_write", "write failed", sh_pid, pid1, pid2, master);
    if (read_until(master, buf, sizeof(buf), "$ ", 5000) != 0)
        return fail("bg2_prompt", buf, sh_pid, pid1, pid2, master);
    if (!strstr(buf, "[2]+"))
        return fail("bg2_output", buf, sh_pid, pid1, pid2, master);
    if (wait_proc_state(pid2, 'T', 1, 2000) != 0)
        return fail("proc_state_resumed", "pid2 still in state T", sh_pid, pid1, pid2, master);

    /* 6. Bring job 2 to foreground with `fg %2`, then terminate with ^C (0x03) */
    const char *fg2_cmd = "fg %2\n";
    if (write_all(master, fg2_cmd, strlen(fg2_cmd)) != 0)
        return fail("fg2_write", "write failed", sh_pid, pid1, pid2, master);
    if (wait_fg_pgrp(master, sh_pid, pid2, 5000) != pid2)
        return fail("fg2_pgrp", "fg %2 did not set fg pgrp to pid2", sh_pid, pid1, pid2, master);

    char ctrl_c = 0x03;
    if (write_all(master, &ctrl_c, 1) != 0)
        return fail("ctrl_c_write", "write ^C failed", sh_pid, pid1, pid2, master);
    if (read_until(master, buf, sizeof(buf), "$ ", 5000) != 0)
        return fail("ctrl_c_prompt", buf, sh_pid, pid1, pid2, master);

    /* Verify pid2 is gone while pid1 is still alive */
    int dead = 0;
    for (int i = 0; i < 50; i++) {
        if (kill(pid2, 0) < 0 && errno == ESRCH) {
            dead = 1;
            break;
        }
        sleep_ms(20);
    }
    if (!dead)
        return fail("ctrl_c_dead", "pid2 still alive after ^C", sh_pid, pid1, pid2, master);
    if (kill(pid1, 0) != 0)
        return fail("job1_alive", "pid1 died unexpectedly", sh_pid, pid1, pid2, master);

    /* 7. Clean up job 1 and exit shell */
    kill(pid1, SIGKILL);
    pid1 = -1;
    const char *exit_cmd = "exit\n";
    if (write_all(master, exit_cmd, strlen(exit_cmd)) != 0)
        return fail("exit_write", "write exit failed", sh_pid, pid1, pid2, master);

    int st = 0;
    if (waitpid(sh_pid, &st, 0) != sh_pid)
        return fail("wait_sh", "waitpid(sh) failed", -1, pid1, pid2, master);
    close(master);

    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        printf("[JOB_CONTROL_PTY] FAIL sh_exit: status=0x%x\n", st);
        fflush(stdout);
        return 1;
    }

    printf("[JOB_CONTROL_PTY] PASS\n");
    fflush(stdout);
    return 0;
}
