/* user/testd/testd.c — Guest-side deterministic test orchestrator
 *
 * Reads /etc/test.plan (or argv[1]), executes each step via fork+exec,
 * and writes raw JSON events directly to /dev/testchan (the kernel assigns
 * the global monotonic sequence number and CRC-16/CCITT-FALSE framing).
 */
#include "plan_parse.h"
#include <os01/test_proto.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static char g_plan_buf[8192];
static char g_json_buf[OS01_TEST_MAX_PAYLOAD];
static struct testd_plan g_plan;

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

static int run_step(const struct testd_step *st)
{
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        char *argv[] = { "/bin/sh", "-c", (char *)st->cmd, NULL };
        execve("/bin/sh", argv, NULL);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0)
        return -1;
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    return -1;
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

    int tc_fd = open("/dev/testchan", O_WRONLY);

    emit_kv(tc_fd, "start", g_plan.suite, 0, 0);
    for (int i = 0; i < g_plan.step_count; i++) {
        emit_select(tc_fd, &g_plan.steps[i]);
    }

    int failed = 0;
    for (int i = 0; i < g_plan.step_count; i++) {
        const struct testd_step *st = &g_plan.steps[i];
        int rc = run_step(st);
        if (rc == 0) {
            emit_kv(tc_fd, "pass", st->id, 0, 0);
        } else {
            emit_kv(tc_fd, "fail", st->id, rc, 1);
            if (st->required)
                failed++;
        }
    }

    emit_kv(tc_fd, "end", g_plan.suite, failed, 1);
    if (tc_fd >= 0)
        close(tc_fd);
    return (failed == 0) ? 0 : 1;
}
