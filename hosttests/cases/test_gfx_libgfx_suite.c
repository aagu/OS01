/* @os01-test
 * id: test_gfx_libgfx_suite
 * layer: host
 * subsystem: display
 * timing: strict
 * tier: nightly
 * link: gfx-libgfx-suite
 * framework: none
 * scenarios: [display.libgfx.suite]
 */
/*
 * Aggregated libgfx suite combining:
 *   - test_gfx_client (31 cases)
 *   - test_gfx_primitives (41 cases)
 */
#define HOSTTEST_SUITE_ID gfx_libgfx_suite

/* ══ Section 1: gfx_client ══ */
/*
 * test_gfx_client.c — libgfx client lifecycle (Task 3)
 *
 * Spec (docs/superpowers/specs/2026-09-30-2d-graphics-api-design.md)
 * §3 ("Components and kernel interfaces") + §4 ("ABI and userspace
 * API") + §5 ("Errors and lifecycle"):
 *   - gfx_open(x,y,w,h) opens /dev/gfx0, issues GFX_CREATE_VIEW,
 *     issues GFX_GET_INFO, allocates a zeroed width*height*4 buffer,
 *     and returns an opaque gfx_handle_t.
 *   - The handle is opaque to callers: the public gfx.h does NOT
 *     expose the pixels field. libgfx/internal.h is the shared
 *     private header (never installed to sysroot).
 *   - ENOENT from open("/dev/gfx0", ...) is normalized to ENODEV
 *     (the device simply does not exist in the OS).
 *   - gfx_close frees the pixels buffer, closes the fd, and frees
 *     the handle. On every failure path of gfx_open, the resources
 *     already acquired are released before returning NULL.
 *   - gfx_get_info(NULL) returns a zero gfx_info_t and sets
 *     errno=EINVAL.
 *   - gfx_set_clip stores clip state in the handle; it does NOT
 *     issue any ioctl (the GFX_SET_CLIP ioctl is not part of the
 *     ABI; clip is library-local state per spec §4).
 *   - gfx_present issues exactly ONE ioctl (GFX_PRESENT).
 *
 * Build:
 *   - The REAL libgfx/gfx.c is host-compiled with HOST_CC (no
 *     --target, no sysroot) and linked together with this TU.
 *   - libc's open / ioctl / close / malloc / free are routed
 *     through -Wl,--wrap=... so this TU's __wrap_* stubs observe
 *     every call libgfx makes without disturbing libc internals
 *     (those resolve intra-libc.so and do not flow through the
 *     .elf's wrapped symbols).
 *   - The test exercises the real libgfx public ABI: gfx_open,
 *     gfx_close, gfx_get_info, gfx_set_clip, gfx_present.
 */

#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <gfx.h>
#include <gfx_cursor_icon.h>
#include <uapi/gfx.h>

/* internal.h exposes the opaque handle's layout to hosttests so the
 * pixel-pointer snapshot test can read back what gfx.c stored.  This
 * mirrors test_gfx_primitives.c (Task 4).  internal.h is NOT shipped
 * to the sysroot; the test reaches it via -I$(libgfx_dir) on the
 * host compile line in hosttests/Makefile. */
#include "internal.h"

/* ── Mock state ───────────────────────────────────────────────
 * Call counters and the values each mock returns.  reset_mocks()
 * restores every default at the start of a test so individual
 * cases never leak state into each other. */
static int   mock_open_count;
static int   mock_close_count;
static int   mock_ioctl_count;
/* mock_alloc_count covers __wrap_malloc and __wrap_calloc (for handle).
 * mock_mmap_count / mock_munmap_count cover anonymous mmap / munmap
 * (for pixels buffer). */
static int   mock_alloc_count;
static int   mock_free_count;
static int   mock_mmap_count;
static int   mock_munmap_count;
static int   mock_mmap_fail;

/* Failure injection: 0 = never fail, N = fail on the Nth allocation
 * (counts both malloc and calloc).  Default 0 means the happy path
 * always succeeds; tests that need to exercise the cleanup branch
 * set mock_alloc_fail_at before calling gfx_open. */
static int   mock_alloc_fail_at;

static int   mock_open_fd_to_return;          /* default 7 */
static int   mock_open_errno;                 /* 0 = success */
static int   mock_ioctl_create_view_rv;       /* default 0 */
static int   mock_ioctl_get_info_rv;          /* default 0 */
static int   mock_ioctl_present_rv;           /* default 0 */
static int   mock_ioctl_acquire_rv;           /* default 0 */
static int   mock_ioctl_release_rv;           /* default 0 */
static int   mock_ioctl_register_fallback_rv; /* default 0 */
static int   mock_ioctl_get_display_state_rv; /* default 0 */
static int   mock_ioctl_replace_fallback_rv;  /* default 0 */
static int   mock_ioctl_present_rect_rv;      /* default 0 (Task 2) */
static int   mock_ioctl_present_rects_rv;     /* default 0 (batch present) */
static uint32_t mock_ioctl_present_rects_completed; /* kernel write-back k */
static int   mock_ioctl_present_rects_no_writeback; /* 1 = simulate lost wb */

static gfx_info_t mock_ioctl_get_info_value;  /* default 4x4 */
static gfx_display_state_t mock_ioctl_display_state_value;
static gfx_replace_fallback_t mock_ioctl_replace_fallback_passed;
static gfx_bind_input_t mock_ioctl_bind_value;      /* the kernel's answer */
static gfx_bind_input_t mock_ioctl_bind_passed;     /* what the client sent */
static int mock_ioctl_bind_rv;
static int mock_ioctl_unbind_rv;

#define MAX_IOCTL_LOG 16
static struct {
    int fd;
    unsigned long cmd;
    void *arg;
    uint64_t raw_arg;
} mock_ioctl_log[MAX_IOCTL_LOG];

static void reset_mocks(void)
{
    mock_open_count = 0;
    mock_close_count = 0;
    mock_ioctl_count = 0;
    mock_alloc_count = 0;
    mock_free_count = 0;
    mock_mmap_count = 0;
    mock_munmap_count = 0;
    mock_mmap_fail = 0;
    mock_alloc_fail_at = 0;
    mock_open_fd_to_return = 7;
    mock_open_errno = 0;
    mock_ioctl_create_view_rv = 0;
    mock_ioctl_get_info_rv = 0;
    mock_ioctl_present_rv = 0;
    mock_ioctl_acquire_rv = 0;
    mock_ioctl_release_rv = 0;
    mock_ioctl_register_fallback_rv = 0;
    mock_ioctl_get_display_state_rv = 0;
    mock_ioctl_replace_fallback_rv = 0;
    mock_ioctl_present_rect_rv = 0;
    mock_ioctl_present_rects_rv = 0;
    mock_ioctl_present_rects_completed = 0;
    mock_ioctl_present_rects_no_writeback = 0;
    mock_ioctl_bind_rv = 0;
    mock_ioctl_unbind_rv = 0;
    mock_ioctl_get_info_value.width = 4;
    mock_ioctl_get_info_value.height = 4;
    mock_ioctl_get_info_value.stride = 16;
    mock_ioctl_get_info_value.format = GFX_FORMAT_RGB32;
    memset(&mock_ioctl_display_state_value, 0, sizeof(mock_ioctl_display_state_value));
    mock_ioctl_display_state_value.generation = 1;
    mock_ioctl_display_state_value.flags = GFX_DISPLAY_STATE_FOREGROUND;
    mock_ioctl_display_state_value.reserved = 0;
    memset(&mock_ioctl_replace_fallback_passed, 0, sizeof(mock_ioctl_replace_fallback_passed));
    memset(&mock_ioctl_bind_value, 0, sizeof(mock_ioctl_bind_value));
    memset(&mock_ioctl_bind_passed, 0, sizeof(mock_ioctl_bind_passed));
    memset(mock_ioctl_log, 0, sizeof(mock_ioctl_log));
}

/* ── Wrapped libc functions (--wrap=open --wrap=close
 *    --wrap=ioctl --wrap=malloc --wrap=free --wrap=mmap --wrap=munmap).
 *
 * Each stub records the call and returns its configured value.
 * __wrap_malloc / __wrap_free call through to __real_malloc /
 * __real_free so internal libc users (printf, ...) that resolve
 * inside libc.so are not affected.  Only calls originating from
 * libgfx flow through the wrappers; call counts therefore measure
 * libgfx's behaviour precisely.
 *
 * __real_malloc / __real_free are forward-declared below because
 * the --wrap linker option generates them only at link time — the
 * compiler must be told they exist. */

/* Forward-declarations for the linker-generated fallthrough symbols.
 * --wrap=malloc rewrites `malloc` calls inside libgfx to `__wrap_malloc`
 * and renames the libc malloc to `__real_malloc`; --wrap=free likewise.
 * --wrap=calloc does the same for calloc.  --wrap=mmap and --wrap=munmap
 * intercept anonymous mmap/munmap for the pixels buffer. */
extern void *__real_malloc(size_t);
extern void *__real_calloc(size_t, size_t);
extern void  __real_free(void *);
extern void *__real_mmap(void *, size_t, int, int, int, off_t);
extern int   __real_munmap(void *, size_t);

int __wrap_open(const char *path, int flags, ...)
{
    mock_open_count++;
    (void)path; (void)flags;
    if (mock_open_errno) {
        errno = mock_open_errno;
        return -1;
    }
    return mock_open_fd_to_return++;
}

int __wrap_close(int fd)
{
    mock_close_count++;
    (void)fd;
    return 0;
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    va_start(ap, request);
    uint64_t raw_arg = va_arg(ap, uint64_t);
    void *arg = (void *)(uintptr_t)raw_arg;
    va_end(ap);
    if (mock_ioctl_count < MAX_IOCTL_LOG) {
        mock_ioctl_log[mock_ioctl_count].fd = fd;
        mock_ioctl_log[mock_ioctl_count].cmd = request;
        mock_ioctl_log[mock_ioctl_count].arg = arg;
        mock_ioctl_log[mock_ioctl_count].raw_arg = raw_arg;
    }
    mock_ioctl_count++;
    int rv;
    switch ((int)request) {
    case GFX_CREATE_VIEW:
        rv = mock_ioctl_create_view_rv;
        break;
    case GFX_GET_INFO:
        rv = mock_ioctl_get_info_rv;
        if (rv == 0 && arg) {
            memcpy(arg, &mock_ioctl_get_info_value,
                   sizeof(mock_ioctl_get_info_value));
        }
        break;
    case GFX_PRESENT:
        rv = mock_ioctl_present_rv;
        break;
    case GFX_PRESENT_RECT:
        rv = mock_ioctl_present_rect_rv;
        break;
    case GFX_PRESENT_RECTS:
        rv = mock_ioctl_present_rects_rv;
        /* The kernel writes k back on BOTH success and failure
         * (best-effort); no_writeback simulates a lost write-back. */
        if (arg && !mock_ioctl_present_rects_no_writeback) {
            ((gfx_present_rects_req_t *)arg)->completed_rects =
                mock_ioctl_present_rects_completed;
        }
        break;
    case GFX_ACQUIRE:
        rv = mock_ioctl_acquire_rv;
        break;
    case GFX_RELEASE:
        rv = mock_ioctl_release_rv;
        break;
    case GFX_REGISTER_FALLBACK:
        rv = mock_ioctl_register_fallback_rv;
        break;
    case GFX_GET_DISPLAY_STATE:
        rv = mock_ioctl_get_display_state_rv;
        if (rv == 0 && arg) {
            memcpy(arg, &mock_ioctl_display_state_value,
                   sizeof(mock_ioctl_display_state_value));
        }
        break;
    case GFX_REPLACE_FALLBACK:
        rv = mock_ioctl_replace_fallback_rv;
        if (arg) {
            memcpy(&mock_ioctl_replace_fallback_passed, arg,
                   sizeof(mock_ioctl_replace_fallback_passed));
        }
        break;
    case GFX_BIND_INPUT:
        rv = mock_ioctl_bind_rv;
        if (arg) {
            /* Keep what the client sent, then answer with the lease
             * result the kernel would have written back. */
            memcpy(&mock_ioctl_bind_passed, arg, sizeof(mock_ioctl_bind_passed));
            if (rv == 0) {
                memcpy(arg, &mock_ioctl_bind_value, sizeof(mock_ioctl_bind_value));
            }
        }
        break;
    case GFX_UNBIND_INPUT:
        rv = mock_ioctl_unbind_rv;
        break;
    case GFX_GET_DISPLAY_CAPS:
    case GFX_CURSOR_SET_IMAGE:
    case GFX_CURSOR_MOVE:
    case GFX_POLL_DISPLAY_EVT:
        rv = 0;
        break;
    default:
        rv = -ENOTTY;
        break;
    }
    if (rv < 0) {
        errno = -rv;
        return -1;
    }
    return rv;
}

void *__wrap_malloc(size_t size)
{
    mock_alloc_count++;
    /* Failure injection: when mock_alloc_fail_at == N and this is the
     * Nth allocation overall (counting malloc+calloc), return NULL
     * with errno=ENOMEM.  libgfx's malloc-failure paths translate the
     * result into NULL return with errno=ENOMEM, which is what the
     * cleanup contract tests assert. */
    if (mock_alloc_fail_at != 0 && mock_alloc_count == mock_alloc_fail_at) {
        errno = ENOMEM;
        return NULL;
    }
    return __real_malloc(size);
}

void *__wrap_calloc(size_t nmemb, size_t size)
{
    mock_alloc_count++;
    /* Same failure-injection contract as __wrap_malloc.  Used by
     * gfx_open()'s pixel-buffer allocation (libgfx uses calloc to
     * get a zeroed buffer; the contract test needs a deterministic
     * way to make it fail without relying on Linux overcommit). */
    if (mock_alloc_fail_at != 0 && mock_alloc_count == mock_alloc_fail_at) {
        errno = ENOMEM;
        return NULL;
    }
    return __real_calloc(nmemb, size);
}

void __wrap_free(void *ptr)
{
    if (ptr) mock_free_count++;
    __real_free(ptr);
}

void *__wrap_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
    mock_mmap_count++;
    if (mock_mmap_fail) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return __real_mmap(addr, length, prot, flags, fd, offset);
}

int __wrap_munmap(void *addr, size_t length)
{
    mock_munmap_count++;
    return __real_munmap(addr, length);
}

/* ── Test cases ─────────────────────────────────────────────── */

static void test_open_happy_path(void)
{
    TEST_SUITE("open: happy path");
    reset_mocks();
    errno = 0;
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    assert_eq(1, mock_open_count);
    assert_eq(0, mock_close_count);
    assert_eq(2, mock_ioctl_count);
    /* open -> CREATE_VIEW -> GET_INFO */
    assert_eq((int)GFX_CREATE_VIEW, (int)mock_ioctl_log[0].cmd);
    assert_eq((int)GFX_GET_INFO,    (int)mock_ioctl_log[1].cmd);
    /* 1 heap allocation for handle (malloc) + 1 anonymous mmap for pixels */
    assert_eq(1, mock_alloc_count);
    assert_eq(1, mock_mmap_count);
    assert_eq(0, mock_free_count);
    assert_eq(0, mock_munmap_count);
    /* closing cleans up */
    gfx_close(h);
    assert_eq(1, mock_close_count);
    assert_eq(1, mock_free_count);
    assert_eq(1, mock_munmap_count);
    assert_eq(1, mock_alloc_count);  /* no new allocs on close */
}

static void test_open_enoint_normalized_to_enodev(void)
{
    TEST_SUITE("open: ENOENT -> ENODEV");
    reset_mocks();
    mock_open_errno = ENOENT;
    errno = 0;
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_null(h);
    assert_eq(ENODEV, errno);
    /* No further calls were made (no fd to close, no handle allocated). */
    assert_eq(1, mock_open_count);
    assert_eq(0, mock_close_count);
    assert_eq(0, mock_ioctl_count);
    assert_eq(0, mock_alloc_count);
    assert_eq(0, mock_free_count);
}

static void test_open_enfile_is_preserved(void)
{
    TEST_SUITE("open: fd table full preserves ENFILE");
    reset_mocks();
    mock_open_errno = ENFILE;
    errno = 0;
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_null(h);
    assert_eq(ENFILE, errno);
    assert_eq(0, mock_ioctl_count);
    assert_eq(0, mock_alloc_count);
}

static void test_open_create_view_failure_cleanup(void)
{
    TEST_SUITE("open: CREATE_VIEW ioctl failure");
    reset_mocks();
    mock_ioctl_create_view_rv = -EINVAL;
    errno = 0;
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_null(h);
    assert_eq(EINVAL, errno);  /* propagated from ioctl wrapper */
    assert_eq(1, mock_open_count);
    assert_eq(1, mock_ioctl_count);  /* only CREATE_VIEW reached */
    /* Handle was malloc'd; cleanup free'd it. */
    assert_eq(1, mock_alloc_count);
    assert_eq(1, mock_free_count);
    assert_eq(1, mock_close_count);  /* fd was opened, then closed */
}

static void test_open_get_info_failure_cleanup(void)
{
    TEST_SUITE("open: GET_INFO ioctl failure");
    reset_mocks();
    mock_ioctl_get_info_rv = -EINVAL;
    errno = 0;
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_null(h);
    assert_eq(EINVAL, errno);
    assert_eq(2, mock_ioctl_count);  /* CREATE then GET_INFO */
    assert_eq(1, mock_alloc_count);
    assert_eq(1, mock_free_count);
    assert_eq(1, mock_close_count);
}

static void test_open_pixel_alloc_failure_cleanup(void)
{
    TEST_SUITE("open: pixel buffer mmap failure");
    reset_mocks();
    /* Force the pixel-buffer mmap to fail (returns MAP_FAILED with errno=ENOMEM). */
    mock_mmap_fail = 1;
    errno = 0;
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_null(h);
    assert_eq(ENOMEM, errno);
    /* Handle was allocated (count==1) and the pixel mmap was
     * attempted (count==1, returned MAP_FAILED).  Cleanup closes the fd
     * and frees the handle (handle->pixels was never mapped, so
     * munmap is not called). */
    assert_eq(1, mock_alloc_count);
    assert_eq(1, mock_mmap_count);
    assert_eq(1, mock_free_count);
    assert_eq(0, mock_munmap_count);
    assert_eq(1, mock_close_count);
}

static void test_get_info_null_returns_zero_with_einval(void)
{
    TEST_SUITE("get_info(NULL)");
    reset_mocks();
    errno = 0;
    gfx_info_t info = gfx_get_info(NULL);
    assert_eq(0, info.width);
    assert_eq(0, info.height);
    assert_eq(0, info.stride);
    assert_eq(0, info.format);
    assert_eq(EINVAL, errno);
    assert_eq(0, mock_ioctl_count);  /* never issues an ioctl */
}

static void test_get_info_valid_handle_returns_stored_info(void)
{
    TEST_SUITE("get_info: valid handle returns stored info");
    reset_mocks();
    mock_ioctl_get_info_value.width = 320;
    mock_ioctl_get_info_value.height = 200;
    mock_ioctl_get_info_value.stride = 320u * 4u;
    mock_ioctl_get_info_value.format = GFX_FORMAT_RGB32;
    gfx_handle_t *h = gfx_open(0, 0, 320, 200);
    assert_not_null(h);
    int ioctls_after_open = mock_ioctl_count;  /* 2 */
    errno = 0;
    gfx_info_t info = gfx_get_info(h);
    assert_eq(320u, info.width);
    assert_eq(200u, info.height);
    assert_eq(320u * 4u, info.stride);
    assert_eq((unsigned)GFX_FORMAT_RGB32, info.format);
    assert_eq(0, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);  /* no new ioctl */
    gfx_close(h);
}

static void test_set_clip_null_returns_einval(void)
{
    TEST_SUITE("set_clip(NULL)");
    reset_mocks();
    errno = 0;
    int rc = gfx_set_clip(NULL, 0, 0, 10, 10);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(0, mock_ioctl_count);
}

static void test_set_clip_valid_does_no_ioctl(void)
{
    TEST_SUITE("set_clip: no ioctl");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    int ioctls_after_open = mock_ioctl_count;  /* 2 */
    errno = 0;
    int rc = gfx_set_clip(h, 1, 2, 3, 4);
    assert_eq(0, rc);
    assert_eq(0, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);  /* no ioctl */
    gfx_close(h);
}

static void test_present_issues_exactly_one_ioctl(void)
{
    TEST_SUITE("present: exactly one ioctl");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    int ioctls_after_open = mock_ioctl_count;  /* 2 */
    errno = 0;
    int rc = gfx_present(h);
    assert_eq(0, rc);
    assert_eq(ioctls_after_open + 1, mock_ioctl_count);  /* +1 PRESENT */
    assert_eq((int)GFX_PRESENT, (int)mock_ioctl_log[ioctls_after_open].cmd);
    /* second present is a second ioctl */
    rc = gfx_present(h);
    assert_eq(0, rc);
    assert_eq(ioctls_after_open + 2, mock_ioctl_count);
    gfx_close(h);
}

static void test_present_null_returns_einval(void)
{
    TEST_SUITE("present(NULL)");
    reset_mocks();
    errno = 0;
    int rc = gfx_present(NULL);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(0, mock_ioctl_count);
}

static void test_present_propagates_einval(void)
{
    TEST_SUITE("present: ioctl EINVAL propagated");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    mock_ioctl_present_rv = -EINVAL;
    errno = 0;
    int rc = gfx_present(h);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    gfx_close(h);
}

static void test_present_propagates_switch_errnos(void)
{
    TEST_SUITE("present: EAGAIN / ESTALE / EIO propagated unchanged");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    /* The resolution-switcher contract (spec §3.3) depends on libgfx
     * forwarding these three errnos verbatim; a wrapper that swallowed
     * or remapped them would break the client retry/exit policy. */
    const int errs[] = { EAGAIN, ESTALE, EIO };
    for (int i = 0; i < 3; i++) {
        mock_ioctl_present_rv = -errs[i];
        errno = 0;
        int rc = gfx_present(h);
        assert_eq(-1, rc);
        assert_eq(errs[i], errno);
    }
    gfx_close(h);
}

static void test_close_null_is_safe(void)
{
    TEST_SUITE("close(NULL) safe");
    reset_mocks();
    gfx_close(NULL);
    /* No mock calls (NULL guard). */
    assert_eq(0, mock_open_count);
    assert_eq(0, mock_close_count);
    assert_eq(0, mock_alloc_count);
    assert_eq(0, mock_free_count);
    assert_eq(0, mock_mmap_count);
    assert_eq(0, mock_munmap_count);
    assert_eq(0, mock_ioctl_count);
}

static void test_present_req_pixel_pointer_is_buffer(void)
{
    TEST_SUITE("present: req.pixels is the handle's buffer");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    int present_idx = mock_ioctl_count;
    gfx_present(h);
    gfx_present_req_t *req =
        (gfx_present_req_t *)mock_ioctl_log[present_idx].arg;
    assert_not_null(req);
    assert_eq((unsigned)mock_ioctl_get_info_value.stride, req->stride);
    assert_eq(0u, req->reserved);
    /* pixels must be non-NULL and equal to what the handle allocated. */
    assert_true(req->pixels != 0);
    /* stride matches info.stride; libgfx never trusts a user-supplied
     * stride - the kernel validates against info.stride too (spec §4). */
    gfx_close(h);
}

static void test_ownership_invalid_arguments_no_ioctl(void)
{
    TEST_SUITE("ownership: invalid arguments return EINVAL without ioctl");
    reset_mocks();
    gfx_display_state_t st;
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    int ioctls_after_open = mock_ioctl_count;

    /* gfx_acquire(NULL) */
    errno = 0;
    int rc = gfx_acquire(NULL);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);

    /* gfx_release(NULL) */
    errno = 0;
    rc = gfx_release(NULL);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);

    /* gfx_register_fallback(NULL) */
    errno = 0;
    rc = gfx_register_fallback(NULL);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);

    /* gfx_get_display_state(NULL, &st) */
    errno = 0;
    rc = gfx_get_display_state(NULL, &st);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);

    /* gfx_get_display_state(h, NULL) */
    errno = 0;
    rc = gfx_get_display_state(h, NULL);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);

    /* gfx_replace_fallback(NULL, h) */
    errno = 0;
    rc = gfx_replace_fallback(NULL, h);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);

    /* gfx_replace_fallback(h, NULL) */
    errno = 0;
    rc = gfx_replace_fallback(h, NULL);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);

    /* gfx_replace_fallback(NULL, NULL) */
    errno = 0;
    rc = gfx_replace_fallback(NULL, NULL);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);

    gfx_close(h);
}

static void test_ownership_no_arg_commands_explicit_zero_arg(void)
{
    TEST_SUITE("ownership: no-arg commands pass explicit (uint64_t)0");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    int idx = mock_ioctl_count;

    /* GFX_ACQUIRE */
    int rc = gfx_acquire(h);
    assert_eq(0, rc);
    assert_eq(idx + 1, mock_ioctl_count);
    assert_eq((int)GFX_ACQUIRE, (int)mock_ioctl_log[idx].cmd);
    assert_eq(0ULL, mock_ioctl_log[idx].raw_arg);
    idx++;

    /* GFX_RELEASE */
    rc = gfx_release(h);
    assert_eq(0, rc);
    assert_eq(idx + 1, mock_ioctl_count);
    assert_eq((int)GFX_RELEASE, (int)mock_ioctl_log[idx].cmd);
    assert_eq(0ULL, mock_ioctl_log[idx].raw_arg);
    idx++;

    /* GFX_REGISTER_FALLBACK */
    rc = gfx_register_fallback(h);
    assert_eq(0, rc);
    assert_eq(idx + 1, mock_ioctl_count);
    assert_eq((int)GFX_REGISTER_FALLBACK, (int)mock_ioctl_log[idx].cmd);
    assert_eq(0ULL, mock_ioctl_log[idx].raw_arg);

    gfx_close(h);
}

static void test_ownership_success_preserves_errno(void)
{
    TEST_SUITE("ownership: success preserves caller errno");
    reset_mocks();
    gfx_handle_t *h1 = gfx_open(0, 0, 4, 4);
    gfx_handle_t *h2 = gfx_open(0, 0, 4, 4);
    assert_not_null(h1);
    assert_not_null(h2);

    /* acquire */
    errno = ENOENT;
    int rc = gfx_acquire(h1);
    assert_eq(0, rc);
    assert_eq(ENOENT, errno);

    /* release */
    errno = ENOENT;
    rc = gfx_release(h1);
    assert_eq(0, rc);
    assert_eq(ENOENT, errno);

    /* register_fallback */
    errno = ENOENT;
    rc = gfx_register_fallback(h1);
    assert_eq(0, rc);
    assert_eq(ENOENT, errno);

    /* get_display_state */
    gfx_display_state_t st;
    errno = ENOENT;
    rc = gfx_get_display_state(h1, &st);
    assert_eq(0, rc);
    assert_eq(ENOENT, errno);

    /* replace_fallback */
    errno = ENOENT;
    rc = gfx_replace_fallback(h1, h2);
    assert_eq(0, rc);
    assert_eq(ENOENT, errno);

    gfx_close(h1);
    gfx_close(h2);
}

static void test_replace_fallback_arguments_and_reserved(void)
{
    TEST_SUITE("replace_fallback: old/new FD routing and reserved=0");
    reset_mocks();
    gfx_handle_t *old_h = gfx_open(0, 0, 4, 4);
    gfx_handle_t *new_h = gfx_open(0, 0, 4, 4);
    assert_not_null(old_h);
    assert_not_null(new_h);
    /* old_h got first open (fd 7), new_h got second open (fd 8) */
    int old_fd = 7;
    int new_fd = 8;

    int idx = mock_ioctl_count;
    int rc = gfx_replace_fallback(old_h, new_h);
    assert_eq(0, rc);
    assert_eq(idx + 1, mock_ioctl_count);

    /* Verify ioctl was called on new_h->fd */
    assert_eq((int)GFX_REPLACE_FALLBACK, (int)mock_ioctl_log[idx].cmd);
    assert_eq(new_fd, mock_ioctl_log[idx].fd);

    /* Verify payload carries old_h->fd and reserved is 0 */
    assert_eq(old_fd, mock_ioctl_replace_fallback_passed.old_fd);
    assert_eq(0u, mock_ioctl_replace_fallback_passed.reserved);

    gfx_close(old_h);
    gfx_close(new_h);
}

static void test_ownership_error_propagation(void)
{
    TEST_SUITE("ownership: ioctl errors propagated unchanged");
    reset_mocks();
    gfx_handle_t *h1 = gfx_open(0, 0, 4, 4);
    gfx_handle_t *h2 = gfx_open(0, 0, 4, 4);
    assert_not_null(h1);
    assert_not_null(h2);

    /* acquire: EBUSY */
    mock_ioctl_acquire_rv = -EBUSY;
    errno = 0;
    int rc = gfx_acquire(h1);
    assert_eq(-1, rc);
    assert_eq(EBUSY, errno);

    /* release: EINVAL */
    mock_ioctl_release_rv = -EINVAL;
    errno = 0;
    rc = gfx_release(h1);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);

    /* register_fallback: EBUSY */
    mock_ioctl_register_fallback_rv = -EBUSY;
    errno = 0;
    rc = gfx_register_fallback(h1);
    assert_eq(-1, rc);
    assert_eq(EBUSY, errno);

    /* get_display_state: EINVAL */
    mock_ioctl_get_display_state_rv = -EINVAL;
    gfx_display_state_t st;
    errno = 0;
    rc = gfx_get_display_state(h1, &st);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);

    /* replace_fallback: EBADF */
    mock_ioctl_replace_fallback_rv = -EBADF;
    errno = 0;
    rc = gfx_replace_fallback(h1, h2);
    assert_eq(-1, rc);
    assert_eq(EBADF, errno);

    gfx_close(h1);
    gfx_close(h2);
}

static void test_get_display_state_populates_output(void)
{
    TEST_SUITE("get_display_state: populates output struct");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);

    mock_ioctl_display_state_value.generation = 42;
    mock_ioctl_display_state_value.flags =
        GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK;
    mock_ioctl_display_state_value.reserved = 0;

    gfx_display_state_t st;
    memset(&st, 0xff, sizeof(st));
    int rc = gfx_get_display_state(h, &st);
    assert_eq(0, rc);
    assert_eq(42ULL, st.generation);
    assert_eq((unsigned)(GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK),
              st.flags);
    assert_eq(0u, st.reserved);

    gfx_close(h);
}

/* Task 2: GFX_PRESENT_RECT client wrapper.
 *
 * Spec (docs/superpowers/specs/2026-10-12-terminal-partial-present-design.md)
 * §4: libgfx exposes `int gfx_present_rect(handle, x, y, w, h_)`, validates
 * inputs up-front with subtraction-form geometry, returns -1/EINVAL
 * without ioctl on bad input, and re-forms the UAPI request on every
 * call (no user-pointer caching).  Full-view rectangles must call the
 * old gfx_present (one GFX_PRESENT ioctl); other valid rectangles must
 * call the new ioctl (one GFX_PRESENT_RECT ioctl).  Successful calls
 * must NOT modify errno; failed calls must propagate the ioctl errno
 * (EFAULT/EACCES/EAGAIN/ESTALE/EIO/ENOTTY/...) verbatim.
 *
 * Test plan:
 *   - The handle is a 4×4 view, so stride = 16 and the full-view rect
 *     is exactly (0,0,4,4).  Req fields pins the source pixels, the
 *     stride = view_w*4, reserved=0, and the exact (x,y,w,h_) passed.
 *   - gfx_set_clip has no influence on the present_rect request (the
 *     clip is library-local drawing state per spec §4).
 *   - NULL handle / zero w / zero h_ / out-of-range / UINT32_MAX w or
 *     h_ all return -1/EINVAL with mock_ioctl_count unchanged.
 *   - Full-view (0,0,4,4) issues a single GFX_PRESENT (NOT
 *     GFX_PRESENT_RECT) ioctl.
 *   - Pre-set errno=EDOM is preserved across a successful
 *     gfx_present_rect call.
 *   - mocked ioctl return values -EACCES/-EAGAIN/-ESTALE/-EIO/-ENOTTY
 *     propagate verbatim (rc=-1, errno=the same value). */
static void test_present_rect_request_and_errno(void)
{
    TEST_SUITE("present_rect: request fields, errno, full-view dispatch");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);

    /* Snapshot the handle's pixels pointer and stride; the wrapper
     * must place these into the UAPI request verbatim on every call
     * (no caching). */
    const struct gfx_handle *internal = (const struct gfx_handle *)h;
    uint64_t expected_pixels = (uint64_t)(uintptr_t)internal->pixels;
    assert_true(expected_pixels != 0u);
    uint32_t expected_stride = 4u * 4u;  /* view_w * 4 */

    /* ── Partial-rect happy path: source/stride/reserved/rect/ioctl count ── */
    int idx = mock_ioctl_count;
    errno = 0;
    int rc = gfx_present_rect(h, 1u, 1u, 2u, 1u);
    assert_eq(0, rc);
    /* Exactly ONE new ioctl and it is the new GFX_PRESENT_RECT command. */
    assert_eq(idx + 1, mock_ioctl_count);
    assert_eq((int)GFX_PRESENT_RECT, (int)mock_ioctl_log[idx].cmd);

    gfx_present_rect_req_t *req =
        (gfx_present_rect_req_t *)mock_ioctl_log[idx].arg;
    assert_not_null(req);
    /* Source base == handle's full pixels buffer. */
    assert_eq((long)expected_pixels, (long)req->pixels);
    /* Stride == view_w * 4. */
    assert_eq((long)expected_stride, (long)req->stride);
    /* reserved MUST be 0. */
    assert_eq(0u, req->reserved);
    /* Rect fields equal what the caller passed. */
    assert_eq(1u, req->x);
    assert_eq(1u, req->y);
    assert_eq(2u, req->w);
    assert_eq(1u, req->h);

    /* ── gfx_set_clip must NOT affect the rect request (clip is drawing-only) ── */
    int clip_idx = mock_ioctl_count;
    gfx_set_clip(h, 0u, 0u, 3u, 3u);  /* different "region" */
    errno = 0;
    rc = gfx_present_rect(h, 2u, 0u, 2u, 1u);
    assert_eq(0, rc);
    assert_eq(clip_idx + 1, mock_ioctl_count);
    gfx_present_rect_req_t *clip_req =
        (gfx_present_rect_req_t *)mock_ioctl_log[clip_idx].arg;
    assert_not_null(clip_req);
    assert_eq(2u, clip_req->x);
    assert_eq(0u, clip_req->y);
    assert_eq(2u, clip_req->w);
    assert_eq(1u, clip_req->h);

    /* ── NULL handle: -1/EINVAL, no ioctl increment ── */
    int before_null = mock_ioctl_count;
    errno = 0;
    rc = gfx_present_rect(NULL, 1u, 1u, 2u, 1u);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(before_null, mock_ioctl_count);

    /* ── zero w: -1/EINVAL, no ioctl increment ── */
    int before_zw = mock_ioctl_count;
    errno = 0;
    rc = gfx_present_rect(h, 1u, 1u, 0u, 1u);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(before_zw, mock_ioctl_count);

    /* ── zero h_: -1/EINVAL, no ioctl increment ── */
    int before_zh = mock_ioctl_count;
    errno = 0;
    rc = gfx_present_rect(h, 1u, 1u, 2u, 0u);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(before_zh, mock_ioctl_count);

    /* ── out-of-range x + w > view_w (subtraction form): -1/EINVAL, no ioctl ── */
    int before_oor = mock_ioctl_count;
    errno = 0;
    rc = gfx_present_rect(h, 3u, 0u, 2u, 1u);  /* x=3+w=2 > view_w=4 */
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(before_oor, mock_ioctl_count);

    /* ── UINT32_MAX w overflow rejected by subtraction-form check ── */
    int before_uw = mock_ioctl_count;
    errno = 0;
    rc = gfx_present_rect(h, 0u, 0u, UINT32_MAX, 1u);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(before_uw, mock_ioctl_count);

    /* ── UINT32_MAX h_ overflow rejected by subtraction-form check ── */
    int before_uh = mock_ioctl_count;
    errno = 0;
    rc = gfx_present_rect(h, 0u, 0u, 1u, UINT32_MAX);
    assert_eq(-1, rc);
    assert_eq(EINVAL, errno);
    assert_eq(before_uh, mock_ioctl_count);

    /* ── Full-view rect must dispatch to gfx_present (GFX_PRESENT), NOT
     *    GFX_PRESENT_RECT. The test pins this distinction directly. ── */
    int before_full = mock_ioctl_count;
    errno = 0;
    rc = gfx_present_rect(h, 0u, 0u, 4u, 4u);  /* == entire 4x4 view */
    assert_eq(0, rc);
    assert_eq(before_full + 1, mock_ioctl_count);
    assert_eq((int)GFX_PRESENT, (int)mock_ioctl_log[before_full].cmd);
    assert_true((int)GFX_PRESENT_RECT !=
                (int)mock_ioctl_log[before_full].cmd);

    /* ── Success preserves caller errno (wrapper does NOT touch errno). ── */
    errno = EDOM;
    rc = gfx_present_rect(h, 1u, 1u, 2u, 1u);
    assert_eq(0, rc);
    assert_eq(EDOM, errno);

    /* ── Failed-call errno passthrough verbatim. ── */
    const int errs[] = { EACCES, EAGAIN, ESTALE, EIO, ENOTTY };
    for (int i = 0; i < 5; i++) {
        mock_ioctl_present_rect_rv = -errs[i];
        errno = 0;
        rc = gfx_present_rect(h, 1u, 1u, 2u, 1u);
        assert_eq(-1, rc);
        assert_eq(errs[i], errno);
    }
    /* Reset mock so gfx_close (and any incidental cleanup) see success. */
    mock_ioctl_present_rect_rv = 0;

    gfx_close(h);
}

static void test_bind_input_lifecycle(void)
{
    TEST_SUITE("bind_input: the lease lifecycle of one view");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);

    /* The kernel's answer: a lease generation and the modifier
     * snapshot (bit0 = Caps Lock). */
    mock_ioctl_bind_value.generation = 7;
    mock_ioctl_bind_value.initial_modifiers = 1;

    int idx = mock_ioctl_count;
    gfx_input_state_t state;
    memset(&state, 0, sizeof(state));
    errno = ENOENT;
    int rc = gfx_bind_input(h, 3, 4, &state);
    assert_eq(0, rc);
    assert_eq(ENOENT, errno);
    assert_eq(idx + 1, mock_ioctl_count);
    assert_eq((int)GFX_BIND_INPUT, (int)mock_ioctl_log[idx].cmd);
    assert_eq(7, mock_ioctl_log[idx].fd);

    /* The descriptors travel with the request ... */
    assert_eq(3, mock_ioctl_bind_passed.keyboard_fd);
    assert_eq(4, mock_ioctl_bind_passed.mouse_fd);
    /* ... and the input result fields are 0 on entry. */
    assert_eq(0, mock_ioctl_bind_passed.flags);
    assert_eq(0, mock_ioctl_bind_passed.reserved);
    assert_eq(0, mock_ioctl_bind_passed.generation);
    assert_eq(0, mock_ioctl_bind_passed.initial_modifiers);
    assert_eq(0, mock_ioctl_bind_passed.reserved2);

    /* The lease result lands in the caller's state. */
    assert_eq(7, (long)state.generation);
    assert_eq(1, (long)state.initial_modifiers);
    assert_eq(0, (long)state.reserved);

    /* A keyboard-only lease (mouse_fd = -1) is a legal request. */
    idx = mock_ioctl_count;
    memset(&state, 0, sizeof(state));
    rc = gfx_bind_input(h, 3, -1, &state);
    assert_eq(0, rc);
    assert_eq(idx + 1, mock_ioctl_count);
    assert_eq(3, mock_ioctl_bind_passed.keyboard_fd);
    assert_eq(-1, mock_ioctl_bind_passed.mouse_fd);

    /* The release closes the lease of THIS view only. */
    idx = mock_ioctl_count;
    errno = ENOENT;
    rc = gfx_unbind_input(h);
    assert_eq(0, rc);
    assert_eq(ENOENT, errno);
    assert_eq(idx + 1, mock_ioctl_count);
    assert_eq((int)GFX_UNBIND_INPUT, (int)mock_ioctl_log[idx].cmd);
    assert_eq(7, mock_ioctl_log[idx].fd);

    gfx_close(h);
}

static void test_bind_input_errors_and_arguments(void)
{
    TEST_SUITE("bind_input: argument checks and errno passthrough");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    int ioctls_after_open = mock_ioctl_count;

    gfx_input_state_t state;
    memset(&state, 0, sizeof(state));

    /* A NULL handle and a NULL out_state are refused without an
     * ioctl. */
    errno = 0;
    assert_eq(-1, gfx_bind_input(NULL, 3, 4, &state));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gfx_bind_input(h, 3, 4, NULL));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(-1, gfx_unbind_input(NULL));
    assert_eq(EINVAL, errno);
    assert_eq(ioctls_after_open, mock_ioctl_count);

    /* The kernel's errno reaches the caller unchanged. */
    const int errs[] = { EACCES, ESTALE, EBUSY, EINVAL, EFAULT, EBADF };
    for (int i = 0; i < 6; i++) {
        mock_ioctl_bind_rv = -errs[i];
        errno = 0;
        assert_eq(-1, gfx_bind_input(h, 3, 4, &state));
        assert_eq(errs[i], errno);
    }
    mock_ioctl_bind_rv = 0;

    mock_ioctl_unbind_rv = -EIO;
    errno = 0;
    assert_eq(-1, gfx_unbind_input(h));
    assert_eq(EIO, errno);

    gfx_close(h);
}

/* ── gfx_present_rects: damage-region batch wrapper (batch present spec §4) ── */

static void test_present_rects_one_ioctl_request_shape(void)
{
    TEST_SUITE("present_rects: exactly one ioctl, request fields verbatim");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    const struct gfx_handle *internal = (const struct gfx_handle *)h;
    uint64_t expected_pixels = (uint64_t)(uintptr_t)internal->pixels;

    gfx_rect_t rects[2] = {
        { 0, 0, 1, 1 },
        { 2, 1, 2, 1 },
    };
    int idx = mock_ioctl_count;
    uint32_t k = 12345u;   /* poison: wrapper must overwrite on success */
    errno = 0;
    int rc = gfx_present_rects(h, rects, 2u, &k);
    assert_eq(0, rc);
    assert_eq(idx + 1, mock_ioctl_count);   /* exactly ONE new ioctl */
    assert_eq((int)GFX_PRESENT_RECTS, (int)mock_ioctl_log[idx].cmd);

    gfx_present_rects_req_t *req =
        (gfx_present_rects_req_t *)mock_ioctl_log[idx].arg;
    assert_not_null(req);
    assert_eq((long)expected_pixels, (long)req->pixels);
    assert_eq(16u, req->stride);          /* view_w * 4 */
    assert_eq(0u, req->reserved);
    assert_eq((uint64_t)(uintptr_t)rects, req->rects);
    assert_eq(2u, req->count);
    assert_eq(0u, req->completed_rects);  /* transmitted as 0 */
    assert_eq(2u, k);                     /* success → count */

    /* Success does not touch errno. */
    errno = EDOM;
    rc = gfx_present_rects(h, rects, 2u, &k);
    assert_eq(0, rc);
    assert_eq(EDOM, errno);

    gfx_close(h);
}

static void test_present_rects_shortcircuit_no_ioctl(void)
{
    TEST_SUITE("present_rects: invalid args → -1/EINVAL, no ioctl");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);

    gfx_rect_t rects[2] = {
        { 0, 0, 1, 1 },
        { 2, 1, 2, 1 },
    };
    int base = mock_ioctl_count;

    /* NULL handle. */
    uint32_t k = 77u;
    errno = 0;
    assert_eq(-1, gfx_present_rects(NULL, rects, 2u, &k));
    assert_eq(EINVAL, errno);
    assert_eq(0u, k);

    /* NULL rects with count > 0. */
    k = 77u;
    errno = 0;
    assert_eq(-1, gfx_present_rects(h, NULL, 2u, &k));
    assert_eq(EINVAL, errno);
    assert_eq(0u, k);

    /* count == 0. */
    errno = 0;
    assert_eq(-1, gfx_present_rects(h, rects, 0u, &k));
    assert_eq(EINVAL, errno);

    /* count > GFX_PRESENT_RECTS_MAX. */
    errno = 0;
    assert_eq(-1, gfx_present_rects(h, rects, GFX_PRESENT_RECTS_MAX + 1u, &k));
    assert_eq(EINVAL, errno);

    /* Per-rect geometry violations (each field probed once). */
    gfx_rect_t bad;
    bad = (gfx_rect_t){ 0, 0, 0, 1 };
    errno = 0;
    assert_eq(-1, gfx_present_rects(h, &bad, 1u, &k));
    assert_eq(EINVAL, errno);
    bad = (gfx_rect_t){ 0, 0, 1, 0 };
    assert_eq(-1, gfx_present_rects(h, &bad, 1u, &k));
    bad = (gfx_rect_t){ 0, 0, UINT32_MAX, 1 };
    assert_eq(-1, gfx_present_rects(h, &bad, 1u, &k));
    bad = (gfx_rect_t){ 0, 0, 1, UINT32_MAX };
    assert_eq(-1, gfx_present_rects(h, &bad, 1u, &k));
    bad = (gfx_rect_t){ 4, 0, 1, 1 };        /* x == view_w */
    assert_eq(-1, gfx_present_rects(h, &bad, 1u, &k));
    bad = (gfx_rect_t){ 0, 4, 1, 1 };        /* y == view_h */
    assert_eq(-1, gfx_present_rects(h, &bad, 1u, &k));
    /* Second rect bad → still rejected. */
    gfx_rect_t pair[2] = {
        { 0, 0, 1, 1 },
        { 2, 1, 2, 0 },
    };
    assert_eq(-1, gfx_present_rects(h, pair, 2u, &k));

    /* No ioctl issued for any short-circuit. */
    assert_eq(base, mock_ioctl_count);

    gfx_close(h);
}

static void test_present_rects_errno_passthrough(void)
{
    TEST_SUITE("present_rects: errno verbatim, completed_out on failure");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);

    gfx_rect_t rects[2] = {
        { 0, 0, 1, 1 },
        { 2, 1, 2, 1 },
    };
    const int errs[] = { EACCES, EAGAIN, ESTALE, EIO, EINVAL };
    for (int i = 0; i < 5; i++) {
        mock_ioctl_present_rects_rv = -errs[i];
        mock_ioctl_present_rects_completed = 1u;  /* kernel reports k=1 */
        uint32_t k = 99u;
        errno = 0;
        int rc = gfx_present_rects(h, rects, 2u, &k);
        assert_eq(-1, rc);
        assert_eq(errs[i], errno);
        assert_eq(1u, k);   /* k from kernel write-back */
    }

    /* Lost write-back → unknown k folds to 0. */
    mock_ioctl_present_rects_rv = -EFAULT;
    mock_ioctl_present_rects_completed = 0u;
    mock_ioctl_present_rects_no_writeback = 1;
    uint32_t k = 42u;
    assert_eq(-1, gfx_present_rects(h, rects, 2u, &k));
    assert_eq(0u, k);
    mock_ioctl_present_rects_no_writeback = 0;

    mock_ioctl_present_rects_rv = 0;
    gfx_close(h);
}

static void test_present_rects_completed_out_null(void)
{
    TEST_SUITE("present_rects: completed_out == NULL is safe");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);

    gfx_rect_t rects[1] = { { 0, 0, 1, 1 } };
    errno = 0;
    assert_eq(0, gfx_present_rects(h, rects, 1u, NULL));

    /* And on the failure path. */
    mock_ioctl_present_rects_rv = -EACCES;
    assert_eq(-1, gfx_present_rects(h, rects, 1u, NULL));
    mock_ioctl_present_rects_rv = 0;

    /* Short-circuits tolerate NULL too. */
    assert_eq(-1, gfx_present_rects(h, NULL, 1u, NULL));
    assert_eq(-1, gfx_present_rects(h, rects, 0u, NULL));

    gfx_close(h);
}

static void test_present_rects_fullview_no_route(void)
{
    TEST_SUITE("present_rects: full-view rect does NOT route to gfx_present");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);

    int base = mock_ioctl_count;
    gfx_rect_t rects[1] = { { 0, 0, 4, 4 } };   /* == entire view */
    uint32_t k = 0u;
    errno = 0;
    assert_eq(0, gfx_present_rects(h, rects, 1u, &k));
    assert_eq(base + 1, mock_ioctl_count);
    /* The one ioctl is the BATCH command, not GFX_PRESENT. */
    assert_eq((int)GFX_PRESENT_RECTS, (int)mock_ioctl_log[base].cmd);
    assert_eq(1u, k);

    gfx_close(h);
}

static void test_present_rects_clip_independent(void)
{
    TEST_SUITE("present_rects: drawing clip does not affect the request");
    reset_mocks();
    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);

    assert_eq(0, gfx_set_clip(h, 0u, 0u, 1u, 1u));
    int idx = mock_ioctl_count;
    gfx_rect_t rects[1] = { { 1, 1, 3, 3 } };   /* outside the clip */
    uint32_t k = 0u;
    errno = 0;
    assert_eq(0, gfx_present_rects(h, rects, 1u, &k));
    assert_eq(idx + 1, mock_ioctl_count);
    gfx_present_rects_req_t *req =
        (gfx_present_rects_req_t *)mock_ioctl_log[idx].arg;
    assert_not_null(req);
    /* The caller's rect ARRAY pointer passes through verbatim — the
     * clip (drawing-only) neither filtered nor rewrote it. */
    assert_eq((uint64_t)(uintptr_t)rects, req->rects);
    assert_eq(1u, req->count);

    gfx_close(h);
}


/* ══ Section 2: gfx_primitives ══ */
/*
 * test_gfx_primitives.c — libgfx 2D primitives (Task 4)
 *
 * Spec (docs/superpowers/specs/2026-09-30-2d-graphics-api-design.md)
 * §4 ("ABI and userspace API"): point / horizontal line / vertical
 * line / integer Bresenham line (8 octants, both endpoints) / rect
 * / filled rect / opaque sprite blit / color-key sprite blit (key=0
 * is transparent) / mask-bit sprite blit (MSB = leftmost).  All
 * primitives intersect the configured view AND the library-local
 * clip rectangle, silently no-op on empty intersection.  Every
 * coordinate pair is in VIEW-LOCAL space; INT32_MIN/MAX endpoints
 * must not overflow and must not loop forever.  Drawing happens
 * into the handle's private pixels buffer; the test reaches the
 * buffer through the in-tree internal header so the test exercises
 * the SAME code that /bin/test_gfx (Task 5) uses.
 *
 * Test buffer layout (matches spec wording: 7×5 buffer + sentinel
 * word before/after):
 *
 *   struct {
 *       uint32_t sentinel_before[8];   // one row worth of sentinels
 *       uint32_t pixels[BUF_W * BUF_H]; // 7×5 = 35 buffer pixels
 *       uint32_t sentinel_after[8];    // one row worth of sentinels
 *   };
 *
 * The C standard guarantees struct member layout, so sentinel_before
 * lives immediately BEFORE pixels in memory and sentinel_after lives
 * immediately AFTER.  Any out-of-bounds pixel write by the lib (e.g.,
 * y < 0 → writes into sentinel_before; y >= BUF_H → writes into
 * sentinel_after) clobbers a sentinel and the test detects it.
 *
 * The view the lib sees is BUF_W × BUF_H = 7 × 5 (set via
 * info.width and info.height when the test constructs the handle).
 * libgfx indexes pixels as `pixels[y * info.width + x]`; with
 * info.width = 7, the buffer matches that layout exactly.
 */

#include "test_framework.h"
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <gfx.h>
#include <uapi/gfx.h>

/* internal.h is NOT installed to the sysroot; the test reads the
 * handle layout directly through the in-tree include path. */
#include "internal.h"

/* ── Buffer geometry ────────────────────────────────────────── */
#define SENTINEL 0xDEADBEEFu

#define BUF_W 7    /* view width  (= info.width) */
#define BUF_H 5    /* view height (= info.height) */

/* The sentinel slots need to cover one full row of width BUF_W
 * (7 pixels) for the y-axis overflow checks to land somewhere. */
#define SENTINEL_SLOTS 8

typedef struct {
    uint32_t sentinel_before[SENTINEL_SLOTS];
    uint32_t pixels[BUF_W * BUF_H];
    uint32_t sentinel_after[SENTINEL_SLOTS];
} test_buffer_t;

static test_buffer_t test_mem;

static inline uint32_t *view_at(int32_t y, int32_t x)
{
    return &test_mem.pixels[(size_t)y * BUF_W + (size_t)x];
}

static void reset_state(void)
{
    /* Fill sentinels first; clear the buffer to zero.  Drawing a
     * color of 0 will not accidentally match a sentinel. */
    for (size_t i = 0; i < SENTINEL_SLOTS; ++i) {
        test_mem.sentinel_before[i] = SENTINEL;
        test_mem.sentinel_after[i] = SENTINEL;
    }
    for (size_t i = 0; i < BUF_W * BUF_H; ++i) {
        test_mem.pixels[i] = 0u;
    }
}

static int sentinels_intact(void)
{
    for (size_t i = 0; i < SENTINEL_SLOTS; ++i) {
        if (test_mem.sentinel_before[i] != SENTINEL) return 0;
        if (test_mem.sentinel_after[i]  != SENTINEL) return 0;
    }
    return 1;
}

/* Build a freshly opened handle backed by the test buffer.  The
 * handle's `pixels` pointer is forced to point at test_mem.pixels;
 * info.width = BUF_W, info.height = BUF_H match the buffer's
 * contiguous 7×5 layout. */
static gfx_handle_t *open_test_handle(void)
{
    gfx_handle_t *h = (gfx_handle_t *)calloc(1, sizeof(*h));
    /* No fd — the test only exercises the in-memory drawing path;
     * gfx_present would need the fd, but no test in this file
     * calls it. */
    h->fd = -1;
    h->info.width = BUF_W;
    h->info.height = BUF_H;
    h->info.stride = BUF_W * 4u;
    h->info.format = GFX_FORMAT_RGB32;
    h->pixels = test_mem.pixels;
    /* Default clip = full view. */
    h->clip_x = 0;
    h->clip_y = 0;
    h->clip_w = BUF_W;
    h->clip_h = BUF_H;
    return h;
}

/* ── pixel ────────────────────────────────────────────────── */
static void test_pixel_inside_view(void)
{
    TEST_SUITE("pixel: inside view writes the color");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_pixel(h, 3, 2, 0xAABBCCDDu);
    assert_eq((uint32_t)0xAABBCCDDu, *view_at(2, 3));
    assert_true(sentinels_intact());
    free(h);
}

static void test_pixel_outside_view_no_op(void)
{
    TEST_SUITE("pixel: outside view is a no-op");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_pixel(h, -5, 2, 0x11111111u);
    gfx_pixel(h, 100, 2, 0x22222222u);
    gfx_pixel(h, 3, -5, 0x33333333u);
    gfx_pixel(h, 3, 100, 0x44444444u);
    /* The buffer is untouched. */
    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            assert_eq(0u, *view_at(y, x));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_pixel_respects_clip(void)
{
    TEST_SUITE("pixel: respects clip rectangle");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_set_clip(h, 2, 1, 3, 3);  /* x ∈ [2, 5), y ∈ [1, 4) */
    gfx_pixel(h, 1, 1, 0xAAAAAAAAu);  /* inside view, outside clip */
    gfx_pixel(h, 2, 1, 0xBBBBBBBBu);  /* inside clip */
    gfx_pixel(h, 5, 1, 0xCCCCCCCCu);  /* inside view, outside clip */
    gfx_pixel(h, 2, 0, 0xDDDDDDDDu);  /* outside clip */
    assert_eq(0u,                   *view_at(1, 1));
    assert_eq((uint32_t)0xBBBBBBBBu, *view_at(1, 2));
    assert_eq(0u,                   *view_at(1, 5));
    assert_eq(0u,                   *view_at(0, 2));
    assert_true(sentinels_intact());
    free(h);
}

/* ── hline / vline ─────────────────────────────────────────── */
static void test_hline_horizontal_axis(void)
{
    TEST_SUITE("hline: writes row y across [x, x+w)");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_hline(h, 1, 2, 4, 0x12345678u);  /* y=2, x=1..4 inclusive */
    for (int32_t x = 1; x <= 4; ++x) {
        assert_eq((uint32_t)0x12345678u, *view_at(2, x));
    }
    /* Unset columns stay zero */
    assert_eq(0u, *view_at(2, 0));
    assert_eq(0u, *view_at(2, 5));
    /* Other rows untouched */
    for (int32_t y = 0; y < BUF_H; ++y) {
        if (y == 2) continue;
        for (int32_t x = 0; x < BUF_W; ++x) {
            assert_eq(0u, *view_at(y, x));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_hline_clipped_left_and_right(void)
{
    TEST_SUITE("hline: clipped to view");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* Request spans (-3, +5) at y=3 → visible is [0, 5) on row 3. */
    gfx_hline(h, -3, 3, 8, 0xCAFE0001u);
    for (int32_t x = 0; x <= 4; ++x) {
        assert_eq((uint32_t)0xCAFE0001u, *view_at(3, x));
    }
    /* Columns 5..6 untouched */
    assert_eq(0u, *view_at(3, 5));
    assert_eq(0u, *view_at(3, 6));
    assert_true(sentinels_intact());
    free(h);
}

static void test_vline_clipped_top_and_bottom(void)
{
    TEST_SUITE("vline: clipped to view");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_vline(h, 4, -2, 12, 0xBEEF0002u);  /* spans [-2, +10), view y ∈ [0, 5) */
    /* Visible y=0..4 at x=4 */
    for (int32_t y = 0; y < BUF_H; ++y) {
        assert_eq((uint32_t)0xBEEF0002u, *view_at(y, 4));
    }
    /* Other columns untouched */
    for (int32_t x = 0; x < BUF_W; ++x) {
        if (x == 4) continue;
        for (int32_t y = 0; y < BUF_H; ++y) {
            assert_eq(0u, *view_at(y, x));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_hline_completely_outside(void)
{
    TEST_SUITE("hline: completely outside is a no-op");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_hline(h, 0, -10, 7, 0xDEAD0001u);  /* y above view */
    gfx_hline(h, 0, 100, 7, 0xDEAD0002u);  /* y below view */
    gfx_hline(h, -100, 2, 7, 0xDEAD0003u);  /* x entirely negative */
    gfx_hline(h, 100, 2, 7, 0xDEAD0004u);  /* x entirely > view */
    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            assert_eq(0u, *view_at(y, x));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

/* ── rect / fill_rect ──────────────────────────────────────── */
static void test_rect_outline_only(void)
{
    TEST_SUITE("rect: outline only, interior zeroed");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_rect(h, 1, 0, 5, 3, 0xFEEDFACEu);  /* (x=1..5, y=0..2) */
    /* Top edge */
    for (int32_t x = 1; x <= 5; ++x) {
        assert_eq((uint32_t)0xFEEDFACEu, *view_at(0, x));
    }
    /* Bottom edge */
    for (int32_t x = 1; x <= 5; ++x) {
        assert_eq((uint32_t)0xFEEDFACEu, *view_at(2, x));
    }
    /* Left edge */
    for (int32_t y = 0; y <= 2; ++y) {
        assert_eq((uint32_t)0xFEEDFACEu, *view_at(y, 1));
    }
    /* Right edge */
    for (int32_t y = 0; y <= 2; ++y) {
        assert_eq((uint32_t)0xFEEDFACEu, *view_at(y, 5));
    }
    /* Single-row rect reduces to a single hline; the interior
     * cells of the larger rect must NOT be touched. */
    for (int32_t y = 1; y <= 1; ++y) {
        for (int32_t x = 2; x <= 4; ++x) {
            assert_eq(0u, *view_at(y, x));  /* interior stays zero */
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_fill_rect_full(void)
{
    TEST_SUITE("fill_rect: fills the entire buffer");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0xA5A5A5A5u);
    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            assert_eq((uint32_t)0xA5A5A5A5u, *view_at(y, x));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_fill_rect_clipped(void)
{
    TEST_SUITE("fill_rect: clipped to view (negative and oversize coords)");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* Request spans (-3, -2) → (+5, +8).  Visible is the full
     * intersection with view (0, 0, 7, 5): from (0, 0) to (5, 5). */
    gfx_fill_rect(h, -3, -2, 8, 10, 0xCAFEBABEu);
    for (int32_t y = 0; y <= 4; ++y) {
        for (int32_t x = 0; x <= 4; ++x) {
            assert_eq((uint32_t)0xCAFEBABEu, *view_at(y, x));
        }
    }
    /* Last two columns and last row untouched */
    for (int32_t y = 0; y < BUF_H; ++y) {
        assert_eq(0u, *view_at(y, 5));
        assert_eq(0u, *view_at(y, 6));
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_fill_rect_zero_size_no_op(void)
{
    TEST_SUITE("fill_rect: zero w or h is a no-op");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_fill_rect(h, 0, 0, 0, 5, 0xBADD0001u);
    gfx_fill_rect(h, 0, 0, 5, 0, 0xBADD0002u);
    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            assert_eq(0u, *view_at(y, x));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

/* ── Bresenham line: 8 octants + extreme endpoints ─────────── */
static void test_line_horizontal_octant(void)
{
    TEST_SUITE("line: horizontal octant (y constant)");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_line(h, 1, 2, 5, 2, 0x01020304u);
    for (int32_t x = 1; x <= 5; ++x) {
        assert_eq((uint32_t)0x01020304u, *view_at(2, x));
    }
    /* Both endpoints included */
    assert_eq((uint32_t)0x01020304u, *view_at(2, 1));
    assert_eq((uint32_t)0x01020304u, *view_at(2, 5));
    assert_true(sentinels_intact());
    free(h);
}

static void test_line_vertical_octant(void)
{
    TEST_SUITE("line: vertical octant (x constant)");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_line(h, 3, 0, 3, 4, 0x0A0B0C0Du);
    for (int32_t y = 0; y <= 4; ++y) {
        assert_eq((uint32_t)0x0A0B0C0Du, *view_at(y, 3));
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_line_diagonal_octants(void)
{
    /* Four diagonal lines crossing the same pixels — tested in
     * isolation per direction so each color is verifiable.  Each
     * line is drawn on a fresh buffer to avoid colour
     * overwrites. */
    {
        reset_state();
        gfx_handle_t *h = open_test_handle();
        gfx_line(h, 0, 0, 4, 4, 0x10101010u);
        for (int32_t k = 0; k <= 4; ++k) {
            assert_eq((uint32_t)0x10101010u, *view_at(k, k));
        }
        assert_eq((uint32_t)0x10101010u, *view_at(0, 0));
        assert_eq((uint32_t)0x10101010u, *view_at(4, 4));
        assert_true(sentinels_intact());
        free(h);
    }
    {
        reset_state();
        gfx_handle_t *h = open_test_handle();
        gfx_line(h, 4, 0, 0, 4, 0x20202020u);
        for (int32_t k = 0; k <= 4; ++k) {
            assert_eq((uint32_t)0x20202020u, *view_at(k, 4 - k));
        }
        assert_eq((uint32_t)0x20202020u, *view_at(0, 4));
        assert_eq((uint32_t)0x20202020u, *view_at(4, 0));
        assert_true(sentinels_intact());
        free(h);
    }
    {
        reset_state();
        gfx_handle_t *h = open_test_handle();
        gfx_line(h, 0, 4, 4, 0, 0x30303030u);
        for (int32_t k = 0; k <= 4; ++k) {
            assert_eq((uint32_t)0x30303030u, *view_at(4 - k, k));
        }
        assert_eq((uint32_t)0x30303030u, *view_at(4, 0));
        assert_eq((uint32_t)0x30303030u, *view_at(0, 4));
        assert_true(sentinels_intact());
        free(h);
    }
    {
        reset_state();
        gfx_handle_t *h = open_test_handle();
        gfx_line(h, 4, 4, 0, 0, 0x40404040u);
        for (int32_t k = 0; k <= 4; ++k) {
            assert_eq((uint32_t)0x40404040u, *view_at(4 - k, 4 - k));
        }
        assert_eq((uint32_t)0x40404040u, *view_at(4, 4));
        assert_eq((uint32_t)0x40404040u, *view_at(0, 0));
        assert_true(sentinels_intact());
        free(h);
    }
    TEST_SUITE("line: 4 diagonal octants, both endpoints");
}

static void test_line_shallow_octants(void)
{
    TEST_SUITE("line: shallow octants (|dx| > |dy|, 4 directions)");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    /* slope 1/2: from (0,0) to (6,3).  We only assert endpoints
     * — the inner distribution depends on the Bresenham convention. */
    gfx_line(h, 0, 0, 6, 3, 0xA1A1A1A1u);
    assert_eq((uint32_t)0xA1A1A1A1u, *view_at(0, 0));
    assert_eq((uint32_t)0xA1A1A1A1u, *view_at(3, 6));

    /* slope -1/2: from (6,0) to (0,3) */
    gfx_line(h, 6, 0, 0, 3, 0xB2B2B2B2u);
    assert_eq((uint32_t)0xB2B2B2B2u, *view_at(0, 6));
    assert_eq((uint32_t)0xB2B2B2B2u, *view_at(3, 0));

    /* slope 1/2 reversed */
    gfx_line(h, 6, 3, 0, 0, 0xC3C3C3C3u);
    assert_eq((uint32_t)0xC3C3C3C3u, *view_at(3, 6));
    assert_eq((uint32_t)0xC3C3C3C3u, *view_at(0, 0));

    /* slope -1/2 reversed */
    gfx_line(h, 0, 3, 6, 0, 0xD4D4D4D4u);
    assert_eq((uint32_t)0xD4D4D4D4u, *view_at(3, 0));
    assert_eq((uint32_t)0xD4D4D4D4u, *view_at(0, 6));
    assert_true(sentinels_intact());
    free(h);
}

static void test_line_steep_octants(void)
{
    TEST_SUITE("line: steep octants (|dy| > |dx|, 4 directions)");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    /* slope 2: from (0,0) to (3,4). Endpoints are in the buffer. */
    gfx_line(h, 0, 0, 3, 4, 0x1A2B3C4Du);
    assert_eq((uint32_t)0x1A2B3C4Du, *view_at(0, 0));
    assert_eq((uint32_t)0x1A2B3C4Du, *view_at(4, 3));

    /* slope -2: from (3,0) to (0,4).  Endpoints. */
    gfx_line(h, 3, 0, 0, 4, 0x2A2A2A2Au);
    assert_eq((uint32_t)0x2A2A2A2Au, *view_at(0, 3));
    assert_eq((uint32_t)0x2A2A2A2Au, *view_at(4, 0));

    /* slope 2 reversed */
    gfx_line(h, 3, 4, 0, 0, 0x3A3A3A3Au);
    assert_eq((uint32_t)0x3A3A3A3Au, *view_at(4, 3));
    assert_eq((uint32_t)0x3A3A3A3Au, *view_at(0, 0));

    /* slope -2 reversed */
    gfx_line(h, 0, 4, 3, 0, 0x4A4A4A4Au);
    assert_eq((uint32_t)0x4A4A4A4Au, *view_at(4, 0));
    assert_eq((uint32_t)0x4A4A4A4Au, *view_at(0, 3));
    assert_true(sentinels_intact());
    free(h);
}

static void test_line_clipped_to_view(void)
{
    TEST_SUITE("line: long line clipped to view bounds");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* From far outside on both sides; only the visible segment
     * crosses the view.  At least one pixel inside must be drawn. */
    gfx_line(h, -3, 2, 8, 3, 0xABCDEF01u);
    int saw_color = 0;
    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            if (*view_at(y, x) == 0xABCDEF01u) saw_color = 1;
        }
    }
    assert_true(saw_color);
    assert_true(sentinels_intact());
    free(h);
}

static void test_line_completely_outside(void)
{
    TEST_SUITE("line: completely outside is a no-op");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_line(h, -100, -100, -50, -50, 0x0BAD0001u);
    gfx_line(h, 100, 100, 200, 200, 0x0BAD0002u);
    gfx_line(h, -100, 100, 50, -100, 0x0BAD0003u);
    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            assert_eq(0u, *view_at(y, x));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_line_extreme_endpoints_no_overflow(void)
{
    TEST_SUITE("line: INT32_MIN/MAX endpoints do not overflow or loop");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* The canonical overflow test: the algorithm must (a) not
     * loop forever, (b) not write outside the view.  The line
     * from (INT32_MIN, INT32_MIN) to (INT32_MAX, INT32_MAX) DOES
     * cross the (0, 0) → (4, 4) diagonal of the view (the line
     * y = x crosses x = 0..4); the other three lines miss.  We
     * only assert the contract "no buffer overflow", which is
     * what sentinels_intact() checks. */
    gfx_line(h, INT32_MIN, INT32_MIN, INT32_MAX, INT32_MAX, 0xFFFF0001u);
    gfx_line(h, INT32_MIN, INT32_MAX, INT32_MAX, INT32_MIN, 0xFFFF0002u);
    gfx_line(h, INT32_MIN, 0,       INT32_MAX, 0,       0xFFFF0003u);
    gfx_line(h, 0,       INT32_MIN, 0,       INT32_MAX, 0xFFFF0004u);
    assert_true(sentinels_intact());
    free(h);
}

static void test_line_extreme_clip_partial(void)
{
    TEST_SUITE("line: extreme endpoints with a clip that excludes the view");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* Tight clip inside the view; the line crosses the view but
     * never enters the clip rectangle.  The Bresenham clipping
     * must still terminate without overflow. */
    gfx_set_clip(h, 2, 2, 2, 2);
    gfx_line(h, INT32_MIN, INT32_MIN, INT32_MAX, INT32_MAX, 0xFEED0001u);
    assert_true(sentinels_intact());
    free(h);
}

/* ── sprite: opaque, color-key, mask, stride ───────────────── */
static void test_sprite_opaque_with_stride_padding(void)
{
    TEST_SUITE("sprite: opaque blit, source stride > src_w*4");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* 3×2 sprite with 16-byte (4-pixel) stride padding per row:
     * src layout (one pixel = 4 bytes):
     *   row 0: p0 p1 p2 PAD
     *   row 1: p3 p4 p5 PAD
     */
    uint32_t src[2 * 4] = {
        0x11111111u, 0x22222222u, 0x33333333u, 0xDEADDEADu,
        0x44444444u, 0x55555555u, 0x66666666u, 0xDEADDEADu,
    };
    /* Draw at (1, 1) of the view → fills a 3x2 block at rows 1..2,
     * cols 1..3. */
    gfx_sprite_blit(h, 1, 1, src, 4 * 4, 3, 2, false, 0u);
    assert_eq((uint32_t)0x11111111u, *view_at(1, 1));
    assert_eq((uint32_t)0x22222222u, *view_at(1, 2));
    assert_eq((uint32_t)0x33333333u, *view_at(1, 3));
    assert_eq((uint32_t)0x44444444u, *view_at(2, 1));
    assert_eq((uint32_t)0x55555555u, *view_at(2, 2));
    assert_eq((uint32_t)0x66666666u, *view_at(2, 3));
    /* Sprite stride padding MUST NOT contaminate the destination. */
    assert_true(sentinels_intact());
    free(h);
}

static void test_sprite_opaque_with_byte_stride(void)
{
    TEST_SUITE("sprite: byte stride need not be pixel aligned");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    _Alignas(4) uint8_t bytes[26] = {0};
    const uint32_t values[6] = {
        0x11111111u, 0x22222222u, 0x33333333u,
        0x44444444u, 0x55555555u, 0x66666666u,
    };
    for (size_t col = 0; col < 3; ++col) {
        memcpy(bytes + col * 4, &values[col], 4);
        memcpy(bytes + 13 + col * 4, &values[3 + col], 4);
    }
    gfx_sprite_blit(h, 1, 1, (const uint32_t *)bytes, 13, 3, 2,
                    false, 0u);
    for (int32_t row = 0; row < 2; ++row) {
        for (int32_t col = 0; col < 3; ++col) {
            assert_eq(values[row * 3 + col], *view_at(1 + row, 1 + col));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_sprite_mask_with_byte_stride(void)
{
    TEST_SUITE("sprite: mask blit honors byte stride");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    _Alignas(4) uint8_t bytes[26] = {0};
    const uint32_t values[6] = {
        0x11111111u, 0x22222222u, 0x33333333u,
        0x44444444u, 0x55555555u, 0x66666666u,
    };
    for (size_t col = 0; col < 3; ++col) {
        memcpy(bytes + col * 4, &values[col], 4);
        memcpy(bytes + 13 + col * 4, &values[3 + col], 4);
    }
    const uint8_t mask[2] = {0xA0u, 0x60u};
    gfx_sprite_blit_mask(h, 1, 1, (const uint32_t *)bytes, 13,
                         mask, 1, 3, 2);
    assert_eq(values[0], *view_at(1, 1));
    assert_eq(0u, *view_at(1, 2));
    assert_eq(values[2], *view_at(1, 3));
    assert_eq(0u, *view_at(2, 1));
    assert_eq(values[4], *view_at(2, 2));
    assert_eq(values[5], *view_at(2, 3));
    assert_true(sentinels_intact());
    free(h);
}

static void test_sprite_color_key_black_transparent(void)
{
    TEST_SUITE("sprite: color_key=0 is transparent (key includes black)");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* Seed the destination with a known color so we can confirm
     * the transparent pixel kept it. */
    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x99999999u);
    /* 3×1 sprite: middle pixel is key color (black). */
    uint32_t src[3] = {
        0x11223344u,
        0x00000000u,  /* transparent */
        0x55667788u,
    };
    gfx_sprite_blit(h, 0, 0, src, 3 * 4, 3, 1, true, 0u);
    /* Pixel at (0,0) and (0,2) are overwritten; pixel at (0,1)
     * keeps the background because the source matches the
     * color key (key=0). */
    assert_eq((uint32_t)0x11223344u, *view_at(0, 0));
    assert_eq((uint32_t)0x99999999u, *view_at(0, 1));
    assert_eq((uint32_t)0x55667788u, *view_at(0, 2));
    free(h);
}

static void test_sprite_color_key_nonzero(void)
{
    TEST_SUITE("sprite: non-zero color key is also transparent");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x77777777u);
    uint32_t src[4] = {
        0xAAAA0001u, 0xBEEF0002u, 0xAAAA0003u, 0xAAAA0004u,
    };
    gfx_sprite_blit(h, 0, 0, src, 4 * 4, 4, 1, true, 0xBEEF0002u);
    /* Only the second pixel was key=0xBEEF0002 → kept background. */
    assert_eq((uint32_t)0xAAAA0001u, *view_at(0, 0));
    assert_eq((uint32_t)0x77777777u, *view_at(0, 1));
    assert_eq((uint32_t)0xAAAA0003u, *view_at(0, 2));
    assert_eq((uint32_t)0xAAAA0004u, *view_at(0, 3));
    free(h);
}

static void test_sprite_color_key_disabled(void)
{
    TEST_SUITE("sprite: use_color_key=false disables transparency");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x88888888u);
    uint32_t src[3] = {
        0x11111111u, 0x00000000u, 0x22222222u,
    };
    gfx_sprite_blit(h, 0, 0, src, 3 * 4, 3, 1, false, 0u);
    /* All three pixels copied even though one is black. */
    assert_eq((uint32_t)0x11111111u, *view_at(0, 0));
    assert_eq((uint32_t)0x00000000u, *view_at(0, 1));
    assert_eq((uint32_t)0x22222222u, *view_at(0, 2));
    free(h);
}

static void test_sprite_clip_and_partial(void)
{
    TEST_SUITE("sprite: clipped to view + clip rectangle");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* Tight clip: x ∈ [2, 4), y ∈ [1, 3) — a 2x2 visible rect. */
    gfx_set_clip(h, 2, 1, 2, 2);
    uint32_t src[3 * 3] = {
        0xAA000001u, 0xAA000002u, 0xAA000003u,
        0xAA000004u, 0xAA000005u, 0xAA000006u,
        0xAA000007u, 0xAA000008u, 0xAA000009u,
    };
    /* Sprite drawn at (2, 1): sprite pixel (sx, sy) lands at
     * destination (2 + sx, 1 + sy).  The clip allows destination
     * (2..3, 1..2), which corresponds to sprite (0..1, 0..1). */
    gfx_sprite_blit(h, 2, 1, src, 3 * 4, 3, 3, false, 0u);
    assert_eq((uint32_t)0xAA000001u, *view_at(1, 2));
    assert_eq((uint32_t)0xAA000002u, *view_at(1, 3));
    assert_eq((uint32_t)0xAA000004u, *view_at(2, 2));
    assert_eq((uint32_t)0xAA000005u, *view_at(2, 3));
    /* Outside the clip rectangle stays zero */
    assert_eq(0u, *view_at(1, 1));
    assert_eq(0u, *view_at(1, 4));
    assert_eq(0u, *view_at(2, 1));
    assert_eq(0u, *view_at(2, 4));
    assert_true(sentinels_intact());
    free(h);
}

static void test_sprite_mask_bit_order(void)
{
    TEST_SUITE("sprite: mask is MSB-first, 1 means copy");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* 8-pixel-wide sprite row.  Mask byte 0xA5 = 10100101:
     *   bit 7 (leftmost) = 1 → copy pixel 0
     *   bit 6           = 0 → skip pixel 1
     *   bit 5           = 1 → copy pixel 2
     *   bit 4           = 0 → skip pixel 3
     *   bit 3           = 0 → skip pixel 4
     *   bit 2           = 1 → copy pixel 5
     *   bit 1           = 0 → skip pixel 6
     *   bit 0 (rightmost) = 1 → copy pixel 7
     */
    uint32_t src[8] = {
        0xC0000001u, 0xC0000002u, 0xC0000003u, 0xC0000004u,
        0xC0000005u, 0xC0000006u, 0xC0000007u, 0xC0000008u,
    };
    uint8_t  mask[1] = { 0xA5u };
    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x77777777u);
    /* Draw a 7-wide sprite at (0, 0); only 7 mask bits apply
     * because the buffer is only 7 wide.  Bit 0 (rightmost) is
     * outside the destination — it must not write anywhere. */
    gfx_sprite_blit_mask(h, 0, 0, src, 8 * 4, mask, 1, 8, 1);
    assert_eq((uint32_t)0xC0000001u, *view_at(0, 0));
    assert_eq((uint32_t)0x77777777u, *view_at(0, 1));
    assert_eq((uint32_t)0xC0000003u, *view_at(0, 2));
    assert_eq((uint32_t)0x77777777u, *view_at(0, 3));
    assert_eq((uint32_t)0x77777777u, *view_at(0, 4));
    assert_eq((uint32_t)0xC0000006u, *view_at(0, 5));
    assert_eq((uint32_t)0x77777777u, *view_at(0, 6));
    /* Mask bit 0 would have copied src[7] at destination col 7
     * — but the destination is only 7 wide, so col 7 is past the
     * view.  The bit must not write anywhere.  The sentinel after
     * the buffer catches a buffer-overrun. */
    assert_true(sentinels_intact());
    free(h);
}

static void test_sprite_mask_padded_stride(void)
{
    TEST_SUITE("sprite: mask stride padding is ignored");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* 8-pixel-wide sprite, 2 rows.  Mask row stride is 4 bytes
     * but the row only uses 1 byte; the extra 3 bytes per row are
     * ignored. */
    uint32_t src[8 * 2] = {
        0xD0000001u, 0xD0000002u, 0xD0000003u, 0xD0000004u,
        0xD0000005u, 0xD0000006u, 0xD0000007u, 0xD0000008u,
        0xD0000011u, 0xD0000012u, 0xD0000013u, 0xD0000014u,
        0xD0000015u, 0xD0000016u, 0xD0000017u, 0xD0000018u,
    };
    uint8_t mask[4 * 2] = {
        /* row 0: copy pixel 0, skip 1..7 */
        0x80u, 0x00u, 0x00u, 0x00u,
        /* row 1: copy pixel 7, skip 0..6 */
        0x01u, 0x00u, 0x00u, 0x00u,
    };
    /* Draw a 7-wide sprite at (0, 0); mask covers bits for src
     * pixels 0..7, but the destination is only 7 columns wide.
     * For row 1 mask 0x01: bit 0 means copy pixel 7 → but pixel
     * 7 is past the destination.  The lib must not write there.
     * The sentinel after the buffer catches a buffer-overrun. */
    gfx_sprite_blit_mask(h, 0, 0, src, 8 * 4, mask, 4, 8, 2);
    assert_eq((uint32_t)0xD0000001u, *view_at(0, 0));
    assert_eq((uint32_t)0u,           *view_at(0, 1));
    assert_eq((uint32_t)0u,           *view_at(1, 0));
    assert_true(sentinels_intact());
    free(h);
}

static void test_sprite_completely_outside(void)
{
    TEST_SUITE("sprite: completely outside view is a no-op");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    uint32_t src[4] = { 0x1u, 0x2u, 0x3u, 0x4u };
    gfx_sprite_blit(h, -100, -100, src, 4 * 4, 2, 2, false, 0u);
    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            assert_eq(0u, *view_at(y, x));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

/* ── glyph: opaque, transparent bg, clipping, padding ───────── */
static void test_glyph_opaque_fg_bg(void)
{
    TEST_SUITE("glyph: opaque writes fgc for 1 and bgc for 0");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    uint8_t mask[2] = { 0x90u, 0x60u }; /* row 0: 1001, row 1: 0110 */
    uint32_t fgc = 0xFFFFFFFFu;
    uint32_t bgc = 0x11223344u;

    gfx_draw_glyph(h, 1, 1, mask, 1, 4, 2, fgc, bgc, true);

    /* Row 1 */
    assert_eq(fgc, *view_at(1, 1));
    assert_eq(bgc, *view_at(1, 2));
    assert_eq(bgc, *view_at(1, 3));
    assert_eq(fgc, *view_at(1, 4));
    /* Row 2 */
    assert_eq(bgc, *view_at(2, 1));
    assert_eq(fgc, *view_at(2, 2));
    assert_eq(fgc, *view_at(2, 3));
    assert_eq(bgc, *view_at(2, 4));

    /* Untouched pixels */
    assert_eq(0u, *view_at(0, 0));
    assert_eq(0u, *view_at(3, 1));
    assert_true(sentinels_intact());
    free(h);
}

static void test_glyph_transparent_bg(void)
{
    TEST_SUITE("glyph: transparent background preserves destination");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x77777777u);
    uint8_t mask[2] = { 0x90u, 0x60u };
    uint32_t fgc = 0xAABBCCDDu;

    gfx_draw_glyph(h, 1, 1, mask, 1, 4, 2, fgc, 0x00000000u, false);

    /* Row 1: 1001 -> fgc, bg, bg, fgc */
    assert_eq(fgc, *view_at(1, 1));
    assert_eq(0x77777777u, *view_at(1, 2));
    assert_eq(0x77777777u, *view_at(1, 3));
    assert_eq(fgc, *view_at(1, 4));
    /* Row 2: 0110 -> bg, fgc, fgc, bg */
    assert_eq(0x77777777u, *view_at(2, 1));
    assert_eq(fgc, *view_at(2, 2));
    assert_eq(fgc, *view_at(2, 3));
    assert_eq(0x77777777u, *view_at(2, 4));

    assert_true(sentinels_intact());
    free(h);
}

static void test_glyph_clipped_partial(void)
{
    TEST_SUITE("glyph: clipped across boundaries");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* 4x2 glyph placed at (-2, -1):
     * visible part is only rows y in [0..0], cols x in [0..1]
     * which corresponds to src row 1, src cols 2..3 (mask row 1: 0x60 = 0110 -> 1, 0) */
    uint8_t mask[2] = { 0x90u, 0x60u };
    uint32_t fgc = 0xFF00FF00u;
    uint32_t bgc = 0x00FF00FFu;

    gfx_draw_glyph(h, -2, -1, mask, 1, 4, 2, fgc, bgc, true);

    assert_eq(fgc, *view_at(0, 0)); /* src_col 2 = 1 */
    assert_eq(bgc, *view_at(0, 1)); /* src_col 3 = 0 */
    assert_eq(0u, *view_at(0, 2));
    assert_eq(0u, *view_at(1, 0));
    assert_true(sentinels_intact());
    free(h);
}

static void test_glyph_stride_padding(void)
{
    TEST_SUITE("glyph: stride padding bytes ignored");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    /* 4x1 glyph, mask_stride = 2 (1 extra padding byte) */
    uint8_t mask[2] = { 0x80u, 0xFFu }; /* 1000 ..., padding 0xFF */
    uint32_t fgc = 0x11111111u;
    uint32_t bgc = 0x22222222u;

    gfx_draw_glyph(h, 0, 0, mask, 2, 4, 1, fgc, bgc, true);

    assert_eq(fgc, *view_at(0, 0));
    assert_eq(bgc, *view_at(0, 1));
    assert_eq(bgc, *view_at(0, 2));
    assert_eq(bgc, *view_at(0, 3));
    assert_eq(0u, *view_at(0, 4));
    assert_true(sentinels_intact());
    free(h);
}

static void test_glyph_null_and_zero_safety(void)
{
    TEST_SUITE("glyph: NULL and zero size safe no-ops");
    reset_state();
    gfx_handle_t *h = open_test_handle();
    uint8_t mask[1] = { 0x80u };

    gfx_draw_glyph(NULL, 0, 0, mask, 1, 4, 1, 0xFFu, 0x00u, true);
    gfx_draw_glyph(h, 0, 0, NULL, 1, 4, 1, 0xFFu, 0x00u, true);
    gfx_draw_glyph(h, 0, 0, mask, 1, 0, 1, 0xFFu, 0x00u, true);
    gfx_draw_glyph(h, 0, 0, mask, 1, 4, 0, 0xFFu, 0x00u, true);
    gfx_draw_glyph(h, 0, 0, mask, 0, 4, 1, 0xFFu, 0x00u, true); /* stride < 1 */

    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            assert_eq(0u, *view_at(y, x));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_scroll_full_view_up(void)
{
    TEST_SUITE("scroll: full view shift up");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            *view_at(y, x) = (uint32_t)((y + 1) * 0x10);
        }
    }

    gfx_scroll(h, 0, -2, 0x99u);

    for (int32_t x = 0; x < BUF_W; ++x) {
        assert_eq(0x30u, *view_at(0, x));
        assert_eq(0x40u, *view_at(1, x));
        assert_eq(0x50u, *view_at(2, x));
        assert_eq(0x99u, *view_at(3, x));
        assert_eq(0x99u, *view_at(4, x));
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_scroll_full_view_down(void)
{
    TEST_SUITE("scroll: full view shift down");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            *view_at(y, x) = (uint32_t)((y + 1) * 0x10);
        }
    }

    gfx_scroll(h, 0, 2, 0x88u);

    for (int32_t x = 0; x < BUF_W; ++x) {
        assert_eq(0x88u, *view_at(0, x));
        assert_eq(0x88u, *view_at(1, x));
        assert_eq(0x10u, *view_at(2, x));
        assert_eq(0x20u, *view_at(3, x));
        assert_eq(0x30u, *view_at(4, x));
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_scroll_horizontal(void)
{
    TEST_SUITE("scroll: horizontal shift left");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            *view_at(y, x) = (uint32_t)(x + 1);
        }
    }

    gfx_scroll(h, -2, 0, 0xEEu);

    for (int32_t y = 0; y < BUF_H; ++y) {
        assert_eq(3u, *view_at(y, 0));
        assert_eq(4u, *view_at(y, 1));
        assert_eq(5u, *view_at(y, 2));
        assert_eq(6u, *view_at(y, 3));
        assert_eq(7u, *view_at(y, 4));
        assert_eq(0xEEu, *view_at(y, 5));
        assert_eq(0xEEu, *view_at(y, 6));
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_scroll_exceeds_bounds(void)
{
    TEST_SUITE("scroll: shift >= dimension fills view");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            *view_at(y, x) = 0x11u;
        }
    }

    gfx_scroll(h, 0, -10, 0x77u);

    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            assert_eq(0x77u, *view_at(y, x));
        }
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_scroll_clipped(void)
{
    TEST_SUITE("scroll: inside clipped rect");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    for (int32_t y = 0; y < BUF_H; ++y) {
        for (int32_t x = 0; x < BUF_W; ++x) {
            *view_at(y, x) = (uint32_t)((y + 1) * 0x10 + x);
        }
    }

    /* Clip to x in [1..4], y in [1..3] -> w=4, h=3 */
    gfx_set_clip(h, 1, 1, 4, 3);
    gfx_scroll(h, 0, -1, 0x55u);

    /* Pixels outside clip rectangle remain untouched */
    for (int32_t x = 0; x < BUF_W; ++x) {
        assert_eq((uint32_t)(0x10 + x), *view_at(0, x)); /* y=0 untouched */
        assert_eq((uint32_t)(0x50 + x), *view_at(4, x)); /* y=4 untouched */
    }
    for (int32_t y = 1; y <= 3; ++y) {
        assert_eq((uint32_t)((y + 1) * 0x10), *view_at(y, 0)); /* x=0 untouched */
        assert_eq((uint32_t)((y + 1) * 0x10 + 5), *view_at(y, 5)); /* x=5 untouched */
        assert_eq((uint32_t)((y + 1) * 0x10 + 6), *view_at(y, 6)); /* x=6 untouched */
    }

    /* Inside clip: y=1 gets old y=2, y=2 gets old y=3, y=3 gets fill 0x55 */
    for (int32_t x = 1; x <= 4; ++x) {
        assert_eq((uint32_t)(0x30 + x), *view_at(1, x));
        assert_eq((uint32_t)(0x40 + x), *view_at(2, x));
        assert_eq(0x55u, *view_at(3, x));
    }
    assert_true(sentinels_intact());
    free(h);
}

static void test_scroll_null_and_zero_safety(void)
{
    TEST_SUITE("scroll: NULL and zero delta safety");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    *view_at(0, 0) = 0xAAu;
    gfx_scroll(NULL, 0, -1, 0xFFu);
    gfx_scroll(h, 0, 0, 0xFFu);

    assert_eq(0xAAu, *view_at(0, 0));
    assert_true(sentinels_intact());
    free(h);
}
TEST_FUNC(test_sprite_argb_alpha_blend)
{
    TEST_SUITE("sprite: ARGB8888 straight-alpha blend and byte stride");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x00204080u);

    /* 3x2 ARGB8888 sprite packed with 13-byte row stride (1 byte padding). */
    uint32_t row0[3] = {
        0x00FF0000u, /* alpha=0 -> dst unchanged (0x00204080) */
        0xFF102030u, /* alpha=255 -> opaque RGB24 (0x00102030) */
        0x80FF8000u, /* alpha=128 over 0x204080 -> R=144(0x90), G=96(0x60), B=64(0x40) */
    };
    uint32_t row1[3] = {
        0x40FFFFFFu, /* alpha=64 over 0x204080 -> R=88(0x58), G=112(0x70), B=160(0xA0) */
        0x00000000u, /* alpha=0 -> dst unchanged */
        0xFFABCDEFu, /* alpha=255 -> 0x00ABCDEF */
    };
    uint8_t bytes[2 * 13];
    memset(bytes, 0xCC, sizeof(bytes));
    memcpy(bytes + 0, row0, sizeof(row0));
    memcpy(bytes + 13, row1, sizeof(row1));

    gfx_sprite_blit_argb(h, 1, 1, (const uint32_t *)bytes, 13, 3, 2);

    assert_eq(0x00204080u, *view_at(1, 1));
    assert_eq(0x00102030u, *view_at(1, 2));
    assert_eq(0x00906040u, *view_at(1, 3));
    assert_eq(0x005870A0u, *view_at(2, 1));
    assert_eq(0x00204080u, *view_at(2, 2));
    assert_eq(0x00ABCDEFu, *view_at(2, 3));
    assert_eq(0x00204080u, *view_at(0, 0));
    assert_true(sentinels_intact());
    free(h);
}

TEST_FUNC(test_sprite_argb_clipped_and_null_safety)
{
    TEST_SUITE("sprite: ARGB8888 clipping and NULL/stride guards");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x00101010u);
    uint32_t src[4] = {
        0xFF111111u, 0xFF222222u,
        0xFF333333u, 0x80F0F0F0u,
    };

    /* Null / zero / under-stride guards are silent no-ops */
    gfx_sprite_blit_argb(NULL, 0, 0, src, 8, 2, 2);
    gfx_sprite_blit_argb(h, 0, 0, NULL, 8, 2, 2);
    gfx_sprite_blit_argb(h, 0, 0, src, 8, 0, 2);
    gfx_sprite_blit_argb(h, 0, 0, src, 8, 2, 0);
    gfx_sprite_blit_argb(h, 0, 0, src, 4, 2, 2); /* stride < 2*4 */
    assert_eq(0x00101010u, *view_at(0, 0));

    /* Place at (-1, -1) so only bottom-right pixel (1,1) lands at (0,0) */
    gfx_sprite_blit_argb(h, -1, -1, src, 8, 2, 2);
    /* (0xF0 * 128 + 0x10 * 127 + 127) / 255 = (30720 + 2032 + 127) / 255 = 128 = 0x80 */
    assert_eq(0x00808080u, *view_at(0, 0));
    assert_eq(0x00101010u, *view_at(0, 1));
    assert_eq(0x00101010u, *view_at(1, 0));
    assert_true(sentinels_intact());
    free(h);
}

TEST_FUNC(test_glyph_alpha_blend_and_stride)
{
    TEST_SUITE("glyph_alpha: 8-bpp coverage blend and stride padding");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x00204080u);

    /* 3x2 alpha bitmap with stride=5 (2 padding bytes per row) */
    const uint8_t alpha[2 * 5] = {
        0u, 255u, 128u, 0xFFu, 0xFFu,
        64u, 0u,  255u, 0xFFu, 0xFFu,
    };
    gfx_draw_glyph_alpha(h, 1, 1, alpha, 5, 3, 2, 0xAAFF8000u);

    assert_eq(0x00204080u, *view_at(1, 1)); /* a=0 untouched */
    assert_eq(0x00FF8000u, *view_at(1, 2)); /* a=255 fg RGB24 (top byte cleared) */
    assert_eq(0x00906040u, *view_at(1, 3)); /* a=128 blended */
    /* a=64: R=(255*64+32*191+127)/255=88(0x58), G=(128*64+64*191+127)/255=80(0x50), B=(0*64+128*191+127)/255=96(0x60) */
    assert_eq(0x00585060u, *view_at(2, 1));
    assert_eq(0x00204080u, *view_at(2, 2));
    assert_eq(0x00FF8000u, *view_at(2, 3));
    assert_true(sentinels_intact());
    free(h);
}

TEST_FUNC(test_glyph_alpha_clipped_and_null_safety)
{
    TEST_SUITE("glyph_alpha: clipping and NULL/stride guards");
    reset_state();
    gfx_handle_t *h = open_test_handle();

    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x00101010u);
    const uint8_t alpha[4] = { 255u, 255u, 255u, 128u };

    gfx_draw_glyph_alpha(NULL, 0, 0, alpha, 2, 2, 2, 0x00F0F0F0u);
    gfx_draw_glyph_alpha(h, 0, 0, NULL, 2, 2, 2, 0x00F0F0F0u);
    gfx_draw_glyph_alpha(h, 0, 0, alpha, 2, 0, 2, 0x00F0F0F0u);
    gfx_draw_glyph_alpha(h, 0, 0, alpha, 2, 2, 0, 0x00F0F0F0u);
    gfx_draw_glyph_alpha(h, 0, 0, alpha, 1, 2, 2, 0x00F0F0F0u); /* stride < w */
    assert_eq(0x00101010u, *view_at(0, 0));

    gfx_set_clip(h, 1, 1, 1, 1);
    gfx_draw_glyph_alpha(h, 0, 0, alpha, 2, 2, 2, 0x00F0F0F0u);
    assert_eq(0x00101010u, *view_at(0, 0));
    assert_eq(0x00808080u, *view_at(1, 1));
    assert_eq(0x00101010u, *view_at(1, 0));
    assert_eq(0x00101010u, *view_at(0, 1));
    assert_true(sentinels_intact());
    free(h);
}

TEST_FUNC(test_sprite_blit_scaled_modes_and_clip)
{
    TEST_SUITE("sprite_blit_scaled: 2x fast path, 1.5x general, and clip invariance");
    uint32_t src[4] = {
        0x110000u, 0x220000u,
        0x001100u, 0x002200u,
    };

    /* 2x fast path: 2x2 -> 4x4 inside 7x5 view */
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x000000u);
    gfx_sprite_blit_scaled(h, 1, 1, 4u, 4u, src, 8u, 2u, 2u);
    assert_eq(*view_at(1, 1), 0x110000u);
    assert_eq(*view_at(1, 2), 0x110000u);
    assert_eq(*view_at(1, 3), 0x220000u);
    assert_eq(*view_at(1, 4), 0x220000u);
    assert_eq(*view_at(3, 1), 0x001100u);
    assert_eq(*view_at(4, 4), 0x002200u);
    assert_eq(*view_at(1, 0), 0x000000u);
    assert_eq(*view_at(1, 5), 0x000000u);
    assert_true(sentinels_intact());
    free(h);

    /* 1.5x general nearest-neighbor: 2x2 -> 3x3, plus clip invariance */
    uint32_t expected[BUF_H][BUF_W];
    reset_state();
    h = open_test_handle();
    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x000000u);
    gfx_sprite_blit_scaled(h, 1, 1, 3u, 3u, src, 8u, 2u, 2u);
    for (uint32_t y = 0u; y < BUF_H; y++) {
        for (uint32_t x = 0u; x < BUF_W; x++) {
            expected[y][x] = *view_at(y, x);
        }
    }
    assert_true(sentinels_intact());
    free(h);

    reset_state();
    h = open_test_handle();
    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x000000u);
    gfx_set_clip(h, 2, 2, 2u, 2u);
    gfx_sprite_blit_scaled(h, 1, 1, 3u, 3u, src, 8u, 2u, 2u);
    for (uint32_t y = 2u; y < 4u; y++) {
        for (uint32_t x = 2u; x < 4u; x++) {
            assert_eq(*view_at(y, x), expected[y][x]);
        }
    }
    assert_eq(*view_at(2, 1), 0x000000u);
    assert_eq(*view_at(2, 4), 0x000000u);
    assert_true(sentinels_intact());
    free(h);
}

TEST_FUNC(test_glyph_mask_stride_2)
{
    TEST_SUITE("glyph: 12px wide glyph with mask_stride == 2");
    /* 12x2 glyph (mask_stride == 2) placed at dx=-6 so bits 6..11 map to x=0..5 */
    uint8_t mask[4] = {
        0x02u, 0x10u, /* bit 6 (0x02) -> x=0, bit 11 (byte1 0x10) -> x=5 */
        0x01u, 0x80u, /* bit 7 (0x01) -> x=1, bit 8  (byte1 0x80) -> x=2 */
    };
    reset_state();
    gfx_handle_t *h = open_test_handle();
    gfx_fill_rect(h, 0, 0, BUF_W, BUF_H, 0x000000u);
    gfx_draw_glyph(h, -6, 1, mask, 2u, 12u, 2u, 0xFFFFFFu, 0x102030u, true);
    assert_eq(*view_at(1, 0), 0xFFFFFFu);
    assert_eq(*view_at(1, 1), 0x102030u);
    assert_eq(*view_at(1, 5), 0xFFFFFFu);
    assert_eq(*view_at(1, 6), 0x000000u);
    assert_eq(*view_at(2, 1), 0xFFFFFFu);
    assert_eq(*view_at(2, 2), 0xFFFFFFu);
    assert_eq(*view_at(2, 3), 0x102030u);
    assert_true(sentinels_intact());
    free(h);
}



HOST_CASE(HOSTTEST_SUITE_ID, client_test_open_happy_path, reset_mocks, test_open_happy_path, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_open_enoint_normalized_to_enodev, reset_mocks, test_open_enoint_normalized_to_enodev, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_open_enfile_is_preserved, reset_mocks, test_open_enfile_is_preserved, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_open_create_view_failure_cleanup, reset_mocks, test_open_create_view_failure_cleanup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_open_get_info_failure_cleanup, reset_mocks, test_open_get_info_failure_cleanup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_open_pixel_alloc_failure_cleanup, reset_mocks, test_open_pixel_alloc_failure_cleanup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_get_info_null_returns_zero_with_einval, reset_mocks, test_get_info_null_returns_zero_with_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_get_info_valid_handle_returns_stored_info, reset_mocks, test_get_info_valid_handle_returns_stored_info, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_set_clip_null_returns_einval, reset_mocks, test_set_clip_null_returns_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_set_clip_valid_does_no_ioctl, reset_mocks, test_set_clip_valid_does_no_ioctl, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_issues_exactly_one_ioctl, reset_mocks, test_present_issues_exactly_one_ioctl, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_null_returns_einval, reset_mocks, test_present_null_returns_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_propagates_einval, reset_mocks, test_present_propagates_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_propagates_switch_errnos, reset_mocks, test_present_propagates_switch_errnos, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_close_null_is_safe, reset_mocks, test_close_null_is_safe, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_req_pixel_pointer_is_buffer, reset_mocks, test_present_req_pixel_pointer_is_buffer, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_ownership_invalid_arguments_no_ioctl, reset_mocks, test_ownership_invalid_arguments_no_ioctl, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_ownership_no_arg_commands_explicit_zero_arg, reset_mocks, test_ownership_no_arg_commands_explicit_zero_arg, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_ownership_success_preserves_errno, reset_mocks, test_ownership_success_preserves_errno, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_replace_fallback_arguments_and_reserved, reset_mocks, test_replace_fallback_arguments_and_reserved, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_ownership_error_propagation, reset_mocks, test_ownership_error_propagation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_get_display_state_populates_output, reset_mocks, test_get_display_state_populates_output, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_rect_request_and_errno, reset_mocks, test_present_rect_request_and_errno, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_bind_input_lifecycle, reset_mocks, test_bind_input_lifecycle, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_bind_input_errors_and_arguments, reset_mocks, test_bind_input_errors_and_arguments, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_rects_one_ioctl_request_shape, reset_mocks, test_present_rects_one_ioctl_request_shape, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_rects_shortcircuit_no_ioctl, reset_mocks, test_present_rects_shortcircuit_no_ioctl, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_rects_errno_passthrough, reset_mocks, test_present_rects_errno_passthrough, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_rects_completed_out_null, reset_mocks, test_present_rects_completed_out_null, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_rects_fullview_no_route, reset_mocks, test_present_rects_fullview_no_route, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, client_test_present_rects_clip_independent, reset_mocks, test_present_rects_clip_independent, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_pixel_inside_view, reset_mocks, test_pixel_inside_view, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_pixel_outside_view_no_op, reset_mocks, test_pixel_outside_view_no_op, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_pixel_respects_clip, reset_mocks, test_pixel_respects_clip, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_hline_horizontal_axis, reset_mocks, test_hline_horizontal_axis, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_hline_clipped_left_and_right, reset_mocks, test_hline_clipped_left_and_right, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_vline_clipped_top_and_bottom, reset_mocks, test_vline_clipped_top_and_bottom, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_hline_completely_outside, reset_mocks, test_hline_completely_outside, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_rect_outline_only, reset_mocks, test_rect_outline_only, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_fill_rect_full, reset_mocks, test_fill_rect_full, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_fill_rect_clipped, reset_mocks, test_fill_rect_clipped, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_fill_rect_zero_size_no_op, reset_mocks, test_fill_rect_zero_size_no_op, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_line_horizontal_octant, reset_mocks, test_line_horizontal_octant, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_line_vertical_octant, reset_mocks, test_line_vertical_octant, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_line_diagonal_octants, reset_mocks, test_line_diagonal_octants, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_line_shallow_octants, reset_mocks, test_line_shallow_octants, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_line_steep_octants, reset_mocks, test_line_steep_octants, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_line_clipped_to_view, reset_mocks, test_line_clipped_to_view, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_line_completely_outside, reset_mocks, test_line_completely_outside, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_line_extreme_endpoints_no_overflow, reset_mocks, test_line_extreme_endpoints_no_overflow, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_line_extreme_clip_partial, reset_mocks, test_line_extreme_clip_partial, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_opaque_with_stride_padding, reset_mocks, test_sprite_opaque_with_stride_padding, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_opaque_with_byte_stride, reset_mocks, test_sprite_opaque_with_byte_stride, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_mask_with_byte_stride, reset_mocks, test_sprite_mask_with_byte_stride, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_color_key_black_transparent, reset_mocks, test_sprite_color_key_black_transparent, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_color_key_nonzero, reset_mocks, test_sprite_color_key_nonzero, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_color_key_disabled, reset_mocks, test_sprite_color_key_disabled, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_clip_and_partial, reset_mocks, test_sprite_clip_and_partial, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_mask_bit_order, reset_mocks, test_sprite_mask_bit_order, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_mask_padded_stride, reset_mocks, test_sprite_mask_padded_stride, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_completely_outside, reset_mocks, test_sprite_completely_outside, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_glyph_opaque_fg_bg, reset_mocks, test_glyph_opaque_fg_bg, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_glyph_transparent_bg, reset_mocks, test_glyph_transparent_bg, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_glyph_clipped_partial, reset_mocks, test_glyph_clipped_partial, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_glyph_stride_padding, reset_mocks, test_glyph_stride_padding, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_glyph_null_and_zero_safety, reset_mocks, test_glyph_null_and_zero_safety, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_scroll_full_view_up, reset_mocks, test_scroll_full_view_up, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_scroll_full_view_down, reset_mocks, test_scroll_full_view_down, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_scroll_horizontal, reset_mocks, test_scroll_horizontal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_scroll_exceeds_bounds, reset_mocks, test_scroll_exceeds_bounds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_scroll_clipped, reset_mocks, test_scroll_clipped, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_scroll_null_and_zero_safety, reset_mocks, test_scroll_null_and_zero_safety, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_argb_alpha_blend, reset_mocks, test_sprite_argb_alpha_blend, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_argb_clipped_and_null_safety, reset_mocks, test_sprite_argb_clipped_and_null_safety, NULL);
static void test_gfx_borrowed_fd(void)
{
    TEST_SUITE("libgfx: borrowed fd");
    errno = 0;
    assert_eq(-1, gfx_get_fd(NULL));
    assert_eq(EINVAL, errno);

    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);
    int fd1 = gfx_get_fd(h);
    int fd2 = gfx_get_fd(h);
    assert_true(fd1 >= 0);
    assert_eq(fd1, fd2);
    gfx_close(h);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_gfx_borrowed_fd, reset_mocks, test_gfx_borrowed_fd, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_glyph_alpha_blend_and_stride, reset_mocks, test_glyph_alpha_blend_and_stride, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_glyph_alpha_clipped_and_null_safety, reset_mocks, test_glyph_alpha_clipped_and_null_safety, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_sprite_blit_scaled_modes_and_clip, reset_mocks, test_sprite_blit_scaled_modes_and_clip, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, prim_test_glyph_mask_stride_2, reset_mocks, test_glyph_mask_stride_2, NULL);

static void test_disp1a_libgfx_wrappers(void)
{
    TEST_SUITE("libgfx: DISP-1A caps/cursor/events wrappers");
    struct fb_caps caps;
    struct fb_display_event ev;
    uint32_t pix[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };

    /* NULL guards issue no ioctl */
    int before = mock_ioctl_count;
    errno = 0;
    assert_eq(-1, gfx_get_display_caps(NULL, &caps));
    assert_eq(EINVAL, errno);
    assert_eq(-1, gfx_cursor_set_image(NULL, 2, 2, 0, 0, pix));
    assert_eq(EINVAL, errno);
    assert_eq(-1, gfx_cursor_move(NULL, 10, 20, true));
    assert_eq(EINVAL, errno);
    assert_eq(-1, gfx_poll_display_event(NULL, &ev));
    assert_eq(EINVAL, errno);
    assert_eq(before, mock_ioctl_count);

    gfx_handle_t *h = gfx_open(0, 0, 4, 4);
    assert_not_null(h);

    /* Invalid cursor image args rejected client-side */
    before = mock_ioctl_count;
    assert_eq(-1, gfx_cursor_set_image(h, 2, 0, 0, 0, pix));
    assert_eq(EINVAL, errno);
    assert_eq(-1, gfx_cursor_set_image(h, 2, 2, 2, 0, pix));
    assert_eq(EINVAL, errno);
    assert_eq(-1, gfx_cursor_set_image(h, 65, 2, 0, 0, pix));
    assert_eq(EINVAL, errno);
    assert_eq(-1, gfx_cursor_set_image(h, 2, 2, 0, 0, NULL));
    assert_eq(EINVAL, errno);
    assert_eq(before, mock_ioctl_count);

    /* Valid calls dispatch exact DISP-1A ioctls */
    int idx = mock_ioctl_count;
    assert_eq(0, gfx_get_display_caps(h, &caps));
    assert_eq((unsigned long)GFX_GET_DISPLAY_CAPS, mock_ioctl_log[idx].cmd);

    idx = mock_ioctl_count;
    assert_eq(0, gfx_cursor_set_image(h, 2, 2, 1, 0, pix));
    assert_eq((unsigned long)GFX_CURSOR_SET_IMAGE, mock_ioctl_log[idx].cmd);

    idx = mock_ioctl_count;
    assert_eq(0, gfx_cursor_move(h, 12, 34, true));
    assert_eq((unsigned long)GFX_CURSOR_MOVE, mock_ioctl_log[idx].cmd);

    idx = mock_ioctl_count;
    assert_eq(0, gfx_poll_display_event(h, &ev));
    assert_eq((unsigned long)GFX_POLL_DISPLAY_EVT, mock_ioctl_log[idx].cmd);

    gfx_close(h);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_disp1a_libgfx_wrappers, reset_mocks, test_disp1a_libgfx_wrappers, NULL);

static void test_cursor_shapes_catalog(void)
{
    static const uint32_t scales[4] = { 100u, 125u, 150u, 200u };
    for (uint32_t s = 0; s < (uint32_t)GFX_CURSOR_SHAPE_COUNT; s++) {
        const gfx_cursor_icon_t *def = gfx_cursor_get((gfx_cursor_shape_t)s);
        assert_not_null(def);
        assert_eq(def, gfx_cursor_get_scaled((gfx_cursor_shape_t)s, 100u));

        for (size_t i = 0; i < 4; i++) {
            const gfx_cursor_icon_t *icon =
                gfx_cursor_get_scaled((gfx_cursor_shape_t)s, scales[i]);
            assert_not_null(icon);
            assert_not_null(icon->pixels);
            assert_true(icon->width > 0u && icon->width <= FB_CURSOR_MAX_SIZE);
            assert_true(icon->height > 0u && icon->height <= FB_CURSOR_MAX_SIZE);
            assert_true(icon->hot_x < icon->width);
            assert_true(icon->hot_y < icon->height);

            bool any_opaque = false;
            size_t count = (size_t)icon->width * (size_t)icon->height;
            for (size_t p = 0; p < count; p++) {
                if ((icon->pixels[p] >> 24) != 0u) {
                    any_opaque = true;
                    break;
                }
            }
            assert_true(any_opaque);
        }
    }

    /* Arrow hotspot is (0, 0) and matches legacy API */
    const gfx_cursor_icon_t *arrow100 = gfx_cursor_get_scaled(GFX_CURSOR_SHAPE_ARROW, 100u);
    const gfx_bitmap_argb8888_t *legacy100 = gfx_cursor_icon_get();
    assert_eq(0u, arrow100->hot_x);
    assert_eq(0u, arrow100->hot_y);
    assert_eq(legacy100->width, arrow100->width);
    assert_eq(legacy100->height, arrow100->height);
    assert_eq(legacy100->pixels, arrow100->pixels);

    /* Non-arrow shapes have non-zero centered/fingertip hotspots */
    const gfx_cursor_icon_t *text100 = gfx_cursor_get(GFX_CURSOR_SHAPE_TEXT);
    assert_eq(text100->width / 2u, text100->hot_x);
    assert_eq(text100->height / 2u, text100->hot_y);

    const gfx_cursor_icon_t *nwse100 = gfx_cursor_get(GFX_CURSOR_SHAPE_RESIZE_NWSE);
    assert_eq(nwse100->width / 2u, nwse100->hot_x);
    assert_eq(nwse100->height / 2u, nwse100->hot_y);

    /* Invalid shape falls back to ARROW; unknown scale falls back to 100% */
    assert_eq(arrow100, gfx_cursor_get_scaled((gfx_cursor_shape_t)99, 100u));
    assert_eq(arrow100, gfx_cursor_get_scaled(GFX_CURSOR_SHAPE_ARROW, 175u));
}

HOST_CASE(HOSTTEST_SUITE_ID, test_cursor_shapes_catalog, reset_mocks, test_cursor_shapes_catalog, NULL);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)