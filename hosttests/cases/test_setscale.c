/* @os01-test
 * id: test_setscale
 * layer: host
 * subsystem: display
 * timing: strict
 * tier: pr
 * scenarios: [display.setscale.contract]
 */
#include "test_framework.h"
#include <wm/wm_scale.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

extern int setscale_main(int argc, char **argv);

typedef struct {
    char sock_path[108];
    int  listen_fd;
    char last_req[64];
    char reply[64];
    int  handled;
} mock_tty_srv_t;

static void *mock_tty_thread(void *arg)
{
    mock_tty_srv_t *s = (mock_tty_srv_t *)arg;
    int cfd = accept(s->listen_fd, NULL, NULL);
    if (cfd >= 0) {
        ssize_t n = read(cfd, s->last_req, sizeof(s->last_req) - 1u);
        if (n > 0) {
            s->last_req[n] = '\0';
            (void)write(cfd, s->reply, strlen(s->reply));
            s->handled = 1;
        }
        close(cfd);
    }
    return NULL;
}

TEST_FUNC(test_setscale_cli_validation)
{
    char *argv_help[] = { "setscale", "--help" };
    assert_eq(0, setscale_main(2, argv_help));

    char *argv_empty[] = { "setscale" };
    assert_eq(2, setscale_main(1, argv_empty));

    char *argv_bad[] = { "setscale", "175" };
    assert_eq(2, setscale_main(2, argv_bad));

    char *argv_bad_osc[] = { "setscale", "get", "--osc" };
    assert_eq(2, setscale_main(3, argv_bad_osc));

    int pfd[2];
    assert_eq(0, pipe(pfd));
    fflush(stdout);
    int saved_out = dup(STDOUT_FILENO);
    assert_true(saved_out >= 0);
    assert_eq(STDOUT_FILENO, dup2(pfd[1], STDOUT_FILENO));
    close(pfd[1]);

    char *argv_ok_osc[] = { "setscale", "150", "--osc" };
    int rc_osc = setscale_main(3, argv_ok_osc);
    fflush(stdout);
    assert_eq(STDOUT_FILENO, dup2(saved_out, STDOUT_FILENO));
    close(saved_out);

    char osc_buf[64];
    ssize_t osc_n = read(pfd[0], osc_buf, sizeof(osc_buf) - 1u);
    close(pfd[0]);
    assert_eq(0, rc_osc);
    assert_true(osc_n > 0);
    osc_buf[osc_n] = '\0';
    assert_eq(0, strcmp(osc_buf, "\x1b]701;scale=150\x07"));
}

TEST_FUNC(test_setscale_tty_socket_roundtrip)
{
    mock_tty_srv_t srv;
    memset(&srv, 0, sizeof(srv));
    snprintf(srv.sock_path, sizeof(srv.sock_path), "/tmp/test_setscale_tty_%d.sock", (int)getpid());
    unlink(srv.sock_path);

    srv.listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(srv.listen_fd >= 0);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, srv.sock_path, sizeof(addr.sun_path) - 1u);
    assert_eq(0, bind(srv.listen_fd, (struct sockaddr *)&addr, sizeof(addr)));
    assert_eq(0, listen(srv.listen_fd, 2));

    snprintf(srv.reply, sizeof(srv.reply), "ok 150 106x30\n");
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, mock_tty_thread, &srv));

    char *argv_set[] = { "setscale", "150", "--tty", "--ctl-socket", srv.sock_path };
    assert_eq(0, setscale_main(5, argv_set));
    pthread_join(th, NULL);
    assert_eq(1, srv.handled);
    assert_eq(0, strcmp(srv.last_req, "scale 150\n"));

    srv.handled = 0;
    srv.last_req[0] = '\0';
    snprintf(srv.reply, sizeof(srv.reply), "ok 150 106x30\n");
    assert_eq(0, pthread_create(&th, NULL, mock_tty_thread, &srv));
    char *argv_get[] = { "setscale", "get", "--tty", "--ctl-socket", srv.sock_path };
    assert_eq(0, setscale_main(5, argv_get));
    pthread_join(th, NULL);
    assert_eq(1, srv.handled);
    assert_eq(0, strcmp(srv.last_req, "get\n"));

    close(srv.listen_fd);
    unlink(srv.sock_path);
}

HOST_CASE(setscale, test_setscale_cli_validation, NULL, test_setscale_cli_validation, NULL);
HOST_CASE(setscale, test_setscale_tty_socket_roundtrip, NULL, test_setscale_tty_socket_roundtrip, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
