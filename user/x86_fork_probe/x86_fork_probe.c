#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PAGE_4K 4096ULL
#define PAGE_2M (2ULL * 1024ULL * 1024ULL)

#define PROBE_META_MAGIC 0x58383646U /* 'X86F' */
#define ELF_DATA_MAGIC   0x1122334455667788ULL
#define PROT_NONE_MAGIC  0xCAFEBABE12345678ULL

#define PATH_META         "/tmp/x86_fork_meta"
#define PATH_READY        "/tmp/x86_fork_ready"
#define PATH_GO           "/tmp/x86_fork_go"
#define PATH_PARENT_READY "/tmp/x86_fork_parent_ready"
#define PATH_CHILD_READY  "/tmp/x86_fork_child_ready"
#define PATH_TRUNC_DONE   "/tmp/x86_fork_trunc_done"
#define PATH_DONE         "/tmp/x86_fork_done"
#define PATH_DETAIL       "/tmp/x86_fork_detail"
#define PATH_DETAIL_CHILD "/tmp/x86_fork_detail_child"
#define PATH_SHARED_RB    "/tmp/x86_fork_shared_rb"
#define PATH_TRUNC_FILE   "/tmp/x86_fork_trunc_file"

struct x86_fork_probe_meta {
    uint32_t magic;
    int32_t  pid;
    uint64_t stack_va;
    uint64_t elf_data_va;
    uint64_t prot_none_va;
    uint64_t fb_va;
    uint64_t shared_va0;
    uint64_t shared_va1;
    uint64_t existing_cow_va0;
    uint64_t existing_cow_va1;
    uint64_t first_cow_va0;
    uint64_t first_cow_va1;
};

static volatile uint64_t g_elf_data_word = ELF_DATA_MAGIC;

static uint64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void sleep_1ms(void)
{
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 1000000L };
    nanosleep(&ts, NULL);
}

static int touch_file(const char *path, const void *buf, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    if (buf && len > 0) {
        ssize_t n = write(fd, buf, len);
        if (n != (ssize_t)len) {
            close(fd);
            return -1;
        }
    }
    close(fd);
    return 0;
}

/* The probe runs with no console attached: the kernel spawns it with
 * PF_KERNEL_WAIT, so its stdout never reaches the serial log.  The
 * detail of a failed invariant therefore travels through the VFS: the
 * parent writes PATH_DETAIL, the child PATH_DETAIL_CHILD, and the
 * kernel selftest prints whatever it finds there. */
#define DETAIL_MAX 512
static char g_detail[DETAIL_MAX];
static size_t g_detail_len;

static void detail_add(const char *fmt, ...)
{
    va_list ap;
    if (g_detail_len + 1 >= DETAIL_MAX)
        return;
    va_start(ap, fmt);
    vsnprintf(g_detail + g_detail_len, DETAIL_MAX - g_detail_len, fmt, ap);
    va_end(ap);
    g_detail_len = strlen(g_detail);
    if (g_detail_len >= DETAIL_MAX)
        g_detail_len = DETAIL_MAX - 1;
}

static void write_detail(const char *path)
{
    if (g_detail_len == 0)
        return;
    (void)touch_file(path, g_detail, g_detail_len);
}

static int wait_for_file(const char *path, uint64_t timeout_ms)
{
    uint64_t start = now_ms();
    for (;;) {
        int fd = open(path, O_RDONLY);
        if (fd >= 0) {
            close(fd);
            return 0;
        }
        if (now_ms() - start >= timeout_ms)
            return -1;
        sleep_1ms();
    }
}

static void write_done(int ok)
{
    uint8_t v = ok ? 1 : 0;
    write_detail(PATH_DETAIL);
    (void)touch_file(PATH_DONE, &v, sizeof(v));
    /* Read the DONE byte back at once and publish the value together with
     * the file identity: it separates "the probe never wrote it" from
     * "the reader saw a different file" -- the two cases look identical
     * from the kernel side, which only gets a single byte. */
    uint8_t rb = 0xAA;
    int rn = -1;
    uint64_t ino = 0;
    int fd = open(PATH_DONE, O_RDONLY);
    if (fd >= 0) {
        rn = (int)read(fd, &rb, 1);
        struct stat st;
        if (fstat(fd, &st) == 0)
            ino = (uint64_t)st.st_ino;
        close(fd);
    }
    detail_add(" done_v=%d rb=%d rn=%d ino=0x%llx",
               (int)v, (int)rb, rn, (unsigned long long)ino);
    write_detail(PATH_DETAIL);
}

static int run_rollback_scenario(const char *mode)
{
    int is_success = (strcmp(mode, "success") == 0);
    int expected_errno = 0;
    if (strcmp(mode, "clone_a") == 0) {
        expected_errno = ENOMEM;
    } else if (strcmp(mode, "existing_cow") == 0) {
        expected_errno = EOVERFLOW;
    } else if (strcmp(mode, "publish_b") == 0 ||
               strcmp(mode, "first_cow") == 0) {
        expected_errno = EINVAL;
    } else if (!is_success) {
        return 1;
    }

    volatile uint64_t stack_probe = 0x123456789ABCDEF0ULL;
    uint64_t stack_va = ((uint64_t)(uintptr_t)&stack_probe) & ~(PAGE_2M - 1ULL);
    uint64_t elf_data_va = ((uint64_t)(uintptr_t)&g_elf_data_word) & ~(PAGE_4K - 1ULL);

    void *prot_none_p = mmap(NULL, PAGE_4K, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (prot_none_p == MAP_FAILED)
        return 1;
    *(volatile uint64_t *)prot_none_p = PROT_NONE_MAGIC;
    if (mprotect(prot_none_p, PAGE_4K, PROT_NONE) != 0)
        return 1;

    int fb_fd = open("/dev/fb", O_RDONLY);
    if (fb_fd < 0)
        return 1;
    void *fb_p = mmap(NULL, PAGE_4K, PROT_READ, MAP_SHARED, fb_fd, 0);
    close(fb_fd);
    if (fb_p == MAP_FAILED)
        return 1;
    uint64_t fb_va = (uint64_t)(uintptr_t)fb_p;

    int sfd = open(PATH_SHARED_RB, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (sfd < 0 || ftruncate(sfd, 2 * PAGE_4K) != 0)
        return 1;
    void *shared_p = mmap(NULL, 2 * PAGE_4K, PROT_READ | PROT_WRITE,
                          MAP_SHARED, sfd, 0);
    close(sfd);
    if (shared_p == MAP_FAILED)
        return 1;
    *(volatile uint64_t *)shared_p = 0xAA00000000000001ULL;
    *(volatile uint64_t *)((char *)shared_p + PAGE_4K) = 0xAA00000000000002ULL;

    void *existing_p = mmap(NULL, 2 * PAGE_4K, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (existing_p == MAP_FAILED)
        return 1;
    *(volatile uint64_t *)existing_p = 0xEC00000000000001ULL;
    *(volatile uint64_t *)((char *)existing_p + PAGE_4K) = 0xEC00000000000002ULL;

    /* Warm-up fork turns existing_p[0..1] into PAGE_COW in the parent. */
    pid_t warm = fork();
    if (warm < 0)
        return 1;
    if (warm == 0)
        _exit(0);
    int wstatus = 0;
    if (waitpid(warm, &wstatus, 0) != warm)
        return 1;

    void *first_p = mmap(NULL, 2 * PAGE_4K, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (first_p == MAP_FAILED)
        return 1;
    *(volatile uint64_t *)first_p = 0xFC00000000000001ULL;
    *(volatile uint64_t *)((char *)first_p + PAGE_4K) = 0xFC00000000000002ULL;

    pid_t parent_pid = getpid();
    struct x86_fork_probe_meta meta = {
        .magic = PROBE_META_MAGIC,
        .pid = parent_pid,
        .stack_va = stack_va,
        .elf_data_va = elf_data_va,
        .prot_none_va = (uint64_t)(uintptr_t)prot_none_p,
        .fb_va = fb_va,
        .shared_va0 = (uint64_t)(uintptr_t)shared_p,
        .shared_va1 = (uint64_t)(uintptr_t)shared_p + PAGE_4K,
        .existing_cow_va0 = (uint64_t)(uintptr_t)existing_p,
        .existing_cow_va1 = (uint64_t)(uintptr_t)existing_p + PAGE_4K,
        .first_cow_va0 = (uint64_t)(uintptr_t)first_p,
        .first_cow_va1 = (uint64_t)(uintptr_t)first_p + PAGE_4K,
    };

    if (touch_file(PATH_META, &meta, sizeof(meta)) != 0 ||
        touch_file(PATH_READY, "1", 1) != 0)
        return 1;

    if (wait_for_file(PATH_GO, 5000) != 0)
        return 1;

    errno = 0;
    pid_t pid = fork();
    if (is_success) {
        if (pid < 0) {
            detail_add("fork() failed: errno=%d", errno);
            write_done(0);
            return 1;
        }
        if (pid == 0) {
            detail_add("child: mode=%s parent_pid=%d", mode, (int)parent_pid);
            if (getpid() == parent_pid) {
                detail_add("child: getpid() returned the parent pid");
                write_detail(PATH_DETAIL_CHILD);
                _exit(2);
            }
            g_elf_data_word = 0xDEADBEEFDEADBEEFULL;
            if (mprotect(prot_none_p, PAGE_4K, PROT_READ | PROT_WRITE) != 0) {
                detail_add("child: mprotect(PROT_NONE -> RW) failed");
                write_detail(PATH_DETAIL_CHILD);
                _exit(3);
            }
            if (*(volatile uint64_t *)prot_none_p != PROT_NONE_MAGIC) {
                detail_add("child: prot_none copy lost its content "
                           "(got=0x%llx want=0x%llx)",
                           (unsigned long long)*(volatile uint64_t *)prot_none_p,
                           (unsigned long long)PROT_NONE_MAGIC);
                write_detail(PATH_DETAIL_CHILD);
                _exit(4);
            }
            *(volatile uint64_t *)prot_none_p = 0x9999999999999999ULL;
            stack_probe = 0x5555555555555555ULL;
            *(volatile uint64_t *)first_p = 0xFC11111111111111ULL;
            *(volatile uint64_t *)existing_p = 0xEC11111111111111ULL;
            detail_add("child: ok=1");
            write_detail(PATH_DETAIL_CHILD);
            _exit(0);
        }
        int status = 0;
        pid_t waited = waitpid(pid, &status, 0);
        if (waited != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            detail_add("child failed: waited=%d exited=%d code=%d signal=%d status=0x%x",
                   (int)waited, WIFEXITED(status),
                   WIFEXITED(status) ? WEXITSTATUS(status) : -1,
                   WIFSIGNALED(status) ? WTERMSIG(status) : 0,
                   (unsigned)status);
            write_done(0);
            return 1;
        }
        /* Each parent-side observation is reported on its own: the CI
         * gate only sees the single DONE byte, and "u_ok=0" alone does
         * not say WHICH invariant the fork broke.  The observations are
         * published UNCONDITIONALLY (pass or fail): a detail file that
         * only exists on failure cannot distinguish "no check ran" from
         * "the check failed silently", and that ambiguity is what made
         * the 65-CPU CI flake unreadable. */
        int ok = 1;
        uint64_t elf_val = g_elf_data_word;
        uint64_t stack_val = stack_probe;
        uint64_t pnone_val = 0;
        uint64_t first_val = *(volatile uint64_t *)first_p;
        uint64_t exist_val = *(volatile uint64_t *)existing_p;
        int pnone_readable = 0;
        if (elf_val != ELF_DATA_MAGIC) {
            ok = 0;
            detail_add("elf_data leaked: got=0x%llx want=0x%llx",
                   (unsigned long long)elf_val,
                   (unsigned long long)ELF_DATA_MAGIC);
        }
        if (stack_val != 0x123456789ABCDEF0ULL) {
            ok = 0;
            detail_add("stack leaked: got=0x%llx want=0x123456789abcdef0",
                   (unsigned long long)stack_val);
        }
        if (mprotect(prot_none_p, PAGE_4K, PROT_READ | PROT_WRITE) != 0) {
            ok = 0;
            detail_add("prot_none mprotect(PROT_NONE -> RW) failed");
        } else {
            pnone_readable = 1;
            pnone_val = *(volatile uint64_t *)prot_none_p;
            if (pnone_val != PROT_NONE_MAGIC) {
                ok = 0;
                detail_add("prot_none content lost: got=0x%llx want=0x%llx",
                       (unsigned long long)pnone_val,
                       (unsigned long long)PROT_NONE_MAGIC);
            }
        }
        if (first_val != 0xFC00000000000001ULL) {
            ok = 0;
            detail_add("first_cow leaked: got=0x%llx want=0xfc00000000000001",
                   (unsigned long long)first_val);
        }
        if (exist_val != 0xEC00000000000001ULL) {
            ok = 0;
            detail_add("existing_cow leaked: got=0x%llx want=0xec00000000000001",
                   (unsigned long long)exist_val);
        }
        detail_add("parent: mode=%s ok=%d fork=%d", mode, ok, (int)pid);
        detail_add(" elf=0x%llx/0x%llx",
               (unsigned long long)elf_val,
               (unsigned long long)ELF_DATA_MAGIC);
        detail_add(" stack=0x%llx/0x123456789abcdef0",
               (unsigned long long)stack_val);
        detail_add(" pnone=%s0x%llx/0x%llx",
               pnone_readable ? "" : "unreadable:",
               (unsigned long long)pnone_val,
               (unsigned long long)PROT_NONE_MAGIC);
        detail_add(" first=0x%llx/0xfc00000000000001",
               (unsigned long long)first_val);
        detail_add(" exist=0x%llx/0xec00000000000001",
               (unsigned long long)exist_val);
        write_done(ok);
        return ok ? 0 : 1;
    }

    /* Fault-injection scenarios: fork() must fail with expected_errno. */
    if (pid == 0)
        _exit(2);
    if (pid > 0) {
        int status = 0;
        (void)waitpid(pid, &status, 0);
        write_done(0);
        return 1;
    }

    int ok = (pid == -expected_errno) ||
             (pid == -1 && errno == expected_errno);
    if (g_elf_data_word != ELF_DATA_MAGIC)
        ok = 0;
    if (*(volatile uint64_t *)first_p != 0xFC00000000000001ULL ||
        *(volatile uint64_t *)((char *)first_p + PAGE_4K) != 0xFC00000000000002ULL)
        ok = 0;
    *(volatile uint64_t *)first_p = 0xFC22222222222222ULL;
    *(volatile uint64_t *)((char *)first_p + PAGE_4K) = 0xFC33333333333333ULL;
    if (*(volatile uint64_t *)first_p != 0xFC22222222222222ULL ||
        *(volatile uint64_t *)((char *)first_p + PAGE_4K) != 0xFC33333333333333ULL)
        ok = 0;

    if (*(volatile uint64_t *)existing_p != 0xEC00000000000001ULL ||
        *(volatile uint64_t *)((char *)existing_p + PAGE_4K) != 0xEC00000000000002ULL)
        ok = 0;
    *(volatile uint64_t *)existing_p = 0xEC22222222222222ULL;
    if (*(volatile uint64_t *)existing_p != 0xEC22222222222222ULL)
        ok = 0;

    if (mprotect(prot_none_p, PAGE_4K, PROT_READ | PROT_WRITE) != 0 ||
        *(volatile uint64_t *)prot_none_p != PROT_NONE_MAGIC)
        ok = 0;

    write_done(ok);
    return ok ? 0 : 1;
}

static int run_truncate_scenario(const char *mode)
{
    int publish_first = (strcmp(mode, "publish_first") == 0);
    int snapshot_present = (strcmp(mode, "snapshot_first_present") == 0);
    int snapshot_stash = (strcmp(mode, "snapshot_first_stash") == 0);
    int use_barriers = publish_first || snapshot_present || snapshot_stash;
    if (!use_barriers && strcmp(mode, "trunc_first") != 0)
        return 1;

    int fd = open(PATH_TRUNC_FILE, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, 2 * PAGE_4K) != 0)
        return 1;
    void *shared_p = mmap(NULL, 2 * PAGE_4K, PROT_READ | PROT_WRITE,
                          MAP_SHARED, fd, 0);
    close(fd);
    if (shared_p == MAP_FAILED)
        return 1;

    volatile uint64_t *va0 = (volatile uint64_t *)shared_p;
    volatile uint64_t *va1 = (volatile uint64_t *)((char *)shared_p + PAGE_4K);
    *va0 = 0x1111111111111111ULL;
    *va1 = 0x2222222222222222ULL;
    if (snapshot_stash && mprotect((void *)va1, PAGE_4K, PROT_NONE) != 0)
        return 1;

    struct x86_fork_probe_meta meta = {
        .magic = PROBE_META_MAGIC,
        .pid = getpid(),
        .shared_va0 = (uint64_t)(uintptr_t)va0,
        .shared_va1 = (uint64_t)(uintptr_t)va1,
    };

    if (touch_file(PATH_META, &meta, sizeof(meta)) != 0 ||
        touch_file(PATH_READY, "1", 1) != 0)
        return 1;

    if (wait_for_file(PATH_GO, 5000) != 0)
        return 1;

    pid_t pid = fork();
    if (pid < 0) {
        write_done(0);
        return 1;
    }

    if (!use_barriers) {
        if (pid == 0) {
            detail_add("child: mode=%s va0=0x%llx", mode,
                   (unsigned long long)*va0);
            if (wait_for_file(PATH_TRUNC_DONE, 5000) != 0)
                _exit(3);
            if (*va0 != 0x1111111111111111ULL)
                _exit(2);
            *va0 = 0xAAAABBBBCCCCDDDDULL;
            detail_add("child: wrote va0=0x%llx",
                   (unsigned long long)*va0);
            write_detail(PATH_DETAIL_CHILD);
            _exit(0);
        }
        int status = 0;
        if (waitpid(pid, &status, 0) != pid ||
            !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            detail_add("trunc parent: child failed waited=%d exited=%d code=%d signal=%d status=0x%x va0=0x%llx",
                   (int)pid, WIFEXITED(status),
                   WIFEXITED(status) ? WEXITSTATUS(status) : -1,
                   WIFSIGNALED(status) ? WTERMSIG(status) : 0,
                   (unsigned)status, (unsigned long long)*va0);
            write_done(0);
            return 1;
        }
        int ok = (*va0 == 0xAAAABBBBCCCCDDDDULL);
        detail_add("trunc parent: mode=%s ok=%d va0=0x%llx want=0xaaaabbbbccccdddd",
               mode, ok, (unsigned long long)*va0);
        write_done(ok);
        return ok ? 0 : 1;
    }

    /* publish_first / snapshot_first_*: both parent and child stay alive and avoid va1 until truncate completes. */
    if (pid == 0) {
        detail_add("child: mode=%s va0=0x%llx", mode,
               (unsigned long long)*va0);
        if (touch_file(PATH_CHILD_READY, "1", 1) != 0)
            _exit(2);
        if (wait_for_file(PATH_TRUNC_DONE, 5000) != 0)
            _exit(3);
        *va0 = 0x5555666677778888ULL;
        detail_add("child: wrote va0=0x%llx",
               (unsigned long long)*va0);
        write_detail(PATH_DETAIL_CHILD);
        _exit(0);
    }

    if (touch_file(PATH_PARENT_READY, "1", 1) != 0) {
        detail_add("trunc parent: parent-ready write failed");
        write_done(0);
        return 1;
    }
    if (wait_for_file(PATH_TRUNC_DONE, 5000) != 0) {
        int status = 0;
        (void)waitpid(pid, &status, 0);
        detail_add("trunc parent: trunc-done timeout va0=0x%llx",
               (unsigned long long)*va0);
        write_done(0);
        return 1;
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid ||
        !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        detail_add("trunc parent: child failed waited=%d exited=%d code=%d signal=%d status=0x%x va0=0x%llx",
               (int)pid, WIFEXITED(status),
               WIFEXITED(status) ? WEXITSTATUS(status) : -1,
               WIFSIGNALED(status) ? WTERMSIG(status) : 0,
               (unsigned)status, (unsigned long long)*va0);
        write_done(0);
        return 1;
    }
    int ok = (*va0 == 0x5555666677778888ULL);
    detail_add("trunc parent: mode=%s ok=%d va0=0x%llx want=0x5555666677778888",
           mode, ok, (unsigned long long)*va0);
    write_done(ok);
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 1;
    if (strcmp(argv[1], "trunc_first") == 0 ||
        strcmp(argv[1], "publish_first") == 0 ||
        strcmp(argv[1], "snapshot_first_present") == 0 ||
        strcmp(argv[1], "snapshot_first_stash") == 0)
        return run_truncate_scenario(argv[1]);
    return run_rollback_scenario(argv[1]);
}
