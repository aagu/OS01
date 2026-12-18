#ifndef _SYS_EVENT_H
#define _SYS_EVENT_H

#include <stddef.h>
#include <stdint.h>
#include <sys/time.h>

/* BSD kqueue filter identifiers */
#define EVFILT_READ     (-1)
#define EVFILT_WRITE    (-2)
#define EVFILT_SIGNAL   (-6)
#define EVFILT_TIMER    (-7)
#define EVFILT_USER     (-10)

/* kevent.flags */
#define EV_ADD          0x0001u
#define EV_DELETE       0x0002u
#define EV_ENABLE       0x0004u
#define EV_DISABLE      0x0008u
#define EV_ONESHOT      0x0010u
#define EV_CLEAR        0x0020u
#define EV_RECEIPT      0x0040u
#define EV_ERROR        0x4000u
#define EV_EOF          0x8000u

/* EVFILT_TIMER fflags */
#define NOTE_SECONDS    0x00000001u
#define NOTE_USECONDS   0x00000002u
#define NOTE_NSECONDS   0x00000004u

/* EVFILT_USER fflags */
#define NOTE_TRIGGER    0x01000000u

struct kevent {
    uintptr_t ident;
    int16_t   filter;
    uint16_t  flags;
    uint32_t  fflags;
    int64_t   data;
    void     *udata;
};

#define EV_SET(kevp, a, b, c, d, e, f) do { \
    struct kevent *__kevp = (kevp);         \
    __kevp->ident  = (a);                   \
    __kevp->filter = (b);                   \
    __kevp->flags  = (c);                   \
    __kevp->fflags = (d);                   \
    __kevp->data   = (e);                   \
    __kevp->udata  = (f);                   \
} while (0)

#ifndef __cplusplus
_Static_assert(sizeof(struct kevent) == 32,
               "struct kevent size must be 32 on LP64");
_Static_assert(offsetof(struct kevent, filter) == 8,
               "struct kevent.filter offset must be 8");
_Static_assert(offsetof(struct kevent, flags) == 10,
               "struct kevent.flags offset must be 10");
_Static_assert(offsetof(struct kevent, fflags) == 12,
               "struct kevent.fflags offset must be 12");
_Static_assert(offsetof(struct kevent, data) == 16,
               "struct kevent.data offset must be 16");
_Static_assert(offsetof(struct kevent, udata) == 24,
               "struct kevent.udata offset must be 24");
#endif

#ifdef __cplusplus
extern "C" {
#endif

int kqueue(void);
int kevent(int kq, const struct kevent *changelist, int nchanges,
           struct kevent *eventlist, int nevents,
           const struct timespec *timeout);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_EVENT_H */
