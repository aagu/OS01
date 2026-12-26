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

#define LDSO_INIT_ARRAY_MAX 256U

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
} dso_img_t;

typedef struct {
    uint64_t bias;
    uint64_t init_raw, fini_raw;
    uint64_t init_array_raw, init_arraysz;
    uint64_t fini_array_raw, fini_arraysz;
    uint64_t preinit_array_raw, preinit_arraysz;
    bool     has_init, has_fini;
    bool     init_called, fini_called;
} ldso_life_t;

static ldso_life_t g_life[1U + LDSO_MAX_LIBS];
static uint32_t    g_life_count;
static uint16_t    g_init_order[1U + LDSO_MAX_LIBS];
static uint32_t    g_init_order_len;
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

static void ldso_tables_release(void)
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
    if (g_dso && g_dso_cap > 0) {
        ldso_munmap(g_dso, (uint64_t)g_dso_cap * sizeof(dso_img_t));
        g_dso = NULL;
        g_dso_cap = 0;
        g_ndso = 0;
    }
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

    for (uint32_t i = skip_main ? 1U : 0U; i < g_ndso; i++) {
        if (i == 0 && !g_main_hash_ok)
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

    if (have_weak) {
        *out = weak_val;
        if (out_sym)
            *out_sym = weak_sym;
        if (out_dso_idx)
            *out_dso_idx = weak_idx;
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
            rtype != LDSO_R_IRELATIVE)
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
                if (ELF64_ST_BIND(req_sym->st_info) != STB_WEAK)
                    return 96;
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
                if (ELF64_ST_BIND(dst_sym->st_info) != STB_WEAK)
                    return 96;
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
            const elf64_phdr_t *src_ph = (src_idx == 0)
                ? ph : &g_phdr_pool[g_dso[src_idx].phdr_off];
            unsigned src_phnum = (src_idx == 0)
                ? phnum : g_dso[src_idx].phdr_num;
            if (src_sym->st_shndx != SHN_ABS &&
                !range_in_readable_mem(src_ph, src_phnum,
                                       src_sym->st_value, copy_sz))
                return 98;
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

static bool is_loaded_by_name_or_soname(const char *name)
{
    return find_loaded_by_name_or_soname(name, NULL);
}

static bool find_loaded_by_dev_ino(uint64_t dev, uint64_t ino, uint32_t *out_idx)
{
    if (dev == 0 && ino == 0)
        return false;
    for (uint32_t i = 1; i < g_ndso; i++) {
        if (g_dso[i].st_dev == dev && g_dso[i].st_ino == ino) {
            if (out_idx)
                *out_idx = i;
            return true;
        }
    }
    return false;
}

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

static int load_lib(const char *name, uint32_t req_idx, bool *out_dedup,
                    uint32_t *out_existing,
                    const elf64_phdr_t **out_ph, unsigned *out_phnum)
{
    *out_dedup = false;
    if (out_existing)
        *out_existing = 0;
    char resolved[LDSO_PATH_MAX];
    long fd = open_needed_lib(name, req_idx, resolved, sizeof(resolved));
    if (fd < 0) {
        LDSO_ERR("OPEN");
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

    if (!dso_table_ensure(g_ndso + 1U)) {
        ldso_close(fd);
        LDSO_ERR("ELF");
        return 98;
    }

    long fsize = sysc3(SYS_lseek, fd, 0, SEEK_END);
    if (fsize <= 0) {
        ldso_close(fd);
        LDSO_ERR("ELF");
        return 98;
    }
    elf64_ehdr_t eh;
    if (sysc3(SYS_lseek, fd, 0, SEEK_SET) < 0 ||
        !read_full(fd, &eh, sizeof(eh))) {
        ldso_close(fd);
        LDSO_ERR("EHDR");
        return 99;
    }
    if (eh.e_ident[0] != 0x7f || eh.e_ident[1] != 'E' ||
        eh.e_ident[2] != 'L' || eh.e_ident[3] != 'F' ||
        eh.e_ident[4] != ELFCLASS64 || eh.e_ident[5] != ELFDATA2LSB ||
        eh.e_machine != LDSO_EM_MACHINE || eh.e_type != ET_DYN) {
        ldso_close(fd);
        LDSO_ERR("ELF");
        return 98;
    }

    dso_img_t *d = &g_dso[g_ndso];
    lds_zero(d, sizeof(*d));
    const char *errtag = "ELF";
    int rc = validate_lib_shape(fd, (uint64_t)fsize, &eh,
                                (elf64_phdr_t *)g_phdr_scratch, d,
                                &errtag);
    if (rc == 95) {
        ldso_close(fd);
        return rc;
    }
    if (rc != 0) {
        ldso_close(fd);
        if (errtag[0] == 'D')
            LDSO_ERR("DYN");
        else
            LDSO_ERR("ELF");
        return rc;
    }

    ldso_map_plan_t plan;
    if (!ldso_plan_segments((const elf64_phdr_t *)g_phdr_scratch,
                            eh.e_phnum, &plan)) {
        ldso_close(fd);
        LDSO_ERR("ELF");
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
            LDSO_ERR("MAP");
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
                LDSO_ERR("MAP");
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
                LDSO_ERR("MAP");
                return 99;
            }
        }
        if (sp->clr_hi > sp->clr_lo)
            lds_zero((void *)(d->bias + sp->clr_lo),
                     sp->clr_hi - sp->clr_lo);
    }
    ldso_close(fd);

    for (unsigned h = 0; h < plan.nhole; h++) {
        uint64_t hbase = map_start + (plan.hole_lo[h] - lo);
        if (sysc3(SYS_munmap, (long)hbase,
                  (long)(plan.hole_hi[h] - plan.hole_lo[h]), 0) != 0) {
            LDSO_ERR("MAP");
            return 99;
        }
    }

    for (unsigned i = 0; i < plan.nseg; i++) {
        const ldso_seg_plan_t *sp = &plan.seg[i];
        uint64_t vbase = map_start + (sp->win_lo - lo);
        if (sysc3(SYS_mprotect, (long)vbase,
                  (long)(sp->win_hi - sp->win_lo), sp->prot) != 0) {
            LDSO_ERR("PROT");
            return 99;
        }
    }

    if (!init_hash_tables(d, (const elf64_phdr_t *)g_phdr_scratch,
                          eh.e_phnum)) {
        LDSO_ERR("ELF");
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

    *out_ph = (const elf64_phdr_t *)g_phdr_scratch;
    *out_phnum = eh.e_phnum;
    return 0;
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

static void snapshot_lifecycle(void)
{
    g_life_count = (g_ndso <= 1U + LDSO_MAX_LIBS) ? g_ndso : (1U + LDSO_MAX_LIBS);
    for (uint32_t i = 0; i < g_life_count; i++) {
        const dso_img_t *d = &g_dso[i];
        ldso_life_t *l = &g_life[i];
        lds_zero(l, sizeof(*l));
        l->bias = d->bias;
        l->init_raw = d->init_raw;
        l->fini_raw = d->fini_raw;
        l->init_array_raw = d->init_array_raw;
        l->init_arraysz = d->init_arraysz;
        l->fini_array_raw = d->fini_array_raw;
        l->fini_arraysz = d->fini_arraysz;
        l->preinit_array_raw = d->preinit_array_raw;
        l->preinit_arraysz = d->preinit_arraysz;
        l->has_init = d->has_init;
        l->has_fini = d->has_fini;
    }
    build_init_order();
}

static void ldso_run_init(int argc, char **argv, char **envp)
{
    if (g_life_count == 0)
        return;
    const ldso_life_t *m = &g_life[0];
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
        if (idx >= g_life_count)
            continue;
        ldso_life_t *l = &g_life[idx];
        if (l->init_called)
            continue;
        l->init_called = true;
        if (l->has_init && l->init_raw != 0) {
            void (*init_fn)(void) =
                (void (*)(void))(uintptr_t)(l->bias + l->init_raw);
            init_fn();
        }
        if (l->init_arraysz > 0 && l->init_array_raw != 0) {
            uint64_t n = l->init_arraysz / 8ULL;
            const uint64_t *arr =
                (const uint64_t *)(uintptr_t)(l->bias + l->init_array_raw);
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
}

static void ldso_run_fini(void)
{
    for (uint32_t k = g_init_order_len; k > 0; k--) {
        uint32_t idx = g_init_order[k - 1];
        if (idx >= g_life_count)
            continue;
        ldso_life_t *l = &g_life[idx];
        if (!l->init_called || l->fini_called)
            continue;
        l->fini_called = true;
        if (l->fini_arraysz > 0 && l->fini_array_raw != 0) {
            uint64_t n = l->fini_arraysz / 8ULL;
            const uint64_t *arr =
                (const uint64_t *)(uintptr_t)(l->bias + l->fini_array_raw);
            for (uint64_t i = n; i > 0; i--) {
                uint64_t addr = arr[i - 1];
                if (addr != 0 && addr != (uint64_t)-1) {
                    void (*fn)(void) = (void (*)(void))(uintptr_t)addr;
                    fn();
                }
            }
        }
        if (l->has_fini && l->fini_raw != 0) {
            void (*fini_fn)(void) =
                (void (*)(void))(uintptr_t)(l->bias + l->fini_raw);
            fini_fn();
        }
    }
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
    g_ndso = 1;
    g_npending = 0;
    g_phdr_len = 0;
    g_main_hash_ok = false;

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

    snapshot_lifecycle();
    uint64_t reg_addr = 0;
    if (lookup_symbol_ex(NULL, "__os01_rtld_register", true, &reg_addr,
                         NULL, NULL) && reg_addr != 0) {
        g_rtld_ops.abi_version = OS01_RTLD_OPS_ABI_V1;
        g_rtld_ops.reserved = 0;
        g_rtld_ops.run_init = ldso_run_init;
        g_rtld_ops.run_fini = ldso_run_fini;
        void (*reg_fn)(const struct os01_rtld_ops *) =
            (void (*)(const struct os01_rtld_ops *))(uintptr_t)reg_addr;
        reg_fn(&g_rtld_ops);
    }

    /* Release loader-private startup tables so no anonymous scratch pages
     * linger in /proc/self/maps (or occupy unmapped inter-segment holes). */
    ldso_tables_release();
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
