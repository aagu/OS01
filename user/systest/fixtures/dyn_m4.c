#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern __thread uint64_t m4_static_tdata;
extern uint64_t  m4_static_get_tdata(void);
extern void      m4_static_set_tdata(uint64_t v);
extern uint64_t  m4_static_get_tbss(void);
extern void      m4_static_set_tbss(uint64_t v);
extern uintptr_t m4_static_align64_addr(void);
extern uint64_t  m4_static_get_align64(void);
extern void      m4_static_set_align64(uint64_t v);

static __thread uint64_t m4_main_tdata = 0x5566778899AABBCCULL;
static __thread uint64_t m4_main_tbss;
static __thread uint64_t __attribute__((aligned(64))) m4_main_align64 = 0x13579BDF2468ACE0ULL;

typedef uint64_t  (*u64_get_fn)(void);
typedef void      (*u64_set_fn)(uint64_t);
typedef uintptr_t (*uptr_get_fn)(void);

typedef struct {
    u64_get_fn  get_tdata;
    u64_set_fn  set_tdata;
    u64_get_fn  get_tbss;
    u64_set_fn  set_tbss;
    uptr_get_fn align64_addr;
    u64_get_fn  get_align64;
    u64_set_fn  set_align64;
} dyn_api_t;

static dyn_api_t g_dyn;
static pthread_t g_main_tid;
static volatile int g_worker_fail;
static volatile int g_detach_done;
static volatile int g_detach_fail;

#define FAIL(msg) do { \
    printf("[DYNM4-FAIL] %s\n", (msg)); \
    fflush(stdout); \
    return 1; \
} while (0)

static int load_dyn_api(void *h, dyn_api_t *api)
{
    api->get_tdata    = (u64_get_fn)dlsym(h, "m4_dyn_get_tdata");
    api->set_tdata    = (u64_set_fn)dlsym(h, "m4_dyn_set_tdata");
    api->get_tbss     = (u64_get_fn)dlsym(h, "m4_dyn_get_tbss");
    api->set_tbss     = (u64_set_fn)dlsym(h, "m4_dyn_set_tbss");
    api->align64_addr = (uptr_get_fn)dlsym(h, "m4_dyn_align64_addr");
    api->get_align64  = (u64_get_fn)dlsym(h, "m4_dyn_get_align64");
    api->set_align64  = (u64_set_fn)dlsym(h, "m4_dyn_set_align64");
    return (api->get_tdata && api->set_tdata && api->get_tbss && api->set_tbss &&
            api->align64_addr && api->get_align64 && api->set_align64) ? 0 : -1;
}

static void *worker_fn(void *arg)
{
    uint64_t id = (uint64_t)(uintptr_t)arg;

    if (pthread_equal(pthread_self(), g_main_tid)) {
        __atomic_store_n(&g_worker_fail, 1, __ATOMIC_RELEASE);
        return NULL;
    }

    /* Verify fresh initial TLS in main, startup .so, and dlopen .so. */
    if (m4_main_tdata != 0x5566778899AABBCCULL || m4_main_tbss != 0 ||
        m4_main_align64 != 0x13579BDF2468ACE0ULL ||
        (((uintptr_t)&m4_main_align64) & 63ULL) != 0) {
        __atomic_store_n(&g_worker_fail, 2, __ATOMIC_RELEASE);
        return NULL;
    }
    if (m4_static_tdata != 0x1122334455667788ULL ||
        m4_static_get_tdata() != 0x1122334455667788ULL ||
        m4_static_get_tbss() != 0 ||
        m4_static_get_align64() != 0xCAFEBABE00000042ULL ||
        (m4_static_align64_addr() & 63ULL) != 0) {
        __atomic_store_n(&g_worker_fail, 3, __ATOMIC_RELEASE);
        return NULL;
    }
    if (g_dyn.get_tdata() != 0xAABBCCDDEEFF0011ULL ||
        g_dyn.get_tbss() != 0 ||
        g_dyn.get_align64() != 0xDEADBEEF12345678ULL ||
        (g_dyn.align64_addr() & 63ULL) != 0) {
        __atomic_store_n(&g_worker_fail, 4, __ATOMIC_RELEASE);
        return NULL;
    }

    /* Per-thread errno & dlerror isolation. */
    if (errno != 0) {
        __atomic_store_n(&g_worker_fail, 5, __ATOMIC_RELEASE);
        return NULL;
    }
    errno = (int)(100 + id);
    if (dlsym(RTLD_DEFAULT, "__m4_nonexistent_sym") != NULL || dlerror() == NULL) {
        __atomic_store_n(&g_worker_fail, 6, __ATOMIC_RELEASE);
        return NULL;
    }
    if (dlerror() != NULL) {
        __atomic_store_n(&g_worker_fail, 7, __ATOMIC_RELEASE);
        return NULL;
    }

    /* Write distinct per-thread values and verify isolation across yields. */
    uint64_t tag = (id + 1ULL) * 0x0101010101010101ULL;
    m4_main_tdata = tag ^ 1ULL;
    m4_main_tbss = tag ^ 2ULL;
    m4_main_align64 = tag ^ 3ULL;
    m4_static_set_tdata(tag ^ 4ULL);
    m4_static_set_tbss(tag ^ 5ULL);
    m4_static_set_align64(tag ^ 6ULL);
    g_dyn.set_tdata(tag ^ 7ULL);
    g_dyn.set_tbss(tag ^ 8ULL);
    g_dyn.set_align64(tag ^ 9ULL);

    for (int i = 0; i < 8; i++)
        sched_yield();

    if (m4_main_tdata != (tag ^ 1ULL) || m4_main_tbss != (tag ^ 2ULL) ||
        m4_main_align64 != (tag ^ 3ULL) ||
        m4_static_get_tdata() != (tag ^ 4ULL) ||
        m4_static_get_tbss() != (tag ^ 5ULL) ||
        m4_static_get_align64() != (tag ^ 6ULL) ||
        g_dyn.get_tdata() != (tag ^ 7ULL) ||
        g_dyn.get_tbss() != (tag ^ 8ULL) ||
        g_dyn.get_align64() != (tag ^ 9ULL) ||
        errno != (int)(100 + id)) {
        __atomic_store_n(&g_worker_fail, 8, __ATOMIC_RELEASE);
        return NULL;
    }

    return (void *)(uintptr_t)(0x400 + id);
}

static void *detached_worker_fn(void *arg)
{
    uint64_t id = (uint64_t)(uintptr_t)arg;
    if (m4_main_tdata != 0x5566778899AABBCCULL || m4_main_tbss != 0 ||
        m4_static_get_tdata() != 0x1122334455667788ULL ||
        m4_static_get_tbss() != 0) {
        __atomic_store_n(&g_detach_fail, 1, __ATOMIC_RELEASE);
    }
    m4_main_tbss = 0x7000 + id;
    m4_static_set_tbss(0x8000 + id);
    errno = (int)(200 + id);
    sched_yield();
    if (m4_main_tbss != 0x7000 + id || m4_static_get_tbss() != 0x8000 + id ||
        errno != (int)(200 + id)) {
        __atomic_store_n(&g_detach_fail, 2, __ATOMIC_RELEASE);
    }
    __atomic_fetch_add(&g_detach_done, 1, __ATOMIC_ACQ_REL);
    return NULL;
}

int main(void)
{
    g_main_tid = pthread_self();

    /* 1. Main thread initial TLS & 64B alignment in main + startup libm4_static.so. */
    if (m4_main_tdata != 0x5566778899AABBCCULL || m4_main_tbss != 0 ||
        m4_main_align64 != 0x13579BDF2468ACE0ULL ||
        (((uintptr_t)&m4_main_align64) & 63ULL) != 0)
        FAIL("main initial TLS");
    if (m4_static_tdata != 0x1122334455667788ULL ||
        m4_static_get_tdata() != 0x1122334455667788ULL ||
        m4_static_get_tbss() != 0 ||
        m4_static_get_align64() != 0xCAFEBABE00000042ULL ||
        (m4_static_align64_addr() & 63ULL) != 0)
        FAIL("static DSO initial TLS");

    /* Mutate main thread TLS + errno. */
    m4_main_tdata = 0xAAAA1111ULL;
    m4_main_tbss = 0xBBBB2222ULL;
    m4_main_align64 = 0xCCCC3333ULL;
    m4_static_set_tdata(0xDDDD4444ULL);
    m4_static_set_tbss(0xEEEE5555ULL);
    m4_static_set_align64(0xFFFF6666ULL);
    errno = ENOENT;

    /* 2. dlopen libm4_dyn.so and check dynamic TLS on main thread. */
    void *h = dlopen("/lib/libm4_dyn.so", RTLD_NOW);
    if (!h)
        FAIL("dlopen libm4_dyn.so");
    if (load_dyn_api(h, &g_dyn) != 0)
        FAIL("dlsym libm4_dyn.so");
    if (g_dyn.get_tdata() != 0xAABBCCDDEEFF0011ULL ||
        g_dyn.get_tbss() != 0 ||
        g_dyn.get_align64() != 0xDEADBEEF12345678ULL ||
        (g_dyn.align64_addr() & 63ULL) != 0)
        FAIL("dyn DSO initial TLS");

    g_dyn.set_tdata(0x1111AAAAULL);
    g_dyn.set_tbss(0x2222BBBBULL);
    g_dyn.set_align64(0x3333CCCCULL);

    /* 3. 4 joinable worker threads verify full TLS/DTV/errno/dlerror isolation. */
    pthread_t th[4];
    for (int i = 0; i < 4; i++) {
        if (pthread_create(&th[i], NULL, worker_fn, (void *)(uintptr_t)i) != 0)
            FAIL("pthread_create worker");
    }
    for (int i = 0; i < 4; i++) {
        void *ret = NULL;
        if (pthread_join(th[i], &ret) != 0)
            FAIL("pthread_join worker");
        if ((uintptr_t)ret != (uintptr_t)(0x400 + i))
            FAIL("worker return value");
    }
    if (__atomic_load_n(&g_worker_fail, __ATOMIC_ACQUIRE) != 0)
        FAIL("worker TLS check failed");

    /* Verify main thread TLS and errno survived worker execution untouched. */
    if (m4_main_tdata != 0xAAAA1111ULL || m4_main_tbss != 0xBBBB2222ULL ||
        m4_main_align64 != 0xCCCC3333ULL ||
        m4_static_get_tdata() != 0xDDDD4444ULL ||
        m4_static_get_tbss() != 0xEEEE5555ULL ||
        m4_static_get_align64() != 0xFFFF6666ULL ||
        g_dyn.get_tdata() != 0x1111AAAAULL ||
        g_dyn.get_tbss() != 0x2222BBBBULL ||
        g_dyn.get_align64() != 0x3333CCCCULL ||
        errno != ENOENT)
        FAIL("main TLS corrupted after workers");

    /* 4. dlclose + reload libm4_dyn.so -> generation bump re-initializes DTV slot. */
    if (dlclose(h) != 0)
        FAIL("dlclose libm4_dyn.so");
    h = dlopen("/lib/libm4_dyn.so", RTLD_NOW);
    if (!h)
        FAIL("dlopen reload libm4_dyn.so");
    if (load_dyn_api(h, &g_dyn) != 0)
        FAIL("dlsym reload libm4_dyn.so");
    if (g_dyn.get_tdata() != 0xAABBCCDDEEFF0011ULL ||
        g_dyn.get_tbss() != 0 ||
        g_dyn.get_align64() != 0xDEADBEEF12345678ULL)
        FAIL("dyn DSO reload fresh TLS");
    if (dlclose(h) != 0)
        FAIL("dlclose reload libm4_dyn.so");

    /* 5. Detached threads exercise TCB/DTV reaping without join. */
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0 ||
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) != 0)
        FAIL("pthread_attr detached");
    for (int i = 0; i < 2; i++) {
        pthread_t dt;
        if (pthread_create(&dt, &attr, detached_worker_fn, (void *)(uintptr_t)i) != 0)
            FAIL("pthread_create detached");
    }
    pthread_attr_destroy(&attr);
    for (int spin = 0; spin < 500000; spin++) {
        if (__atomic_load_n(&g_detach_done, __ATOMIC_ACQUIRE) == 2)
            break;
        sched_yield();
    }
    if (__atomic_load_n(&g_detach_done, __ATOMIC_ACQUIRE) != 2 ||
        __atomic_load_n(&g_detach_fail, __ATOMIC_ACQUIRE) != 0)
        FAIL("detached worker TLS");

    printf("[DYNM4-OK]\n");
    fflush(stdout);
    return 0;
}
