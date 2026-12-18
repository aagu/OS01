#ifndef _KERNEL_KQUEUE_H
#define _KERNEL_KQUEUE_H

#include <stdint.h>
#include <stddef.h>
#include <uapi/event.h>
#include <uapi/time.h>

struct file;
struct files_struct;

#define KQUEUE_MAX_KNOTES 256
#define KEVENT_MAX_BATCH  256

/* Create a new BSD kqueue file descriptor (O_CLOEXEC). */
int64_t do_kqueue(void);

/* Core kevent logic (kernel-space buffers only; directly callable by hosttests). */
int64_t do_kevent_core(int kq_fd,
                       const struct kevent *changelist, int nchanges,
                       struct kevent *eventlist, int nevents,
                       const struct timespec *timeout);

/* Syscall entry point for SYS_kevent (copies user buffers with _ft helpers). */
int64_t do_kevent(int kq_fd,
                  const struct kevent *user_changelist, int nchanges,
                  struct kevent *user_eventlist, int nevents,
                  const struct timespec *user_timeout);

/* Called from fd_close() / fd_dup2() before file_put() to purge stale FD knotes. */
void kqueue_notify_fd_close(struct files_struct *fs, int fd,
                            struct file *closed_file);

#endif /* _KERNEL_KQUEUE_H */
