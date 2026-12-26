/*
 * ldso.c — the OS01 dynamic linker (/lib/ld.so).
 *
 * The kernel loads this image as a second ET_DYN at its own ASLR-B
 * bias whenever the main image carries PT_INTERP, hands it the
 * initial RIP with the original SysV stack untouched, and publishes
 * the interpreter bias in auxv AT_BASE while AT_ENTRY/AT_PHDR keep
 * describing the main image.  Behaviour by slice:
 *
 *   T1 (contract preserved verbatim): walk auxv — the pair scan
 *   starts at the FIRST pair, anywhere else silently falls back —
 *   sign the handshake pad after AT_NULL, jump to AT_ENTRY.  Execed
 *   directly (AT_BASE == 0) it exits 91.  The success markers are
 *   DEBUG output: compiled only with -DLDSO_DEBUG (systest and
 *   USER_DEBUG builds), silent in production images; failure
 *   diagnostics stay unconditional.
 *
 *   T2: locate the main image's PT_DYNAMIC through AT_PHDR, load
 *   each DT_NEEDED object (open, shape-validate, one anonymous
 *   mmap, read the file in per PT_LOAD, mprotect each segment
 *   window), resolve symbols through the SYSV DT_HASH tables, and
 *   apply GLOB_DAT/JUMP_SLOT and main-image zero-addend ABS64
 *   relocations (libraries additionally
 *   apply their own RELATIVE records; the kernel already applied
 *   the main image's — repeating them is idempotent, so they are
 *   skipped there).  GNU hash is not supported: shared objects are
 *   linked --hash-style=sysv and must carry DT_HASH; the MAIN image
 *   may carry a GNU hash alongside (T1 fixtures link the default
 *   style) — it is ignored, DT_HASH is what this linker reads.
 *
 * Freestanding, no libc: raw int $0x80 with the OS01 native ABI
 * (rax=nr, rdi/rsi/rdx[/r10/r8/r9]).  Every failure exits with a
 * distinct code (91, 95-99) after printing one [LDSO-ERR-*] line so
 * a serial log pins the failure point:
 *   95 open/missing library, 96 unresolved symbol, 97 unknown
 *   relocation type, 98 shape/contract/validation violation,
 *   99 internal error.
 */

#include "ldso_elf.h"
#include <rtld/ops.h>
#include <pthread/tcb.h>
#ifndef OS01_HOST_TEST
#include <dlfcn.h>
#endif

#define LDSO_INIT_ARRAY_MAX 256U

/* Mirror <dlfcn.h> constants so host tests do not depend on host glibc macros. */
#define LDSO_RTLD_LAZY      0x0001
#define LDSO_RTLD_NOW       0x0002
#define LDSO_RTLD_NOLOAD    0x0004
#define LDSO_RTLD_GLOBAL    0x0100
#define LDSO_RTLD_LOCAL     0x0000
#define LDSO_RTLD_NODELETE  0x1000
#define LDSO_RTLD_VALID_MASK \
    (LDSO_RTLD_LAZY | LDSO_RTLD_NOW | LDSO_RTLD_NOLOAD | \
     LDSO_RTLD_GLOBAL | LDSO_RTLD_LOCAL | LDSO_RTLD_NODELETE)

#define LDSO_RTLD_DEFAULT   ((void *)0)
#define LDSO_RTLD_NEXT      ((void *)-1)

typedef struct {
    const char *dli_fname;
    void       *dli_fbase;
    const char *dli_sname;
    void       *dli_saddr;
} ldso_dl_info_t;

#ifndef OS01_HOST_TEST
_Static_assert(LDSO_RTLD_LAZY == RTLD_LAZY, "RTLD_LAZY mismatch");
_Static_assert(LDSO_RTLD_NOW == RTLD_NOW, "RTLD_NOW mismatch");
_Static_assert(LDSO_RTLD_NOLOAD == RTLD_NOLOAD, "RTLD_NOLOAD mismatch");
_Static_assert(LDSO_RTLD_GLOBAL == RTLD_GLOBAL, "RTLD_GLOBAL mismatch");
_Static_assert(LDSO_RTLD_LOCAL == RTLD_LOCAL, "RTLD_LOCAL mismatch");
_Static_assert(LDSO_RTLD_NODELETE == RTLD_NODELETE, "RTLD_NODELETE mismatch");
_Static_assert(sizeof(ldso_dl_info_t) == sizeof(Dl_info), "Dl_info size mismatch");
#endif

/* ── raw system calls (OS01 native int $0x80 ABI) ───────────── */

#define SYS_write    1L
#define SYS_exit     2L
#define SYS_read     6L
#define SYS_open     7L
#define SYS_close    8L
#define SYS_fstat    17L
#define SYS_lseek    18L
#define SYS_mmap     44L
#define SYS_mprotect 45L
#define SYS_munmap   46L
#define SYS_futex      47L
#define SYS_arch_prctl 79L
#define SYS_gettid     94L
#define OS01_ARCH_SET_FS 0x1002ULL
#define OS01_ARCH_GET_FS 0x1003ULL

#define FUTEX_WAIT   0L
#define FUTEX_WAKE   1L

#define SEEK_SET 0L
#define SEEK_END 2L

#define PROT_READ  0x1L
#define PROT_WRITE 0x2L
#define PROT_EXEC  0x4L

#define MAP_PRIVATE   0x02L
#define MAP_FIXED     0x10L
#define MAP_ANONYMOUS 0x20L

static long sysc3(long n, long a, long b, long c)
{
#if defined(__aarch64__)
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    __asm__ __volatile__("svc #0"
                         : "=r"(x0)
                         : "0"(x0), "r"(x1), "r"(x2), "r"(x8)
                         : "memory", "cc");
    return x0;
#else
    long r;
    __asm__ __volatile__("int $0x80"
                         : "=a"(r)
                         : "a"(n), "D"(a), "S"(b), "d"(c)
                         : "memory");
    return r;
#endif
}

static long sysc6(long n, long a, long b, long c, long d, long e, long f)
{
#if defined(__aarch64__)
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    __asm__ __volatile__("svc #0"
                         : "=r"(x0)
                         : "0"(x0), "r"(x1), "r"(x2), "r"(x3),
                           "r"(x4), "r"(x5), "r"(x8)
                         : "memory", "cc");
    return x0;
#else
    long r;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ __volatile__("int $0x80"
                         : "=a"(r)
                         : "a"(n), "D"(a), "S"(b), "d"(c),
                           "r"(r10), "r"(r8), "r"(r9)
                         : "memory");
    return r;
#endif
}

static void put_line(const char *s, unsigned len)
{
    /* Keep both debug markers and load errors out of redirected stdout. */
    sysc3(SYS_write, 2, (long)s, (long)len);
}

static void exit_raw(long code)
{
    sysc3(SYS_exit, code, 0, 0);
    for (;;)
        ;
}

/* ── diagnostics: fixed literals printed whole, one line each ── */
#define LDSO_ERR(tag) put_line("[LDSO-ERR-" tag "]\n", \
                               sizeof("[LDSO-ERR-" tag "]\n") - 1)

/* ── markers (T1 strings preserved verbatim) ────────────────── */

/* Success-path markers are DEBUG output (spec 2026-11-28: quiet by
 * default).  systest/USER_DEBUG builds compile with -DLDSO_DEBUG so
 * the serial-window gates keep their evidence; production images exec
 * dynamic programs silently.  Failure diagnostics ([LDSO-ERR-*],
 * one line per failed load) stay unconditional. */
#ifdef LDSO_DEBUG
static const char ldso_enter[] = "[LDSO-ENTER]\n";
static const char ldso_marker[] = "OS01_LDSO\n";
static const char ldso_reloc[] = "[LDSO-RELOC]\n";
#endif

/* ── per-image view ─────────────────────────────────────────── */

#define LDSO_MAX_LIBS     256U
#define LDSO_PATH_MAX     256U
#define LDSO_PHDR_MAX     128U
#define LDSO_DYN_MAX      256U   /* dynamic entry cap per image */
#define LDSO_NEEDED_MAX   64U    /* DT_NEEDED entries per image */
#define LDSO_PENDING_MAX  2048U  /* pending BFS queue cap (decoupled from MAX_LIBS) */
#define LDSO_ENVP_MAX     256U   /* bounded envp scan cap */
#define LDSO_PAGE         4096ULL
#define LDSO_SEG_MAX      32U    /* PT_LOAD windows per image */
#define LDSO_SYMENT       24U
#define LDSO_SCOPE_BOUND  65536U /* hash nbucket/nchain/gnu_hash bound */
#define LDSO_GOT_RESERVED 24ULL  /* GOT[0..2] behind DT_PLTGOT */

typedef struct {
    uint64_t st_dev;
    uint64_t st_ino;
    uint8_t  pad[128];
} ldso_stat_t;

_Static_assert(sizeof(ldso_stat_t) == 144, "ldso_stat_t must match OS01 struct stat");


/* ── tiny string/memory helpers (freestanding) ──────────────── */

/* Freestanding memcpy/memset: clang lowers struct assignment and
 * recognized idioms to these calls even under -fno-builtin, and the
 * -nostdlib link provides no library — define them here. */
void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = dst;
    while (n--)
        *d++ = (uint8_t)c;
    return dst;
}

static void lds_zero(void *dst, uint64_t n)
{
    memset(dst, 0, n);
}

static void lds_copy(void *dst, const void *src, uint64_t n)
{
    memcpy(dst, src, n);
}

static bool lds_streq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static bool add_ovf(uint64_t a, uint64_t b, uint64_t *out)
{
    if (a > UINT64_MAX - b)
        return true;
    *out = a + b;
    return false;
}

static bool mul_ovf(uint64_t a, uint64_t b, uint64_t *out)
{
    if (b != 0 && a > UINT64_MAX / b)
        return true;
    *out = a * b;
    return false;
}

static uint64_t align_down4k(uint64_t v)
{
    return v & ~(LDSO_PAGE - 1);
}

static bool align_up4k(uint64_t v, uint64_t *out)
{
    uint64_t r;
    if (add_ovf(v, LDSO_PAGE - 1, &r))
        return true;
    *out = r & ~(LDSO_PAGE - 1);
    return false;
}

/* Page window of a PT_LOAD's MEMORY extent (p_memsz).  The vaddr+size
 * addition is checked BEFORE rounding: a wrapping sum must reject —
 * aligning a wrapped value yields a small window the map, pre-touch
 * and mprotect passes would then trust. */
static bool load_page_window(const elf64_phdr_t *l, uint64_t *lo, uint64_t *hi)
{
    uint64_t end;
    if (add_ovf(l->p_vaddr, l->p_memsz, &end))
        return false;
    *lo = align_down4k(l->p_vaddr);
    return !align_up4k(end, hi);
}

/* Page window of a PT_LOAD's FILE-BACKED extent (p_filesz): the range
 * fd_read fills and the pre-touch loop covers. */
static bool content_page_window(const elf64_phdr_t *l, uint64_t *lo, uint64_t *hi)
{
    uint64_t end;
    if (add_ovf(l->p_vaddr, l->p_filesz, &end))
        return false;
    *lo = align_down4k(l->p_vaddr);
    return !align_up4k(end, hi);
}

/* ── per-segment install plan (pure logic, T3 spec
 *    2026-11-28-dyn-libc-x86 §ld.so §1) ─────────────────────────
 *
 * The file-backed loader maps each PT_LOAD as: a file-backed window
 * [align_down(p_vaddr), align_up(p_vaddr+p_filesz)) at file offset
 * align_down(p_offset), an ANONYMOUS BSS tail only when the memory
 * window's page edge is STRICTLY beyond the file window's (equal edges
 * — file end and memsz end on the same page — mean a zero-length mmap,
 * which the kernel rejects with EINVAL), an in-page memset of the BSS
 * bytes behind p_filesz, and a final mprotect over the whole memory
 * window.  Overlap is decided on the FULL memory windows
 * [align_down(p_vaddr), align_up(p_vaddr+p_memsz)) — checking only the
 * file-backed parts would miss overlapping BSS tails / pure-BSS
 * segments whose MAP_FIXED install would clobber a neighbour's pages.
 * Overlapping windows are REJECTED (exit 98), never merged.
 *
 * Window gaps (inter-segment holes) are recorded for munmap so a stray
 * access dies instead of silently reading the reservation. */
static long prot_for(uint32_t p_flags)
{
    long p = 0;
    if (p_flags & PF_R) p |= PROT_READ;
    if (p_flags & PF_W) p |= PROT_WRITE;
    if (p_flags & PF_X) p |= PROT_EXEC;
    return p;
}

typedef struct {
    uint64_t win_lo, win_hi;   /* full memory window, page-aligned */
    uint64_t file_lo, file_hi; /* file-backed subrange (empty when equal) */
    uint64_t file_off;         /* align_down(p_offset), page-aligned */
    uint64_t anon_lo, anon_hi; /* anonymous BSS tail (empty when equal) */
    uint64_t clr_lo, clr_hi;   /* in-page BSS memset (empty when equal) */
    long prot;
} ldso_seg_plan_t;

typedef struct {
    uint64_t span_lo, span_hi; /* master anonymous reservation */
    unsigned nseg;
    ldso_seg_plan_t seg[LDSO_SEG_MAX];
    unsigned nhole;
    uint64_t hole_lo[LDSO_SEG_MAX], hole_hi[LDSO_SEG_MAX];
    bool overlap;
} ldso_map_plan_t;

static bool ldso_plan_segments(const elf64_phdr_t *ph, unsigned phnum,
                               ldso_map_plan_t *out)
{
    lds_zero(out, sizeof(*out));
    unsigned n = 0;
    for (unsigned i = 0; i < phnum; i++) {
        const elf64_phdr_t *l = &ph[i];
        if (l->p_type != PT_LOAD || l->p_memsz == 0)
            continue;
        if (n == LDSO_SEG_MAX)
            return false;
        ldso_seg_plan_t *sp = &out->seg[n];
        sp->prot = prot_for(l->p_flags);
        if (!load_page_window(l, &sp->win_lo, &sp->win_hi))
            return false;
        uint64_t fend;
        if (add_ovf(l->p_vaddr, l->p_filesz, &fend))
            return false;
        if (l->p_filesz > 0) {
            if (!content_page_window(l, &sp->file_lo, &sp->file_hi))
                return false;
            sp->file_off = align_down4k(l->p_offset);
        }
        uint64_t fup;
        /* align_up4k returns TRUE on overflow (failure) — opposite of
         * the load/content window helpers' ok semantics. */
        if (align_up4k(fend, &fup))
            return false;
        /* File end mid-page and memsz beyond: only the tail bytes
         * behind p_filesz are BSS — clear them while the window is
         * still writable (BEFORE the final mprotect; clearing after a
         * RO/X flip would fault).  p_filesz == 0: the whole segment is
         * anonymous starting at the window's left edge. */
        sp->anon_lo = (l->p_filesz == 0) ? sp->win_lo : fup;
        sp->anon_hi = sp->win_hi;
        if (sp->anon_hi <= sp->anon_lo) {
            sp->anon_lo = 0;
            sp->anon_hi = 0;
        }
        if (l->p_memsz > l->p_filesz && l->p_filesz > 0 &&
            (fend & (LDSO_PAGE - 1)) != 0) {
            sp->clr_lo = fend;
            sp->clr_hi = fup;
        }
        n++;
    }
    if (n == 0)
        return false;
    out->nseg = n;

    /* Address order for the span, the hole walk and the overlap scan. */
    for (unsigned a = 1; a < n; a++) {
        ldso_seg_plan_t key = out->seg[a];
        unsigned b = a;
        while (b > 0 && out->seg[b - 1].win_lo > key.win_lo) {
            out->seg[b] = out->seg[b - 1];
            b--;
        }
        out->seg[b] = key;
    }

    out->span_lo = out->seg[0].win_lo;
    out->span_hi = out->seg[n - 1].win_hi;
    for (unsigned a = 0; a < n; a++) {
        for (unsigned b = a + 1; b < n; b++) {
            if (out->seg[a].win_lo < out->seg[b].win_hi &&
                out->seg[b].win_lo < out->seg[a].win_hi)
                out->overlap = true;
        }
    }
    for (unsigned k = 1; k < n; k++) {
        if (out->seg[k - 1].win_hi < out->seg[k].win_lo) {
            out->hole_lo[out->nhole] = out->seg[k - 1].win_hi;
            out->hole_hi[out->nhole] = out->seg[k].win_lo;
            out->nhole++;
        }
    }
    return !out->overlap;
}

/* P2: PT_DYNAMIC's declared range must (a) fit the file and (b) be
 * mapped by a readable PT_LOAD whose file mapping of dyn's vaddr is
 * EXACTLY dyn's p_offset — otherwise the bytes read at p_offset are
 * not the bytes the dynamic vaddrs point into. */
static bool dyn_file_range_ok(const elf64_phdr_t *ph, unsigned phnum,
                              uint64_t file_size, const elf64_phdr_t *dynp)
{
    if (dynp->p_offset > file_size ||
        dynp->p_filesz > file_size - dynp->p_offset)
        return false;
    for (unsigned i = 0; i < phnum; i++) {
        const elf64_phdr_t *l = &ph[i];
        if (l->p_type != PT_LOAD || !(l->p_flags & PF_R) ||
            l->p_filesz == 0)
            continue;
        if (dynp->p_vaddr < l->p_vaddr)
            continue;
        uint64_t off = dynp->p_vaddr - l->p_vaddr;
        if (off > l->p_filesz || dynp->p_filesz > l->p_filesz - off)
            continue;
        return l->p_offset + off == dynp->p_offset;
    }
    return false;
}

/* ── thin OS/host wrappers for dynamic tables & file probes ──── */

#ifdef OS01_HOST_TEST
extern void *calloc(size_t nmemb, size_t size);
extern void free(void *ptr);

static long (*g_test_open_hook)(const char *path);
static long (*g_test_fstat_hook)(long fd, ldso_stat_t *st);
static long (*g_test_close_hook)(long fd);

static void *ldso_mmap_anon(uint64_t bytes)
{
    if (bytes == 0)
        return NULL;
    return calloc(1, (size_t)bytes);
}

static void ldso_munmap(void *ptr, uint64_t bytes)
{
    (void)bytes;
    free(ptr);
}

static long ldso_open_ro(const char *path)
{
    if (g_test_open_hook)
        return g_test_open_hook(path);
    return -1;
}

static long ldso_fstat(long fd, ldso_stat_t *st)
{
    if (g_test_fstat_hook)
        return g_test_fstat_hook(fd, st);
    return -1;
}

static void ldso_close(long fd)
{
    if (g_test_close_hook)
        g_test_close_hook(fd);
}

static long ldso_mprotect(uint64_t addr, uint64_t len, long prot)
{
    (void)addr; (void)len; (void)prot;
    return 0;
}
#else
static void *ldso_mmap_anon(uint64_t bytes)
{
    uint64_t pg_bytes = 0;
    if (bytes == 0 || align_up4k(bytes, &pg_bytes))
        return NULL;
    long r = sysc6(SYS_mmap, 0, (long)pg_bytes,
                   PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1L, 0);
    if (r < 0)
        return NULL;
    return (void *)(uintptr_t)r;
}

static void ldso_munmap(void *ptr, uint64_t bytes)
{
    uint64_t pg_bytes = 0;
    if (!ptr || bytes == 0 || align_up4k(bytes, &pg_bytes))
        return;
    sysc3(SYS_munmap, (long)(uintptr_t)ptr, (long)pg_bytes, 0);
}

static long ldso_open_ro(const char *path)
{
    return sysc3(SYS_open, (long)path, 0 /* O_RDONLY */, 0);
}

static long ldso_fstat(long fd, ldso_stat_t *st)
{
    return sysc3(SYS_fstat, fd, (long)st, 0);
}

static void ldso_close(long fd)
{
    sysc3(SYS_close, fd, 0, 0);
}

static long ldso_mprotect(uint64_t addr, uint64_t len, long prot)
{
    return sysc3(SYS_mprotect, (long)addr, (long)len, prot);
}
#endif

/* ── recursive futex lock (protects runtime dlopen/dlsym/dlclose/dladdr) ── */

typedef struct {
    int      futex_word; /* 0 = unlocked, 1 = locked, 2 = contended */
    int      owner_tid;  /* 0 = unowned, else kernel TID */
    uint32_t depth;
} ldso_rlock_t;

static ldso_rlock_t g_ldso_lock;

static void ldso_lock(void)
{
#ifdef OS01_HOST_TEST
    g_ldso_lock.depth++;
#else
    int tid = (int)sysc3(SYS_gettid, 0, 0, 0);
    if (tid <= 0)
        tid = 1;
    if (__atomic_load_n(&g_ldso_lock.owner_tid, __ATOMIC_RELAXED) == tid) {
        g_ldso_lock.depth++;
        return;
    }
    int expected = 0;
    if (!__atomic_compare_exchange_n(&g_ldso_lock.futex_word, &expected, 1, 0,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        for (;;) {
            if (__atomic_exchange_n(&g_ldso_lock.futex_word, 2,
                                    __ATOMIC_ACQ_REL) == 0)
                break;
            sysc3(SYS_futex, (long)&g_ldso_lock.futex_word, FUTEX_WAIT, 2L);
        }
    }
    __atomic_store_n(&g_ldso_lock.owner_tid, tid, __ATOMIC_RELAXED);
    g_ldso_lock.depth = 1;
#endif
}

static void ldso_unlock(void)
{
#ifdef OS01_HOST_TEST
    if (g_ldso_lock.depth > 0)
        g_ldso_lock.depth--;
#else
    if (g_ldso_lock.depth > 1) {
        g_ldso_lock.depth--;
        return;
    }
    g_ldso_lock.depth = 0;
    __atomic_store_n(&g_ldso_lock.owner_tid, 0, __ATOMIC_RELAXED);
    int expected = 1;
    if (__atomic_compare_exchange_n(&g_ldso_lock.futex_word, &expected, 0, 0,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        return;
    __atomic_store_n(&g_ldso_lock.futex_word, 0, __ATOMIC_RELEASE);
    sysc3(SYS_futex, (long)&g_ldso_lock.futex_word, FUTEX_WAKE, 1L);
#endif
}

static void ldso_set_err(char *errbuf, size_t errlen, const char *a,
                         const char *b)
{
    if (!errbuf || errlen == 0)
        return;
    size_t pos = 0;
    if (a) {
        while (a[pos] != '\0' && pos + 1 < errlen) {
            errbuf[pos] = a[pos];
            pos++;
        }
    }
    if (b) {
        size_t j = 0;
        while (b[j] != '\0' && pos + 1 < errlen) {
            errbuf[pos++] = b[j++];
        }
    }
    errbuf[pos] = '\0';
}

static uint64_t lds_strlen(const char *s)
{
    uint64_t n = 0;
    while (s[n] != '\0')
        n++;
    return n;
}

static bool lds_has_slash(const char *s)
{
    for (uint64_t i = 0; s[i] != '\0'; i++) {
        if (s[i] == '/')
            return true;
    }
    return false;
}

static bool lds_copy_cstr(char *dst, uint64_t cap, const char *src)
{
    if (cap == 0 || !src)
        return false;
    uint64_t len = lds_strlen(src);
    if (len >= cap)
        return false;
    lds_copy(dst, src, len + 1);
    return true;
}

/* ── auxv / envp walk (bounded) ──────────────────────────────── */

static const uint64_t *stack_skip_to_envp(const uint64_t *sp)
{
    const uint64_t *p = sp;
    uint64_t argc = *p++;
    if (argc > 4096ULL)
        return NULL;
    p += argc;                 /* skip argv[] */
    if (*p != 0)               /* argv NULL terminator */
        return NULL;
    return p + 1;              /* start of envp[] */
}

static const uint64_t *stack_skip_to_auxv(const uint64_t *sp)
{
    const uint64_t *p = stack_skip_to_envp(sp);
    if (!p)
        return NULL;
    for (unsigned i = 0; i <= LDSO_ENVP_MAX; i++, p++) {
        if (*p == 0)
            return p + 1;      /* first auxv pair */
    }
    return NULL;
}

static const uint64_t *auxv_null_slot(const uint64_t *sp)
{
    const uint64_t *p = stack_skip_to_auxv(sp);
    if (!p)
        return NULL;
    for (unsigned i = 0; i < 64; i++, p += 2) {
        if (p[0] == 0)
            return p;
    }
    return NULL;
}

static uint64_t auxv_get(const uint64_t *sp, uint64_t tag, uint64_t fallback)
{
    const uint64_t *p = stack_skip_to_auxv(sp);
    if (!p)
        return fallback;
    for (unsigned i = 0; i < 64 && p[0] != 0; i++, p += 2) {
        if (p[0] == tag)
            return p[1];
    }
    return fallback;
}

static const char *envp_find_ld_library_path(const uint64_t *sp)
{
    const uint64_t *p = stack_skip_to_envp(sp);
    if (!p)
        return NULL;
    static const char prefix[] = "LD_LIBRARY_PATH=";
    const unsigned plen = (unsigned)(sizeof(prefix) - 1);
    for (unsigned i = 0; i < LDSO_ENVP_MAX && p[i] != 0; i++) {
        const char *e = (const char *)(uintptr_t)p[i];
        bool match = true;
        for (unsigned j = 0; j < plen; j++) {
            if (e[j] != prefix[j]) {
                match = false;
                break;
            }
        }
        if (match)
            return e + plen;
    }
    return NULL;
}

typedef struct {
    uint64_t bias;             /* map_start - lo (libs); AT_PHDR - PT_PHDR (main) */
    uint64_t dyn_raw, dyn_bytes;
    uint64_t rela_raw, rela_bytes;
    uint64_t jmprel_raw, jmprel_bytes;
    uint64_t pltgot_raw;       /* 0 = absent */
    uint64_t strtab_raw, strsz;
    uint64_t symtab_raw, syment;
    uint64_t hash_raw;
    uint64_t nbucket, nchain;  /* SYSV hash header (0 = not read yet) */
    uint64_t gnu_hash_raw, gnu_hash_bytes;
    uint32_t gnu_nbuckets, gnu_symoffset, gnu_bloom_size, gnu_bloom_shift;
    uint64_t gnu_nsyms;
    uint64_t nsyms;            /* unified symtab upper bound: max(nchain, gnu_nsyms) */
    uint64_t soname_off, rpath_off, runpath_off;
    bool     has_soname, has_rpath, has_runpath;
    uint64_t st_dev, st_ino;
    uint32_t phdr_off, phdr_num;
    uint64_t needed_off[LDSO_NEEDED_MAX];
    unsigned nneeded;
    uint16_t dep_idx[LDSO_NEEDED_MAX];
    uint16_t ndep;
    bool has_pltrel;           /* DT_PLTREL seen; value pinned to DT_RELA */
    bool symbolic;             /* DT_SYMBOLIC or DT_FLAGS & DF_SYMBOLIC */
    bool has_relro;
    uint64_t relro_vaddr, relro_memsz;
    uint64_t init_raw, fini_raw;
    uint64_t init_array_raw, init_arraysz;
    uint64_t fini_array_raw, fini_arraysz;
    uint64_t preinit_array_raw, preinit_arraysz;
    bool has_init, has_fini;
    bool has_init_array, has_init_arraysz;
    bool has_fini_array, has_fini_arraysz;
    bool has_preinit_array, has_preinit_arraysz;
    char path[LDSO_PATH_MAX];
    char soname[LDSO_PATH_MAX];
    struct {
        uint64_t vbase;
        uint64_t len;
        uint32_t prot;
        uint32_t pad;
    } segs[LDSO_SEG_MAX];
    uint32_t nsegs;
    uint32_t gen;
    uint32_t open_count;
    bool     active;
    bool     pinned;
    bool     global;
    bool     init_called;
    bool     fini_called;
    bool     has_tls;
    bool     has_static_tls_flag;
    uint32_t tls_modid;
    uint64_t tls_vaddr;
    uint64_t tls_filesz;
    uint64_t tls_memsz;
    uint64_t tls_align;
    void    *tlsdesc_pool;
    uint32_t tlsdesc_cap;
    uint32_t tlsdesc_len;
} dso_img_t;

static uint16_t    g_init_order[1U + LDSO_MAX_LIBS];
static uint32_t    g_init_order_len;
static uint16_t    g_global_order[1U + LDSO_MAX_LIBS];
static uint32_t    g_global_order_len;
static const uint16_t *g_local_scope;
static uint32_t        g_local_scope_len;
static bool            g_runtime_active;
static int             g_saved_argc;
static char          **g_saved_argv;
static char          **g_saved_envp;
static void          (*g_cxa_finalize_fn)(void *);
static char            g_last_missing_sym[128];
static struct os01_rtld_ops g_rtld_ops;

typedef struct {
    char     name[LDSO_PATH_MAX];
    uint32_t req_idx;
} pending_item_t;

/* Dynamically allocated tables (page-wise anonymous mmap on target). */
static dso_img_t      *g_dso;
static uint32_t        g_dso_cap;
static uint32_t        g_ndso;
static bool            g_main_hash_ok;

static elf64_phdr_t   *g_phdr_pool;
static uint32_t        g_phdr_cap;
static uint32_t        g_phdr_len;

static pending_item_t *g_pending;
static uint32_t        g_pending_cap;
static uint32_t        g_npending;

static bool            g_secure;
static const char     *g_ld_library_path;

/* ── M4 ELF TLS & unified TCB state ────────────────────────────── */

#define LDSO_STATIC_TLS_SURPLUS 1024ULL
#define LDSO_TLS_MAX_ALIGN      LDSO_PAGE

typedef struct {
    uint64_t ti_module;
    uint64_t ti_offset;
} ldso_tls_index_t;

typedef struct {
    void    *ptr;
    void    *raw_base;
    size_t   raw_size;
    uint64_t gen;
} ldso_dtv_slot_t;

typedef struct {
    bool     active;
    bool     in_static;
    uint64_t gen;
    int64_t  tpoff;
    uint64_t template_addr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
    uint64_t vaddr_mod_align;
} ldso_tls_mod_t;

static ldso_tls_mod_t g_tls_mods[1U + LDSO_MAX_LIBS];
static uint64_t       g_tls_gen;
static uint64_t       g_tls_static_used;
static uint64_t       g_tls_static_limit;
static uint64_t       g_tls_static_align;
static bool           g_tls_ready;

#ifdef OS01_HOST_TEST
static void *g_host_tp;
static void *ldso_tp_get(void) { return g_host_tp; }
static void  ldso_tp_set(void *tp) { g_host_tp = tp; }
#elif defined(__aarch64__)
static void *ldso_tp_get(void)
{
    uint64_t tp = 0;
    __asm__ __volatile__("mrs %0, tpidr_el0" : "=r"(tp));
    return (void *)(uintptr_t)tp;
}
static void ldso_tp_set(void *tp)
{
    __asm__ __volatile__("msr tpidr_el0, %0"
                         :: "r"((uint64_t)(uintptr_t)tp)
                         : "memory");
}
#else
static void *ldso_tp_get(void)
{
    void *tp = NULL;
    __asm__ __volatile__("movq %%fs:0, %0" : "=r"(tp));
    return tp;
}
static void ldso_tp_set(void *tp)
{
    (void)sysc3(SYS_arch_prctl, (long)OS01_ARCH_SET_FS,
                (long)(uintptr_t)tp, 0);
}
#endif

static os01_tcb_t *ldso_tp_to_tcb(void *tp)
{
#if defined(__aarch64__)
    return tp ? (os01_tcb_t *)((uintptr_t)tp - sizeof(os01_tcb_t)) : NULL;
#else
    return (os01_tcb_t *)tp;
#endif
}

static __attribute__((unused)) void *ldso_tcb_to_tp(os01_tcb_t *tcb)
{
#if defined(__aarch64__)
    return tcb ? (void *)((uintptr_t)tcb + sizeof(os01_tcb_t)) : NULL;
#else
    return (void *)tcb;
#endif
}

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
extern void __ldso_tlsdesc_static(void);
extern void __ldso_tlsdesc_dynamic(void);
#endif

static void *ldso_tls_get_addr_impl(void *arg);

static bool dso_table_ensure(uint32_t need)
{
    if (need > 1U + LDSO_MAX_LIBS)
        return false;
    if (need <= g_dso_cap)
        return true;
    uint32_t new_cap = g_dso_cap ? g_dso_cap * 2U : 16U;
    while (new_cap < need)
        new_cap *= 2U;
    if (new_cap > 1U + LDSO_MAX_LIBS)
        new_cap = 1U + LDSO_MAX_LIBS;

    uint64_t new_bytes = (uint64_t)new_cap * sizeof(dso_img_t);
    dso_img_t *nb = (dso_img_t *)ldso_mmap_anon(new_bytes);
    if (!nb)
        return false;
    if (g_dso && g_dso_cap > 0) {
        uint64_t old_bytes = (uint64_t)g_dso_cap * sizeof(dso_img_t);
        lds_copy(nb, g_dso, old_bytes);
        ldso_munmap(g_dso, old_bytes);
    }
    g_dso = nb;
    g_dso_cap = new_cap;
    return true;
}

static bool phdr_pool_append(const elf64_phdr_t *ph, uint32_t phnum,
                             uint32_t *out_off)
{
    if (phnum == 0 || phnum > LDSO_PHDR_MAX)
        return false;
    uint32_t max_total = LDSO_MAX_LIBS * LDSO_PHDR_MAX;
    if (g_phdr_len > max_total - phnum)
        return false;
    uint32_t need = g_phdr_len + phnum;
    if (need > g_phdr_cap) {
        uint32_t new_cap = g_phdr_cap ? g_phdr_cap * 2U : 64U;
        while (new_cap < need)
            new_cap *= 2U;
        if (new_cap > max_total)
            new_cap = max_total;
        uint64_t new_bytes = (uint64_t)new_cap * sizeof(elf64_phdr_t);
        elf64_phdr_t *nb = (elf64_phdr_t *)ldso_mmap_anon(new_bytes);
        if (!nb)
            return false;
        if (g_phdr_pool && g_phdr_cap > 0) {
            uint64_t old_bytes = (uint64_t)g_phdr_cap * sizeof(elf64_phdr_t);
            lds_copy(nb, g_phdr_pool, old_bytes);
            ldso_munmap(g_phdr_pool, old_bytes);
        }
        g_phdr_pool = nb;
        g_phdr_cap = new_cap;
    }
    *out_off = g_phdr_len;
    lds_copy(&g_phdr_pool[g_phdr_len], ph, (uint64_t)phnum * sizeof(elf64_phdr_t));
    g_phdr_len += phnum;
    return true;
}

static bool pending_ensure(uint32_t need)
{
    if (need > LDSO_PENDING_MAX)
        return false;
    if (need <= g_pending_cap)
        return true;
    uint32_t new_cap = g_pending_cap ? g_pending_cap * 2U : 32U;
    while (new_cap < need)
        new_cap *= 2U;
    if (new_cap > LDSO_PENDING_MAX)
        new_cap = LDSO_PENDING_MAX;

    uint64_t new_bytes = (uint64_t)new_cap * sizeof(pending_item_t);
    pending_item_t *nb = (pending_item_t *)ldso_mmap_anon(new_bytes);
    if (!nb)
        return false;
    if (g_pending && g_pending_cap > 0) {
        uint64_t old_bytes = (uint64_t)g_pending_cap * sizeof(pending_item_t);
        lds_copy(nb, g_pending, old_bytes);
        ldso_munmap(g_pending, old_bytes);
    }
    g_pending = nb;
    g_pending_cap = new_cap;
    return true;
}

static void ldso_transient_release(void)
{
    if (g_pending && g_pending_cap > 0) {
        ldso_munmap(g_pending, (uint64_t)g_pending_cap * sizeof(pending_item_t));
        g_pending = NULL;
        g_pending_cap = 0;
        g_npending = 0;
    }
    if (g_phdr_pool && g_phdr_cap > 0) {
        ldso_munmap(g_phdr_pool, (uint64_t)g_phdr_cap * sizeof(elf64_phdr_t));
        g_phdr_pool = NULL;
        g_phdr_cap = 0;
        g_phdr_len = 0;
    }
}

static void ldso_tables_release(void)
{
    ldso_transient_release();
    if (g_dso && g_dso_cap > 0) {
        ldso_munmap(g_dso, (uint64_t)g_dso_cap * sizeof(dso_img_t));
        g_dso = NULL;
        g_dso_cap = 0;
        g_ndso = 0;
    }
}

static bool dso_is_live(uint32_t idx)
{
    if (!g_dso || idx >= g_ndso)
        return false;
    return !g_runtime_active || g_dso[idx].active;
}

static bool dso_alloc_slot(uint32_t *out_idx)
{
    for (uint32_t i = 1; i < g_ndso; i++) {
        if (!g_dso[i].active) {
            uint32_t gen = g_dso[i].gen + 1U;
            if ((gen & 0x7FFFU) == 0)
                gen = 1U;
            lds_zero(&g_dso[i], sizeof(g_dso[i]));
            g_dso[i].gen = gen;
            g_dso[i].active = true;
            *out_idx = i;
            return true;
        }
    }
    if (!dso_table_ensure(g_ndso + 1U))
        return false;
    uint32_t idx = g_ndso++;
    lds_zero(&g_dso[idx], sizeof(g_dso[idx]));
    g_dso[idx].gen = 1U;
    g_dso[idx].active = true;
    *out_idx = idx;
    return true;
}

static void *dso_make_handle(uint32_t idx)
{
    uintptr_t tag = (uintptr_t)((g_dso[idx].gen & 0x7FFFU) | 0x8000U);
    return (void *)((tag << 16) | (uintptr_t)(idx + 1U));
}

static bool dso_decode_handle(void *handle, uint32_t *out_idx)
{
    if (!handle || handle == LDSO_RTLD_NEXT || !g_dso)
        return false;
    uintptr_t h = (uintptr_t)handle;
    uint32_t raw_idx = (uint32_t)(h & 0xFFFFU);
    if (raw_idx == 0)
        return false;
    uint32_t idx = raw_idx - 1U;
    if (idx >= g_ndso || !g_dso[idx].active)
        return false;
    uint32_t expected_tag = (g_dso[idx].gen & 0x7FFFU) | 0x8000U;
    uint32_t got_tag = (uint32_t)((h >> 16) & 0xFFFFU);
    if (got_tag != expected_tag || (h >> 32) != 0)
        return false;
    *out_idx = idx;
    return true;
}

static void dso_unmap_segments(const dso_img_t *d)
{
    if (!d)
        return;
    for (uint32_t s = 0; s < d->nsegs && s < LDSO_SEG_MAX; s++) {
        if (d->segs[s].vbase != 0 && d->segs[s].len != 0)
            ldso_munmap((void *)(uintptr_t)d->segs[s].vbase, d->segs[s].len);
    }
}

static bool addr_range_in_dso_segs(const dso_img_t *d, uint64_t addr,
                                   uint64_t len)
{
    if (!d || len == 0)
        return false;
    for (uint32_t s = 0; s < d->nsegs && s < LDSO_SEG_MAX; s++) {
        if (!(d->segs[s].prot & PROT_READ))
            continue;
        if (addr >= d->segs[s].vbase) {
            uint64_t off = addr - d->segs[s].vbase;
            if (off <= d->segs[s].len && len <= d->segs[s].len - off)
                return true;
        }
    }
    return false;
}

static void global_order_add(uint32_t idx)
{
    if (!g_dso || idx >= g_ndso || !g_dso[idx].active)
        return;
    g_dso[idx].global = true;
    for (uint32_t i = 0; i < g_global_order_len; i++) {
        if (g_global_order[i] == (uint16_t)idx)
            return;
    }
    if (g_global_order_len < 1U + LDSO_MAX_LIBS)
        g_global_order[g_global_order_len++] = (uint16_t)idx;
}

static void global_order_remove(uint32_t idx)
{
    if (g_dso && idx < g_ndso)
        g_dso[idx].global = false;
    for (uint32_t i = 0; i < g_global_order_len; i++) {
        if (g_global_order[i] == (uint16_t)idx) {
            for (uint32_t j = i; j + 1 < g_global_order_len; j++)
                g_global_order[j] = g_global_order[j + 1];
            g_global_order_len--;
            return;
        }
    }
}

static void init_order_remove(uint32_t idx)
{
    for (uint32_t i = 0; i < g_init_order_len; i++) {
        if (g_init_order[i] == (uint16_t)idx) {
            for (uint32_t j = i; j + 1 < g_init_order_len; j++)
                g_init_order[j] = g_init_order[j + 1];
            g_init_order_len--;
            return;
        }
    }
}

static bool find_dso_by_addr(uint64_t addr, uint32_t *out_idx)
{
    if (!g_dso || addr == 0)
        return false;
    for (uint32_t i = 0; i < g_ndso; i++) {
        if (!dso_is_live(i))
            continue;
        const dso_img_t *d = &g_dso[i];
        for (uint32_t s = 0; s < d->nsegs && s < LDSO_SEG_MAX; s++) {
            if (addr >= d->segs[s].vbase &&
                (addr - d->segs[s].vbase) < d->segs[s].len) {
                if (out_idx)
                    *out_idx = i;
                return true;
            }
        }
    }
    return false;
}

static uint32_t collect_bfs_closure(uint32_t root, uint16_t *out_list,
                                    uint32_t max_len)
{
    if (!dso_is_live(root) || max_len == 0)
        return 0;
    uint8_t seen[1U + LDSO_MAX_LIBS];
    lds_zero(seen, sizeof(seen));
    uint32_t count = 0;
    out_list[count++] = (uint16_t)root;
    seen[root] = 1;
    for (uint32_t head = 0; head < count; head++) {
        uint32_t cur = out_list[head];
        const dso_img_t *d = &g_dso[cur];
        for (uint16_t k = 0; k < d->ndep; k++) {
            uint32_t dep = d->dep_idx[k];
            if (dep < g_ndso && dso_is_live(dep) && !seen[dep] &&
                count < max_len) {
                seen[dep] = 1;
                out_list[count++] = (uint16_t)dep;
            }
        }
    }
    return count;
}

static const elf64_phdr_t *find_phdr(const elf64_phdr_t *ph, unsigned phnum,
                                     uint32_t type)
{
    for (unsigned i = 0; i < phnum; i++) {
        if (ph[i].p_type == type)
            return &ph[i];
    }
    return NULL;
}

static bool range_in_readable_load(const elf64_phdr_t *ph, unsigned phnum,
                                   uint64_t vaddr, uint64_t bytes)
{
    if (bytes == 0)
        return false;
    for (unsigned i = 0; i < phnum; i++) {
        const elf64_phdr_t *l = &ph[i];
        if (l->p_type != PT_LOAD || !(l->p_flags & PF_R) ||
            l->p_filesz == 0)
            continue;
        if (vaddr < l->p_vaddr)
            continue;
        uint64_t off = vaddr - l->p_vaddr;
        if (off > l->p_filesz || bytes > l->p_filesz - off)
            continue;
        return true;
    }
    return false;
}

static bool range_in_readable_mem(const elf64_phdr_t *ph, unsigned phnum,
                                  uint64_t vaddr, uint64_t bytes)
{
    if (bytes == 0)
        return false;
    for (unsigned i = 0; i < phnum; i++) {
        const elf64_phdr_t *l = &ph[i];
        if (l->p_type != PT_LOAD || !(l->p_flags & PF_R) || l->p_memsz == 0)
            continue;
        if (vaddr < l->p_vaddr)
            continue;
        uint64_t off = vaddr - l->p_vaddr;
        if (off > l->p_memsz || bytes > l->p_memsz - off)
            continue;
        return true;
    }
    return false;
}

static bool range_in_writable_load(const elf64_phdr_t *ph, unsigned phnum,
                                   uint64_t vaddr, uint64_t bytes)
{
    if (bytes == 0)
        return false;
    for (unsigned i = 0; i < phnum; i++) {
        const elf64_phdr_t *l = &ph[i];
        if (l->p_type != PT_LOAD)
            continue;
        if (!(l->p_flags & PF_W) || (l->p_flags & PF_X))
            continue;
        if (vaddr < l->p_vaddr)
            continue;
        uint64_t off = vaddr - l->p_vaddr;
        if (off > l->p_memsz || bytes > l->p_memsz - off)
            continue;
        return true;
    }
    return false;
}

static bool target_in_writable_load(const elf64_phdr_t *ph, unsigned phnum,
                                    uint64_t vaddr)
{
    return range_in_writable_load(ph, phnum, vaddr, 8ULL);
}

static bool addr_in_exec_load(const elf64_phdr_t *ph, unsigned phnum,
                              uint64_t vaddr)
{
    for (unsigned i = 0; i < phnum; i++) {
        const elf64_phdr_t *l = &ph[i];
        if (l->p_type != PT_LOAD || !(l->p_flags & PF_X) || l->p_filesz == 0)
            continue;
        if (vaddr >= l->p_vaddr && (vaddr - l->p_vaddr) < l->p_filesz)
            return true;
    }
    return false;
}

static bool extract_relro_phdr(const elf64_phdr_t *ph, unsigned phnum,
                               dso_img_t *d)
{
    const elf64_phdr_t *relro = NULL;
    for (unsigned i = 0; i < phnum; i++) {
        if (ph[i].p_type != PT_GNU_RELRO)
            continue;
        if (relro != NULL)
            return false;
        relro = &ph[i];
    }
    if (!relro)
        return true;
    uint64_t file_end = 0, end = 0;
    if (relro->p_memsz == 0 || relro->p_filesz > relro->p_memsz ||
        add_ovf(relro->p_vaddr, relro->p_filesz, &file_end) ||
        add_ovf(relro->p_vaddr, relro->p_memsz, &end))
        return false;
    bool covered = false;
    for (unsigned i = 0; i < phnum; i++) {
        const elf64_phdr_t *l = &ph[i];
        if (l->p_type != PT_LOAD || !(l->p_flags & PF_W) || (l->p_flags & PF_X))
            continue;
        uint64_t load_end = 0, page_end = 0;
        if (add_ovf(l->p_vaddr, l->p_memsz, &load_end))
            continue;
        if (align_up4k(load_end, &page_end))
            continue;
        if (relro->p_vaddr >= l->p_vaddr && file_end <= load_end &&
            end <= page_end) {
            covered = true;
            break;
        }
    }
    if (!covered)
        return false;
    d->has_relro = true;
    d->relro_vaddr = relro->p_vaddr;
    d->relro_memsz = relro->p_memsz;
    return true;
}

static bool extract_tls_phdr(const elf64_phdr_t *ph, unsigned phnum,
                             dso_img_t *d)
{
    const elf64_phdr_t *tls = NULL;
    for (unsigned i = 0; i < phnum; i++) {
        if (ph[i].p_type != PT_TLS)
            continue;
        if (tls != NULL)
            return false;
        tls = &ph[i];
    }
    if (!tls)
        return true;
    if (tls->p_filesz > tls->p_memsz)
        return false;
    uint64_t align = tls->p_align ? tls->p_align : 1ULL;
    if ((align & (align - 1ULL)) != 0 || align > LDSO_TLS_MAX_ALIGN)
        return false;
    if (tls->p_filesz > 0 &&
        !range_in_readable_load(ph, phnum, tls->p_vaddr, tls->p_filesz))
        return false;
    d->has_tls = true;
    d->tls_vaddr = tls->p_vaddr;
    d->tls_filesz = tls->p_filesz;
    d->tls_memsz = tls->p_memsz;
    d->tls_align = align;
    return true;
}

static bool tls_align_up_checked(uint64_t v, uint64_t a, uint64_t *out)
{
    uint64_t mask = a - 1ULL;
    if (v > UINT64_MAX - mask)
        return false;
    *out = (v + mask) & ~mask;
    return true;
}

static __attribute__((unused)) bool tls_calc_variant_ii(uint64_t *cur_off, uint64_t memsz,
                                uint64_t align, uint64_t vaddr_mod_align,
                                int64_t *out_tpoff)
{
    if (align == 0)
        align = 1ULL;
    if ((align & (align - 1ULL)) != 0)
        return false;
    uint64_t base = 0;
    if (add_ovf(*cur_off, memsz, &base))
        return false;
    uint64_t r = vaddr_mod_align & (align - 1ULL);
    uint64_t sum = 0;
    if (add_ovf(base, r, &sum))
        return false;
    uint64_t aligned = 0;
    if (!tls_align_up_checked(sum, align, &aligned))
        return false;
    uint64_t d = aligned - r;
    if (d > (uint64_t)INT64_MAX)
        return false;
    *out_tpoff = -(int64_t)d;
    *cur_off = d;
    return true;
}

static __attribute__((unused)) bool tls_calc_variant_i(uint64_t *cur_off, uint64_t memsz,
                               uint64_t align, uint64_t vaddr_mod_align,
                               int64_t *out_tpoff)
{
    if (align == 0)
        align = 1ULL;
    if ((align & (align - 1ULL)) != 0)
        return false;
    uint64_t r = vaddr_mod_align & (align - 1ULL);
    uint64_t rem = *cur_off & (align - 1ULL);
    uint64_t pad = (r - rem) & (align - 1ULL);
    uint64_t d = 0;
    if (add_ovf(*cur_off, pad, &d))
        return false;
    uint64_t next_off = 0;
    if (add_ovf(d, memsz, &next_off))
        return false;
    if (d > (uint64_t)INT64_MAX)
        return false;
    *out_tpoff = (int64_t)d;
    *cur_off = next_off;
    return true;
}

static bool tls_calc_arch(uint64_t *cur_off, uint64_t memsz,
                          uint64_t align, uint64_t vaddr_mod_align,
                          int64_t *out_tpoff)
{
#if defined(__aarch64__)
    return tls_calc_variant_i(cur_off, memsz, align, vaddr_mod_align, out_tpoff);
#else
    return tls_calc_variant_ii(cur_off, memsz, align, vaddr_mod_align, out_tpoff);
#endif
}

static uint32_t tls_alloc_modid(void)
{
    for (uint32_t m = 1U; m <= LDSO_MAX_LIBS; m++) {
        if (!g_tls_mods[m].active)
            return m;
    }
    return 0U;
}

static void tls_copy_module_template(void *dst, const ldso_tls_mod_t *mod)
{
    if (mod->filesz > 0)
        lds_copy(dst, (const void *)(uintptr_t)mod->template_addr, mod->filesz);
    if (mod->memsz > mod->filesz)
        lds_zero((uint8_t *)dst + mod->filesz, mod->memsz - mod->filesz);
}

static bool tls_assign_static_surplus(dso_img_t *d, uint32_t modid)
{
    if (modid == 0 || modid > LDSO_MAX_LIBS || !g_tls_mods[modid].active)
        return false;
    ldso_tls_mod_t *mod = &g_tls_mods[modid];
    if (mod->in_static)
        return true;
    if (!g_tls_ready || mod->align > g_tls_static_align)
        return false;
    uint64_t trial = g_tls_static_used;
    int64_t tpoff = 0;
    if (!tls_calc_arch(&trial, mod->memsz, mod->align,
                       mod->vaddr_mod_align, &tpoff))
        return false;
    if (trial > g_tls_static_limit)
        return false;
    g_tls_static_used = trial;
    mod->tpoff = tpoff;
    mod->in_static = true;
    if (d)
        d->pinned = true;

    /* Initialize this static TLS slot on the current thread immediately. */
    void *cur_tp = ldso_tp_get();
    if (cur_tp) {
        void *slot_ptr = (void *)(uintptr_t)((int64_t)(uintptr_t)cur_tp + tpoff);
        tls_copy_module_template(slot_ptr, mod);
    }
    return true;
}

static bool tls_register_dso_mod(dso_img_t *d, bool is_startup)
{
    if (!d->has_tls)
        return true;
    uint32_t m = tls_alloc_modid();
    if (m == 0)
        return false;
    uint64_t align = d->tls_align ? d->tls_align : 1ULL;
    uint64_t r = d->tls_vaddr & (align - 1ULL);
    ldso_tls_mod_t *mod = &g_tls_mods[m];
    lds_zero(mod, sizeof(*mod));
    mod->active = true;
    mod->template_addr = d->bias + d->tls_vaddr;
    mod->filesz = d->tls_filesz;
    mod->memsz = d->tls_memsz;
    mod->align = align;
    mod->vaddr_mod_align = r;
    uint64_t new_gen = ++g_tls_gen;
    __atomic_store_n(&mod->gen, new_gen, __ATOMIC_RELEASE);
    d->tls_modid = m;

    if (is_startup) {
        if (align > g_tls_static_align)
            g_tls_static_align = align;
        int64_t tpoff = 0;
        if (!tls_calc_arch(&g_tls_static_used, mod->memsz, align, r, &tpoff)) {
            mod->active = false;
            d->tls_modid = 0;
            return false;
        }
        mod->tpoff = tpoff;
        mod->in_static = true;
    } else if (d->has_static_tls_flag) {
        if (!tls_assign_static_surplus(d, m)) {
            mod->active = false;
            d->tls_modid = 0;
            return false;
        }
    }
    return true;
}

static void tls_release_dso(dso_img_t *d)
{
    if (d->tlsdesc_pool && d->tlsdesc_cap > 0) {
        uint64_t bytes = ((uint64_t)d->tlsdesc_cap * sizeof(ldso_tls_index_t) +
                          LDSO_PAGE - 1ULL) & ~(LDSO_PAGE - 1ULL);
        ldso_munmap(d->tlsdesc_pool, bytes);
        d->tlsdesc_pool = NULL;
        d->tlsdesc_cap = 0;
        d->tlsdesc_len = 0;
    }
    uint32_t m = d->tls_modid;
    d->tls_modid = 0;
    if (m > 0 && m <= LDSO_MAX_LIBS && g_tls_mods[m].active &&
        !g_tls_mods[m].in_static) {
        uint64_t new_gen = ++g_tls_gen;
        __atomic_store_n(&g_tls_mods[m].gen, new_gen, __ATOMIC_RELEASE);
        g_tls_mods[m].active = false;
    }
}

static __attribute__((unused)) ldso_tls_index_t *dso_alloc_tlsdesc(dso_img_t *d)
{
    if (d->tlsdesc_len >= d->tlsdesc_cap) {
        uint32_t new_cap = d->tlsdesc_cap ? d->tlsdesc_cap * 2U : 128U;
        if (new_cap > 8192U)
            return NULL;
        uint64_t new_bytes = ((uint64_t)new_cap * sizeof(ldso_tls_index_t) +
                              LDSO_PAGE - 1ULL) & ~(LDSO_PAGE - 1ULL);
        void *mem = ldso_mmap_anon(new_bytes);
        if (!mem)
            return NULL;
        if (d->tlsdesc_pool && d->tlsdesc_len > 0) {
            lds_copy(mem, d->tlsdesc_pool,
                     (uint64_t)d->tlsdesc_len * sizeof(ldso_tls_index_t));
            uint64_t old_bytes = ((uint64_t)d->tlsdesc_cap * sizeof(ldso_tls_index_t) +
                                  LDSO_PAGE - 1ULL) & ~(LDSO_PAGE - 1ULL);
            ldso_munmap(d->tlsdesc_pool, old_bytes);
        }
        d->tlsdesc_pool = mem;
        d->tlsdesc_cap = new_cap;
    }
    return &((ldso_tls_index_t *)d->tlsdesc_pool)[d->tlsdesc_len++];
}

static void ldso_tls_layout_impl(size_t *out_bytes, size_t *out_align)
{
    uint64_t align = g_tls_static_align >= 16ULL ? g_tls_static_align : 16ULL;
    uint64_t limit = g_tls_static_limit;
    uint64_t total = 0;
#if defined(__aarch64__)
    if (limit < 16ULL)
        limit = 16ULL;
    total = sizeof(os01_tcb_t) + limit;
#else
    uint64_t pre = 0;
    if (!tls_align_up_checked(limit, align, &pre))
        pre = limit;
    total = pre + sizeof(os01_tcb_t);
#endif
    if (out_bytes)
        *out_bytes = (size_t)total;
    if (out_align)
        *out_align = (size_t)align;
}

static int ldso_tls_init_thread_locked(void *block_base, size_t block_size,
                                       void **out_tcb, void **out_tp)
{
    if (!block_base || !out_tcb || !out_tp)
        return -1;
    uint64_t align = g_tls_static_align >= 16ULL ? g_tls_static_align : 16ULL;
    uint64_t limit = g_tls_static_limit;
    uintptr_t bstart = (uintptr_t)block_base;
    uintptr_t bend = bstart + block_size;
    os01_tcb_t *tcb = NULL;
    void *tp = NULL;

#if defined(__aarch64__)
    if (limit < 16ULL)
        limit = 16ULL;
    uint64_t tp_u = 0;
    if (!tls_align_up_checked((uint64_t)bstart + sizeof(os01_tcb_t), align, &tp_u))
        return -1;
    if (tp_u + limit > (uint64_t)bend)
        return -1;
    tp = (void *)(uintptr_t)tp_u;
    tcb = (os01_tcb_t *)(uintptr_t)(tp_u - sizeof(os01_tcb_t));
#else
    uint64_t tp_u = 0;
    if (!tls_align_up_checked((uint64_t)bstart + limit, align, &tp_u))
        return -1;
    if (tp_u + sizeof(os01_tcb_t) > (uint64_t)bend)
        return -1;
    tp = (void *)(uintptr_t)tp_u;
    tcb = (os01_tcb_t *)(uintptr_t)tp_u;
#endif

    lds_zero(block_base, block_size);
    tcb->self = tcb;
    tcb->magic = OS01_TCB_MAGIC;

    /* Copy all active static TLS templates into the new thread's block. */
    uint32_t max_mod = 0;
    for (uint32_t m = 1U; m <= LDSO_MAX_LIBS; m++) {
        if (!g_tls_mods[m].active)
            continue;
        if (m > max_mod)
            max_mod = m;
        if (g_tls_mods[m].in_static) {
            void *slot_ptr = (void *)(uintptr_t)((int64_t)(uintptr_t)tp +
                                                 g_tls_mods[m].tpoff);
            tls_copy_module_template(slot_ptr, &g_tls_mods[m]);
        }
    }

    /* Allocate initial DTV covering all currently active module IDs. */
    size_t dtv_cap = (size_t)max_mod + 16U;
    uint64_t dtv_bytes = ((uint64_t)dtv_cap * sizeof(ldso_dtv_slot_t) +
                          LDSO_PAGE - 1ULL) & ~(LDSO_PAGE - 1ULL);
    ldso_dtv_slot_t *dtv = (ldso_dtv_slot_t *)ldso_mmap_anon(dtv_bytes);
    if (!dtv)
        return -1;
    for (uint32_t m = 1U; m <= max_mod; m++) {
        if (g_tls_mods[m].active && g_tls_mods[m].in_static) {
            dtv[m].ptr = (void *)(uintptr_t)((int64_t)(uintptr_t)tp +
                                             g_tls_mods[m].tpoff);
            dtv[m].raw_base = NULL;
            dtv[m].raw_size = 0;
            dtv[m].gen = g_tls_mods[m].gen;
        }
    }
    tcb->dtv = dtv;
    tcb->dtv_cap = dtv_cap;
    tcb->dtv_gen = g_tls_gen;
#if defined(__aarch64__)
    ((void **)tp)[0] = dtv;
    ((void **)tp)[1] = NULL;
#endif

    *out_tcb = tcb;
    *out_tp = tp;
    return 0;
}

static int ldso_tls_init_thread_impl(void *block_base, size_t block_size,
                                     void **out_tcb, void **out_tp)
{
    ldso_lock();
    int rc = ldso_tls_init_thread_locked(block_base, block_size, out_tcb, out_tp);
    ldso_unlock();
    return rc;
}

static void ldso_tls_fini_thread_impl(void *tcb_arg)
{
    os01_tcb_t *tcb = (os01_tcb_t *)tcb_arg;
    if (!tcb || !tcb->dtv)
        return;
    ldso_dtv_slot_t *dtv = (ldso_dtv_slot_t *)tcb->dtv;
    size_t cap = tcb->dtv_cap;
    for (size_t i = 1; i < cap; i++) {
        if (dtv[i].raw_base && dtv[i].raw_size > 0) {
            ldso_munmap(dtv[i].raw_base, dtv[i].raw_size);
            dtv[i].raw_base = NULL;
            dtv[i].raw_size = 0;
            dtv[i].ptr = NULL;
        }
    }
    uint64_t dtv_bytes = ((uint64_t)cap * sizeof(ldso_dtv_slot_t) +
                          LDSO_PAGE - 1ULL) & ~(LDSO_PAGE - 1ULL);
    ldso_munmap(dtv, dtv_bytes);
    tcb->dtv = NULL;
    tcb->dtv_cap = 0;
}

static void *ldso_tls_get_addr_impl(void *arg)
{
    const ldso_tls_index_t *ti = (const ldso_tls_index_t *)arg;
    if (!ti || ti->ti_module == 0 || ti->ti_module > LDSO_MAX_LIBS)
        return NULL;
    uint32_t modid = (uint32_t)ti->ti_module;
    void *tp = ldso_tp_get();
    os01_tcb_t *tcb = ldso_tp_to_tcb(tp);
    if (!tcb || tcb->magic != OS01_TCB_MAGIC)
        return NULL;

    /* Lock-free fast path. */
    ldso_dtv_slot_t *dtv = (ldso_dtv_slot_t *)tcb->dtv;
    if (dtv && modid < tcb->dtv_cap) {
        uint64_t cur_gen = __atomic_load_n(&g_tls_mods[modid].gen, __ATOMIC_ACQUIRE);
        if (dtv[modid].ptr != NULL && dtv[modid].gen == cur_gen)
            return (void *)((uintptr_t)dtv[modid].ptr + ti->ti_offset);
    }

    /* Slow path: grow DTV / allocate dynamic TLS block under lock. */
    ldso_lock();
    ldso_tls_mod_t *mod = &g_tls_mods[modid];
    if (!mod->active) {
        ldso_unlock();
        return NULL;
    }
    dtv = (ldso_dtv_slot_t *)tcb->dtv;
    if (!dtv || modid >= tcb->dtv_cap) {
        size_t new_cap = (size_t)modid + 16U;
        if (new_cap < tcb->dtv_cap * 2U)
            new_cap = tcb->dtv_cap * 2U;
        uint64_t new_bytes = ((uint64_t)new_cap * sizeof(ldso_dtv_slot_t) +
                              LDSO_PAGE - 1ULL) & ~(LDSO_PAGE - 1ULL);
        ldso_dtv_slot_t *new_dtv = (ldso_dtv_slot_t *)ldso_mmap_anon(new_bytes);
        if (!new_dtv) {
            ldso_unlock();
            return NULL;
        }
        if (dtv && tcb->dtv_cap > 0) {
            lds_copy(new_dtv, dtv,
                     (uint64_t)tcb->dtv_cap * sizeof(ldso_dtv_slot_t));
            uint64_t old_bytes = ((uint64_t)tcb->dtv_cap * sizeof(ldso_dtv_slot_t) +
                                  LDSO_PAGE - 1ULL) & ~(LDSO_PAGE - 1ULL);
            ldso_munmap(dtv, old_bytes);
        }
        tcb->dtv = new_dtv;
        tcb->dtv_cap = new_cap;
        dtv = new_dtv;
#if defined(__aarch64__)
        ((void **)tp)[0] = new_dtv;
#endif
    }

    if (dtv[modid].ptr != NULL && dtv[modid].gen != mod->gen) {
        if (dtv[modid].raw_base && dtv[modid].raw_size > 0)
            ldso_munmap(dtv[modid].raw_base, dtv[modid].raw_size);
        lds_zero(&dtv[modid], sizeof(dtv[modid]));
    }

    if (dtv[modid].ptr == NULL) {
        if (mod->in_static) {
            dtv[modid].ptr = (void *)(uintptr_t)((int64_t)(uintptr_t)tp +
                                                 mod->tpoff);
            dtv[modid].raw_base = NULL;
            dtv[modid].raw_size = 0;
            dtv[modid].gen = mod->gen;
        } else {
            uint64_t align = mod->align ? mod->align : 1ULL;
            uint64_t r = mod->vaddr_mod_align & (align - 1ULL);
            uint64_t need = mod->memsz + align + r;
            uint64_t raw_size = (need + LDSO_PAGE - 1ULL) & ~(LDSO_PAGE - 1ULL);
            if (raw_size == 0)
                raw_size = LDSO_PAGE;
            void *raw = ldso_mmap_anon(raw_size);
            if (!raw) {
                ldso_unlock();
                return NULL;
            }
            uintptr_t base = (uintptr_t)raw;
            uint64_t rem = (uint64_t)base & (align - 1ULL);
            uintptr_t aligned = base + (uintptr_t)((r - rem) & (align - 1ULL));
            tls_copy_module_template((void *)aligned, mod);
            dtv[modid].ptr = (void *)aligned;
            dtv[modid].raw_base = raw;
            dtv[modid].raw_size = (size_t)raw_size;
            dtv[modid].gen = mod->gen;
        }
    }

    void *res = (void *)((uintptr_t)dtv[modid].ptr + ti->ti_offset);
    ldso_unlock();
    return res;
}

__attribute__((used))
int64_t ldso_tlsdesc_dynamic_c(const void *got_pair)
{
    const uint64_t *got = (const uint64_t *)got_pair;
    ldso_tls_index_t *ti = (ldso_tls_index_t *)(uintptr_t)got[1];
    void *addr = ldso_tls_get_addr_impl(ti);
    uintptr_t tp = (uintptr_t)ldso_tp_get();
    return (int64_t)((uintptr_t)addr - tp);
}

static bool relro_protect_window(const dso_img_t *d,
                                 uint64_t *out_start, uint64_t *out_len)
{
    if (!d->has_relro || d->relro_memsz == 0)
        return false;
    uint64_t v_start = 0, v_end = 0;
    if (add_ovf(d->bias, d->relro_vaddr, &v_start) ||
        add_ovf(v_start, d->relro_memsz, &v_end))
        return false;
    uint64_t start = align_down4k(v_start);
    uint64_t end = align_down4k(v_end);
    if (end <= start)
        return false;
    *out_start = start;
    *out_len = end - start;
    return true;
}

static bool validate_lifecycle_tables(const dso_img_t *d,
                                      const elf64_phdr_t *ph, unsigned phnum,
                                      bool is_main)
{
    if (!is_main && (d->preinit_arraysz != 0 || d->preinit_array_raw != 0))
        return false;
    if (d->preinit_arraysz > 0) {
        if ((d->preinit_arraysz & 7ULL) != 0 ||
            d->preinit_arraysz / 8ULL > LDSO_INIT_ARRAY_MAX ||
            d->preinit_array_raw == 0 ||
            !range_in_readable_load(ph, phnum, d->preinit_array_raw,
                                    d->preinit_arraysz))
            return false;
    }
    if (d->init_arraysz > 0) {
        if ((d->init_arraysz & 7ULL) != 0 ||
            d->init_arraysz / 8ULL > LDSO_INIT_ARRAY_MAX ||
            d->init_array_raw == 0 ||
            !range_in_readable_load(ph, phnum, d->init_array_raw,
                                    d->init_arraysz))
            return false;
    }
    if (d->fini_arraysz > 0) {
        if ((d->fini_arraysz & 7ULL) != 0 ||
            d->fini_arraysz / 8ULL > LDSO_INIT_ARRAY_MAX ||
            d->fini_array_raw == 0 ||
            !range_in_readable_load(ph, phnum, d->fini_array_raw,
                                    d->fini_arraysz))
            return false;
    }
    if (d->has_init && !addr_in_exec_load(ph, phnum, d->init_raw))
        return false;
    if (d->has_fini && !addr_in_exec_load(ph, phnum, d->fini_raw))
        return false;
    return true;
}

/* ── bounded dynamic-section scan ─────────────────────────────── */

static bool scan_dynamic(const elf64_dyn_t *dyn, uint64_t bytes,
                         dso_img_t *out)
{
    if ((bytes & 15ULL) != 0 || bytes < 16)
        return false;
    uint64_t n = bytes / 16;
    if (n == 0 || n > LDSO_DYN_MAX)
        return false;
    bool seen_null = false;
    for (uint64_t i = 0; i < n; i++) {
        int64_t tag = dyn[i].d_tag;
        uint64_t val = dyn[i].d_val;
        if (tag == DT_NULL) {
            seen_null = true;
            break;
        }
        switch (tag) {
        case DT_NEEDED:
            if (out->nneeded >= LDSO_NEEDED_MAX)
                return false;
            out->needed_off[out->nneeded++] = val;
            break;
        case DT_RELA:
            if (out->rela_raw != 0)
                return false;
            out->rela_raw = val;
            break;
        case DT_RELASZ:
            if (out->rela_bytes != 0)
                return false;
            out->rela_bytes = val;
            break;
        case DT_RELAENT:
            if (val != LDSO_SYMENT)
                return false;
            break;
        case DT_RELACOUNT:
            break;
        case DT_JMPREL:
            if (out->jmprel_raw != 0)
                return false;
            out->jmprel_raw = val;
            break;
        case DT_PLTRELSZ:
            if (out->jmprel_bytes != 0)
                return false;
            out->jmprel_bytes = val;
            break;
        case DT_PLTGOT:
            if (out->pltgot_raw != 0)
                return false;
            out->pltgot_raw = val;
            break;
        case DT_PLTREL:
            if (out->has_pltrel || val != DT_RELA)
                return false;
            out->has_pltrel = true;
            break;
        case DT_STRTAB:
            if (out->strtab_raw != 0)
                return false;
            out->strtab_raw = val;
            break;
        case DT_STRSZ:
            if (out->strsz != 0)
                return false;
            out->strsz = val;
            break;
        case DT_SYMTAB:
            if (out->symtab_raw != 0)
                return false;
            out->symtab_raw = val;
            break;
        case DT_SYMENT:
            if (out->syment != 0)
                return false;
            out->syment = val;
            break;
        case DT_SONAME:
            if (out->has_soname)
                return false;
            out->has_soname = true;
            out->soname_off = val;
            break;
        case DT_RPATH:
            if (out->has_rpath)
                return false;
            out->has_rpath = true;
            out->rpath_off = val;
            break;
        case DT_RUNPATH:
            if (out->has_runpath)
                return false;
            out->has_runpath = true;
            out->runpath_off = val;
            break;
        case DT_HASH:
            if (out->hash_raw != 0)
                return false;
            out->hash_raw = val;
            break;
        case DT_GNU_HASH:
            if (out->gnu_hash_raw != 0)
                return false;
            out->gnu_hash_raw = val;
            break;
        case DT_SYMBOLIC:
            out->symbolic = true;
            break;
        case DT_INIT:
            if (out->has_init)
                return false;
            out->has_init = true;
            out->init_raw = val;
            break;
        case DT_FINI:
            if (out->has_fini)
                return false;
            out->has_fini = true;
            out->fini_raw = val;
            break;
        case DT_INIT_ARRAY:
            if (out->has_init_array)
                return false;
            out->has_init_array = true;
            out->init_array_raw = val;
            break;
        case DT_INIT_ARRAYSZ:
            if (out->has_init_arraysz)
                return false;
            out->has_init_arraysz = true;
            out->init_arraysz = val;
            break;
        case DT_FINI_ARRAY:
            if (out->has_fini_array)
                return false;
            out->has_fini_array = true;
            out->fini_array_raw = val;
            break;
        case DT_FINI_ARRAYSZ:
            if (out->has_fini_arraysz)
                return false;
            out->has_fini_arraysz = true;
            out->fini_arraysz = val;
            break;
        case DT_PREINIT_ARRAY:
            if (out->has_preinit_array)
                return false;
            out->has_preinit_array = true;
            out->preinit_array_raw = val;
            break;
        case DT_PREINIT_ARRAYSZ:
            if (out->has_preinit_arraysz)
                return false;
            out->has_preinit_arraysz = true;
            out->preinit_arraysz = val;
            break;
        case DT_FLAGS:
            if (val & DF_SYMBOLIC)
                out->symbolic = true;
            if (val & DF_STATIC_TLS)
                out->has_static_tls_flag = true;
            break;
        case DT_DEBUG:
        case DT_FLAGS_1:
        case DT_VERSYM:
        case DT_VERDEF:
        case DT_VERDEFNUM:
        case DT_VERNEED:
        case DT_VERNEEDNUM:
            break;
        default:
            return false;
        }
    }
    return seen_null;
}

/* Read + bound one image's SYSV hash header. */
static bool init_hash_header(dso_img_t *d, const elf64_phdr_t *ph,
                             unsigned phnum)
{
    if (d->hash_raw == 0 || d->nbucket != 0)
        return d->nbucket != 0;
    if ((d->hash_raw & 3ULL) != 0)
        return false;
    if (!range_in_readable_load(ph, phnum, d->hash_raw, 8))
        return false;
    const uint32_t *hash = (const uint32_t *)(d->bias + d->hash_raw);
    uint64_t nbucket = hash[0];
    uint64_t nchain = hash[1];
    if (nbucket == 0 || nchain == 0 ||
        nbucket > LDSO_SCOPE_BOUND || nchain > LDSO_SCOPE_BOUND)
        return false;
    uint64_t entries, bytes;
    if (add_ovf(2, nbucket, &entries) ||
        add_ovf(entries, nchain, &entries) ||
        mul_ovf(entries, 4, &bytes))
        return false;
    if (!range_in_readable_load(ph, phnum, d->hash_raw, bytes))
        return false;
    if (d->syment != LDSO_SYMENT)
        return false;
    uint64_t symtab_bytes;
    if (mul_ovf(nchain, LDSO_SYMENT, &symtab_bytes))
        return false;
    if (d->symtab_raw == 0 ||
        !range_in_readable_load(ph, phnum, d->symtab_raw, symtab_bytes))
        return false;
    d->nbucket = nbucket;
    d->nchain = nchain;
    return true;
}

/* Read + bound one image's DT_GNU_HASH header, Bloom filter, buckets,
 * and chains (P1 bounded validation; 8-byte aligned, symoffset >= 1). */
static bool init_gnu_hash_header(dso_img_t *d, const elf64_phdr_t *ph,
                                 unsigned phnum)
{
    if (d->gnu_hash_raw == 0 || d->gnu_nbuckets != 0)
        return d->gnu_nbuckets != 0;
    if ((d->gnu_hash_raw & 7ULL) != 0)
        return false;
    if (!range_in_readable_load(ph, phnum, d->gnu_hash_raw, 16))
        return false;

    const uint32_t *hdr = (const uint32_t *)(d->bias + d->gnu_hash_raw);
    uint32_t nbuckets = hdr[0];
    uint32_t symoffset = hdr[1];
    uint32_t bloom_size = hdr[2];
    uint32_t bloom_shift = hdr[3];

    if (nbuckets == 0 || nbuckets > LDSO_SCOPE_BOUND ||
        symoffset == 0 || symoffset > LDSO_SCOPE_BOUND ||
        bloom_size == 0 || bloom_size > LDSO_SCOPE_BOUND ||
        (bloom_size & (bloom_size - 1U)) != 0 || bloom_shift >= 64U)
        return false;

    uint64_t bloom_bytes = (uint64_t)bloom_size * 8ULL;
    uint64_t buckets_bytes = (uint64_t)nbuckets * 4ULL;
    uint64_t prefix_bytes = 0;
    if (add_ovf(16ULL, bloom_bytes, &prefix_bytes) ||
        add_ovf(prefix_bytes, buckets_bytes, &prefix_bytes))
        return false;
    if (!range_in_readable_load(ph, phnum, d->gnu_hash_raw, prefix_bytes))
        return false;

    const uint32_t *buckets =
        (const uint32_t *)(d->bias + d->gnu_hash_raw + 16ULL + bloom_bytes);
    uint32_t max_sym = 0;
    for (uint32_t i = 0; i < nbuckets; i++) {
        uint32_t b = buckets[i];
        if (b == 0)
            continue;
        if (b < symoffset || b >= LDSO_SCOPE_BOUND)
            return false;
        if (b > max_sym)
            max_sym = b;
    }

    uint64_t gnu_nsyms = 0;
    uint64_t total_bytes = prefix_bytes;
    if (max_sym == 0) {
        gnu_nsyms = symoffset;
    } else {
        uint64_t idx = max_sym;
        bool found_end = false;
        for (uint64_t step = 0; idx < LDSO_SCOPE_BOUND && step < LDSO_SCOPE_BOUND;
             step++, idx++) {
            uint64_t chain_off = prefix_bytes + (idx - symoffset) * 4ULL;
            uint64_t chain_va = 0;
            if (add_ovf(d->gnu_hash_raw, chain_off, &chain_va) ||
                !range_in_readable_load(ph, phnum, chain_va, 4))
                return false;
            uint32_t val = *(const uint32_t *)(d->bias + chain_va);
            if (val & 1U) {
                gnu_nsyms = idx + 1ULL;
                total_bytes = chain_off + 4ULL;
                found_end = true;
                break;
            }
        }
        if (!found_end)
            return false;
    }

    if (!range_in_readable_load(ph, phnum, d->gnu_hash_raw, total_bytes))
        return false;
    if (d->syment != LDSO_SYMENT)
        return false;
    uint64_t symtab_bytes = 0;
    if (mul_ovf(gnu_nsyms, LDSO_SYMENT, &symtab_bytes))
        return false;
    if (d->symtab_raw == 0 ||
        !range_in_readable_load(ph, phnum, d->symtab_raw, symtab_bytes))
        return false;

    d->gnu_nbuckets = nbuckets;
    d->gnu_symoffset = symoffset;
    d->gnu_bloom_size = bloom_size;
    d->gnu_bloom_shift = bloom_shift;
    d->gnu_nsyms = gnu_nsyms;
    d->gnu_hash_bytes = total_bytes;
    return true;
}

static bool init_hash_tables(dso_img_t *d, const elf64_phdr_t *ph,
                             unsigned phnum)
{
    if (d->hash_raw == 0 && d->gnu_hash_raw == 0)
        return false;
    if (d->hash_raw != 0 && !init_hash_header(d, ph, phnum))
        return false;
    if (d->gnu_hash_raw != 0 && !init_gnu_hash_header(d, ph, phnum))
        return false;
    d->nsyms = (d->gnu_nsyms > d->nchain) ? d->gnu_nsyms : d->nchain;
    return d->nsyms > 0;
}

/* ── SYSV & GNU ELF hash + scope lookup ─────────────────────── */

static uint64_t elf_hash(const char *name)
{
    uint64_t h = 0, g;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        h = (h << 4) + *p;
        g = h & 0xf0000000ULL;
        if (g)
            h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

static uint32_t gnu_hash_str(const char *name)
{
    uint32_t h = 5381U;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++)
        h = (h << 5) + h + (uint32_t)(*p);
    return h;
}

static bool strtab_name_eq(const char *strtab, uint64_t strsz,
                           uint32_t off, const char *name)
{
    if (off >= strsz)
        return false;
    const char *s = strtab + off;
    uint64_t rem = strsz - off;
    for (uint64_t i = 0; i < rem; i++) {
        if (s[i] != name[i])
            return false;
        if (s[i] == '\0')
            return name[i] == '\0';
    }
    return false;
}

static bool sym_is_exported(const elf64_sym_t *sym)
{
    uint32_t bind = ELF64_ST_BIND(sym->st_info);
    uint32_t vis = ELF64_ST_VISIBILITY(sym->st_other);
    if (bind != STB_GLOBAL && bind != STB_WEAK)
        return false;
    if (vis == STV_HIDDEN || vis == STV_INTERNAL)
        return false;
    return sym->st_shndx != SHN_UNDEF;
}

static bool lookup_in_dso_gnu(const dso_img_t *d, const char *name,
                              uint64_t *out, const elf64_sym_t **out_sym)
{
    if (d->gnu_nbuckets == 0 || d->gnu_nsyms == 0 ||
        d->symtab_raw == 0 || d->strtab_raw == 0 || d->strsz == 0)
        return false;

    uint32_t h = gnu_hash_str(name);
    const uint8_t *base = (const uint8_t *)(d->bias + d->gnu_hash_raw);
    const uint8_t *bloom_bytes_ptr = base + 16ULL;
    uint32_t word_idx = (h / 64U) & (d->gnu_bloom_size - 1U);
    uint64_t word = 0;
    lds_copy(&word, bloom_bytes_ptr + (uint64_t)word_idx * 8ULL, sizeof(word));

    uint64_t mask = (1ULL << (h & 63U)) |
                    (1ULL << ((h >> d->gnu_bloom_shift) & 63U));
    if ((word & mask) != mask)
        return false;

    uint64_t bloom_bytes = (uint64_t)d->gnu_bloom_size * 8ULL;
    const uint32_t *buckets = (const uint32_t *)(base + 16ULL + bloom_bytes);
    uint32_t idx = buckets[h % d->gnu_nbuckets];
    if (idx == 0U || idx < d->gnu_symoffset || (uint64_t)idx >= d->gnu_nsyms)
        return false;

    const uint32_t *chains = buckets + d->gnu_nbuckets;
    const elf64_sym_t *symtab = (const elf64_sym_t *)(d->bias + d->symtab_raw);
    const char *strtab = (const char *)(d->bias + d->strtab_raw);

    for (uint64_t cur = idx; cur < d->gnu_nsyms; cur++) {
        uint32_t cval = chains[cur - d->gnu_symoffset];
        if ((cval & ~1U) == (h & ~1U)) {
            const elf64_sym_t *sym = &symtab[cur];
            if (sym_is_exported(sym) &&
                strtab_name_eq(strtab, d->strsz, sym->st_name, name)) {
                *out = (sym->st_shndx == SHN_ABS) ? sym->st_value
                                                  : d->bias + sym->st_value;
                if (out_sym)
                    *out_sym = sym;
                return true;
            }
        }
        if (cval & 1U)
            break;
    }
    return false;
}

static bool lookup_in_dso_sym(const dso_img_t *d, const char *name,
                              uint64_t *out, const elf64_sym_t **out_sym)
{
    if (d->gnu_nbuckets > 0)
        return lookup_in_dso_gnu(d, name, out, out_sym);
    if (d->nbucket == 0 || d->nchain == 0 ||
        d->symtab_raw == 0 || d->strtab_raw == 0 || d->strsz == 0)
        return false;
    const uint32_t *hash = (const uint32_t *)(d->bias + d->hash_raw);
    uint64_t bucket = elf_hash(name) % d->nbucket;
    uint64_t idx = hash[2 + bucket];
    const uint32_t *chains = &hash[2 + d->nbucket];
    const elf64_sym_t *symtab = (const elf64_sym_t *)(d->bias + d->symtab_raw);
    const char *strtab = (const char *)(d->bias + d->strtab_raw);
    for (uint64_t step = 0; idx != 0 && step < d->nchain; step++) {
        if (idx >= d->nchain)
            return false;
        const elf64_sym_t *sym = &symtab[idx];
        if (sym_is_exported(sym) &&
            strtab_name_eq(strtab, d->strsz, sym->st_name, name)) {
            *out = (sym->st_shndx == SHN_ABS) ? sym->st_value
                                              : d->bias + sym->st_value;
            if (out_sym)
                *out_sym = sym;
            return true;
        }
        idx = chains[idx];
    }
    return false;
}

static bool lookup_in_dso(const dso_img_t *d, const char *name, uint64_t *out)
{
    return lookup_in_dso_sym(d, name, out, NULL);
}

static bool lookup_symbol_ex(const dso_img_t *requester, const char *name,
                             bool skip_main, uint64_t *out,
                             const elf64_sym_t **out_sym,
                             uint32_t *out_dso_idx)
{
    if (requester && requester->symbolic &&
        !(skip_main && requester == &g_dso[0])) {
        uint64_t val = 0;
        const elf64_sym_t *sym = NULL;
        if (lookup_in_dso_sym(requester, name, &val, &sym)) {
            *out = val;
            if (out_sym)
                *out_sym = sym;
            if (out_dso_idx)
                *out_dso_idx = (uint32_t)(requester - g_dso);
            return true;
        }
    }

    bool have_weak = false;
    uint64_t weak_val = 0;
    const elf64_sym_t *weak_sym = NULL;
    uint32_t weak_idx = 0;

    if (g_global_order_len > 0) {
        for (uint32_t pos = 0; pos < g_global_order_len; pos++) {
            uint32_t i = g_global_order[pos];
            if (skip_main && i == 0)
                continue;
            if (i == 0 && !g_main_hash_ok)
                continue;
            if (!dso_is_live(i))
                continue;
            uint64_t val = 0;
            const elf64_sym_t *sym = NULL;
            if (!lookup_in_dso_sym(&g_dso[i], name, &val, &sym))
                continue;
            if (ELF64_ST_BIND(sym->st_info) == STB_GLOBAL) {
                *out = val;
                if (out_sym)
                    *out_sym = sym;
                if (out_dso_idx)
                    *out_dso_idx = i;
                return true;
            }
            if (!have_weak) {
                have_weak = true;
                weak_val = val;
                weak_sym = sym;
                weak_idx = i;
            }
        }
        for (uint32_t pos = 0; pos < g_local_scope_len; pos++) {
            uint32_t i = g_local_scope[pos];
            if (skip_main && i == 0)
                continue;
            if (i == 0 && !g_main_hash_ok)
                continue;
            if (!dso_is_live(i) || g_dso[i].global)
                continue;
            uint64_t val = 0;
            const elf64_sym_t *sym = NULL;
            if (!lookup_in_dso_sym(&g_dso[i], name, &val, &sym))
                continue;
            if (ELF64_ST_BIND(sym->st_info) == STB_GLOBAL) {
                *out = val;
                if (out_sym)
                    *out_sym = sym;
                if (out_dso_idx)
                    *out_dso_idx = i;
                return true;
            }
            if (!have_weak) {
                have_weak = true;
                weak_val = val;
                weak_sym = sym;
                weak_idx = i;
            }
        }
    } else {
        for (uint32_t i = skip_main ? 1U : 0U; i < g_ndso; i++) {
            if (i == 0 && !g_main_hash_ok)
                continue;
            if (!dso_is_live(i))
                continue;
            uint64_t val = 0;
            const elf64_sym_t *sym = NULL;
            if (!lookup_in_dso_sym(&g_dso[i], name, &val, &sym))
                continue;
            if (ELF64_ST_BIND(sym->st_info) == STB_GLOBAL) {
                *out = val;
                if (out_sym)
                    *out_sym = sym;
                if (out_dso_idx)
                    *out_dso_idx = i;
                return true;
            }
            if (!have_weak) {
                have_weak = true;
                weak_val = val;
                weak_sym = sym;
                weak_idx = i;
            }
        }
    }

    if (have_weak) {
        *out = weak_val;
        if (out_sym)
            *out_sym = weak_sym;
        if (out_dso_idx)
            *out_dso_idx = weak_idx;
        return true;
    }
    if (lds_streq(name, "__tls_get_addr")) {
        *out = (uint64_t)(uintptr_t)&ldso_tls_get_addr_impl;
        if (out_sym)
            *out_sym = NULL;
        if (out_dso_idx)
            *out_dso_idx = 0;
        return true;
    }
    return false;
}

static __attribute__((unused)) bool lookup_symbol(const char *name, uint64_t *out)
{
    return lookup_symbol_ex(NULL, name, false, out, NULL, NULL);
}

/* ── relocation application ─────────────────────────────────── */

typedef struct {
    uint64_t lo, hi;   /* forbidden write windows, image-relative */
} guard_t;

#define GUARD_MAX 8U

static unsigned build_guards(const dso_img_t *d, guard_t *g)
{
    unsigned n = 0;
    g[n].lo = d->dyn_raw;
    g[n].hi = d->dyn_raw + d->dyn_bytes;
    n++;
    if (d->rela_bytes > 0) {
        g[n].lo = d->rela_raw;
        g[n].hi = d->rela_raw + d->rela_bytes;
        n++;
    }
    if (d->jmprel_bytes > 0) {
        g[n].lo = d->jmprel_raw;
        g[n].hi = d->jmprel_raw + d->jmprel_bytes;
        n++;
    }
    if (d->strsz > 0 && d->strtab_raw != 0) {
        g[n].lo = d->strtab_raw;
        g[n].hi = d->strtab_raw + d->strsz;
        n++;
    }
    uint64_t nsyms = d->nsyms ? d->nsyms : d->nchain;
    if (d->symtab_raw != 0 && d->syment == LDSO_SYMENT && nsyms > 0) {
        uint64_t bytes;
        if (!mul_ovf(nsyms, d->syment, &bytes)) {
            g[n].lo = d->symtab_raw;
            g[n].hi = d->symtab_raw + bytes;
            n++;
        }
    }
    if (d->hash_raw != 0 && d->nbucket > 0 && d->nchain > 0) {
        uint64_t entries, bytes;
        if (!add_ovf(2, d->nbucket, &entries) &&
            !add_ovf(entries, d->nchain, &entries) &&
            !mul_ovf(entries, 4, &bytes)) {
            g[n].lo = d->hash_raw;
            g[n].hi = d->hash_raw + bytes;
            n++;
        }
    }
    if (d->gnu_hash_raw != 0 && d->gnu_hash_bytes > 0) {
        g[n].lo = d->gnu_hash_raw;
        g[n].hi = d->gnu_hash_raw + d->gnu_hash_bytes;
        n++;
    }
    if (d->pltgot_raw != 0) {
        g[n].lo = d->pltgot_raw;
        g[n].hi = d->pltgot_raw + LDSO_GOT_RESERVED;
        n++;
    }
    return n;
}

/* Zero-copy symbol name lookup inside the owning image's bounded strtab. */
static const elf64_sym_t *sym_of(const dso_img_t *d, uint32_t rsym)
{
    uint64_t nsyms = d->nsyms ? d->nsyms : d->nchain;
    if (d->symtab_raw == 0 || d->syment != LDSO_SYMENT || nsyms == 0)
        return NULL;
    if ((uint64_t)rsym >= nsyms)
        return NULL;
    return &((const elf64_sym_t *)(d->bias + d->symtab_raw))[rsym];
}

/* Zero-copy symbol name lookup inside the owning image's bounded strtab. */
static const char *sym_name_of(const dso_img_t *d, uint32_t rsym)
{
    const elf64_sym_t *sym = sym_of(d, rsym);
    if (!sym || d->strtab_raw == 0 || d->strsz == 0)
        return NULL;
    if (sym->st_name >= d->strsz)
        return NULL;
    const char *s = (const char *)(d->bias + d->strtab_raw) + sym->st_name;
    uint64_t rem = d->strsz - sym->st_name;
    for (uint64_t i = 0; i < rem; i++) {
        if (s[i] == '\0')
            return i > 0 ? s : NULL;
    }
    return NULL;
}

enum {
    LDSO_PASS_BASE = 0,
    LDSO_PASS_COPY = 1,
    LDSO_PASS_IRELATIVE = 2,
};

static bool target_overlaps_guards(uint64_t off, uint64_t len,
                                   const guard_t *guards, unsigned nguards)
{
    uint64_t end = 0;
    if (add_ovf(off, len, &end))
        return true;
    for (unsigned g = 0; g < nguards; g++) {
        if (off < guards[g].hi && guards[g].lo < end)
            return true;
    }
    return false;
}

static int apply_rela_table_pass(dso_img_t *d, const elf64_phdr_t *ph,
                                 unsigned phnum, bool is_main,
                                 bool jmprel_mode, int pass,
                                 uint64_t table_raw, uint64_t bytes,
                                 const guard_t *guards, unsigned nguards)
{
    if (bytes == 0)
        return 0;
    if ((bytes % 24) != 0)
        return 98;
    uint64_t n = bytes / 24;
    if (n > LDSO_SCOPE_BOUND)
        return 98;
    if (!range_in_readable_load(ph, phnum, table_raw, bytes))
        return 98;
    const elf64_rela_t *rela = (const elf64_rela_t *)(d->bias + table_raw);

    for (uint64_t i = 0; i < n; i++) {
        const elf64_rela_t *rel = &rela[i];
        uint64_t off = rel->r_offset;
        uint32_t rtype = ELF64_R_TYPE(rel->r_info);
        uint32_t rsym = ELF64_R_SYM(rel->r_info);

        if (rtype == LDSO_R_NONE)
            continue;

        if (jmprel_mode && rtype != LDSO_R_JUMP_SLOT &&
            rtype != LDSO_R_IRELATIVE &&
            (LDSO_R_TLS_DESC == 0U || rtype != LDSO_R_TLS_DESC))
            return 98;

        if (pass == LDSO_PASS_BASE) {
            if (rtype == LDSO_R_COPY || rtype == LDSO_R_IRELATIVE)
                continue;
            if ((off & 7ULL) != 0)
                return 98;
            if (!target_in_writable_load(ph, phnum, off))
                return 98;
            if (target_overlaps_guards(off, 8ULL, guards, nguards))
                return 98;
            if (rtype == LDSO_R_RELATIVE) {
                if (is_main)
                    continue;
                *(uint64_t *)(d->bias + off) =
                    d->bias + (uint64_t)rel->r_addend;
                continue;
            }
            if (rtype == LDSO_R_TLS_DTPMOD64 || rtype == LDSO_R_TLS_DTPOFF64 ||
                rtype == LDSO_R_TLS_TPOFF64 ||
                (LDSO_R_TLS_DESC != 0U && rtype == LDSO_R_TLS_DESC)) {
                if (LDSO_R_TLS_DESC != 0U && rtype == LDSO_R_TLS_DESC) {
                    if (!range_in_writable_load(ph, phnum, off, 16ULL) ||
                        target_overlaps_guards(off, 16ULL, guards, nguards))
                        return 98;
                }
                dso_img_t *target_dso = d;
                uint64_t sym_val = 0;
                if (rsym != 0) {
                    if (is_main && !g_main_hash_ok) {
                        if (!init_hash_tables(d, ph, phnum))
                            return 98;
                        g_main_hash_ok = true;
                    }
                    const elf64_sym_t *req_sym = sym_of(d, rsym);
                    const char *name = sym_name_of(d, rsym);
                    if (!req_sym || !name)
                        return 98;
                    uint64_t sval = 0;
                    const elf64_sym_t *def_sym = NULL;
                    uint32_t def_idx = 0;
                    if (!lookup_symbol_ex(d, name, false, &sval, &def_sym, &def_idx)) {
                        if (ELF64_ST_BIND(req_sym->st_info) != STB_WEAK) {
                            lds_copy_cstr(g_last_missing_sym, sizeof(g_last_missing_sym), name);
                            return 96;
                        }
                        target_dso = NULL;
                        sym_val = 0;
                    } else {
                        if (def_idx >= g_ndso || !def_sym)
                            return 98;
                        target_dso = &g_dso[def_idx];
                        sym_val = def_sym->st_value;
                    }
                }
                if (rtype == LDSO_R_TLS_DTPMOD64) {
                    *(uint64_t *)(d->bias + off) = target_dso ? (uint64_t)target_dso->tls_modid : 0ULL;
                    continue;
                }
                if (rtype == LDSO_R_TLS_DTPOFF64) {
                    *(uint64_t *)(d->bias + off) = target_dso ? (uint64_t)((int64_t)sym_val + rel->r_addend) : 0ULL;
                    continue;
                }
                if (rtype == LDSO_R_TLS_TPOFF64) {
                    if (!target_dso) {
                        *(uint64_t *)(d->bias + off) = 0ULL;
                        continue;
                    }
                    uint32_t m = target_dso->tls_modid;
                    if (m == 0 || m > LDSO_MAX_LIBS || !g_tls_mods[m].active)
                        return 98;
                    if (!g_tls_mods[m].in_static && !tls_assign_static_surplus(target_dso, m))
                        return 98;
                    *(uint64_t *)(d->bias + off) =
                        (uint64_t)(g_tls_mods[m].tpoff + (int64_t)sym_val + rel->r_addend);
                    continue;
                }
#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
                if (LDSO_R_TLS_DESC != 0U && rtype == LDSO_R_TLS_DESC) {
                    uint64_t *got = (uint64_t *)(d->bias + off);
                    if (!target_dso) {
                        got[0] = (uint64_t)(uintptr_t)&__ldso_tlsdesc_static;
                        got[1] = 0ULL;
                        continue;
                    }
                    uint32_t m = target_dso->tls_modid;
                    if (m == 0 || m > LDSO_MAX_LIBS || !g_tls_mods[m].active)
                        return 98;
                    if (g_tls_mods[m].in_static) {
                        got[0] = (uint64_t)(uintptr_t)&__ldso_tlsdesc_static;
                        got[1] = (uint64_t)(g_tls_mods[m].tpoff + (int64_t)sym_val + rel->r_addend);
                    } else {
                        ldso_tls_index_t *desc = dso_alloc_tlsdesc(d);
                        if (!desc)
                            return 99;
                        desc->ti_module = (uint64_t)m;
                        desc->ti_offset = (uint64_t)((int64_t)sym_val + rel->r_addend);
                        got[0] = (uint64_t)(uintptr_t)&__ldso_tlsdesc_dynamic;
                        got[1] = (uint64_t)(uintptr_t)desc;
                    }
                    continue;
                }
#endif
                return 97;
            }
            if (rtype != LDSO_R_GLOB_DAT && rtype != LDSO_R_JUMP_SLOT &&
                rtype != LDSO_R_ABS64)
                return 97;
            if ((rtype == LDSO_R_GLOB_DAT || rtype == LDSO_R_JUMP_SLOT) &&
                rel->r_addend != 0)
                return 98;
            if (is_main && !g_main_hash_ok) {
                if (!init_hash_tables(d, ph, phnum))
                    return 98;
                g_main_hash_ok = true;
            }
            const elf64_sym_t *req_sym = sym_of(d, rsym);
            const char *name = sym_name_of(d, rsym);
            if (!req_sym || !name)
                return 98;
            uint64_t sval = 0;
            if (!lookup_symbol_ex(d, name, false, &sval, NULL, NULL)) {
                if (ELF64_ST_BIND(req_sym->st_info) != STB_WEAK) {
                    lds_copy_cstr(g_last_missing_sym, sizeof(g_last_missing_sym), name);
                    return 96;
                }
                sval = 0;
            }
            if (rtype == LDSO_R_ABS64)
                *(uint64_t *)(d->bias + off) = sval + (uint64_t)rel->r_addend;
            else
                *(uint64_t *)(d->bias + off) = sval;
        } else if (pass == LDSO_PASS_COPY) {
            if (rtype != LDSO_R_COPY)
                continue;
            if (rel->r_addend != 0 || rsym == 0)
                return 98;
            if (is_main && !g_main_hash_ok) {
                if (!init_hash_tables(d, ph, phnum))
                    return 98;
                g_main_hash_ok = true;
            }
            const elf64_sym_t *dst_sym = sym_of(d, rsym);
            const char *name = sym_name_of(d, rsym);
            if (!dst_sym || !name)
                return 98;
            uint64_t sval = 0;
            const elf64_sym_t *src_sym = NULL;
            uint32_t src_idx = 0;
            if (!lookup_symbol_ex(d, name, true, &sval, &src_sym, &src_idx)) {
                if (ELF64_ST_BIND(dst_sym->st_info) != STB_WEAK) {
                    lds_copy_cstr(g_last_missing_sym, sizeof(g_last_missing_sym), name);
                    return 96;
                }
                continue;
            }
            uint64_t copy_sz = dst_sym->st_size;
            if (src_sym->st_size < copy_sz)
                return 98;
            if (copy_sz == 0)
                continue;
            if (!range_in_writable_load(ph, phnum, off, copy_sz) ||
                target_overlaps_guards(off, copy_sz, guards, nguards))
                return 98;
            if (src_idx >= g_ndso)
                return 98;
            if (src_sym->st_shndx != SHN_ABS) {
                bool src_ok = false;
                if (g_dso[src_idx].nsegs > 0) {
                    src_ok = addr_range_in_dso_segs(&g_dso[src_idx], sval, copy_sz);
                } else if (g_phdr_pool && (src_idx == 0 ||
                           g_dso[src_idx].phdr_off + g_dso[src_idx].phdr_num <= g_phdr_len)) {
                    const elf64_phdr_t *src_ph = (src_idx == 0)
                        ? ph : &g_phdr_pool[g_dso[src_idx].phdr_off];
                    unsigned src_phnum = (src_idx == 0)
                        ? phnum : g_dso[src_idx].phdr_num;
                    src_ok = range_in_readable_mem(src_ph, src_phnum,
                                                   src_sym->st_value, copy_sz);
                }
                if (!src_ok)
                    return 98;
            }
            lds_copy((void *)(d->bias + off), (const void *)sval, copy_sz);
        } else if (pass == LDSO_PASS_IRELATIVE) {
            if (rtype != LDSO_R_IRELATIVE)
                continue;
            if (rsym != 0 || (off & 7ULL) != 0 || rel->r_addend < 0)
                return 98;
            if (!target_in_writable_load(ph, phnum, off) ||
                target_overlaps_guards(off, 8ULL, guards, nguards))
                return 98;
            if (!addr_in_exec_load(ph, phnum, (uint64_t)rel->r_addend))
                return 98;
            uint64_t (*resolver)(void) =
                (uint64_t (*)(void))(uintptr_t)(d->bias + (uint64_t)rel->r_addend);
            *(uint64_t *)(d->bias + off) = resolver();
        }
    }
    return 0;
}

__attribute__((unused))
static int apply_rela_table(dso_img_t *d, const elf64_phdr_t *ph,
                            unsigned phnum, bool is_main, bool jmprel_mode,
                            uint64_t table_raw, uint64_t bytes,
                            const guard_t *guards, unsigned nguards)
{
    return apply_rela_table_pass(d, ph, phnum, is_main, jmprel_mode,
                                 LDSO_PASS_BASE, table_raw, bytes,
                                 guards, nguards);
}

static int apply_image_relocs_pass(dso_img_t *d, const elf64_phdr_t *ph,
                                   unsigned phnum, bool is_main, int pass)
{
    guard_t guards[GUARD_MAX];
    unsigned nguards = build_guards(d, guards);
    int rc = apply_rela_table_pass(d, ph, phnum, is_main, false, pass,
                                   d->rela_raw, d->rela_bytes,
                                   guards, nguards);
    if (rc != 0)
        return rc;
    if (d->jmprel_bytes > 0 && !d->has_pltrel)
        return 98;
    if (pass == LDSO_PASS_COPY)
        return 0;
    return apply_rela_table_pass(d, ph, phnum, is_main, true, pass,
                                 d->jmprel_raw, d->jmprel_bytes,
                                 guards, nguards);
}

__attribute__((unused))
static int apply_image_relocs(dso_img_t *d, const elf64_phdr_t *ph,
                              unsigned phnum, bool is_main)
{
    return apply_image_relocs_pass(d, ph, phnum, is_main, LDSO_PASS_BASE);
}

/* ── search path, $ORIGIN expansion, and deduplication ──────── */

static bool read_strtab_cstr(const dso_img_t *d, uint64_t off,
                             const char **out_s, uint64_t *out_len)
{
    if (d->strsz == 0 || d->strtab_raw == 0 || off >= d->strsz)
        return false;
    const char *s = (const char *)(d->bias + d->strtab_raw) + off;
    uint64_t rem = d->strsz - off;
    uint64_t len = 0;
    while (len < rem && s[len] != '\0')
        len++;
    if (len >= rem)
        return false;
    *out_s = s;
    if (out_len)
        *out_len = len;
    return true;
}

/* Expand $ORIGIN / ${ORIGIN} inside a single search directory token.
 * Only expands at token start or immediately after '/'.  Returns false
 * if expansion overflows out_cap or if $ORIGIN is used without a valid
 * origin_path containing '/'. */
static bool expand_search_dir(const char *dir, uint64_t dir_len,
                              const char *origin_path,
                              char *out, uint64_t out_cap)
{
    if (dir_len == 0 || out_cap == 0)
        return false;

    const char *origin_dir = NULL;
    uint64_t origin_dir_len = 0;
    if (origin_path && origin_path[0] != '\0') {
        uint64_t last_slash = UINT64_MAX;
        for (uint64_t i = 0; origin_path[i] != '\0'; i++) {
            if (origin_path[i] == '/')
                last_slash = i;
        }
        if (last_slash != UINT64_MAX) {
            origin_dir = origin_path;
            origin_dir_len = (last_slash == 0) ? 1ULL : last_slash;
        }
    }

    uint64_t o = 0;
    uint64_t i = 0;
    while (i < dir_len) {
        bool at_boundary = (i == 0 || dir[i - 1] == '/');
        if (at_boundary && dir[i] == '$') {
            uint64_t tok_len = 0;
            if (i + 7 <= dir_len &&
                dir[i + 1] == 'O' && dir[i + 2] == 'R' && dir[i + 3] == 'I' &&
                dir[i + 4] == 'G' && dir[i + 5] == 'I' && dir[i + 6] == 'N' &&
                (i + 7 == dir_len || dir[i + 7] == '/')) {
                tok_len = 7;
            } else if (i + 9 <= dir_len &&
                       dir[i + 1] == '{' && dir[i + 2] == 'O' &&
                       dir[i + 3] == 'R' && dir[i + 4] == 'I' &&
                       dir[i + 5] == 'G' && dir[i + 6] == 'I' &&
                       dir[i + 7] == 'N' && dir[i + 8] == '}') {
                tok_len = 9;
            }
            if (tok_len > 0) {
                if (!origin_dir)
                    return false;
                if (origin_dir_len >= out_cap - o)
                    return false;
                lds_copy(out + o, origin_dir, origin_dir_len);
                o += origin_dir_len;
                i += tok_len;
                continue;
            }
        }
        if (o + 1 >= out_cap)
            return false;
        out[o++] = dir[i++];
    }
    out[o] = '\0';
    return o > 0;
}

static long try_open_in_list(const char *list, const char *name,
                             const char *origin_path,
                             char *resolved, uint64_t resolved_cap)
{
    if (!list || list[0] == '\0')
        return -1;
    uint64_t name_len = lds_strlen(name);
    const char *p = list;
    while (*p != '\0') {
        const char *colon = p;
        while (*colon != '\0' && *colon != ':')
            colon++;
        uint64_t seg_len = (uint64_t)(colon - p);
        if (seg_len > 0) {
            char dir_buf[LDSO_PATH_MAX];
            if (expand_search_dir(p, seg_len, origin_path,
                                  dir_buf, sizeof(dir_buf))) {
                uint64_t dlen = lds_strlen(dir_buf);
                bool need_slash = (dlen > 0 && dir_buf[dlen - 1] != '/');
                uint64_t total = dlen + (need_slash ? 1ULL : 0ULL) + name_len;
                if (total < resolved_cap) {
                    lds_copy(resolved, dir_buf, dlen);
                    uint64_t pos = dlen;
                    if (need_slash)
                        resolved[pos++] = '/';
                    lds_copy(resolved + pos, name, name_len + 1);
                    long fd = ldso_open_ro(resolved);
                    if (fd >= 0)
                        return fd;
                }
            }
        }
        if (*colon == '\0')
            break;
        p = colon + 1;
    }
    return -1;
}

static long open_needed_lib(const char *name, uint32_t req_idx,
                            char *resolved, uint64_t resolved_cap)
{
    if (lds_has_slash(name)) {
        if (!lds_copy_cstr(resolved, resolved_cap, name))
            return -1;
        return ldso_open_ro(resolved);
    }

    const dso_img_t *req = &g_dso[req_idx];
    const char *origin_path = req->path;
    long fd = -1;

    /* 1. DT_RPATH (only if requester has no DT_RUNPATH). */
    if (!req->has_runpath && req->has_rpath) {
        const char *rpath = NULL;
        if (read_strtab_cstr(req, req->rpath_off, &rpath, NULL)) {
            fd = try_open_in_list(rpath, name, origin_path,
                                  resolved, resolved_cap);
            if (fd >= 0)
                return fd;
        }
    }

    /* 2. LD_LIBRARY_PATH (unless AT_SECURE != 0). */
    if (!g_secure && g_ld_library_path && g_ld_library_path[0] != '\0') {
        fd = try_open_in_list(g_ld_library_path, name, origin_path,
                              resolved, resolved_cap);
        if (fd >= 0)
            return fd;
    }

    /* 3. DT_RUNPATH. */
    if (req->has_runpath) {
        const char *runpath = NULL;
        if (read_strtab_cstr(req, req->runpath_off, &runpath, NULL)) {
            fd = try_open_in_list(runpath, name, origin_path,
                                  resolved, resolved_cap);
            if (fd >= 0)
                return fd;
        }
    }

    /* 4. Default system search directories. */
    return try_open_in_list("/lib:/usr/lib", name, origin_path,
                            resolved, resolved_cap);
}

static bool find_loaded_by_name_or_soname(const char *name, uint32_t *out_idx)
{
    for (uint32_t i = 1; i < g_ndso; i++) {
        if (!dso_is_live(i))
            continue;
        if (lds_streq(g_dso[i].path, name)) {
            if (out_idx)
                *out_idx = i;
            return true;
        }
        if (g_dso[i].soname[0] != '\0' && lds_streq(g_dso[i].soname, name)) {
            if (out_idx)
                *out_idx = i;
            return true;
        }
    }
    return false;
}

__attribute__((unused))
static bool is_loaded_by_name_or_soname(const char *name)
{
    return find_loaded_by_name_or_soname(name, NULL);
}

static bool find_loaded_by_dev_ino(uint64_t dev, uint64_t ino, uint32_t *out_idx)
{
    if (dev == 0 && ino == 0)
        return false;
    for (uint32_t i = 1; i < g_ndso; i++) {
        if (!dso_is_live(i))
            continue;
        if (g_dso[i].st_dev == dev && g_dso[i].st_ino == ino) {
            if (out_idx)
                *out_idx = i;
            return true;
        }
    }
    return false;
}

__attribute__((unused))
static bool is_loaded_by_dev_ino(uint64_t dev, uint64_t ino)
{
    return find_loaded_by_dev_ino(dev, ino, NULL);
}

static void dso_add_dep(uint32_t req_idx, uint32_t dep_idx)
{
    if (req_idx >= g_ndso || dep_idx >= g_ndso || req_idx == dep_idx)
        return;
    dso_img_t *req = &g_dso[req_idx];
    for (uint16_t i = 0; i < req->ndep; i++) {
        if (req->dep_idx[i] == (uint16_t)dep_idx)
            return;
    }
    if (req->ndep < LDSO_NEEDED_MAX)
        req->dep_idx[req->ndep++] = (uint16_t)dep_idx;
}

/* ── file reading ───────────────────────────────────────────── */

static bool read_full(long fd, void *buf, uint64_t len)
{
    uint8_t *p = buf;
    while (len > 0) {
        uint64_t chunk = len > (1ULL << 30) ? (1ULL << 30) : len;
        long r = sysc3(SYS_read, fd, (long)p, (long)chunk);
        if (r <= 0)
            return false;
        p += r;
        len -= (uint64_t)r;
    }
    return true;
}

/* ── DT_NEEDED library loading ──────────────────────────────── */

static uint8_t g_phdr_scratch[LDSO_PHDR_MAX * sizeof(elf64_phdr_t)];
static uint8_t g_dyn_scratch[LDSO_DYN_MAX * 16];

static int validate_lib_shape(long fd, uint64_t file_size,
                              const elf64_ehdr_t *eh,
                              elf64_phdr_t *ph,
                              dso_img_t *d, const char **errtag)
{
    if (eh->e_phentsize != sizeof(elf64_phdr_t) ||
        eh->e_phnum == 0 || eh->e_phnum > LDSO_PHDR_MAX ||
        eh->e_phoff < sizeof(elf64_ehdr_t) || (eh->e_phoff & 7ULL) != 0)
        return 98;
    uint64_t ph_bytes = (uint64_t)eh->e_phnum * sizeof(elf64_phdr_t);
    if (eh->e_phoff > file_size || ph_bytes > file_size - eh->e_phoff)
        return 98;
    if (sysc3(SYS_lseek, fd, (long)eh->e_phoff, SEEK_SET) < 0) {
        *errtag = "PHRD";
        return 99;
    }
    if (!read_full(fd, ph, ph_bytes)) {
        *errtag = "PHRD";
        return 99;
    }

    unsigned nloads = 0;
    uint64_t lo = 0, hi = 0;
    bool first = true;
    const elf64_phdr_t *dynp = NULL;
    for (unsigned i = 0; i < eh->e_phnum; i++) {
        const elf64_phdr_t *l = &ph[i];
        if (l->p_type == PT_DYNAMIC) {
            if (dynp)
                return 98;
            dynp = l;
            continue;
        }
        if (l->p_type != PT_LOAD)
            continue;
        if (++nloads > LDSO_SEG_MAX)
            return 98;
        if (l->p_memsz == 0 || l->p_filesz > l->p_memsz)
            return 98;
        if ((l->p_flags & (PF_W | PF_X)) == (PF_W | PF_X))
            return 98;
        if ((l->p_offset & (LDSO_PAGE - 1)) !=
            (l->p_vaddr & (LDSO_PAGE - 1)))
            return 98;
        uint64_t fend;
        if (add_ovf(l->p_offset, l->p_filesz, &fend) || fend > file_size)
            return 98;
        uint64_t plo, phi;
        if (!load_page_window(l, &plo, &phi))
            return 98;
        if (!first) {
            if (plo < hi && lo < phi)
                return 98;
        } else {
            lo = plo;
        }
        first = false;
        if (phi > hi)
            hi = phi;
        if (lo > plo)
            lo = plo;
    }
    if (nloads == 0 || !dynp)
        return 98;

    if (!dyn_file_range_ok(ph, eh->e_phnum, file_size, dynp))
        return 98;

    if (dynp->p_filesz == 0 || (dynp->p_filesz & 15ULL) != 0 ||
        dynp->p_filesz > sizeof(g_dyn_scratch) ||
        dynp->p_filesz != dynp->p_memsz)
        return 98;
    if (sysc3(SYS_lseek, fd, (long)dynp->p_offset, SEEK_SET) < 0) {
        *errtag = "DYNRD";
        return 99;
    }
    if (!read_full(fd, g_dyn_scratch, dynp->p_filesz)) {
        *errtag = "DYNRD";
        return 99;
    }
    if (!scan_dynamic((const elf64_dyn_t *)g_dyn_scratch, dynp->p_filesz, d)) {
        *errtag = "DYN";
        return 98;
    }

    if (d->hash_raw == 0 && d->gnu_hash_raw == 0)
        return 98;
    d->dyn_raw = dynp->p_vaddr;
    d->dyn_bytes = dynp->p_filesz;
    if (!range_in_readable_load(ph, eh->e_phnum, d->dyn_raw, d->dyn_bytes))
        return 98;
    if (d->rela_bytes > 0 &&
        (!range_in_readable_load(ph, eh->e_phnum, d->rela_raw,
                                 d->rela_bytes) ||
         (d->rela_bytes % 24) != 0))
        return 98;
    if (d->jmprel_bytes > 0 &&
        (!range_in_readable_load(ph, eh->e_phnum, d->jmprel_raw,
                                 d->jmprel_bytes) ||
         (d->jmprel_bytes % 24) != 0))
        return 98;
    if (d->strsz > 0 &&
        !range_in_readable_load(ph, eh->e_phnum, d->strtab_raw, d->strsz))
        return 98;
    if (!extract_relro_phdr(ph, eh->e_phnum, d))
        return 98;
    if (!extract_tls_phdr(ph, eh->e_phnum, d))
        return 98;
    if (!validate_lifecycle_tables(d, ph, eh->e_phnum, false))
        return 98;
    return 0;
}

/* Queue all DT_NEEDED entries of g_dso[req_idx] by index (safe across
 * g_dso / g_pending reallocations). */
static int queue_needed(uint32_t req_idx)
{
    unsigned nneeded = g_dso[req_idx].nneeded;
    for (unsigned k = 0; k < nneeded; k++) {
        const dso_img_t *d = &g_dso[req_idx];
        const char *s = NULL;
        uint64_t len = 0;
        if (!read_strtab_cstr(d, d->needed_off[k], &s, &len) ||
            len == 0 || len >= LDSO_PATH_MAX)
            return 98;

        uint32_t existing = 0;
        if (find_loaded_by_name_or_soname(s, &existing)) {
            dso_add_dep(req_idx, existing);
            continue;
        }

        bool dup = false;
        for (uint32_t e = 0; e < g_npending; e++) {
            if (g_pending[e].req_idx == req_idx &&
                lds_streq(g_pending[e].name, s)) {
                dup = true;
                break;
            }
        }
        if (dup)
            continue;

        if (!pending_ensure(g_npending + 1U))
            return 98;
        lds_copy(g_pending[g_npending].name, s, len + 1);
        g_pending[g_npending].req_idx = req_idx;
        g_npending++;
    }
    return 0;
}

static int load_lib_into(uint32_t target_slot, const char *name,
                         uint32_t req_idx, bool nonfatal, bool *out_dedup,
                         uint32_t *out_existing,
                         const elf64_phdr_t **out_ph, unsigned *out_phnum,
                         char *errbuf, size_t errlen)
{
    *out_dedup = false;
    if (out_existing)
        *out_existing = 0;
    char resolved[LDSO_PATH_MAX];
    long fd = open_needed_lib(name, req_idx, resolved, sizeof(resolved));
    if (fd < 0) {
        if (!nonfatal)
            LDSO_ERR("OPEN");
        else
            ldso_set_err(errbuf, errlen, "dlopen: cannot open ", name);
        return 95;
    }

    ldso_stat_t st;
    lds_zero(&st, sizeof(st));
    bool have_stat = (ldso_fstat(fd, &st) == 0);
    uint32_t existing = 0;
    if (have_stat && find_loaded_by_dev_ino(st.st_dev, st.st_ino, &existing)) {
        ldso_close(fd);
        *out_dedup = true;
        if (out_existing)
            *out_existing = existing;
        return 0;
    }
    if (find_loaded_by_name_or_soname(resolved, &existing)) {
        ldso_close(fd);
        *out_dedup = true;
        if (out_existing)
            *out_existing = existing;
        return 0;
    }

    if (!dso_table_ensure(target_slot + 1U)) {
        ldso_close(fd);
        if (!nonfatal)
            LDSO_ERR("ELF");
        else
            ldso_set_err(errbuf, errlen, "dlopen: DSO table full", NULL);
        return 98;
    }

    long fsize = sysc3(SYS_lseek, fd, 0, SEEK_END);
    if (fsize <= 0) {
        ldso_close(fd);
        if (!nonfatal)
            LDSO_ERR("ELF");
        else
            ldso_set_err(errbuf, errlen, "dlopen: empty or invalid file ", name);
        return 98;
    }
    elf64_ehdr_t eh;
    if (sysc3(SYS_lseek, fd, 0, SEEK_SET) < 0 ||
        !read_full(fd, &eh, sizeof(eh))) {
        ldso_close(fd);
        if (!nonfatal)
            LDSO_ERR("EHDR");
        else
            ldso_set_err(errbuf, errlen, "dlopen: failed to read ELF header ", name);
        return 99;
    }
    if (eh.e_ident[0] != 0x7f || eh.e_ident[1] != 'E' ||
        eh.e_ident[2] != 'L' || eh.e_ident[3] != 'F' ||
        eh.e_ident[4] != ELFCLASS64 || eh.e_ident[5] != ELFDATA2LSB ||
        eh.e_machine != LDSO_EM_MACHINE || eh.e_type != ET_DYN) {
        ldso_close(fd);
        if (!nonfatal)
            LDSO_ERR("ELF");
        else
            ldso_set_err(errbuf, errlen, "dlopen: invalid ELF object ", name);
        return 98;
    }

    dso_img_t *d = &g_dso[target_slot];
    uint32_t saved_gen = d->gen ? d->gen : 1U;
    lds_zero(d, sizeof(*d));
    d->gen = saved_gen;
    const char *errtag = "ELF";
    int rc = validate_lib_shape(fd, (uint64_t)fsize, &eh,
                                (elf64_phdr_t *)g_phdr_scratch, d,
                                &errtag);
    if (rc == 95) {
        ldso_close(fd);
        if (nonfatal)
            ldso_set_err(errbuf, errlen, "dlopen: read error ", name);
        return rc;
    }
    if (rc != 0) {
        ldso_close(fd);
        if (!nonfatal) {
            if (errtag[0] == 'D')
                LDSO_ERR("DYN");
            else
                LDSO_ERR("ELF");
        } else {
            ldso_set_err(errbuf, errlen, "dlopen: ELF validation failed ", name);
        }
        return rc;
    }

    ldso_map_plan_t plan;
    if (!ldso_plan_segments((const elf64_phdr_t *)g_phdr_scratch,
                            eh.e_phnum, &plan) ||
        plan.nseg > LDSO_SEG_MAX) {
        ldso_close(fd);
        if (!nonfatal)
            LDSO_ERR("ELF");
        else
            ldso_set_err(errbuf, errlen, "dlopen: invalid PT_LOAD layout ", name);
        return 98;
    }
    uint64_t lo = plan.span_lo;
    uint64_t map_len = plan.span_hi - plan.span_lo;
    uint64_t map_start = 0;
    {
        long ms = sysc6(SYS_mmap, 0, (long)map_len,
                        PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1L, 0);
        if (ms < 0) {
            ldso_close(fd);
            if (!nonfatal)
                LDSO_ERR("MAP");
            else
                ldso_set_err(errbuf, errlen, "dlopen: mmap failed for ", name);
            return 99;
        }
        map_start = (uint64_t)ms;
        d->bias = map_start - lo;
    }

    for (unsigned i = 0; i < plan.nseg; i++) {
        const ldso_seg_plan_t *sp = &plan.seg[i];
        uint64_t vbase = map_start + (sp->win_lo - lo);
        if (sp->file_hi > sp->file_lo) {
            long ls = sysc6(SYS_mmap, (long)vbase,
                            (long)(sp->file_hi - sp->file_lo),
                            PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_FIXED, fd,
                            (long)sp->file_off);
            if (ls < 0) {
                ldso_close(fd);
                sysc3(SYS_munmap, (long)map_start, (long)map_len, 0);
                if (!nonfatal)
                    LDSO_ERR("MAP");
                else
                    ldso_set_err(errbuf, errlen, "dlopen: segment mmap failed ", name);
                return 99;
            }
        }
        if (sp->anon_hi > sp->anon_lo) {
            uint64_t abase = map_start + (sp->anon_lo - lo);
            long ls = sysc6(SYS_mmap, (long)abase,
                            (long)(sp->anon_hi - sp->anon_lo),
                            PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                            -1L, 0);
            if (ls < 0) {
                ldso_close(fd);
                sysc3(SYS_munmap, (long)map_start, (long)map_len, 0);
                if (!nonfatal)
                    LDSO_ERR("MAP");
                else
                    ldso_set_err(errbuf, errlen, "dlopen: bss mmap failed ", name);
                return 99;
            }
        }
        if (sp->clr_hi > sp->clr_lo)
            lds_zero((void *)(d->bias + sp->clr_lo),
                     sp->clr_hi - sp->clr_lo);
        d->segs[i].vbase = vbase;
        d->segs[i].len = sp->win_hi - sp->win_lo;
        d->segs[i].prot = (uint32_t)sp->prot;
        d->segs[i].pad = 0;
    }
    d->nsegs = plan.nseg;
    ldso_close(fd);

    for (unsigned h = 0; h < plan.nhole; h++) {
        uint64_t hbase = map_start + (plan.hole_lo[h] - lo);
        if (sysc3(SYS_munmap, (long)hbase,
                  (long)(plan.hole_hi[h] - plan.hole_lo[h]), 0) != 0) {
            dso_unmap_segments(d);
            d->nsegs = 0;
            if (!nonfatal)
                LDSO_ERR("MAP");
            else
                ldso_set_err(errbuf, errlen, "dlopen: hole munmap failed ", name);
            return 99;
        }
    }

    for (unsigned i = 0; i < plan.nseg; i++) {
        const ldso_seg_plan_t *sp = &plan.seg[i];
        uint64_t vbase = map_start + (sp->win_lo - lo);
        if (sysc3(SYS_mprotect, (long)vbase,
                  (long)(sp->win_hi - sp->win_lo), sp->prot) != 0) {
            dso_unmap_segments(d);
            d->nsegs = 0;
            if (!nonfatal)
                LDSO_ERR("PROT");
            else
                ldso_set_err(errbuf, errlen, "dlopen: mprotect failed ", name);
            return 99;
        }
    }

    if (!init_hash_tables(d, (const elf64_phdr_t *)g_phdr_scratch,
                          eh.e_phnum)) {
        dso_unmap_segments(d);
        d->nsegs = 0;
        if (!nonfatal)
            LDSO_ERR("ELF");
        else
            ldso_set_err(errbuf, errlen, "dlopen: invalid hash table ", name);
        return 98;
    }

    if (have_stat) {
        d->st_dev = st.st_dev;
        d->st_ino = st.st_ino;
    }
    lds_copy_cstr(d->path, sizeof(d->path), resolved);
    if (d->has_soname) {
        const char *sn = NULL;
        uint64_t sn_len = 0;
        if (read_strtab_cstr(d, d->soname_off, &sn, &sn_len) &&
            sn_len > 0 && sn_len < sizeof(d->soname)) {
            lds_copy(d->soname, sn, sn_len + 1);
        }
    }
    d->active = true;

    *out_ph = (const elf64_phdr_t *)g_phdr_scratch;
    *out_phnum = eh.e_phnum;
    return 0;
}

static int load_lib(const char *name, uint32_t req_idx, bool *out_dedup,
                    uint32_t *out_existing,
                    const elf64_phdr_t **out_ph, unsigned *out_phnum)
{
    return load_lib_into(g_ndso, name, req_idx, false, out_dedup,
                         out_existing, out_ph, out_phnum, NULL, 0);
}

/* ── T2 / M1 driver ─────────────────────────────────────────── */

#define LDSO_FAIL(rc, tag) \
    do { \
        LDSO_ERR(tag); \
        exit_raw(rc); \
    } while (0)

static void dfs_init_visit(uint32_t idx, uint8_t *state)
{
    if (idx >= g_ndso || state[idx] != 0)
        return;
    state[idx] = 1; /* visiting (breaks cycles deterministically) */
    for (uint16_t k = 0; k < g_dso[idx].ndep; k++) {
        uint32_t dep = g_dso[idx].dep_idx[k];
        if (dep < g_ndso && state[dep] == 0)
            dfs_init_visit(dep, state);
    }
    state[idx] = 2; /* visited */
    if (g_init_order_len < 1U + LDSO_MAX_LIBS)
        g_init_order[g_init_order_len++] = (uint16_t)idx;
}

static void build_init_order(void)
{
    uint8_t state[1U + LDSO_MAX_LIBS];
    lds_zero(state, sizeof(state));
    g_init_order_len = 0;
    if (g_ndso == 0)
        return;
    dfs_init_visit(0U, state);
    for (uint32_t i = 1; i < g_ndso; i++) {
        if (state[i] == 0)
            dfs_init_visit(i, state);
    }
    for (uint32_t i = 0; i + 1 < g_init_order_len; i++) {
        if (g_init_order[i] == 0U) {
            for (uint32_t j = i; j + 1 < g_init_order_len; j++)
                g_init_order[j] = g_init_order[j + 1];
            g_init_order[g_init_order_len - 1] = 0U;
            break;
        }
    }
}

static void run_dso_init_one(dso_img_t *d, int argc, char **argv, char **envp)
{
    if (!d || !d->active || d->init_called)
        return;
    d->init_called = true;
    if (d->has_init && d->init_raw != 0) {
        void (*init_fn)(void) =
            (void (*)(void))(uintptr_t)(d->bias + d->init_raw);
        init_fn();
    }
    if (d->init_arraysz > 0 && d->init_array_raw != 0) {
        uint64_t n = d->init_arraysz / 8ULL;
        const uint64_t *arr =
            (const uint64_t *)(uintptr_t)(d->bias + d->init_array_raw);
        for (uint64_t i = 0; i < n; i++) {
            uint64_t addr = arr[i];
            if (addr != 0 && addr != (uint64_t)-1) {
                void (*fn)(int, char **, char **) =
                    (void (*)(int, char **, char **))(uintptr_t)addr;
                fn(argc, argv, envp);
            }
        }
    }
}

static void run_dso_fini_one(dso_img_t *d)
{
    if (!d || !d->active || !d->init_called || d->fini_called)
        return;
    d->fini_called = true;
    if (d->fini_arraysz > 0 && d->fini_array_raw != 0) {
        uint64_t n = d->fini_arraysz / 8ULL;
        const uint64_t *arr =
            (const uint64_t *)(uintptr_t)(d->bias + d->fini_array_raw);
        for (uint64_t i = n; i > 0; i--) {
            uint64_t addr = arr[i - 1];
            if (addr != 0 && addr != (uint64_t)-1) {
                void (*fn)(void) = (void (*)(void))(uintptr_t)addr;
                fn();
            }
        }
    }
    if (d->has_fini && d->fini_raw != 0) {
        void (*fini_fn)(void) =
            (void (*)(void))(uintptr_t)(d->bias + d->fini_raw);
        fini_fn();
    }
}

static void ldso_run_init(int argc, char **argv, char **envp)
{
    if (!g_dso || g_ndso == 0)
        return;
    g_saved_argc = argc;
    g_saved_argv = argv;
    g_saved_envp = envp;
    const dso_img_t *m = &g_dso[0];
    if (m->preinit_arraysz > 0 && m->preinit_array_raw != 0) {
        uint64_t n = m->preinit_arraysz / 8ULL;
        const uint64_t *arr =
            (const uint64_t *)(uintptr_t)(m->bias + m->preinit_array_raw);
        for (uint64_t i = 0; i < n; i++) {
            uint64_t addr = arr[i];
            if (addr != 0 && addr != (uint64_t)-1) {
                void (*fn)(int, char **, char **) =
                    (void (*)(int, char **, char **))(uintptr_t)addr;
                fn(argc, argv, envp);
            }
        }
    }
    for (uint32_t k = 0; k < g_init_order_len; k++) {
        uint32_t idx = g_init_order[k];
        if (idx < g_ndso)
            run_dso_init_one(&g_dso[idx], argc, argv, envp);
    }
}

static void ldso_run_fini(void)
{
    ldso_lock();
    if (g_dso) {
        for (uint32_t k = g_init_order_len; k > 0; k--) {
            uint32_t idx = g_init_order[k - 1];
            if (idx < g_ndso)
                run_dso_fini_one(&g_dso[idx]);
        }
    }
    ldso_unlock();
}

/* ── M3 runtime dynamic loading (dlopen / dlsym / dlclose / dladdr) ── */

static bool lookup_in_list(const uint16_t *list, uint32_t len,
                           const char *name, uint64_t *out)
{
    bool have_weak = false;
    uint64_t weak_val = 0;
    for (uint32_t pos = 0; pos < len; pos++) {
        uint32_t i = list[pos];
        if (i == 0 && !g_main_hash_ok)
            continue;
        if (!dso_is_live(i))
            continue;
        uint64_t val = 0;
        const elf64_sym_t *sym = NULL;
        if (!lookup_in_dso_sym(&g_dso[i], name, &val, &sym))
            continue;
        if (ELF64_ST_BIND(sym->st_info) == STB_GLOBAL) {
            *out = val;
            return true;
        }
        if (!have_weak) {
            have_weak = true;
            weak_val = val;
        }
    }
    if (have_weak) {
        *out = weak_val;
        return true;
    }
    return false;
}

static void promote_closure_global(uint32_t root)
{
    uint16_t closure[1U + LDSO_MAX_LIBS];
    uint32_t n = collect_bfs_closure(root, closure, 1U + LDSO_MAX_LIBS);
    for (uint32_t i = 0; i < n; i++)
        global_order_add(closure[i]);
}

static void dfs_batch_init_visit(uint32_t idx, const uint8_t *in_batch,
                                 uint8_t *state, uint16_t *order,
                                 uint32_t *order_len)
{
    if (idx >= g_ndso || !in_batch[idx] || state[idx] != 0)
        return;
    state[idx] = 1;
    for (uint16_t k = 0; k < g_dso[idx].ndep; k++) {
        uint32_t dep = g_dso[idx].dep_idx[k];
        if (dep < g_ndso && in_batch[dep] && state[dep] == 0)
            dfs_batch_init_visit(dep, in_batch, state, order, order_len);
    }
    state[idx] = 2;
    if (*order_len < 1U + LDSO_MAX_LIBS)
        order[(*order_len)++] = (uint16_t)idx;
}

static void rollback_batch(const uint16_t *batch_new, uint32_t nbatch_new)
{
    for (uint32_t i = 0; i < nbatch_new; i++) {
        uint32_t idx = batch_new[i];
        if (idx < g_ndso) {
            tls_release_dso(&g_dso[idx]);
            dso_unmap_segments(&g_dso[idx]);
            uint32_t gen = g_dso[idx].gen + 1U;
            if ((gen & 0x7FFFU) == 0)
                gen = 1U;
            lds_zero(&g_dso[idx], sizeof(g_dso[idx]));
            g_dso[idx].gen = gen;
            g_dso[idx].active = false;
        }
    }
    g_local_scope = NULL;
    g_local_scope_len = 0;
    ldso_transient_release();
}

static void *ldso_dlopen_impl(const char *filename, int flags,
                              void *caller_addr, char *errbuf, size_t errlen)
{
    ldso_lock();
    if (!g_dso || g_ndso == 0) {
        ldso_set_err(errbuf, errlen, "dlopen: dynamic linker not initialized", NULL);
        ldso_unlock();
        return NULL;
    }
    if ((flags & ~LDSO_RTLD_VALID_MASK) != 0 ||
        (filename != NULL && !(flags & LDSO_RTLD_NOLOAD) &&
         (flags & (LDSO_RTLD_LAZY | LDSO_RTLD_NOW)) == 0)) {
        ldso_set_err(errbuf, errlen, "dlopen: invalid flags", NULL);
        ldso_unlock();
        return NULL;
    }

    if (filename == NULL) {
        g_dso[0].open_count++;
        if (flags & LDSO_RTLD_NODELETE)
            g_dso[0].pinned = true;
        void *h = dso_make_handle(0);
        ldso_unlock();
        return h;
    }

    if (filename[0] == '\0') {
        ldso_set_err(errbuf, errlen, "dlopen: empty filename", NULL);
        ldso_unlock();
        return NULL;
    }

    uint32_t req_idx = 0;
    if (caller_addr)
        (void)find_dso_by_addr((uint64_t)(uintptr_t)caller_addr, &req_idx);

    uint32_t existing = 0;
    if (find_loaded_by_name_or_soname(filename, &existing)) {
        if (flags & LDSO_RTLD_GLOBAL)
            promote_closure_global(existing);
        if (flags & LDSO_RTLD_NODELETE)
            g_dso[existing].pinned = true;
        g_dso[existing].open_count++;
        void *h = dso_make_handle(existing);
        ldso_unlock();
        return h;
    }

    if (flags & LDSO_RTLD_NOLOAD) {
        char resolved[LDSO_PATH_MAX];
        long fd = open_needed_lib(filename, req_idx, resolved, sizeof(resolved));
        if (fd >= 0) {
            ldso_stat_t st;
            lds_zero(&st, sizeof(st));
            bool hit = false;
            if (ldso_fstat(fd, &st) == 0 &&
                find_loaded_by_dev_ino(st.st_dev, st.st_ino, &existing))
                hit = true;
            else if (find_loaded_by_name_or_soname(resolved, &existing))
                hit = true;
            ldso_close(fd);
            if (hit) {
                if (flags & LDSO_RTLD_GLOBAL)
                    promote_closure_global(existing);
                if (flags & LDSO_RTLD_NODELETE)
                    g_dso[existing].pinned = true;
                g_dso[existing].open_count++;
                void *h = dso_make_handle(existing);
                ldso_unlock();
                return h;
            }
        }
        /* RTLD_NOLOAD miss returns NULL without error. */
        ldso_unlock();
        return NULL;
    }

    uint16_t batch_new[1U + LDSO_MAX_LIBS];
    uint32_t nbatch_new = 0;
    uint32_t root_slot = 0;
    if (!dso_alloc_slot(&root_slot)) {
        ldso_set_err(errbuf, errlen, "dlopen: DSO table full", NULL);
        ldso_unlock();
        return NULL;
    }

    bool dedup = false;
    const elf64_phdr_t *lph = NULL;
    unsigned lphnum = 0;
    int rc = load_lib_into(root_slot, filename, req_idx, true, &dedup,
                           &existing, &lph, &lphnum, errbuf, errlen);
    if (rc != 0) {
        g_dso[root_slot].active = false;
        ldso_transient_release();
        ldso_unlock();
        return NULL;
    }
    if (dedup) {
        g_dso[root_slot].active = false;
        if (flags & LDSO_RTLD_GLOBAL)
            promote_closure_global(existing);
        if (flags & LDSO_RTLD_NODELETE)
            g_dso[existing].pinned = true;
        g_dso[existing].open_count++;
        void *h = dso_make_handle(existing);
        ldso_unlock();
        return h;
    }

    batch_new[nbatch_new++] = (uint16_t)root_slot;
    uint32_t ph_off = 0;
    if (!phdr_pool_append(lph, (uint32_t)lphnum, &ph_off)) {
        ldso_set_err(errbuf, errlen, "dlopen: phdr pool exhausted", NULL);
        rollback_batch(batch_new, nbatch_new);
        ldso_unlock();
        return NULL;
    }
    g_dso[root_slot].phdr_off = ph_off;
    g_dso[root_slot].phdr_num = (uint32_t)lphnum;

    g_npending = 0;
    rc = queue_needed(root_slot);
    if (rc != 0) {
        ldso_set_err(errbuf, errlen, "dlopen: invalid DT_NEEDED table", NULL);
        rollback_batch(batch_new, nbatch_new);
        ldso_unlock();
        return NULL;
    }

    for (uint32_t pi = 0; pi < g_npending; pi++) {
        char cur_name[LDSO_PATH_MAX];
        lds_copy_cstr(cur_name, sizeof(cur_name), g_pending[pi].name);
        uint32_t cur_req = g_pending[pi].req_idx;

        if (find_loaded_by_name_or_soname(cur_name, &existing)) {
            dso_add_dep(cur_req, existing);
            continue;
        }

        uint32_t dep_slot = 0;
        if (!dso_alloc_slot(&dep_slot)) {
            ldso_set_err(errbuf, errlen, "dlopen: DSO table full", NULL);
            rollback_batch(batch_new, nbatch_new);
            ldso_unlock();
            return NULL;
        }
        dedup = false;
        lph = NULL;
        lphnum = 0;
        rc = load_lib_into(dep_slot, cur_name, cur_req, true, &dedup,
                           &existing, &lph, &lphnum, errbuf, errlen);
        if (rc != 0) {
            g_dso[dep_slot].active = false;
            rollback_batch(batch_new, nbatch_new);
            ldso_unlock();
            return NULL;
        }
        if (dedup) {
            g_dso[dep_slot].active = false;
            dso_add_dep(cur_req, existing);
            continue;
        }

        batch_new[nbatch_new++] = (uint16_t)dep_slot;
        if (!phdr_pool_append(lph, (uint32_t)lphnum, &ph_off)) {
            ldso_set_err(errbuf, errlen, "dlopen: phdr pool exhausted", NULL);
            rollback_batch(batch_new, nbatch_new);
            ldso_unlock();
            return NULL;
        }
        g_dso[dep_slot].phdr_off = ph_off;
        g_dso[dep_slot].phdr_num = (uint32_t)lphnum;
        dso_add_dep(cur_req, dep_slot);

        rc = queue_needed(dep_slot);
        if (rc != 0) {
            ldso_set_err(errbuf, errlen, "dlopen: invalid DT_NEEDED table", NULL);
            rollback_batch(batch_new, nbatch_new);
            ldso_unlock();
            return NULL;
        }
    }

    uint16_t local_scope[1U + LDSO_MAX_LIBS];
    uint32_t nlocal = collect_bfs_closure(root_slot, local_scope,
                                          1U + LDSO_MAX_LIBS);
    g_local_scope = local_scope;
    g_local_scope_len = nlocal;
    g_last_missing_sym[0] = '\0';

    for (uint32_t i = 0; i < nbatch_new; i++) {
        uint32_t idx = batch_new[i];
        if (g_dso[idx].has_tls && !tls_register_dso_mod(&g_dso[idx], false)) {
            ldso_set_err(errbuf, errlen, "dlopen: TLS allocation failed", NULL);
            rollback_batch(batch_new, nbatch_new);
            ldso_unlock();
            return NULL;
        }
    }

    for (int pass = LDSO_PASS_BASE; pass <= LDSO_PASS_IRELATIVE; pass++) {
        for (uint32_t i = 0; i < nbatch_new; i++) {
            uint32_t idx = batch_new[i];
            rc = apply_image_relocs_pass(&g_dso[idx],
                                         &g_phdr_pool[g_dso[idx].phdr_off],
                                         g_dso[idx].phdr_num, false, pass);
            if (rc != 0) {
                if (rc == 96)
                    ldso_set_err(errbuf, errlen, "dlopen: undefined symbol ",
                                 g_last_missing_sym);
                else if (rc == 97)
                    ldso_set_err(errbuf, errlen, "dlopen: unsupported relocation", NULL);
                else
                    ldso_set_err(errbuf, errlen, "dlopen: relocation failed", NULL);
                rollback_batch(batch_new, nbatch_new);
                ldso_unlock();
                return NULL;
            }
        }
    }

    for (uint32_t i = 0; i < nbatch_new; i++) {
        uint32_t idx = batch_new[i];
        uint64_t rstart = 0, rlen = 0;
        if (relro_protect_window(&g_dso[idx], &rstart, &rlen)) {
            if (ldso_mprotect(rstart, rlen, PROT_READ) < 0) {
                ldso_set_err(errbuf, errlen, "dlopen: RELRO mprotect failed", NULL);
                rollback_batch(batch_new, nbatch_new);
                ldso_unlock();
                return NULL;
            }
        }
    }

    g_local_scope = NULL;
    g_local_scope_len = 0;
    ldso_transient_release();

    /* Commit open_count, NODELETE, and GLOBAL scope. */
    g_dso[root_slot].open_count++;
    if (flags & LDSO_RTLD_NODELETE) {
        for (uint32_t i = 0; i < nbatch_new; i++)
            g_dso[batch_new[i]].pinned = true;
    }
    if (flags & LDSO_RTLD_GLOBAL) {
        for (uint32_t i = 0; i < nlocal; i++)
            global_order_add(local_scope[i]);
    }

    /* Compute dependency-first DFS init order over newly loaded objects. */
    uint8_t in_batch[1U + LDSO_MAX_LIBS];
    uint8_t state[1U + LDSO_MAX_LIBS];
    uint16_t init_seq[1U + LDSO_MAX_LIBS];
    uint32_t init_seq_len = 0;
    lds_zero(in_batch, sizeof(in_batch));
    lds_zero(state, sizeof(state));
    for (uint32_t i = 0; i < nbatch_new; i++)
        in_batch[batch_new[i]] = 1;
    dfs_batch_init_visit(root_slot, in_batch, state, init_seq, &init_seq_len);
    for (uint32_t i = 0; i < nbatch_new; i++) {
        if (state[batch_new[i]] == 0)
            dfs_batch_init_visit(batch_new[i], in_batch, state,
                                 init_seq, &init_seq_len);
    }

    for (uint32_t i = 0; i < init_seq_len; i++) {
        if (g_init_order_len < 1U + LDSO_MAX_LIBS)
            g_init_order[g_init_order_len++] = init_seq[i];
    }

    /* Run constructors (lock is recursive, so nested dlopen/dlsym is safe). */
    for (uint32_t i = 0; i < init_seq_len; i++)
        run_dso_init_one(&g_dso[init_seq[i]],
                         g_saved_argc, g_saved_argv, g_saved_envp);

    void *h = dso_make_handle(root_slot);
    ldso_unlock();
    return h;
}

static void *ldso_dlsym_impl(void *handle, const char *symbol,
                             void *caller_addr, char *errbuf, size_t errlen)
{
    ldso_lock();
    if (!g_dso || g_ndso == 0 || !symbol || symbol[0] == '\0') {
        ldso_set_err(errbuf, errlen, "dlsym: invalid symbol", NULL);
        ldso_unlock();
        return NULL;
    }

    uint64_t val = 0;
    bool found = false;

    if (handle == LDSO_RTLD_DEFAULT) {
        found = lookup_in_list(g_global_order, g_global_order_len, symbol, &val);
    } else if (handle == LDSO_RTLD_NEXT) {
        uint32_t caller_idx = 0;
        bool have_caller = find_dso_by_addr((uint64_t)(uintptr_t)caller_addr,
                                            &caller_idx);
        if (have_caller) {
            uint32_t pos = g_global_order_len;
            for (uint32_t i = 0; i < g_global_order_len; i++) {
                if (g_global_order[i] == (uint16_t)caller_idx) {
                    pos = i;
                    break;
                }
            }
            if (pos < g_global_order_len) {
                if (pos + 1 < g_global_order_len) {
                    found = lookup_in_list(&g_global_order[pos + 1],
                                           g_global_order_len - (pos + 1),
                                           symbol, &val);
                }
            } else {
                /* Caller is an RTLD_LOCAL DSO: search its deps then global scope. */
                uint16_t closure[1U + LDSO_MAX_LIBS];
                uint32_t n = collect_bfs_closure(caller_idx, closure,
                                                 1U + LDSO_MAX_LIBS);
                if (n > 1)
                    found = lookup_in_list(&closure[1], n - 1, symbol, &val);
                if (!found)
                    found = lookup_in_list(g_global_order, g_global_order_len,
                                           symbol, &val);
            }
        } else {
            found = lookup_in_list(g_global_order, g_global_order_len,
                                   symbol, &val);
        }
    } else {
        uint32_t slot_idx = 0;
        if (!dso_decode_handle(handle, &slot_idx)) {
            ldso_set_err(errbuf, errlen, "dlsym: invalid handle", NULL);
            ldso_unlock();
            return NULL;
        }
        if (slot_idx == 0) {
            found = lookup_in_list(g_global_order, g_global_order_len,
                                   symbol, &val);
        } else {
            uint16_t closure[1U + LDSO_MAX_LIBS];
            uint32_t n = collect_bfs_closure(slot_idx, closure,
                                             1U + LDSO_MAX_LIBS);
            found = lookup_in_list(closure, n, symbol, &val);
        }
    }

    if (!found) {
        ldso_set_err(errbuf, errlen, "dlsym: symbol not found: ", symbol);
        ldso_unlock();
        return NULL;
    }
    ldso_unlock();
    return (void *)(uintptr_t)val;
}

static int ldso_dlclose_impl(void *handle, char *errbuf, size_t errlen)
{
    ldso_lock();
    uint32_t slot_idx = 0;
    if (!dso_decode_handle(handle, &slot_idx) || g_dso[slot_idx].open_count == 0) {
        ldso_set_err(errbuf, errlen, "dlclose: invalid handle", NULL);
        ldso_unlock();
        return -1;
    }

    g_dso[slot_idx].open_count--;

    /* Reachability mark from all live roots (pinned || open_count > 0). */
    uint8_t reachable[1U + LDSO_MAX_LIBS];
    uint16_t queue[1U + LDSO_MAX_LIBS];
    uint32_t qlen = 0;
    lds_zero(reachable, sizeof(reachable));
    for (uint32_t i = 0; i < g_ndso; i++) {
        if (g_dso[i].active && (g_dso[i].pinned || g_dso[i].open_count > 0)) {
            reachable[i] = 1;
            queue[qlen++] = (uint16_t)i;
        }
    }
    for (uint32_t head = 0; head < qlen; head++) {
        uint32_t cur = queue[head];
        for (uint16_t k = 0; k < g_dso[cur].ndep; k++) {
            uint32_t dep = g_dso[cur].dep_idx[k];
            if (dep < g_ndso && g_dso[dep].active && !reachable[dep]) {
                reachable[dep] = 1;
                queue[qlen++] = (uint16_t)dep;
            }
        }
    }

    /* Collect unreachable objects in reverse init order (dependents first). */
    uint16_t unload_list[1U + LDSO_MAX_LIBS];
    uint8_t  queued_unload[1U + LDSO_MAX_LIBS];
    uint32_t nunload = 0;
    lds_zero(queued_unload, sizeof(queued_unload));

    for (uint32_t k = g_init_order_len; k > 0; k--) {
        uint32_t idx = g_init_order[k - 1];
        if (idx < g_ndso && g_dso[idx].active && !reachable[idx] &&
            !queued_unload[idx]) {
            queued_unload[idx] = 1;
            unload_list[nunload++] = (uint16_t)idx;
        }
    }
    for (uint32_t i = 1; i < g_ndso; i++) {
        if (g_dso[i].active && !reachable[i] && !queued_unload[i]) {
            queued_unload[i] = 1;
            unload_list[nunload++] = (uint16_t)i;
        }
    }

    /* Run __cxa_finalize and DT_FINI_ARRAY / DT_FINI before unmapping. */
    for (uint32_t i = 0; i < nunload; i++) {
        uint32_t idx = unload_list[i];
        dso_img_t *d = &g_dso[idx];
        if (g_cxa_finalize_fn) {
            g_cxa_finalize_fn((void *)(uintptr_t)d->bias);
            uint64_t dh_addr = 0;
            if (lookup_in_dso(d, "__dso_handle", &dh_addr) &&
                dh_addr != 0 && dh_addr != d->bias) {
                g_cxa_finalize_fn((void *)(uintptr_t)dh_addr);
            }
        }
        run_dso_fini_one(d);
    }

    /* Detach from scope/init tables, unmap segments, and bump generation. */
    for (uint32_t i = 0; i < nunload; i++) {
        uint32_t idx = unload_list[i];
        global_order_remove(idx);
        init_order_remove(idx);
        tls_release_dso(&g_dso[idx]);
        dso_unmap_segments(&g_dso[idx]);
        uint32_t gen = g_dso[idx].gen + 1U;
        if ((gen & 0x7FFFU) == 0)
            gen = 1U;
        lds_zero(&g_dso[idx], sizeof(g_dso[idx]));
        g_dso[idx].gen = gen;
        g_dso[idx].active = false;
    }

    ldso_unlock();
    return 0;
}

static int ldso_dladdr_impl(const void *addr, void *dl_info_out)
{
    if (!addr || !dl_info_out)
        return 0;
    ldso_dl_info_t *info = (ldso_dl_info_t *)dl_info_out;
    lds_zero(info, sizeof(*info));

    ldso_lock();
    uint32_t idx = 0;
    uint64_t target = (uint64_t)(uintptr_t)addr;
    if (!find_dso_by_addr(target, &idx)) {
        ldso_unlock();
        return 0;
    }

    const dso_img_t *d = &g_dso[idx];
    info->dli_fname = (d->path[0] != '\0') ? d->path : d->soname;
    info->dli_fbase = (void *)(uintptr_t)(d->bias != 0 ? d->bias
                                          : (d->nsegs > 0 ? d->segs[0].vbase : 0));

    if (d->symtab_raw != 0 && d->strtab_raw != 0 && d->strsz > 0 && d->nsyms > 0) {
        const elf64_sym_t *symtab =
            (const elf64_sym_t *)(uintptr_t)(d->bias + d->symtab_raw);
        const char *strtab = (const char *)(uintptr_t)(d->bias + d->strtab_raw);
        uint64_t best_addr = 0;
        const char *best_name = NULL;
        for (uint64_t i = 1; i < d->nsyms; i++) {
            const elf64_sym_t *s = &symtab[i];
            if (!sym_is_exported(s) || s->st_shndx == SHN_ABS)
                continue;
            if (s->st_name == 0 || s->st_name >= d->strsz)
                continue;
            uint64_t saddr = d->bias + s->st_value;
            if (saddr > target)
                continue;
            if (s->st_size > 0 && (target - saddr) >= s->st_size)
                continue;
            if (best_name == NULL || saddr >= best_addr) {
                best_addr = saddr;
                best_name = strtab + s->st_name;
            }
        }
        if (best_name) {
            info->dli_sname = best_name;
            info->dli_saddr = (void *)(uintptr_t)best_addr;
        }
    }

    ldso_unlock();
    return 1;
}

static void fail_reloc_rc(int rc)
{
    if (rc == 96)
        LDSO_FAIL(rc, "SYM");
    else if (rc == 97)
        LDSO_FAIL(rc, "RELOC");
    else
        LDSO_FAIL(rc, "ELF");
}

static void t2_run(const uint64_t *sp)
{
    uint64_t phdr_va = auxv_get(sp, AT_PHDR, 0);
    uint64_t phent   = auxv_get(sp, AT_PHENT, 0);
    uint64_t phnum   = auxv_get(sp, AT_PHNUM, 0);
    if (phdr_va == 0 || phent != sizeof(elf64_phdr_t) ||
        phnum == 0 || phnum > LDSO_PHDR_MAX)
        LDSO_FAIL(98, "ELF");
    const elf64_phdr_t *mph = (const elf64_phdr_t *)phdr_va;

    const elf64_phdr_t *ptp = find_phdr(mph, (unsigned)phnum, PT_PHDR);
    if (!ptp)
        LDSO_FAIL(98, "ELF");

    g_secure = (auxv_get(sp, AT_SECURE, 0) != 0);
    g_ld_library_path = g_secure ? NULL : envp_find_ld_library_path(sp);

    if (!dso_table_ensure(1))
        LDSO_FAIL(99, "MAP");
    dso_img_t *m = &g_dso[0];
    lds_zero(m, sizeof(*m));
    m->bias = phdr_va - ptp->p_vaddr;
    m->active = true;
    m->gen = 1U;
    m->pinned = true;
    m->global = true;
    for (unsigned i = 0; i < (unsigned)phnum && m->nsegs < LDSO_SEG_MAX; i++) {
        if (mph[i].p_type != PT_LOAD || mph[i].p_memsz == 0)
            continue;
        uint64_t slo = align_down4k(mph[i].p_vaddr);
        uint64_t send = 0, shi = 0;
        if (add_ovf(mph[i].p_vaddr, mph[i].p_memsz, &send) ||
            align_up4k(send, &shi) || shi <= slo)
            continue;
        m->segs[m->nsegs].vbase = m->bias + slo;
        m->segs[m->nsegs].len = shi - slo;
        uint32_t prot = 0;
        if (mph[i].p_flags & PF_R) prot |= (uint32_t)PROT_READ;
        if (mph[i].p_flags & PF_W) prot |= (uint32_t)PROT_WRITE;
        if (mph[i].p_flags & PF_X) prot |= (uint32_t)PROT_EXEC;
        m->segs[m->nsegs].prot = prot;
        m->nsegs++;
    }
    g_ndso = 1;
    g_npending = 0;
    g_phdr_len = 0;
    g_main_hash_ok = false;
    g_global_order_len = 0;
    g_runtime_active = false;
    g_cxa_finalize_fn = NULL;

    /* Main image origin path: prefer AT_EXECFN, fall back to argv[0]. */
    uint64_t execfn = auxv_get(sp, AT_EXECFN, 0);
    if (execfn != 0) {
        const char *ef = (const char *)(uintptr_t)execfn;
        if (ef[0] != '\0')
            lds_copy_cstr(m->path, sizeof(m->path), ef);
    }
    if (m->path[0] == '\0' && sp[0] > 0 && sp[1] != 0) {
        const char *argv0 = (const char *)(uintptr_t)sp[1];
        if (argv0[0] != '\0')
            lds_copy_cstr(m->path, sizeof(m->path), argv0);
    }

    const elf64_phdr_t *mdyn = find_phdr(mph, (unsigned)phnum, PT_DYNAMIC);
    if (!mdyn || mdyn->p_filesz == 0 || (mdyn->p_filesz & 15ULL) != 0 ||
        mdyn->p_filesz != mdyn->p_memsz ||
        mdyn->p_filesz > LDSO_DYN_MAX * 16)
        LDSO_FAIL(98, "ELF");
    m->dyn_raw = mdyn->p_vaddr;
    m->dyn_bytes = mdyn->p_filesz;
    if (!range_in_readable_load(mph, (unsigned)phnum, m->dyn_raw,
                                m->dyn_bytes))
        LDSO_FAIL(98, "ELF");
    if (!scan_dynamic((const elf64_dyn_t *)(m->bias + m->dyn_raw),
                      m->dyn_bytes, m))
        LDSO_FAIL(98, "DYN");

    if (m->strsz > 0 &&
        !range_in_readable_load(mph, (unsigned)phnum, m->strtab_raw,
                                m->strsz))
        LDSO_FAIL(98, "ELF");
    if (m->rela_bytes > 0 &&
        (!range_in_readable_load(mph, (unsigned)phnum, m->rela_raw,
                                 m->rela_bytes) ||
         (m->rela_bytes % 24) != 0))
        LDSO_FAIL(98, "ELF");
    if (m->jmprel_bytes > 0 &&
        (!range_in_readable_load(mph, (unsigned)phnum, m->jmprel_raw,
                                 m->jmprel_bytes) ||
         (m->jmprel_bytes % 24) != 0))
        LDSO_FAIL(98, "ELF");

    if (!extract_relro_phdr(mph, (unsigned)phnum, m))
        LDSO_FAIL(98, "ELF");
    if (!extract_tls_phdr(mph, (unsigned)phnum, m))
        LDSO_FAIL(98, "ELF");
    if (!validate_lifecycle_tables(m, mph, (unsigned)phnum, true))
        LDSO_FAIL(98, "ELF");

    int rc = queue_needed(0);
    if (rc != 0)
        LDSO_FAIL(rc, "ELF");

    for (uint32_t pi = 0; pi < g_npending; pi++) {
        char cur_name[LDSO_PATH_MAX];
        lds_copy_cstr(cur_name, sizeof(cur_name), g_pending[pi].name);
        uint32_t cur_req = g_pending[pi].req_idx;

        uint32_t existing = 0;
        if (find_loaded_by_name_or_soname(cur_name, &existing)) {
            dso_add_dep(cur_req, existing);
            continue;
        }

        bool dedup = false;
        const elf64_phdr_t *lph = NULL;
        unsigned lphnum = 0;
        rc = load_lib(cur_name, cur_req, &dedup, &existing, &lph, &lphnum);
        if (rc != 0)
            exit_raw((long)rc);
        if (dedup) {
            dso_add_dep(cur_req, existing);
            continue;
        }

        uint32_t ph_off = 0;
        if (!phdr_pool_append(lph, (uint32_t)lphnum, &ph_off))
            LDSO_FAIL(99, "MAP");
        g_dso[g_ndso].phdr_off = ph_off;
        g_dso[g_ndso].phdr_num = (uint32_t)lphnum;
        g_dso[g_ndso].pinned = true;
        g_dso[g_ndso].global = true;
        uint32_t new_idx = g_ndso++;
        dso_add_dep(cur_req, new_idx);

        rc = queue_needed(new_idx);
        if (rc != 0)
            LDSO_FAIL(rc, "ELF");
    }

    if (g_npending > 0 || g_ndso > 1) {
        if (!init_hash_tables(&g_dso[0], mph, (unsigned)phnum))
            LDSO_FAIL(98, "ELF");
        g_main_hash_ok = true;
    }

    /* Set up unified main-thread TCB + static TLS + DTV before relocations
     * whenever libc.so is present or any startup image carries PT_TLS. */
    uint64_t reg_addr = 0;
    bool has_libc_rtld = lookup_symbol_ex(NULL, "__os01_rtld_register", true,
                                          &reg_addr, NULL, NULL) && reg_addr != 0;
    bool any_startup_tls = false;
    for (uint32_t i = 0; i < g_ndso; i++) {
        if (g_dso[i].has_tls) {
            any_startup_tls = true;
            break;
        }
    }
    if (has_libc_rtld || any_startup_tls) {
        lds_zero(g_tls_mods, sizeof(g_tls_mods));
        g_tls_gen = 0;
#if defined(__aarch64__)
        g_tls_static_used = 16ULL;
#else
        g_tls_static_used = 0ULL;
#endif
        g_tls_static_align = 16ULL;
        for (uint32_t i = 0; i < g_ndso; i++) {
            if (g_dso[i].has_tls && !tls_register_dso_mod(&g_dso[i], true))
                LDSO_FAIL(98, "ELF");
        }
        g_tls_static_limit = (g_tls_static_used + LDSO_STATIC_TLS_SURPLUS + 15ULL) & ~15ULL;
        g_tls_ready = true;

        size_t tls_bytes = 0, tls_align = 16;
        ldso_tls_layout_impl(&tls_bytes, &tls_align);
        uint64_t alloc_sz = ((uint64_t)tls_bytes + (uint64_t)tls_align +
                             LDSO_PAGE - 1ULL) & ~(LDSO_PAGE - 1ULL);
        void *main_block = ldso_mmap_anon(alloc_sz);
        if (!main_block)
            LDSO_FAIL(99, "MAP");
        void *main_tcb_v = NULL, *main_tp = NULL;
        if (ldso_tls_init_thread_locked(main_block, (size_t)alloc_sz,
                                        &main_tcb_v, &main_tp) != 0)
            LDSO_FAIL(99, "MAP");
        os01_tcb_t *main_tcb = (os01_tcb_t *)main_tcb_v;
        main_tcb->is_main = 1;
        main_tcb->exited_futex = 1;
        main_tcb->tls_alloc_base = main_block;
        main_tcb->tls_alloc_size = (size_t)alloc_sz;
        ldso_tp_set(main_tp);
    }

    for (int pass = LDSO_PASS_BASE; pass <= LDSO_PASS_IRELATIVE; pass++) {
        rc = apply_image_relocs_pass(&g_dso[0], mph, (unsigned)phnum, true, pass);
        if (rc != 0)
            fail_reloc_rc(rc);
        for (uint32_t i = 1; i < g_ndso; i++) {
            rc = apply_image_relocs_pass(&g_dso[i],
                                         &g_phdr_pool[g_dso[i].phdr_off],
                                         g_dso[i].phdr_num, false, pass);
            if (rc != 0)
                fail_reloc_rc(rc);
        }
    }

    for (uint32_t i = 0; i < g_ndso; i++) {
        uint64_t rstart = 0, rlen = 0;
        if (relro_protect_window(&g_dso[i], &rstart, &rlen)) {
            if (ldso_mprotect(rstart, rlen, PROT_READ) < 0)
                LDSO_FAIL(99, "MAP");
        }
    }

    build_init_order();
    g_global_order_len = 0;
    for (uint32_t i = 0; i < g_ndso; i++)
        global_order_add(i);

    if (has_libc_rtld) {
        uint64_t cxa_fin = 0;
        if (lookup_symbol_ex(NULL, "__cxa_finalize", true, &cxa_fin,
                             NULL, NULL) && cxa_fin != 0) {
            g_cxa_finalize_fn = (void (*)(void *))(uintptr_t)cxa_fin;
        }
        g_rtld_ops.abi_version = OS01_RTLD_OPS_ABI_V3;
        g_rtld_ops.reserved = 0;
        g_rtld_ops.run_init = ldso_run_init;
        g_rtld_ops.run_fini = ldso_run_fini;
        g_rtld_ops.dlopen = ldso_dlopen_impl;
        g_rtld_ops.dlsym = ldso_dlsym_impl;
        g_rtld_ops.dlclose = ldso_dlclose_impl;
        g_rtld_ops.dladdr = ldso_dladdr_impl;
        g_rtld_ops.tls_layout = ldso_tls_layout_impl;
        g_rtld_ops.tls_init_thread = ldso_tls_init_thread_impl;
        g_rtld_ops.tls_fini_thread = ldso_tls_fini_thread_impl;
        g_rtld_ops.tls_get_addr = ldso_tls_get_addr_impl;
        g_runtime_active = true;
        void (*reg_fn)(const struct os01_rtld_ops *) =
            (void (*)(const struct os01_rtld_ops *))(uintptr_t)reg_addr;
        reg_fn(&g_rtld_ops);
        /* Keep g_dso resident for runtime dlopen/dlsym/dlclose/dladdr,
         * while freeing transient startup pending/phdr scratch pools. */
        ldso_transient_release();
    } else {
        /* Freestanding fixture without libc.so (e.g., exec_dyn_hole):
         * release all loader-private startup tables. */
        g_global_order_len = 0;
        g_runtime_active = false;
        ldso_tables_release();
    }
}

/* ── C entry (T1 skeleton symbol; interp_entry.S calls it) ──── */

void interp_probe_main(uint64_t orig_rsp)
{
    const uint64_t *sp = (const uint64_t *)orig_rsp;
#ifdef LDSO_DEBUG
    put_line(ldso_enter, sizeof(ldso_enter) - 1);
#endif
    uint64_t base  = auxv_get(sp, AT_BASE, 0);
    uint64_t entry = auxv_get(sp, AT_ENTRY, 0);

    if (base == 0 || entry == 0) {
        LDSO_ERR("ROLE");
        exit_raw(91);
    }

    {
        const uint64_t *at_null = auxv_null_slot(sp);
        if (at_null == NULL) {
            LDSO_ERR("ROLE");
            exit_raw(91);
        }
        uint64_t *pad = (uint64_t *)(uintptr_t)at_null;
        pad[2] = OS01_INTERP_TAG;
        pad[3] = OS01_INTERP_MAGIC;
    }

#ifdef LDSO_DEBUG
    put_line(ldso_marker, sizeof(ldso_marker) - 1);
#endif

    t2_run(sp);

#ifdef LDSO_DEBUG
    put_line(ldso_reloc, sizeof(ldso_reloc) - 1);
#endif

#if defined(__aarch64__)
    __asm__ __volatile__("mov sp, %0\n\t"
                         "br %1"
                         :
                         : "r"(orig_rsp), "r"(entry)
                         : "memory");
#else
    __asm__ __volatile__("movq %0, %%rsp\n\t"
                         "jmp *%1"
                         :
                         : "r"(orig_rsp), "r"(entry)
                         : "memory");
#endif
    LDSO_ERR("ROLE");
    exit_raw(91);
}
