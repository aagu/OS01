/* user/testd/testd.c — Guest-side deterministic test orchestrator (static + interactive RPC)
 *
 * Supports two modes configured by /etc/test.plan (or argv[1]):
 *  1. Static plan mode: runs each step sequentially via fork+setpgid+exec,
 *     captures stdout into chunked @OS01EV v=2 "output" frames, enforces
 *     per-step timeout, and emits pass/fail + end.
 *  2. Interactive RPC mode (mode=interactive): after optional static steps,
 *     emits {"ev":"ready","id":"<suite>","mode":"interactive"} and reads
 *     line-oriented commands from /dev/testchan RX:
 *       exec <id> <timeout_s> <shell_cmd>
 *       spawn <id> <shell_cmd>
 *       kill <id> [sig]
 *       quit
 */
#include "plan_parse.h"
#include <os01/test_proto.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#define TESTD_DEFAULT_TIMEOUT_S 30u
#define TESTD_OUT_BUF_CAP       16384u
#define TESTD_OUT_CHUNK_BYTES   200u
#define TESTD_RPC_LINE_MAX      512u
#define TESTD_MAX_JOBS          16

struct testd_job {
    int active;
    char id[TESTD_MAX_ID_LEN];
    pid_t pid;
};

static char g_plan_buf[8192];
static char g_json_buf[OS01_TEST_MAX_PAYLOAD];
static char g_out_buf[TESTD_OUT_BUF_CAP];
static char g_rpc_buf[TESTD_RPC_LINE_MAX];
static struct testd_plan g_plan;
static struct testd_job g_jobs[TESTD_MAX_JOBS];

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0u;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void emit_raw(int tc_fd, const char *json, size_t len)
{
    if (tc_fd >= 0 && len > 0u) {
        (void)write(tc_fd, json, len);
    }
}

static void emit_kv(int tc_fd, const char *ev, const char *id, int extra_rc, int has_rc)
{
    struct os01_test_jbuf jb;
    os01_test_jbuf_init(&jb, g_json_buf, sizeof(g_json_buf));
    os01_test_jbuf_puts(&jb, "{\"ev\":");
    os01_test_jbuf_put_json_str(&jb, ev);
    if (id && id[0] != '\0') {
        os01_test_jbuf_puts(&jb, ",\"id\":");
        os01_test_jbuf_put_json_str(&jb, id);
    }
    if (has_rc) {
        os01_test_jbuf_puts(&jb, ",\"rc\":");
        if (extra_rc < 0) {
            os01_test_jbuf_putc(&jb, '-');
            os01_test_jbuf_put_u64(&jb, (uint64_t)(-(long)extra_rc));
        } else {
            os01_test_jbuf_put_u64(&jb, (uint64_t)extra_rc);
        }
    }
    os01_test_jbuf_putc(&jb, '}');
    if (!jb.overflow)
        emit_raw(tc_fd, jb.buf, jb.len);
}

static void emit_select(int tc_fd, const struct testd_step *st)
{
    struct os01_test_jbuf jb;
    os01_test_jbuf_init(&jb, g_json_buf, sizeof(g_json_buf));
    os01_test_jbuf_puts(&jb, "{\"ev\":\"select\",\"id\":");
    os01_test_jbuf_put_json_str(&jb, st->id);
    os01_test_jbuf_puts(&jb, st->required ? ",\"req\":true}" : ",\"req\":false}");
    if (!jb.overflow)
        emit_raw(tc_fd, jb.buf, jb.len);
}

static void emit_output_chunks(int tc_fd, const char *id, const char *data,
                               size_t len, int truncated)
{
    if (tc_fd < 0 || !id || len == 0u)
        return;

    size_t off = 0u;
    uint64_t chunk_seq = 0u;
    char slice[TESTD_OUT_CHUNK_BYTES + 1u];

    while (off < len) {
        size_t take = len - off;
        if (take > TESTD_OUT_CHUNK_BYTES)
            take = TESTD_OUT_CHUNK_BYTES;
        for (size_t i = 0u; i < take; i++) {
            char c = data[off + i];
            slice[i] = (c == '\0') ? ' ' : c;
        }
        slice[take] = '\0';

        int is_last = (off + take >= len);
        struct os01_test_jbuf jb;
        os01_test_jbuf_init(&jb, g_json_buf, sizeof(g_json_buf));
        os01_test_jbuf_puts(&jb, "{\"ev\":\"output\",\"id\":");
        os01_test_jbuf_put_json_str(&jb, id);
        os01_test_jbuf_puts(&jb, ",\"stream\":\"stdout\",\"chunk\":");
        os01_test_jbuf_put_u64(&jb, chunk_seq);
        os01_test_jbuf_puts(&jb, ",\"data\":");
        os01_test_jbuf_put_json_str(&jb, slice);
        if (is_last && truncated) {
            os01_test_jbuf_puts(&jb, ",\"truncated\":true");
        }
        os01_test_jbuf_putc(&jb, '}');
        if (!jb.overflow)
            emit_raw(tc_fd, jb.buf, jb.len);

        off += take;
        chunk_seq++;
    }
}

static void drain_pipe_nonblock(int rfd, size_t *out_len, int *truncated)
{
    if (rfd < 0)
        return;
    char tmp[256];
    for (;;) {
        ssize_t r = read(rfd, tmp, sizeof(tmp));
        if (r <= 0)
            break;
        size_t n = (size_t)r;
        if (*out_len < TESTD_OUT_BUF_CAP) {
            size_t space = TESTD_OUT_BUF_CAP - *out_len;
            size_t copy = (n <= space) ? n : space;
            memcpy(g_out_buf + *out_len, tmp, copy);
            *out_len += copy;
            if (copy < n)
                *truncated = 1;
        } else {
            *truncated = 1;
        }
    }
}

/* Returns exit status (>=0), -2 on timeout, or -1 on fork/wait/signal error. */
static int run_cmd_capture(int tc_fd, const char *id, const char *cmd, uint32_t timeout_s)
{
    int pfd[2] = { -1, -1 };
    int has_pipe = (pipe(pfd) == 0);

    pid_t pid = fork();
    if (pid < 0) {
        if (has_pipe) {
            close(pfd[0]);
            close(pfd[1]);
        }
        return -1;
    }
    if (pid == 0) {
        (void)setpgid(0, 0);
        if (has_pipe) {
            (void)dup2(pfd[1], STDOUT_FILENO);
            close(pfd[0]);
            close(pfd[1]);
        }
        if (tc_fd >= 0)
            close(tc_fd);
        char *argv[] = { "/bin/sh", "-c", (char *)cmd, NULL };
        execve("/bin/sh", argv, NULL);
        _exit(127);
    }
    (void)setpgid(pid, pid);

    if (has_pipe) {
        close(pfd[1]);
        int fl = fcntl(pfd[0], F_GETFL, 0);
        if (fl >= 0)
            (void)fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);
    }

    size_t out_len = 0u;
    int truncated = 0;
    uint32_t eff_timeout = timeout_s ? timeout_s : TESTD_DEFAULT_TIMEOUT_S;
    uint64_t deadline_ms = monotonic_ms() + (uint64_t)eff_timeout * 1000u;
    int rc = -1;

    for (;;) {
        if (has_pipe)
            drain_pipe_nonblock(pfd[0], &out_len, &truncated);

        int status = 0;
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            if (WIFEXITED(status))
                rc = WEXITSTATUS(status);
            else
                rc = -1;
            break;
        }
        if (w < 0) {
            rc = -1;
            break;
        }

        uint64_t now = monotonic_ms();
        if (now >= deadline_ms) {
            (void)kill(-(pid_t)pid, SIGKILL);
            for (int tries = 0; tries < 20; tries++) {
                if (has_pipe)
                    drain_pipe_nonblock(pfd[0], &out_len, &truncated);
                if (waitpid(pid, &status, WNOHANG) == pid)
                    break;
                (void)poll(NULL, 0, 25);
            }
            rc = -2;
            break;
        }
        (void)poll(NULL, 0, 25);
    }

    if (has_pipe) {
        drain_pipe_nonblock(pfd[0], &out_len, &truncated);
        close(pfd[0]);
    }

    if (out_len > 0u) {
        emit_output_chunks(tc_fd, id, g_out_buf, out_len, truncated);
    }
    return rc;
}

static void emit_spawned(int tc_fd, const char *id, pid_t pid)
{
    struct os01_test_jbuf jb;
    os01_test_jbuf_init(&jb, g_json_buf, sizeof(g_json_buf));
    os01_test_jbuf_puts(&jb, "{\"ev\":\"spawned\",\"id\":");
    os01_test_jbuf_put_json_str(&jb, id);
    os01_test_jbuf_puts(&jb, ",\"pid\":");
    os01_test_jbuf_put_u64(&jb, (uint64_t)pid);
    os01_test_jbuf_putc(&jb, '}');
    if (!jb.overflow)
        emit_raw(tc_fd, jb.buf, jb.len);
}

static void handle_spawn(int tc_fd, const char *id, const char *cmd)
{
    int slot = -1;
    for (int i = 0; i < TESTD_MAX_JOBS; i++) {
        if (!g_jobs[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        emit_kv(tc_fd, "fail", id, -1, 1);
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        emit_kv(tc_fd, "fail", id, -1, 1);
        return;
    }
    if (pid == 0) {
        (void)setpgid(0, 0);
        if (tc_fd >= 0)
            close(tc_fd);
        char *argv[] = { "/bin/sh", "-c", (char *)cmd, NULL };
        execve("/bin/sh", argv, NULL);
        _exit(127);
    }
    (void)setpgid(pid, pid);

    g_jobs[slot].active = 1;
    g_jobs[slot].pid = pid;
    size_t idlen = strlen(id);
    if (idlen >= TESTD_MAX_ID_LEN)
        idlen = TESTD_MAX_ID_LEN - 1u;
    memcpy(g_jobs[slot].id, id, idlen);
    g_jobs[slot].id[idlen] = '\0';

    emit_spawned(tc_fd, g_jobs[slot].id, pid);
}

static int kill_job_slot(int slot, int sig)
{
    if (!g_jobs[slot].active)
        return -1;
    pid_t pid = g_jobs[slot].pid;
    (void)kill(-(int64_t)pid, sig);
    int status = 0;
    int reaped = 0;
    for (int tries = 0; tries < 40; tries++) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid || w < 0) {
            reaped = 1;
            break;
        }
        (void)poll(NULL, 0, 50);
    }
    if (!reaped && sig != SIGKILL) {
        (void)kill(-(int64_t)pid, SIGKILL);
        for (int tries = 0; tries < 20; tries++) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || w < 0)
                break;
            (void)poll(NULL, 0, 25);
        }
    }
    g_jobs[slot].active = 0;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 0;
}

static void reap_finished_jobs(void)
{
    for (int i = 0; i < TESTD_MAX_JOBS; i++) {
        if (!g_jobs[i].active)
            continue;
        int status = 0;
        pid_t w = waitpid(g_jobs[i].pid, &status, WNOHANG);
        if (w == g_jobs[i].pid || w < 0) {
            g_jobs[i].active = 0;
        }
    }
}

static void kill_all_jobs(void)
{
    for (int i = 0; i < TESTD_MAX_JOBS; i++) {
        if (g_jobs[i].active) {
            (void)kill_job_slot(i, SIGKILL);
        }
    }
}

static int dispatch_rpc_line(int tc_fd, char *line)
{
    while (*line == ' ' || *line == '\t')
        line++;
    size_t len = strlen(line);
    while (len > 0u && (line[len - 1u] == '\r' || line[len - 1u] == '\n'))
        line[--len] = '\0';
    if (len == 0u)
        return 0;

    if (strcmp(line, "quit") == 0) {
        return 1;
    }

    if (strncmp(line, "exec ", 5) == 0) {
        char *p = line + 5;
        while (*p == ' ') p++;
        char *id = p;
        while (*p && *p != ' ') p++;
        if (!*p) return 0;
        *p++ = '\0';
        while (*p == ' ') p++;
        char *tstr = p;
        while (*p && *p != ' ') p++;
        if (!*p) return 0;
        *p++ = '\0';
        while (*p == ' ') p++;
        if (!*p) return 0;
        long tv = strtol(tstr, NULL, 10);
        uint32_t timeout_s = (tv > 0) ? (uint32_t)tv : TESTD_DEFAULT_TIMEOUT_S;

        emit_kv(tc_fd, "begin", id, 0, 0);
        int rc = run_cmd_capture(tc_fd, id, p, timeout_s);
        if (rc == 0)
            emit_kv(tc_fd, "pass", id, 0, 0);
        else
            emit_kv(tc_fd, "fail", id, rc, 1);
        return 0;
    }

    if (strncmp(line, "spawn ", 6) == 0) {
        char *p = line + 6;
        while (*p == ' ') p++;
        char *id = p;
        while (*p && *p != ' ') p++;
        if (!*p) return 0;
        *p++ = '\0';
        while (*p == ' ') p++;
        if (!*p) return 0;
        handle_spawn(tc_fd, id, p);
        return 0;
    }

    if (strncmp(line, "kill ", 5) == 0) {
        char *p = line + 5;
        while (*p == ' ') p++;
        char *id = p;
        while (*p && *p != ' ') p++;
        int sig = SIGTERM;
        if (*p == ' ') {
            *p++ = '\0';
            while (*p == ' ') p++;
            if (*p) {
                long sv = strtol(p, NULL, 10);
                if (sv > 0)
                    sig = (int)sv;
            }
        }
        int found = -1;
        for (int i = 0; i < TESTD_MAX_JOBS; i++) {
            if (g_jobs[i].active && strcmp(g_jobs[i].id, id) == 0) {
                found = i;
                break;
            }
        }
        if (found >= 0) {
            int rc = kill_job_slot(found, sig);
            emit_kv(tc_fd, "killed", id, rc, 1);
        } else {
            emit_kv(tc_fd, "killed", id, -1, 1);
        }
        return 0;
    }

    return 0;
}

static void run_interactive_loop(int tc_fd, const char *suite)
{
    struct os01_test_jbuf jb;
    os01_test_jbuf_init(&jb, g_json_buf, sizeof(g_json_buf));
    os01_test_jbuf_puts(&jb, "{\"ev\":\"ready\",\"id\":");
    os01_test_jbuf_put_json_str(&jb, suite);
    os01_test_jbuf_puts(&jb, ",\"mode\":\"interactive\"}");
    if (!jb.overflow)
        emit_raw(tc_fd, jb.buf, jb.len);

    size_t line_len = 0u;
    char rx[128];
    for (;;) {
        reap_finished_jobs();
        ssize_t n = read(tc_fd, rx, sizeof(rx));
        if (n <= 0) {
            (void)poll(NULL, 0, 15);
            continue;
        }
        for (ssize_t i = 0; i < n; i++) {
            char c = rx[i];
            if (c == '\n') {
                g_rpc_buf[line_len] = '\0';
                line_len = 0u;
                if (dispatch_rpc_line(tc_fd, g_rpc_buf) != 0) {
                    kill_all_jobs();
                    return;
                }
            } else if (line_len + 1u < sizeof(g_rpc_buf)) {
                g_rpc_buf[line_len++] = c;
            }
        }
    }
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "/etc/test.plan";
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return 1;
    }
    ssize_t n = read(fd, g_plan_buf, sizeof(g_plan_buf) - 1u);
    close(fd);
    if (n <= 0) {
        return 1;
    }
    g_plan_buf[n] = '\0';

    if (testd_parse_plan(g_plan_buf, (size_t)n, &g_plan) != 0) {
        return 2;
    }

    int tc_fd = open("/dev/testchan", O_RDWR);
    if (tc_fd < 0)
        tc_fd = open("/dev/testchan", O_WRONLY);

    emit_kv(tc_fd, "start", g_plan.suite, 0, 0);
    for (int i = 0; i < g_plan.step_count; i++) {
        emit_select(tc_fd, &g_plan.steps[i]);
    }

    int failed = 0;
    for (int i = 0; i < g_plan.step_count; i++) {
        const struct testd_step *st = &g_plan.steps[i];
        emit_kv(tc_fd, "begin", st->id, 0, 0);
        int rc = run_cmd_capture(tc_fd, st->id, st->cmd, st->timeout_s);
        if (rc == 0) {
            emit_kv(tc_fd, "pass", st->id, 0, 0);
        } else {
            emit_kv(tc_fd, "fail", st->id, rc, 1);
            if (st->required)
                failed++;
        }
    }

    if (g_plan.interactive && tc_fd >= 0) {
        run_interactive_loop(tc_fd, g_plan.suite);
    }

    emit_kv(tc_fd, "end", g_plan.suite, failed, 1);
    if (tc_fd >= 0)
        close(tc_fd);
    (void)sync();
    return (failed == 0) ? 0 : 1;
}
