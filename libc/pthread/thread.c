#if !defined(__is_libk)

#include <pthread.h>
#include <pthread/tcb.h>
#include <libc_arch/tls.h>
#include <rtld/ops.h>
#include <sys/thread.h>
#include <sys/futex.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>

#define PTHREAD_DEFAULT_STACK_SIZE (256u * 1024u)
#define PTHREAD_MIN_STACK_SIZE     (16u * 1024u)
#define PTHREAD_GUARD_SIZE         4096u

static struct {
    os01_tcb_t tcb;
#if defined(__aarch64__)
    uint64_t abi_head[2];
#endif
} g_main_tcb_storage = {
    .tcb = {
        .self         = &g_main_tcb_storage.tcb,
        .magic        = OS01_TCB_MAGIC,
        .tid          = 0,
        .exited_futex = 1,
        .errno_val    = 0,
        .state        = OS01_TCB_STATE_JOINABLE,
        .is_main      = 1,
    },
};

static os01_tcb_t *g_main_tcb_ptr = &g_main_tcb_storage.tcb;

int __libc_multithreaded = 0;

static pthread_mutex_t g_reap_lock = PTHREAD_MUTEX_INITIALIZER;
static os01_tcb_t     *g_reap_head = NULL;

static void install_main_tls(int force)
{
    void *cur_tp = libc_arch_tls_get_base();
    if (cur_tp != NULL) {
        os01_tcb_t *existing = libc_arch_tp_to_tcb(cur_tp);
        if (existing && existing->magic == OS01_TCB_MAGIC) {
            g_main_tcb_ptr = existing;
            return;
        }
        if (!force)
            return;
    }
    libc_arch_tls_set(libc_arch_tcb_to_tp(g_main_tcb_ptr));
}

void __libc_tcb_init_main(void)
{
    install_main_tls(0);
    os01_tcb_t *main_tcb = g_main_tcb_ptr;
    main_tcb->self         = main_tcb;
    main_tcb->magic        = OS01_TCB_MAGIC;
    main_tcb->tid          = (int)syscall(SYS_gettid, 0, 0, 0);
    main_tcb->exited_futex = 1;
    main_tcb->is_main      = 1;
}

os01_tcb_t *__libc_tcb_current(void)
{
    if (__atomic_load_n(&__libc_multithreaded, __ATOMIC_ACQUIRE) == 0)
        return g_main_tcb_ptr;

    os01_tcb_t *tcb = libc_arch_tp_to_tcb(libc_arch_tls_get());
    if (tcb && tcb->magic == OS01_TCB_MAGIC)
        return tcb;
    return g_main_tcb_ptr;
}

static void enqueue_detached_reap(os01_tcb_t *tcb)
{
    pthread_mutex_lock(&g_reap_lock);
    tcb->reap_next = g_reap_head;
    g_reap_head = tcb;
    pthread_mutex_unlock(&g_reap_lock);
}

static void reap_detached_stacks(void)
{
    pthread_mutex_lock(&g_reap_lock);
    os01_tcb_t **pp = &g_reap_head;
    os01_tcb_t  *ready = NULL;
    while (*pp) {
        os01_tcb_t *cur = *pp;
        if (__atomic_load_n(&cur->exited_futex, __ATOMIC_ACQUIRE) == 0) {
            *pp = cur->reap_next;
            cur->reap_next = ready;
            ready = cur;
        } else {
            pp = &cur->reap_next;
        }
    }
    pthread_mutex_unlock(&g_reap_lock);

    while (ready) {
        os01_tcb_t *next = ready->reap_next;
        void *base = ready->stack_base;
        size_t sz  = ready->stack_size;
        __os01_rtld_tls_fini_thread(ready);
        if (base && sz)
            (void)munmap(base, sz);
        ready = next;
    }
}

pid_t gettid(void)
{
    return (pid_t)syscall(SYS_gettid, 0, 0, 0);
}

int tgkill(pid_t tgid, pid_t tid, int sig)
{
    int64_t r = syscall(SYS_tgkill, (uint64_t)(int64_t)tgid,
                        (uint64_t)(int64_t)tid, (uint64_t)(int64_t)sig);
    if (r < 0) {
        errno = (int)(-r);
        return -1;
    }
    return 0;
}

__attribute__((noreturn, used))
void __pthread_start(os01_tcb_t *tcb)
{
    tcb->tid = (int)syscall(SYS_gettid, 0, 0, 0);
    void *ret = tcb->start_routine(tcb->start_arg);
    pthread_exit(ret);
}


int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start_routine)(void *), void *arg)
{
    if (!thread || !start_routine)
        return EINVAL;

    reap_detached_stacks();

    if (__atomic_load_n(&__libc_multithreaded, __ATOMIC_ACQUIRE) == 0) {
        install_main_tls(1);
        os01_tcb_t *main_tcb = g_main_tcb_ptr;
        if (main_tcb->tid == 0)
            main_tcb->tid = (int)syscall(SYS_gettid, 0, 0, 0);
        main_tcb->self  = main_tcb;
        main_tcb->magic = OS01_TCB_MAGIC;
        __atomic_store_n(&__libc_multithreaded, 1, __ATOMIC_RELEASE);
    }

    size_t stack_size = PTHREAD_DEFAULT_STACK_SIZE;
    int detachstate   = PTHREAD_CREATE_JOINABLE;
    if (attr) {
        if (attr->detachstate != PTHREAD_CREATE_JOINABLE &&
            attr->detachstate != PTHREAD_CREATE_DETACHED)
            return EINVAL;
        detachstate = attr->detachstate;
        if (attr->stacksize != 0) {
            if (attr->stacksize < PTHREAD_MIN_STACK_SIZE)
                return EINVAL;
            stack_size = attr->stacksize;
        }
    }

    int use_rtld_tls = 0;
    size_t tls_reserve = 0;
    if (__os01_rtld_is_registered()) {
        size_t tls_bytes = 0;
        size_t tls_align = 16;
        __os01_rtld_tls_layout(&tls_bytes, &tls_align);
        if (tls_bytes > 0) {
            if (tls_align < 16)
                tls_align = 16;
            tls_reserve = (tls_bytes + tls_align + 15u) & ~(size_t)15u;
            use_rtld_tls = 1;
        }
    }

    stack_size = (stack_size + 4095u) & ~(size_t)4095u;
    size_t usable_size = (stack_size + tls_reserve + 4095u) & ~(size_t)4095u;
    size_t total_size = usable_size + PTHREAD_GUARD_SIZE;

    void *base = mmap(NULL, total_size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED)
        return EAGAIN;

    (void)mprotect(base, PTHREAD_GUARD_SIZE, PROT_NONE);

    uintptr_t region_end = (uintptr_t)base + total_size;
    os01_tcb_t *tcb = NULL;
    void *tp = NULL;
    uintptr_t stack_top = 0;

    if (use_rtld_tls) {
        uintptr_t block_base = (region_end - tls_reserve) & ~(uintptr_t)15u;
        size_t block_size = (size_t)(region_end - block_base);
        void *tcb_out = NULL;
        void *tp_out = NULL;
        if (__os01_rtld_tls_init_thread((void *)block_base, block_size,
                                        &tcb_out, &tp_out) != 0 ||
            !tcb_out || !tp_out) {
            (void)munmap(base, total_size);
            return ENOMEM;
        }
        tcb = (os01_tcb_t *)tcb_out;
        tp = tp_out;
        stack_top = block_base & ~(uintptr_t)15u;
    } else {
        size_t tail_pad = 0;
#if defined(__aarch64__)
        tail_pad = 16u;
#endif
        uintptr_t tcb_addr = (region_end - sizeof(os01_tcb_t) - tail_pad) & ~(uintptr_t)15u;
        stack_top = tcb_addr & ~(uintptr_t)15u;
        tcb = (os01_tcb_t *)tcb_addr;
        memset(tcb, 0, sizeof(*tcb) + tail_pad);
        tp = libc_arch_tcb_to_tp(tcb);
    }

    tcb->self          = tcb;
    tcb->magic         = OS01_TCB_MAGIC;
    tcb->exited_futex  = 1;
    tcb->state         = (detachstate == PTHREAD_CREATE_DETACHED)
                             ? OS01_TCB_STATE_DETACHED
                             : OS01_TCB_STATE_JOINABLE;
    tcb->is_main       = 0;
    tcb->start_routine = start_routine;
    tcb->start_arg     = arg;
    tcb->stack_base    = base;
    tcb->stack_size    = total_size;

    struct os01_thread_create_args kargs;
    kargs.entry           = (uint64_t)(uintptr_t)__pthread_entry_stub;
    kargs.stack_top       = (uint64_t)stack_top;
    kargs.arg             = (uint64_t)(uintptr_t)tcb;
    kargs.tls_base        = (uint64_t)(uintptr_t)tp;
    kargs.clear_child_tid = (uint64_t)(uintptr_t)&tcb->exited_futex;
    kargs.flags           = 0;

    int64_t rc = os01_thread_create(&kargs);
    if (rc < 0) {
        if (use_rtld_tls)
            __os01_rtld_tls_fini_thread(tcb);
        (void)munmap(base, total_size);
        return (int)(-rc);
    }

    *thread = tcb;
    return 0;
}

__attribute__((noreturn))
void pthread_exit(void *retval)
{
    os01_tcb_t *tcb = __libc_tcb_current();
    tcb->retval = retval;
    __pthread_tsd_run_destructors(tcb);

    if (!tcb->is_main) {
        int expected = OS01_TCB_STATE_JOINABLE;
        if (!__atomic_compare_exchange_n(&tcb->state, &expected,
                                         OS01_TCB_STATE_EXITED_JOINABLE,
                                         0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (expected == OS01_TCB_STATE_DETACHED)
                enqueue_detached_reap(tcb);
            /* If JOINING, the joiner owns munmap after exited_futex -> 0. */
        }
    }

    os01_thread_exit(0);
}

int pthread_join(pthread_t thread, void **retval)
{
    if (!thread)
        return EINVAL;
    os01_tcb_t *self = __libc_tcb_current();
    if (thread == self)
        return EDEADLK;
    if (thread->is_main)
        return EINVAL;

    int st = __atomic_load_n(&thread->state, __ATOMIC_ACQUIRE);
    for (;;) {
        if (st == OS01_TCB_STATE_DETACHED || st == OS01_TCB_STATE_JOINING)
            return EINVAL;
        if (__atomic_compare_exchange_n(&thread->state, &st,
                                        OS01_TCB_STATE_JOINING,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            break;
    }

    while (__atomic_load_n(&thread->exited_futex, __ATOMIC_ACQUIRE) != 0) {
        (void)futex(&thread->exited_futex, FUTEX_WAIT, 1);
    }

    if (retval)
        *retval = thread->retval;

    void  *base = thread->stack_base;
    size_t sz   = thread->stack_size;
    __os01_rtld_tls_fini_thread(thread);
    if (base && sz)
        (void)munmap(base, sz);

    reap_detached_stacks();
    return 0;
}

int pthread_detach(pthread_t thread)
{
    if (!thread || thread->is_main)
        return EINVAL;

    int st = __atomic_load_n(&thread->state, __ATOMIC_ACQUIRE);
    for (;;) {
        if (st == OS01_TCB_STATE_DETACHED || st == OS01_TCB_STATE_JOINING)
            return EINVAL;
        if (st == OS01_TCB_STATE_EXITED_JOINABLE) {
            if (__atomic_compare_exchange_n(&thread->state, &st,
                                            OS01_TCB_STATE_DETACHED,
                                            0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                enqueue_detached_reap(thread);
                reap_detached_stacks();
                return 0;
            }
            continue;
        }
        if (__atomic_compare_exchange_n(&thread->state, &st,
                                        OS01_TCB_STATE_DETACHED,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return 0;
    }
}

pthread_t pthread_self(void)
{
    return __libc_tcb_current();
}

int pthread_equal(pthread_t t1, pthread_t t2)
{
    return t1 == t2 ? 1 : 0;
}

int pthread_attr_init(pthread_attr_t *attr)
{
    if (!attr)
        return EINVAL;
    attr->stacksize   = PTHREAD_DEFAULT_STACK_SIZE;
    attr->detachstate = PTHREAD_CREATE_JOINABLE;
    return 0;
}

int pthread_attr_destroy(pthread_attr_t *attr)
{
    if (!attr)
        return EINVAL;
    return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t *attr, int detachstate)
{
    if (!attr)
        return EINVAL;
    if (detachstate != PTHREAD_CREATE_JOINABLE &&
        detachstate != PTHREAD_CREATE_DETACHED)
        return EINVAL;
    attr->detachstate = detachstate;
    return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t *attr, int *detachstate)
{
    if (!attr || !detachstate)
        return EINVAL;
    *detachstate = attr->detachstate;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t *attr, size_t stacksize)
{
    if (!attr || stacksize < PTHREAD_MIN_STACK_SIZE)
        return EINVAL;
    attr->stacksize = stacksize;
    return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t *attr, size_t *stacksize)
{
    if (!attr || !stacksize)
        return EINVAL;
    *stacksize = attr->stacksize;
    return 0;
}

#endif /* !__is_libk */
