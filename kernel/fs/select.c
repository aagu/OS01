// kernel/fs/select.c — select/pselect6 system call implementation
//
// Provides: do_select(), do_pselect6()
// Shared helpers (static): do_select_common(), do_select_nofds()
//
// Architecture:
//   Both do_select and do_pselect6 share ~70% logic (nfds validation,
//   fd_set copy, pollfd conversion, do_poll_core, reverse mapping,
//   fd_set write-back).  The shared core is do_select_common().
//   do_select_nofds() handles the degenerate nfds==0 case for both.

#include <fs/select.h>
#include <fs/poll.h>
#include <sched/task.h>
#include <sched/signal.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

// ── do_select_nofds — nfds==0 shared path ───────────────────
// Skips fd_set copy, pollfd allocation, and reverse mapping.
// Allocates a minimal poll_table (1 entry) for do_poll_core.
// Returns 0 on success (timeout), -errno on error.

static int64_t do_select_nofds(int64_t ms)
{
    poll_table_t pt;
    /* A zero-descriptor select still needs one internal wait slot. */
    int max_entries = 0;
    if (poll_wait_capacity(0, &max_entries) != 0)
        return -ENOMEM;
    if (poll_table_setup(&pt, max_entries) != 0)
        return -ENOMEM;
    int64_t ret = do_poll_core(NULL, 0, ms, &pt);
    poll_table_destroy(&pt);
    return (ret < 0) ? ret : 0;
}

// ── do_select_common — shared core for do_select / do_pselect6 ──
// Precondition:
//   kr/kw/ke are valid caller-stack variables (never NULL).
//   pfds is a kmalloc'd pollfd array of length nfds.
//   pt has been poll_table_setup'd.
// Does:
//   do_poll_core → reverse mapping → memcpy write-back to user
//   → kfree pfds + poll_table_destroy.
// Returns: ready count (>=0), or -errno (<0).
// On error (<0), fd_sets in user space are NOT modified.

static int64_t do_select_common(int nfds,
    kernel_fd_set *kr, kernel_fd_set *kw, kernel_fd_set *ke,
    struct pollfd *pfds, poll_table_t *pt, int64_t ms,
    void *ur, void *uw, void *ue)
{
    int64_t count = 0;
    int64_t ret = do_poll_core(pfds, nfds, ms, pt);

    if (ret < 0)
        goto out;

    // ── Reverse mapping: pollfd revents → kernel_fd_set ─────
    memset(kr, 0, sizeof(kernel_fd_set));
    memset(kw, 0, sizeof(kernel_fd_set));
    memset(ke, 0, sizeof(kernel_fd_set));
    count = 0;

    for (uint32_t i = 0; i < (uint32_t)nfds; i++) {
        int fd = pfds[i].fd;
        if (fd < 0)
            continue;
        uint32_t r = pfds[i].revents;
        if (r == 0)
            continue;
        if (r & POLLNVAL) {
            ret = -EBADF;
            goto out;
        }

        bool ready = false;

        if ((pfds[i].events & (POLLIN | POLLRDNORM)) &&
            (r & (POLLIN | POLLRDNORM | POLLHUP | POLLERR))) {
            kern_fd_set(fd, kr);
            ready = true;
        }
        if ((pfds[i].events & (POLLOUT | POLLWRNORM)) &&
            (r & (POLLOUT | POLLWRNORM | POLLERR))) {
            kern_fd_set(fd, kw);
            ready = true;
        }
        if ((pfds[i].events & POLLPRI) &&
            (r & (POLLPRI | POLLERR))) {
            kern_fd_set(fd, ke);
            ready = true;
        }
        if (ready)
            count++;
    }

    // ── Write back to user space (NULL → skip) ──────────────
    // Cat B: each set → _ft.  On any failure, preserve the copy error so the
    // caller knows the write-back was incomplete.
    if (ur) {
        if (!syscall_check_user_range((uint64_t)ur,
                                      sizeof(kernel_fd_set), true)) {
            kfree(pfds);
            poll_table_destroy(pt);
            return -EFAULT;
        }
        {
            ssize_t user_copy_rc = copy_to_user_ft(ur, kr, sizeof(kernel_fd_set));
            if (user_copy_rc < 0) {
                kfree(pfds);
                poll_table_destroy(pt);
                return user_copy_rc;
            }
        }
    }
    if (uw) {
        if (!syscall_check_user_range((uint64_t)uw,
                                      sizeof(kernel_fd_set), true)) {
            kfree(pfds);
            poll_table_destroy(pt);
            return -EFAULT;
        }
        {
            ssize_t user_copy_rc = copy_to_user_ft(uw, kw, sizeof(kernel_fd_set));
            if (user_copy_rc < 0) {
                kfree(pfds);
                poll_table_destroy(pt);
                return user_copy_rc;
            }
        }
    }
    if (ue) {
        if (!syscall_check_user_range((uint64_t)ue,
                                      sizeof(kernel_fd_set), true)) {
            kfree(pfds);
            poll_table_destroy(pt);
            return -EFAULT;
        }
        {
            ssize_t user_copy_rc = copy_to_user_ft(ue, ke, sizeof(kernel_fd_set));
            if (user_copy_rc < 0) {
                kfree(pfds);
                poll_table_destroy(pt);
                return user_copy_rc;
            }
        }
    }

out:
    kfree(pfds);
    poll_table_destroy(pt);
    return (ret < 0) ? ret : count;
}

// ── do_select_fds — shared core for nfds > 0 ─────────────────
static __attribute__((noinline)) int64_t do_select_fds(int nfds,
    void *readfds, void *writefds, void *exceptfds,
    poll_table_t *pt, int64_t ms)
{
    kernel_fd_set kr;
    kernel_fd_set kw;
    kernel_fd_set ke;
    memset(&kr, 0, sizeof(kr));
    memset(&kw, 0, sizeof(kw));
    memset(&ke, 0, sizeof(ke));

    if (readfds) {
        if (!syscall_check_user_range((uint64_t)readfds, sizeof(kernel_fd_set), false))
            return -EFAULT;
        if (copy_from_user_ft(&kr, readfds, sizeof(kernel_fd_set)) < 0)
            return -EFAULT;
    }
    if (writefds) {
        if (!syscall_check_user_range((uint64_t)writefds, sizeof(kernel_fd_set), false))
            return -EFAULT;
        if (copy_from_user_ft(&kw, writefds, sizeof(kernel_fd_set)) < 0)
            return -EFAULT;
    }
    if (exceptfds) {
        if (!syscall_check_user_range((uint64_t)exceptfds, sizeof(kernel_fd_set), false))
            return -EFAULT;
        if (copy_from_user_ft(&ke, exceptfds, sizeof(kernel_fd_set)) < 0)
            return -EFAULT;
    }

    struct pollfd *pfds = kmalloc(nfds * sizeof(struct pollfd));
    if (!pfds)
        return -ENOMEM;

    int monitored_fds = 0;
    for (int i = 0; i < nfds; i++) {
        pfds[i].fd      = (int)i;
        pfds[i].events  = 0;
        pfds[i].revents = 0;

        if ((uint32_t)i >= NOFILE) {
            pfds[i].fd = -1;
            continue;
        }

        if (kern_fd_isset(i, &kr))
            pfds[i].events |= POLLIN | POLLRDNORM;
        if (kern_fd_isset(i, &kw))
            pfds[i].events |= POLLOUT | POLLWRNORM;
        if (kern_fd_isset(i, &ke))
            pfds[i].events |= POLLPRI;

        // Unmonitored descriptors must be ignored by poll_scan(); leaving
        // fd >= 0 with events == 0 turns closed slots into POLLNVAL and
        // causes do_poll_core() to return immediately in a 100% busy loop.
        if (pfds[i].events == 0) {
            pfds[i].fd = -1;
            continue;
        }
        monitored_fds++;
    }

    // ── Wait capacity for the descriptors actually monitored ──
    // select keeps its fixed FD_SETSIZE ABI: the wait capacity is
    // derived from the number of descriptors actually present in
    // readfds/writefds/exceptfds below NOFILE, through the same helper
    // poll() uses.  The helper maps 0 onto one internal wait slot, so
    // poll_table_setup() never sees an illegal size.
    int max_entries = 0;
    if (poll_wait_capacity((uint64_t)monitored_fds, &max_entries) != 0) {
        kfree(pfds);
        return -ENOMEM;
    }
    if (poll_table_setup(pt, max_entries) != 0) {
        kfree(pfds);
        return -ENOMEM;
    }

    return do_select_common(nfds, &kr, &kw, &ke, pfds, pt, ms,
                            readfds, writefds, exceptfds);
}

// ── do_select — select(2) syscall implementation ─────────────
//
// Linux ABI: int select(int nfds, fd_set *readfds, fd_set *writefds,
//                       fd_set *exceptfds, struct timeval *timeout);
// Returns: ready count, 0 = timeout, -1 = -errno (via trap.c).
//
// Timeout: NULL → block indefinitely; {0,0} → non-blocking;
//          >0 → milliseconds (rounded up from timeval).

int64_t do_select(int nfds, void *readfds, void *writefds,
                  void *exceptfds, void *timeout_tv)
{
    if (nfds < 0 || nfds > FD_SETSIZE)
        return -EINVAL;

    if (nfds == 0) {
        if (!timeout_tv)
            return -ENOSYS;

        struct timeval ktv;
        if (!syscall_check_user_range((uint64_t)timeout_tv, sizeof(ktv), false))
            return -EFAULT;
        if (copy_from_user_ft(&ktv, timeout_tv, sizeof(ktv)) < 0)
            return -EFAULT;
        if (ktv.tv_sec > INT32_MAX / 1000 || ktv.tv_usec >= 1000000)
            return -EINVAL;
        if (ktv.tv_sec == 0 && ktv.tv_usec == 0)
            return 0;

        int64_t ms = (int64_t)(ktv.tv_sec * 1000 + (ktv.tv_usec + 999) / 1000);
        return do_select_nofds(ms);
    }

    // ── Signal check: a pending signal that can abort the wait ──
    // Same classification as the core wait path (signal_wait_should_abort):
    // default-ignored and SIG_IGN signals do not interrupt the select.
    if (signal_wait_should_abort(current))
        return -EINTR;

    int64_t ms = -1;
    if (timeout_tv) {
        struct timeval ktv;
        if (!syscall_check_user_range((uint64_t)timeout_tv, sizeof(ktv), false))
            return -EFAULT;
        if (copy_from_user_ft(&ktv, timeout_tv, sizeof(ktv)) < 0)
            return -EFAULT;
        if (ktv.tv_sec > INT32_MAX / 1000 || ktv.tv_usec >= 1000000)
            return -EINVAL;
        ms = (int64_t)(ktv.tv_sec * 1000 + (ktv.tv_usec + 999) / 1000);
    }

    poll_table_t pt;
    return do_select_fds(nfds, readfds, writefds, exceptfds, &pt, ms);
}

// ── do_pselect6 — pselect6(2) syscall implementation ────────
//
// Linux ABI:
//   int pselect6(int nfds, fd_set *readfds, fd_set *writefds,
//                fd_set *exceptfds, const struct timespec *timeout,
//                const struct pselect6_sigmask *sigmask_packed);
// Returns: ready count, 0 = timeout, -1 = -errno (via trap.c).
//
// Sigmask handling:
//   If sigmask_packed is non-NULL, the current blocked mask is
//   swapped atomically before the poll and restored on return.
//   ALL error/success paths after the swap go through "out:" to
//   guarantee restore.

int64_t do_pselect6(int nfds, void *readfds, void *writefds,
                    void *exceptfds, void *timeout_ts,
                    const void *sigmask_packed)
{
    if (nfds < 0 || nfds > FD_SETSIZE)
        return -EINVAL;

    if (nfds == 0) {
        if (!timeout_ts)
            return -ENOSYS;

        struct timespec kts;
        if (!syscall_check_user_range((uint64_t)timeout_ts, sizeof(kts), false))
            return -EFAULT;
        if (copy_from_user_ft(&kts, timeout_ts, sizeof(kts)) < 0)
            return -EFAULT;
        if (kts.tv_sec > INT32_MAX / 1000 || kts.tv_nsec >= 1000000000)
            return -EINVAL;
        if (kts.tv_sec == 0 && kts.tv_nsec == 0)
            return 0;

        int64_t ms = (int64_t)(kts.tv_sec * 1000 + (kts.tv_nsec + 999999) / 1000000);

        struct pselect6_sigmask sm;
        sigset_t sigmask_kern_n0 = 0;
        sigset_t *sigmask_ptr_n0 = NULL;
        if (sigmask_packed) {
            if (!syscall_check_user_range((uint64_t)sigmask_packed, sizeof(sm), false))
                return -EFAULT;
            if (copy_from_user_ft(&sm, sigmask_packed, sizeof(sm)) < 0)
                return -EFAULT;
            if (sm.ss_len != sizeof(sigset_t))
                return -EINVAL;
            if (sm.ss) {
                if (!syscall_check_user_range((uint64_t)sm.ss, sizeof(sigset_t), false))
                    return -EFAULT;
                if (copy_from_user_ft(&sigmask_kern_n0, sm.ss, sizeof(sigset_t)) < 0)
                    return -EFAULT;
                sigmask_ptr_n0 = &sigmask_kern_n0;
            }
        }

        uint64_t old_blocked_n0 = 0;
        bool mask_swapped_n0 = false;
        if (sigmask_ptr_n0) {
            old_blocked_n0 = current->blocked;
            current->blocked = *sigmask_ptr_n0;
            mask_swapped_n0 = true;
        }

        int64_t ret = do_select_nofds(ms);

        if (mask_swapped_n0)
            current->blocked = old_blocked_n0;
        return ret;
    }

    struct pselect6_sigmask sm;
    sigset_t sigmask_kern = 0;
    sigset_t *sigmask_ptr = NULL;

    if (sigmask_packed) {
        if (!syscall_check_user_range((uint64_t)sigmask_packed, sizeof(sm), false))
            return -EFAULT;
        if (copy_from_user_ft(&sm, sigmask_packed, sizeof(sm)) < 0)
            return -EFAULT;
        if (sm.ss_len != sizeof(sigset_t))
            return -EINVAL;
        if (sm.ss) {
            if (!syscall_check_user_range((uint64_t)sm.ss, sizeof(sigset_t), false))
                return -EFAULT;
            if (copy_from_user_ft(&sigmask_kern, sm.ss, sizeof(sigset_t)) < 0)
                return -EFAULT;
            sigmask_ptr = &sigmask_kern;
        }
    }

    uint64_t old_blocked = 0;
    bool     mask_swapped = false;
    int64_t  ret = 0;

    if (sigmask_ptr) {
        old_blocked = current->blocked;
        current->blocked = *sigmask_ptr;
        mask_swapped = true;
    }

    // ── Signal check under the pselect6 mask ──
    // current->blocked already carries the caller-supplied mask, so the
    // shared classification picks up the pselect6 semantics for free.
    if (signal_wait_should_abort(current)) {
        ret = -EINTR;
        goto out;
    }

    int64_t ms = -1;
    if (timeout_ts) {
        struct timespec kts;
        if (!syscall_check_user_range((uint64_t)timeout_ts, sizeof(kts), false)) {
            ret = -EFAULT;
            goto out;
        }
        if (copy_from_user_ft(&kts, timeout_ts, sizeof(kts)) < 0) {
            ret = -EFAULT;
            goto out;
        }
        if (kts.tv_sec > INT32_MAX / 1000 || kts.tv_nsec >= 1000000000) {
            ret = -EINVAL;
            goto out;
        }
        ms = (int64_t)(kts.tv_sec * 1000 + (kts.tv_nsec + 999999) / 1000000);
    }

    poll_table_t pt;
    ret = do_select_fds(nfds, readfds, writefds, exceptfds, &pt, ms);

out:
    if (mask_swapped)
        current->blocked = old_blocked;
    return ret;
}
