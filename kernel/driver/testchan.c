/* kernel/driver/testchan.c — Structured OS01EV v2 test event channel
 *
 * Provides:
 *  - 16 KiB static BSS early buffer before any backend attaches
 *  - Atomic replay on first backend registration
 *  - Global monotonic sequence number + CRC-16/CCITT-FALSE framing
 *  - /dev/testchan char device accepting raw JSON payloads (one event per write)
 *  - Lock-safe panic-context emission via spin_trylock
 */
#include <driver/testchan.h>
#include <os01/test_proto.h>
#include <errno.h>
#include <string.h>

#ifndef OS01_HOST_TEST
#include <arch/spinlock.h>
#include <fs/devfs.h>
#include <fs/vfs.h>
#include <log/log.h>
#else
/* Minimal stubs for hosttests */
typedef struct { volatile unsigned long lock; } spinlock_T;
#define SPINLOCK_INIT { .lock = 1UL }
static inline uint64_t spin_lock_irqsave(spinlock_T *l) { l->lock = 0; return 0; }
static inline void spin_unlock_irqrestore(spinlock_T *l, uint64_t f) { (void)f; l->lock = 1; }
static inline long spin_trylock(spinlock_T *l) {
    if (l->lock == 0) return 0;
    l->lock = 0;
    return 1;
}
static inline void spin_init(spinlock_T *l) { l->lock = 1; }
static inline void spin_unlock(spinlock_T *l) { l->lock = 1; }
#endif

#define TESTCHAN_EARLY_BUF_SIZE 16384u

static spinlock_T g_tc_lock = SPINLOCK_INIT;
static const struct testchan_backend *g_tc_backend = NULL;
static uint64_t g_tc_seq = 0u;

/* Static BSS buffers (respect -Wframe-larger-than=512). */
static char g_tc_early_buf[TESTCHAN_EARLY_BUF_SIZE];
static size_t g_tc_early_len = 0u;
static char g_tc_frame_buf[OS01_TEST_MAX_FRAME_LEN];
static char g_tc_panic_buf[OS01_TEST_MAX_FRAME_LEN];
static char g_tc_ev_buf[OS01_TEST_MAX_PAYLOAD];

static int tc_is_valid_json_object(const char *s, size_t len)
{
    size_t i = 0u;
    size_t end = len;
    while (i < end && (s[i] == ' ' || s[i] == '\t'))
        i++;
    while (end > i && (s[end - 1u] == ' ' || s[end - 1u] == '\t'))
        end--;
    if (end - i < 2u)
        return 0;
    if (s[i] != '{' || s[end - 1u] != '}')
        return 0;
    for (size_t j = 0u; j < len; j++) {
        if (s[j] == '\n' || s[j] == '\r')
            return 0;
    }
    return 1;
}

static void tc_early_append(const char *data, size_t len)
{
    if (len == 0u || len > TESTCHAN_EARLY_BUF_SIZE)
        return;
    if (g_tc_early_len + len <= TESTCHAN_EARLY_BUF_SIZE) {
        memcpy(g_tc_early_buf + g_tc_early_len, data, len);
        g_tc_early_len += len;
    }
    /* Drop newest on overflow so earlier boot seqs stay contiguous. */
}

int testchan_register_backend(const struct testchan_backend *backend)
{
    if (!backend || !backend->write_bytes)
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&g_tc_lock);
    int first = (g_tc_backend == NULL);
    g_tc_backend = backend;
    if (first && g_tc_early_len > 0u) {
        (void)backend->write_bytes(g_tc_early_buf, g_tc_early_len);
        g_tc_early_len = 0u;
    }
    spin_unlock_irqrestore(&g_tc_lock, flags);
    return 0;
}

int testchan_has_backend(void)
{
    uint64_t flags = spin_lock_irqsave(&g_tc_lock);
    int has = (g_tc_backend != NULL);
    spin_unlock_irqrestore(&g_tc_lock, flags);
    return has;
}

uint64_t testchan_current_seq(void)
{
    uint64_t flags = spin_lock_irqsave(&g_tc_lock);
    uint64_t s = g_tc_seq;
    spin_unlock_irqrestore(&g_tc_lock, flags);
    return s;
}

static int tc_emit_locked(char *fbuf, size_t fcap, const char *json, size_t len, int is_panic)
{
    if (!json || len == 0u)
        return -EINVAL;
    /* Strip single trailing LF/CRLF if caller passed a line. */
    while (len > 0u && (json[len - 1u] == '\n' || json[len - 1u] == '\r'))
        len--;
    if (len == 0u)
        return -EINVAL;
    if (len > OS01_TEST_MAX_PAYLOAD)
        return -EMSGSIZE;
    if (!tc_is_valid_json_object(json, len))
        return -EINVAL;

    int flen = os01_test_frame_format(fbuf, fcap, g_tc_seq, json, len);
    if (flen < 0)
        return (flen == -2) ? -EMSGSIZE : -EINVAL;

    g_tc_seq++;

    if (g_tc_backend) {
        if (is_panic && g_tc_backend->write_panic)
            return g_tc_backend->write_panic(fbuf, (size_t)flen);
        if (g_tc_backend->write_bytes)
            return g_tc_backend->write_bytes(fbuf, (size_t)flen);
    }

    tc_early_append(fbuf, (size_t)flen);
    return 0;
}

int testchan_emit_json(const char *json, size_t len)
{
    uint64_t flags = spin_lock_irqsave(&g_tc_lock);
    int rc = tc_emit_locked(g_tc_frame_buf, sizeof(g_tc_frame_buf), json, len, 0);
    spin_unlock_irqrestore(&g_tc_lock, flags);
    return rc;
}

int testchan_emit_panic_json(const char *json, size_t len)
{
    if (!json || len == 0u)
        return -EINVAL;

    if (spin_trylock(&g_tc_lock)) {
        int rc = tc_emit_locked(g_tc_panic_buf, sizeof(g_tc_panic_buf), json, len, 1);
        spin_unlock(&g_tc_lock);
        return rc;
    }

    /* Lock held by interrupted CPU context: emit best-effort directly with
     * current seq snapshot without spinning. */
    if (g_tc_backend && (g_tc_backend->write_panic || g_tc_backend->write_bytes)) {
        int flen = os01_test_frame_format(g_tc_panic_buf, sizeof(g_tc_panic_buf),
                                          g_tc_seq, json,
                                          len > OS01_TEST_MAX_PAYLOAD ? OS01_TEST_MAX_PAYLOAD : len);
        if (flen > 0) {
            if (g_tc_backend->write_panic)
                return g_tc_backend->write_panic(g_tc_panic_buf, (size_t)flen);
            return g_tc_backend->write_bytes(g_tc_panic_buf, (size_t)flen);
        }
    }
    return -EAGAIN;
}

int testchan_emit_event(const char *ev_type, const char *kv_json)
{
    if (!ev_type || ev_type[0] == '\0')
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&g_tc_lock);
    struct os01_test_jbuf jb;
    os01_test_jbuf_init(&jb, g_tc_ev_buf, sizeof(g_tc_ev_buf));
    os01_test_jbuf_puts(&jb, "{\"ev\":");
    os01_test_jbuf_put_json_str(&jb, ev_type);
    if (kv_json && kv_json[0] != '\0') {
        os01_test_jbuf_putc(&jb, ',');
        os01_test_jbuf_puts(&jb, kv_json);
    }
    os01_test_jbuf_putc(&jb, '}');
    int rc;
    if (jb.overflow) {
        rc = -EMSGSIZE;
    } else {
        rc = tc_emit_locked(g_tc_frame_buf, sizeof(g_tc_frame_buf),
                            jb.buf, jb.len, 0);
    }
    spin_unlock_irqrestore(&g_tc_lock, flags);
    return rc;
}

#ifndef OS01_HOST_TEST
static int testchan_dev_write(struct vfs_node *node, uint64_t offset,
                              uint64_t size, void *buffer)
{
    (void)node;
    (void)offset;
    if (!buffer || size == 0u)
        return -EINVAL;
    if (size > OS01_TEST_MAX_PAYLOAD + 2u)
        return -EMSGSIZE;

    int rc = testchan_emit_json((const char *)buffer, (size_t)size);
    if (rc < 0)
        return rc;
    return (int)size;
}

static int testchan_dev_read(struct vfs_node *node, uint64_t offset,
                             uint64_t size, void *buffer)
{
    (void)node;
    (void)offset;
    if (!buffer || size == 0u)
        return 0;
    size_t cap = (size > 1024u) ? 1024u : (size_t)size;
    uint64_t flags = spin_lock_irqsave(&g_tc_lock);
    int n = 0;
    if (g_tc_backend && g_tc_backend->read_bytes) {
        n = g_tc_backend->read_bytes(buffer, cap);
    }
    spin_unlock_irqrestore(&g_tc_lock, flags);
    return n;
}

static const struct devfs_ops g_testchan_devfs_ops = {
    .read  = testchan_dev_read,
    .write = testchan_dev_write,
};

int testchan_devfs_init(void)
{
    int rc = devfs_register_chrdev("testchan", NULL, &g_testchan_devfs_ops);
    if (rc < 0) {
        log_err("[testchan] devfs register failed: %d\n", rc);
        return rc;
    }
    return 0;
}
#else
int testchan_devfs_init(void) { return 0; }

void testchan_reset_for_test(void)
{
    g_tc_backend = NULL;
    g_tc_seq = 0u;
    g_tc_early_len = 0u;
    spin_init(&g_tc_lock);
}
#endif
