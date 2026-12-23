#include <stdint.h>
#include <stddef.h>

/* Linux x86_64 syscall numbers */
#define LNR_read             0
#define LNR_write            1
#define LNR_close            3
#define LNR_mmap             9
#define LNR_munmap           11
#define LNR_brk              12
#define LNR_writev           20
#define LNR_pipe             22
#define LNR_mremap           25
#define LNR_getpid           39
#define LNR_uname            63
#define LNR_fcntl            72
#define LNR_creat            85
#define LNR_getuid           102
#define LNR_getgid           104
#define LNR_geteuid          107
#define LNR_getegid          108
#define LNR_futex            202
#define LNR_set_tid_address  218
#define LNR_clock_gettime    228
#define LNR_exit_group       231
#define LNR_getrandom        318
#define LNR_rseq             334

/* Linux x86_64 constants */
#define L_EAGAIN             11
#define L_ENOSYS             38
#define L_PROT_READ          1
#define L_PROT_WRITE         2
#define L_MAP_PRIVATE        0x02
#define L_MAP_ANONYMOUS      0x20
#define L_F_GETFD            1
#define L_FUTEX_WAIT_PRIVATE 0x80
#define L_FUTEX_WAKE_PRIVATE 0x81
#define L_FUTEX_FD           2
#define L_CLOCK_MONOTONIC    1

struct linux_iovec {
    const void *iov_base;
    size_t      iov_len;
};

struct linux_utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

struct linux_timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

static inline int64_t lsys0(uint64_t nr)
{
    int64_t ret;
    __asm__ volatile(
        "syscall"
        : "=a"(ret)
        : "a"(nr)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline int64_t lsys1(uint64_t nr, uint64_t a1)
{
    int64_t ret;
    __asm__ volatile(
        "syscall"
        : "=a"(ret)
        : "a"(nr), "D"(a1)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline int64_t lsys2(uint64_t nr, uint64_t a1, uint64_t a2)
{
    int64_t ret;
    __asm__ volatile(
        "syscall"
        : "=a"(ret)
        : "a"(nr), "D"(a1), "S"(a2)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline int64_t lsys3(uint64_t nr, uint64_t a1, uint64_t a2, uint64_t a3)
{
    int64_t ret;
    __asm__ volatile(
        "syscall"
        : "=a"(ret)
        : "a"(nr), "D"(a1), "S"(a2), "d"(a3)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline int64_t lsys4(uint64_t nr, uint64_t a1, uint64_t a2,
                            uint64_t a3, uint64_t a4)
{
    int64_t ret;
    register uint64_t r10 __asm__("r10") = a4;
    __asm__ volatile(
        "syscall"
        : "=a"(ret)
        : "a"(nr), "D"(a1), "S"(a2), "d"(a3), "r"(r10)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline int64_t lsys6(uint64_t nr, uint64_t a1, uint64_t a2,
                            uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    int64_t ret;
    register uint64_t r10 __asm__("r10") = a4;
    register uint64_t r8  __asm__("r8")  = a5;
    register uint64_t r9  __asm__("r9")  = a6;
    __asm__ volatile(
        "syscall"
        : "=a"(ret)
        : "a"(nr), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8), "r"(r9)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a != *b)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

int64_t linux_smoke_main(void)
{
    /* 1. write(1, ...) and writev(1, ...) */
    static const char msg_write[] = "LINUX_SMOKE_WRITE\n";
    if (lsys3(LNR_write, 1, (uint64_t)(uintptr_t)msg_write, sizeof(msg_write) - 1) !=
        (int64_t)(sizeof(msg_write) - 1))
        return 1;

    static const char msg_v1[] = "LINUX_SMOKE_";
    static const char msg_v2[] = "WRITEV\n";
    struct linux_iovec iov[2] = {
        { msg_v1, sizeof(msg_v1) - 1 },
        { msg_v2, sizeof(msg_v2) - 1 },
    };
    if (lsys3(LNR_writev, 1, (uint64_t)(uintptr_t)iov, 2) !=
        (int64_t)(sizeof(msg_v1) - 1 + sizeof(msg_v2) - 1))
        return 2;

    /* 2. getpid / getuid / getgid / geteuid / getegid / set_tid_address */
    int64_t pid = lsys0(LNR_getpid);
    if (pid <= 0)
        return 3;
    if (lsys0(LNR_getuid) != 0 || lsys0(LNR_getgid) != 0 ||
        lsys0(LNR_geteuid) != 0 || lsys0(LNR_getegid) != 0)
        return 4;
    int tid_val = 0;
    if (lsys1(LNR_set_tid_address, (uint64_t)(uintptr_t)&tid_val) != pid)
        return 5;

    /* 3. uname (390-byte Linux utsname) */
    struct linux_utsname uts;
    for (size_t i = 0; i < sizeof(uts); i++)
        ((volatile char *)&uts)[i] = 0;
    if (lsys1(LNR_uname, (uint64_t)(uintptr_t)&uts) != 0)
        return 6;
    if (!str_eq(uts.sysname, "Linux") ||
        !str_eq(uts.release, "5.15.0") ||
        !str_eq(uts.machine, "x86_64") ||
        !str_eq(uts.domainname, "(none)"))
        return 7;

    /* 4. brk(0) and anonymous mmap / read-write / munmap */
    if (lsys1(LNR_brk, 0) <= 0)
        return 8;
    int64_t map_ret = lsys6(LNR_mmap, 0, 4096,
                            L_PROT_READ | L_PROT_WRITE,
                            L_MAP_PRIVATE | L_MAP_ANONYMOUS,
                            (uint64_t)-1, 0);
    if (map_ret < 0 && map_ret >= -4095)
        return 9;
    volatile uint8_t *page = (volatile uint8_t *)(uintptr_t)map_ret;
    page[0] = 0x5A;
    page[4095] = 0xA5;
    if (page[0] != 0x5A || page[4095] != 0xA5)
        return 10;
    if (lsys2(LNR_munmap, (uint64_t)(uintptr_t)page, 4096) != 0)
        return 11;

    /* 5. pipe + write/read loopback + fcntl(F_GETFD) + close */
    int fds[2] = { -1, -1 };
    if (lsys1(LNR_pipe, (uint64_t)(uintptr_t)fds) != 0)
        return 12;
    static const char ping[4] = { 'P', 'I', 'N', 'G' };
    char pong[4] = { 0, 0, 0, 0 };
    if (lsys3(LNR_write, (uint64_t)fds[1], (uint64_t)(uintptr_t)ping, 4) != 4)
        return 13;
    if (lsys3(LNR_read, (uint64_t)fds[0], (uint64_t)(uintptr_t)pong, 4) != 4)
        return 14;
    if (pong[0] != 'P' || pong[1] != 'I' || pong[2] != 'N' || pong[3] != 'G')
        return 15;
    if (lsys3(LNR_fcntl, (uint64_t)fds[0], L_F_GETFD, 0) < 0)
        return 16;
    if (lsys1(LNR_close, (uint64_t)fds[0]) != 0 ||
        lsys1(LNR_close, (uint64_t)fds[1]) != 0)
        return 17;

    /* 6. futex: WAIT mismatch -> -EAGAIN, WAKE -> 0, FUTEX_FD -> -ENOSYS */
    int uaddr = 42;
    if (lsys4(LNR_futex, (uint64_t)(uintptr_t)&uaddr, L_FUTEX_WAIT_PRIVATE, 99, 0) != -L_EAGAIN)
        return 18;
    if (lsys4(LNR_futex, (uint64_t)(uintptr_t)&uaddr, L_FUTEX_WAKE_PRIVATE, 1, 0) != 0)
        return 19;
    if (lsys4(LNR_futex, (uint64_t)(uintptr_t)&uaddr, L_FUTEX_FD, 0, 0) != -L_ENOSYS)
        return 20;

    /* 7. clock_gettime(CLOCK_MONOTONIC) & getrandom */
    struct linux_timespec ts = { -1, -1 };
    if (lsys2(LNR_clock_gettime, L_CLOCK_MONOTONIC, (uint64_t)(uintptr_t)&ts) != 0)
        return 21;
    uint64_t rnd = 0;
    if (lsys3(LNR_getrandom, (uint64_t)(uintptr_t)&rnd, sizeof(rnd), 0) != (int64_t)sizeof(rnd))
        return 22;

    /* 8. Unsupported / unmapped syscalls must return -ENOSYS (-38) */
    if (lsys0(LNR_mremap) != -L_ENOSYS ||
        lsys0(LNR_creat) != -L_ENOSYS ||
        lsys0(LNR_rseq) != -L_ENOSYS)
        return 23;

    /* 9. Final marker line & clean exit_group(0) */
    static const char msg_ok[] = "LINUX_SMOKE_OK\n";
    if (lsys3(LNR_write, 1, (uint64_t)(uintptr_t)msg_ok, sizeof(msg_ok) - 1) !=
        (int64_t)(sizeof(msg_ok) - 1))
        return 24;

    return 0;
}
