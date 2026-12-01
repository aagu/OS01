#ifndef OS01_INIT_BACKOFF_H
#define OS01_INIT_BACKOFF_H

#include <stdint.h>

#define INIT_BACKOFF_BASE_MS   200u
#define INIT_BACKOFF_MAX_MS    1600u
#define INIT_STABLE_UPTIME_MS  2000u

struct init_backoff {
    uint64_t started_ms;
    uint64_t next_restart_ms;
    uint32_t backoff_ms;
    uint32_t short_exits;
};

static inline void init_backoff_on_start(struct init_backoff *b, uint64_t now_ms)
{
    b->started_ms = now_ms;
}

static inline uint32_t init_backoff_on_exit(struct init_backoff *b, uint64_t now_ms)
{
    uint64_t uptime = (now_ms >= b->started_ms) ? (now_ms - b->started_ms) : 0;
    if (uptime >= INIT_STABLE_UPTIME_MS) {
        b->short_exits = 0;
        b->backoff_ms = 0;
        b->next_restart_ms = 0;
        return 0;
    }

    b->short_exits++;
    if (b->backoff_ms == 0) {
        b->backoff_ms = INIT_BACKOFF_BASE_MS;
    } else {
        uint32_t doubled = b->backoff_ms * 2u;
        b->backoff_ms = (doubled > INIT_BACKOFF_MAX_MS) ? INIT_BACKOFF_MAX_MS : doubled;
    }
    b->next_restart_ms = now_ms + b->backoff_ms;
    return b->backoff_ms;
}

static inline int init_backoff_can_start(const struct init_backoff *b, uint64_t now_ms)
{
    return b->next_restart_ms == 0 || now_ms >= b->next_restart_ms;
}

#endif /* OS01_INIT_BACKOFF_H */
