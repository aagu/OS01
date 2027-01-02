/* @os01-test
 * id: test_terminal_pty
 * layer: host
 * subsystem: terminal
 * timing: strict
 * tier: pr
 * link: terminal-pty
 * scenarios: [terminal.libterm.pty]
 */
#define _XOPEN_SOURCE 600
#define _DEFAULT_SOURCE

#define HOSTTEST_SUITE_ID terminal_pty
#include "test_framework.h"
#include "terminal_pty.h"
#include "terminal_scale.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

TEST_FUNC(test_scale_helpers)
{
    uint32_t pct = 0;
    assert_true(term_scale_is_valid(100));
    assert_true(term_scale_is_valid(150));
    assert_false(term_scale_is_valid(133));
    assert_eq(TERM_SCALE_PCT_100, term_scale_normalize(999));
    assert_eq(125u, term_scale_step(100, 1));
    assert_eq(150u, term_scale_step(125, 1));
    assert_eq(200u, term_scale_step(200, 1));
    assert_eq(100u, term_scale_step(100, -1));
    assert_true(term_scale_parse("150%", &pct));
    assert_eq(150u, pct);
    assert_true(term_scale_parse("2x", &pct));
    assert_eq(200u, pct);
    assert_false(term_scale_parse("bad", &pct));
}

TEST_FUNC(test_pty_spawn_io_and_exit)
{
    /* Open an extra fd in parent to verify child fd-sweep closes it. */
    int extra_fd = open("/dev/null", O_RDONLY);
    assert_true(extra_fd >= 3);

    term_pty_t pty;
    term_pty_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.cols = 96;
    opts.rows = 32;
    opts.exec_cmd = "printf 'HELLO_PTY\\n'; exit 7";
    opts.nonblock = true;

    int rc = term_pty_spawn(&opts, &pty);
    assert_eq(0, rc);
    assert_true(pty.master_fd >= 0);
    assert_true(pty.child_pid > 0);
    assert_true(pty.slave_path[0] != '\0');

    /* Verify resize succeeds on live PTY. */
    assert_eq(0, term_pty_resize(&pty, 120, 40, 960, 640));
    struct winsize ws;
    assert_eq(0, ioctl(pty.master_fd, TIOCGWINSZ, &ws));
    assert_eq(120, ws.ws_col);
    assert_eq(40, ws.ws_row);

    char acc[256];
    size_t acc_len = 0;
    memset(acc, 0, sizeof(acc));

    for (int iter = 0; iter < 100; ++iter) {
        char buf[64];
        ssize_t n = term_pty_read(&pty, buf, sizeof(buf));
        if (n > 0) {
            size_t take = (acc_len + (size_t)n < sizeof(acc) - 1)
                              ? (size_t)n
                              : (sizeof(acc) - 1 - acc_len);
            memcpy(acc + acc_len, buf, take);
            acc_len += take;
            acc[acc_len] = '\0';
        } else if (n == -EPIPE) {
            break;
        } else {
            assert_eq(0, n); /* EAGAIN */
            (void)poll(NULL, 0, 10);
        }
    }

    assert_true(strstr(acc, "HELLO_PTY") != NULL);

    int status = 0;
    bool exited = false;
    for (int iter = 0; iter < 100; ++iter) {
        if (term_pty_poll_exit(&pty, &status)) {
            exited = true;
            break;
        }
        (void)poll(NULL, 0, 10);
    }
    assert_true(exited);
    assert_true(WIFEXITED(status));
    assert_eq(7, WEXITSTATUS(status));

    term_pty_close(&pty);
    assert_eq(-1, pty.master_fd);
    close(extra_fd);
}

TEST_FUNC(test_pty_spawn_direct_exec_argv)
{
    term_pty_t pty;
    term_pty_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.cols = 80;
    opts.rows = 24;
    opts.shell_path = "/bin/sh";
    char *exec_argv[] = {
        (char *)"/bin/sh",
        (char *)"-c",
        (char *)"printf 'DIRECT:%s:%s\\n' \"$0\" \"$1\"; exit 3",
        (char *)"zero",
        (char *)"one",
        NULL
    };
    opts.shell_argv = exec_argv;
    opts.nonblock = true;

    int rc = term_pty_spawn(&opts, &pty);
    assert_eq(0, rc);
    assert_true(pty.child_pid > 0);

    char acc[256];
    size_t acc_len = 0;
    memset(acc, 0, sizeof(acc));
    for (int iter = 0; iter < 200; ++iter) {
        char buf[64];
        ssize_t n = term_pty_read(&pty, buf, sizeof(buf));
        if (n > 0) {
            size_t take = (acc_len + (size_t)n < sizeof(acc) - 1)
                              ? (size_t)n
                              : (sizeof(acc) - 1 - acc_len);
            memcpy(acc + acc_len, buf, take);
            acc_len += take;
            acc[acc_len] = '\0';
        } else if (n == -EPIPE) {
            break;
        } else {
            assert_eq(0, n); /* EAGAIN */
            (void)poll(NULL, 0, 10);
        }
    }
    assert_true(strstr(acc, "DIRECT:zero:one") != NULL);

    int status = 0;
    bool exited = false;
    for (int iter = 0; iter < 200; ++iter) {
        if (term_pty_poll_exit(&pty, &status)) {
            exited = true;
            break;
        }
        (void)poll(NULL, 0, 10);
    }
    assert_true(exited);
    assert_true(WIFEXITED(status));
    assert_eq(3, WEXITSTATUS(status));

    term_pty_close(&pty);
    assert_eq(-1, pty.master_fd);
}

TEST_FUNC(test_pty_close_reaps_stubborn_child)
{
    term_pty_t pty;
    term_pty_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.cols = 80;
    opts.rows = 24;
    /* Ignore SIGHUP and sleep; term_pty_close must escalate to SIGKILL -pgid. */
    opts.exec_cmd = "trap '' HUP; sleep 30";
    opts.nonblock = true;

    int rc = term_pty_spawn(&opts, &pty);
    assert_eq(0, rc);
    assert_true(pty.child_pid > 0);

    (void)poll(NULL, 0, 30);
    term_pty_close(&pty);
    assert_eq(-1, pty.master_fd);
    assert_true(pty.exited);
    assert_eq(-1, pty.child_pid);
}

HOST_CASE(terminal_pty, test_scale_helpers, NULL, test_scale_helpers, NULL);
HOST_CASE(terminal_pty, test_pty_spawn_io_and_exit, NULL, test_pty_spawn_io_and_exit, NULL);
HOST_CASE(terminal_pty, test_pty_spawn_direct_exec_argv, NULL, test_pty_spawn_direct_exec_argv, NULL);
HOST_CASE(terminal_pty, test_pty_close_reaps_stubborn_child, NULL, test_pty_close_reaps_stubborn_child, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
