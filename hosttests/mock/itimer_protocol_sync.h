#ifndef ITIMER_PROTOCOL_SYNC_H
#define ITIMER_PROTOCOL_SYNC_H

typedef void (*itimer_sync_fn)(void *arg);

struct itimer_sync_thread;

struct itimer_sync_thread *itimer_sync_spawn(itimer_sync_fn fn, void *arg);
void itimer_sync_join(struct itimer_sync_thread *thr);
void itimer_sync_yield_ms(unsigned ms);

#endif
