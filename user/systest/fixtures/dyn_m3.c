/* DYNLINK-M3 end-to-end dynamic loading verification fixture.
 *
 * Linked with --export-dynamic and -ldl to verify:
 *  1. Missing library & relocation-failure rollback + one-shot dlerror()
 *  2. dlopen(NULL) & RTLD_DEFAULT symbol lookup
 *  3. RTLD_LOCAL isolation + transitive DT_NEEDED (libm3_local.so -> libm3_dep.so)
 *  4. RTLD_NOLOAD miss + RTLD_NOLOAD | RTLD_GLOBAL promotion
 *  5. dladdr() symbol/DSO identification & miss handling
 *  6. dlclose() running __cxa_finalize + DT_FINI_ARRAY, stale handle rejection,
 *     and reload re-running DT_INIT_ARRAY
 *  7. RTLD_NEXT interposition (libm3_wrap.so -> libm3_global.so)
 *  8. RTLD_NODELETE persistence across dlclose()
 *  9. 4-thread concurrent dlopen/dlsym/dlclose + per-thread dlerror() isolation
 */

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MAX_EVENTS 128

static int g_events[MAX_EVENTS];
static int g_nevents = 0;
static pthread_mutex_t g_ev_lock = PTHREAD_MUTEX_INITIALIZER;

static void reset_events(void)
{
    pthread_mutex_lock(&g_ev_lock);
    g_nevents = 0;
    pthread_mutex_unlock(&g_ev_lock);
}

void m3_log_event(int code)
{
    pthread_mutex_lock(&g_ev_lock);
    if (g_nevents < MAX_EVENTS)
        g_events[g_nevents++] = code;
    pthread_mutex_unlock(&g_ev_lock);
}

static int find_event_index(int code, int start)
{
    pthread_mutex_lock(&g_ev_lock);
    int res = -1;
    for (int i = start; i < g_nevents; i++) {
        if (g_events[i] == code) {
            res = i;
            break;
        }
    }
    pthread_mutex_unlock(&g_ev_lock);
    return res;
}

int m3_main_sym(void)
{
    return 1234;
}

#define FAIL(rc, msg)                                      \
    do {                                                   \
        printf("[DYNM3-FAIL] (%d): %s\n", (rc), (msg)); fflush(stdout);     \
        return (rc);                                       \
    } while (0)

struct worker_arg {
    int tid;
    int fails;
};

static void *worker_thread(void *arg)
{
    struct worker_arg *wa = (struct worker_arg *)arg;
    for (int i = 0; i < 10; i++) {
        /* 1. Concurrent dlopen/dlsym/dlclose of local plugin */
        void *h = dlopen("/lib/libm3_local.so", RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            wa->fails++;
            continue;
        }
        int (*fn)(void) = (int (*)(void))dlsym(h, "m3_local_fn");
        if (!fn || fn() != 87)
            wa->fails++;
        if (dlclose(h) != 0)
            wa->fails++;

        /* 2. Per-thread dlerror() isolation */
        void *bad = dlopen("/lib/no_such_m3_thread.so", RTLD_NOW);
        if (bad != NULL) {
            wa->fails++;
            (void)dlclose(bad);
        }
        const char *e1 = dlerror();
        const char *e2 = dlerror();
        if (!e1 || e1[0] == '\0' || e2 != NULL)
            wa->fails++;
    }
    return NULL;
}

int main(void)
{
    /* 1. Initial dlerror() must be NULL; missing library sets one-shot dlerror() */
    if (dlerror() != NULL)
        FAIL(1, "initial dlerror not NULL");

    if (dlopen("/lib/no_such_m3.so", RTLD_NOW) != NULL)
        FAIL(2, "missing lib unexpectedly opened");
    const char *err = dlerror();
    if (!err || err[0] == '\0')
        FAIL(3, "missing lib did not set dlerror");
    if (dlerror() != NULL)
        FAIL(4, "dlerror not cleared after read");

    /* 2. Relocation failure transactional rollback */
    if (dlopen("/lib/libm3_bad.so", RTLD_NOW) != NULL)
        FAIL(5, "libm3_bad unexpectedly opened");
    err = dlerror();
    if (!err || !strstr(err, "m3_nonexistent_sym"))
        FAIL(6, "libm3_bad dlerror missing undefined symbol name");
    if (dlerror() != NULL)
        FAIL(7, "dlerror not cleared after bad lib");

    /* 3. dlopen(NULL, RTLD_NOW) & RTLD_DEFAULT */
    void *hmain = dlopen(NULL, RTLD_NOW);
    if (!hmain)
        FAIL(8, "dlopen(NULL) failed");
    int (*main_fn1)(void) = (int (*)(void))dlsym(hmain, "m3_main_sym");
    int (*main_fn2)(void) = (int (*)(void))dlsym(RTLD_DEFAULT, "m3_main_sym");
    if (!main_fn1 || main_fn1() != 1234 || main_fn1 != main_fn2)
        FAIL(9, "dlsym main_sym mismatch");
    if (dlclose(hmain) != 0)
        FAIL(10, "dlclose(hmain) failed");

    /* 4. RTLD_LOCAL isolation + transitive DT_NEEDED + dep-first init */
    reset_events();
    void *h_loc = dlopen("/lib/libm3_local.so", RTLD_NOW | RTLD_LOCAL);
    if (!h_loc)
        FAIL(11, "dlopen libm3_local failed");

    int idx_dep_init = find_event_index(100, 0);
    int idx_loc_init = find_event_index(101, 0);
    if (idx_dep_init < 0 || idx_loc_init < 0 || idx_dep_init >= idx_loc_init)
        FAIL(12, "dep-first init order violated");

    int (*loc_fn)(void) = (int (*)(void))dlsym(h_loc, "m3_local_fn");
    int (*dep_fn)(void) = (int (*)(void))dlsym(h_loc, "m3_dep_val");
    if (!loc_fn || loc_fn() != 87 || !dep_fn || dep_fn() != 77)
        FAIL(13, "dlsym on local handle failed");

    if (dlsym(RTLD_DEFAULT, "m3_local_fn") != NULL)
        FAIL(14, "RTLD_LOCAL symbol leaked into RTLD_DEFAULT");
    (void)dlerror();
    if (dlsym(RTLD_DEFAULT, "m3_dep_val") != NULL)
        FAIL(15, "RTLD_LOCAL dep leaked into RTLD_DEFAULT");
    (void)dlerror();

    /* 5. RTLD_NOLOAD miss & RTLD_NOLOAD | RTLD_GLOBAL promotion */
    if (dlopen("/lib/libm3_global.so", RTLD_NOLOAD) != NULL)
        FAIL(16, "RTLD_NOLOAD unexpectedly found unloaded lib");
    if (dlerror() != NULL)
        FAIL(17, "RTLD_NOLOAD miss should not set dlerror");

    void *h_prom = dlopen("/lib/libm3_local.so", RTLD_NOLOAD | RTLD_GLOBAL);
    if (h_prom != h_loc)
        FAIL(18, "RTLD_NOLOAD | RTLD_GLOBAL did not return existing handle");
    if (dlsym(RTLD_DEFAULT, "m3_local_fn") != (void *)loc_fn)
        FAIL(19, "RTLD_GLOBAL promotion did not expose m3_local_fn");
    if (dlsym(RTLD_DEFAULT, "m3_dep_val") != (void *)dep_fn)
        FAIL(20, "RTLD_GLOBAL promotion did not expose transitive dep");

    /* 6. dladdr() */
    Dl_info info;
    memset(&info, 0, sizeof(info));
    if (dladdr((const void *)loc_fn, &info) == 0)
        FAIL(21, "dladdr failed on m3_local_fn");
    if (!info.dli_fname || !strstr(info.dli_fname, "libm3_local.so"))
        FAIL(22, "dladdr dli_fname mismatch");
    if (!info.dli_fbase || !info.dli_sname ||
        strcmp(info.dli_sname, "m3_local_fn") != 0 ||
        info.dli_saddr != (void *)loc_fn)
        FAIL(23, "dladdr symbol info mismatch");
    if (dladdr((const void *)0x12345ULL, &info) != 0)
        FAIL(24, "dladdr matched unmapped address");

    /* 7. dlclose() refcount, __cxa_finalize + DT_FINI_ARRAY, stale handle, reload */
    reset_events();
    if (dlclose(h_prom) != 0)
        FAIL(25, "first dlclose failed");
    if (g_nevents != 0)
        FAIL(26, "unloaded prematurely with refcount > 0");
    if (dlclose(h_loc) != 0)
        FAIL(27, "second dlclose failed");

    int idx_cxa = find_event_index(201, 0);
    int idx_lfini = find_event_index(301, 0);
    int idx_dfini = find_event_index(300, 0);
    if (idx_cxa < 0 || idx_lfini < 0 || idx_dfini < 0 ||
        idx_cxa >= idx_lfini || idx_lfini >= idx_dfini)
        FAIL(28, "dlclose fini/__cxa_finalize order violated");

    if (dlsym(h_loc, "m3_local_fn") != NULL)
        FAIL(29, "stale handle accepted by dlsym");
    (void)dlerror();
    if (dlclose(h_loc) == 0)
        FAIL(30, "stale handle accepted by dlclose");
    (void)dlerror();
    if (dlsym(RTLD_DEFAULT, "m3_local_fn") != NULL)
        FAIL(31, "unloaded symbol still visible in RTLD_DEFAULT");
    (void)dlerror();

    /* Reload with RTLD_LAZY (mapped to eager) and verify fresh handle + re-init */
    reset_events();
    void *h_loc2 = dlopen("/lib/libm3_local.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h_loc2 || h_loc2 == h_loc)
        FAIL(32, "reload did not return fresh generational handle");
    if (find_event_index(100, 0) < 0 || find_event_index(101, 0) < 0)
        FAIL(33, "reload did not re-run constructors");
    int (*loc_fn2)(void) = (int (*)(void))dlsym(h_loc2, "m3_local_fn");
    if (!loc_fn2 || loc_fn2() != 87)
        FAIL(34, "reloaded m3_local_fn failed");
    if (dlclose(h_loc2) != 0)
        FAIL(35, "dlclose reloaded handle failed");

    /* 8. RTLD_NEXT chain: libm3_wrap.so -> libm3_global.so */
    void *h_wrap = dlopen("/lib/libm3_wrap.so", RTLD_NOW | RTLD_GLOBAL);
    void *h_glob = dlopen("/lib/libm3_global.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h_wrap || !h_glob)
        FAIL(36, "dlopen wrap/global failed");
    int (*chain_fn)(void) = (int (*)(void))dlsym(RTLD_DEFAULT, "m3_chain_fn");
    if (!chain_fn || chain_fn() != 101)
        FAIL(37, "RTLD_NEXT chain did not return 101");
    if (dlclose(h_wrap) != 0 || dlclose(h_glob) != 0)
        FAIL(38, "dlclose wrap/global failed");

    /* 9. RTLD_NODELETE persistence */
    void *h_nd = dlopen("/lib/libm3_global.so",
                        RTLD_NOW | RTLD_GLOBAL | RTLD_NODELETE);
    if (!h_nd)
        FAIL(39, "dlopen RTLD_NODELETE failed");
    if (dlclose(h_nd) != 0)
        FAIL(40, "dlclose RTLD_NODELETE failed");
    void *h_nd2 = dlopen("/lib/libm3_global.so", RTLD_NOLOAD);
    if (!h_nd2)
        FAIL(41, "RTLD_NODELETE library was unloaded");
    if (dlclose(h_nd2) != 0)
        FAIL(42, "dlclose RTLD_NOLOAD of NODELETE lib failed");

    /* 10. 4-thread concurrency + per-thread dlerror() */
    pthread_t th[4];
    struct worker_arg wa[4];
    for (int i = 0; i < 4; i++) {
        wa[i].tid = i;
        wa[i].fails = 0;
        if (pthread_create(&th[i], NULL, worker_thread, &wa[i]) != 0)
            FAIL(43, "pthread_create failed");
    }
    for (int i = 0; i < 4; i++) {
        if (pthread_join(th[i], NULL) != 0)
            FAIL(44, "pthread_join failed");
        if (wa[i].fails != 0)
            FAIL(45, "worker thread observed dlopen/dlerror failure");
    }

    printf("[DYNM3-OK]\n");
    fflush(stdout);
    return 0;
}
