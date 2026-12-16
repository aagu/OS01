#if !defined(__is_libk)

#include <pthread.h>
#include <pthread/tcb.h>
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

#if defined(__x86_64__)
#define OS01_ARCH_SET_FS 0x1002ULL
#define OS01_ARCH_GET_FS 0x1003ULL
#endif

static os01_tcb_t g_main_tcb = {
    .self         = &g_main_tcb,
    .magic        = OS01_TCB_MAGIC,
    .tid          = 0,
    .exited_futex = 1,
    .errno_val    = 0,
    .state        = OS01_TCB_STATE_JOINABLE,
    .is_main      = 1,
};

int __libc_multithreaded = 0;

static pthread_mutex_t g_reap_lock = PTHREAD_MUTEX_INITIALIZER;
static os01_tcb_t     *g_reap_head = NULL;

static void install_main_tls(int force)
{
#if defined(__x86_64__)
    if (!force) {
        uint64_t cur_fs = 0;
        if (syscall2(SYS_arch_prctl, OS01_ARCH_GET_FS,
                     (uint64_t)(uintptr_t)&cur_fs) == 0 && cur_fs != 0)
            return;
    }
    (void)syscall2(SYS_arch_prctl, OS01_ARCH_SET_FS,
                   (uint64_t)(uintptr_t)&g_main_tcb);
#elif defined(__aarch64__)
    if (!force) {
        uint64_t cur_tp = 0;
        __asm__ __volatile__("mrs %0, tpidr_el0" : "=r"(cur_tp));
        if (cur_tp != 0)
            return;
    }
    __asm__ __volatile__("msr tpidr_el0, %0"
                         :: "r"((uint64_t)(uintptr_t)&g_main_tcb)
                         : "memory");
#else
    (void)force;
#endif
}

void __libc_tcb_init_main(void)
{
    g_main_tcb.self         = &g_main_tcb;
    g_main_tcb.magic        = OS01_TCB_MAGIC;
    g_main_tcb.tid          = (int)syscall(SYS_gettid, 0, 0, 0);
    g_main_tcb.exited_futex = 1;
    g_main_tcb.is_main      = 1;
    install_main_tls(0);
}

os01_tcb_t *__libc_tcb_current(void)
{
    if (__atomic_load_n(&__libc_multithreaded, __ATOMIC_ACQUIRE) == 0)
        return &g_main_tcb;

    os01_tcb_t *tcb = NULL;
#if defined(__x86_64__)
    __asm__ __volatile__("movq %%fs:0, %0" : "=r"(tcb));
#elif defined(__aarch64__)
    __asm__ __volatile__("mrs %0, tpidr_el0" : "=r"(tcb));
#endif
    if (tcb && tcb->magic == OS01_TCB_MAGIC)
        return tcb;
    return &g_main_tcb;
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

__attribute__((naked, noreturn))
static void __pthread_entry_stub(void)
{
#if defined(__x86_64__)
    __asm__ __volatile__(
        "xorq %%rbp, %%rbp\n\t"
        "call __pthread_start\n\t"
        "ud2\n\t"
        ::: "memory"
    );
#elif defined(__aarch64__)
    __asm__ __volatile__(
        "mov x29, #0\n\t"
        "mov x30, #0\n\t"
        "b __pthread_start\n\t"
        ::: "memory"
    );
#else
    for (;;) {
    }
#endif
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start_routine)(void *), void *arg)
{
    if (!thread || !start_routine)
        return EINVAL;

    reap_detached_stacks();

    if (__atomic_load_n(&__libc_multithreaded, __ATOMIC_ACQUIRE) == 0) {
        if (g_main_tcb.tid == 0)
            g_main_tcb.tid = (int)syscall(SYS_gettid, 0, 0, 0);
        g_main_tcb.self  = &g_main_tcb;
        g_main_tcb.magic = OS01_TCB_MAGIC;
        install_main_tls(1);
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

    stack_size = (stack_size + 4095u) & ~(size_t)4095u;
    size_t total_size = stack_size + PTHREAD_GUARD_SIZE;

    void *base = mmap(NULL, total_size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED)
        return EAGAIN;

    (void)mprotect(base, PTHREAD_GUARD_SIZE, PROT_NONE);

    uintptr_t region_end = (uintptr_t)base + total_size;
    uintptr_t tcb_addr   = (region_end - sizeof(os01_tcb_t)) & ~(uintptr_t)15u;
    uintptr_t stack_top  = tcb_addr & ~(uintptr_t)15u;

    os01_tcb_t *tcb = (os01_tcb_t *)tcb_addr;
    memset(tcb, 0, sizeof(*tcb));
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
    kargs.tls_base        = (uint64_t)(uintptr_t)tcb;
    kargs.clear_child_tid = (uint64_t)(uintptr_t)&tcb->exited_futex;
    kargs.flags           = 0;

    int64_t rc = os01_thread_create(&kargs);
    if (rc < 0) {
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
