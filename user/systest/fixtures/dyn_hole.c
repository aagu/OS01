// dyn_hole — proves ld.so's file-backed install leaves the scripted
// inter-segment page holes of /lib/libholes.so UNMAPPED (spec
// 2026-11-28-dyn-libc-x86 §dyn_hole 夹具; review round 5: the hole
// range must be computed from the ELF phdrs and TRANSLATED BY BIAS
// before the maps check — the link-time vaddrs themselves have no
// VMA anywhere, and same-path-line gaps would misread a leftover
// reservation as a hole).
//
// Freestanding like the T2 mains (entry stub hands rsp; raw int80),
// DT_NEEDED exactly /lib/libholes.so.  Success: holes_add(1) resolved
// through the loader (JUMP_SLOT + the lib's own GLOB_DAT) returns
// 0x5A5B, and NO maps row intersects the bias-translated hole range
// → [DYNHOLE-OK], exit 0.  Any violation exits 9x after one
// [DYNHOLE-FAIL-n] line.

#include <stdint.h>
#include <stddef.h>

#define SYS_write  1L
#define SYS_exit   2L
#define SYS_read   6L
#define SYS_open   7L
#define SYS_close  8L
#define SYS_lseek  18L

#define SEEK_SET 0L
#define PAGE 4096ULL

typedef struct {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} phdr_t;
typedef struct {
    unsigned char e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
             e_shstrndx;
} ehdr_t;

#define PT_LOAD 1
#define LIB_PATH "/lib/libholes.so"

extern int holes_add(int);

static long sysc3(long n, long a, long b, long c)
{
    long r;
#if defined(__aarch64__)
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    __asm__ __volatile__("svc #0"
                         : "=r"(x0)
                         : "0"(x0), "r"(x1), "r"(x2), "r"(x8)
                         : "memory", "cc");
    r = x0;
#else
    __asm__ __volatile__("int $0x80"
                         : "=a"(r)
                         : "a"(n), "D"(a), "S"(b), "d"(c)
                         : "memory");
#endif
    return r;
}

static void put_line(const char *s, unsigned len)
{
    sysc3(SYS_write, 1, (long)s, (long)len);
}

static void exit_raw(long code)
{
    sysc3(SYS_exit, code, 0, 0);
    for (;;)
        ;
}

static void fail_n(int n, const char *msg)
{
    put_line("[DYNHOLE-FAIL-", 14);
    char d[2] = { (char)('0' + n), '\n' };
    put_line(d, 2);
    put_line(msg, __builtin_strlen(msg));
    put_line("\n", 1);
    exit_raw(90 + n);
}

/* clang lowers copy/clear/len idioms to libcalls even under
 * -ffreestanding -fno-builtin (ldso.c precedent) — provide them. */
unsigned long strlen(const char *s)
{
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}
void *memcpy(void *d, const void *s, unsigned long n)
{
    unsigned char *dd = d;
    const unsigned char *ss = s;
    while (n--) *dd++ = *ss++;
    return d;
}
void *memset(void *d, int c, unsigned long n)
{
    unsigned char *dd = d;
    while (n--) *dd++ = (unsigned char)c;
    return d;
}

static uint64_t align_down(uint64_t v) { return v & ~(PAGE - 1); }
static uint64_t align_up(uint64_t v) { return (v + PAGE - 1) & ~(PAGE - 1); }

static uint64_t parse_hex(const char *p, unsigned n)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (uint64_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (uint64_t)(c - 'a' + 10);
        else break;
    }
    return v;
}

typedef struct {
    uint64_t start, end;
    char path[96];
} mrow_t;

#define MAX_ROWS 96
static mrow_t rows[MAX_ROWS];
static int nrows;
static char maps_buf[16384];

static int read_maps(void)
{
    long fd = sysc3(SYS_open, (long)"/proc/self/maps", 0 /* O_RDONLY */, 0);
    if (fd < 0)
        return -1;
    uint64_t got = 0;
    for (;;) {
        long n = sysc3(SYS_read, fd, (long)(maps_buf + got),
                       (long)(sizeof(maps_buf) - 1 - got));
        if (n < 0) { sysc3(SYS_close, fd, 0, 0); return -1; }
        if (n == 0) break;
        got += (uint64_t)n;
        if (got >= sizeof(maps_buf) - 1) break;
    }
    sysc3(SYS_close, fd, 0, 0);
    maps_buf[got] = '\0';

    char *line = maps_buf;
    while (*line) {
        char *nl = 0;
        for (char *q = line; *q; q++)
            if (*q == '\n') { nl = q; break; }
        if (!nl) break;
        *nl = '\0';
        if (nrows >= MAX_ROWS) break;
        /* start(12hex)-end(12hex) perms off dev ino [path] — five
         * space separators, then the path (may be empty). */
        unsigned i = 0;
        uint64_t s = parse_hex(line + i, 12);
        i += 13; /* 12 hex + '-' */
        uint64_t e = parse_hex(line + i, 12);
        i += 12;
        int field = 0;
        char *path = 0;
        while (line[i] && field < 5) {
            if (line[i] == ' ') {
                int run = 1;
                while (line[i + 1] == ' ') i++;
                field++;
                if (field == 5) { path = &line[i + 1]; break; }
                (void)run;
            }
            i++;
        }
        if (!path)
            path = &line[i]; /* trailing content or empty */
        rows[nrows].start = s;
        rows[nrows].end = e;
        char *dp = rows[nrows].path;
        char *sp = path;
        while (*sp == ' ') sp++;
        while (*sp && sp < nl && dp < rows[nrows].path + sizeof(rows[0].path) - 1)
            *dp++ = *sp++;
        *dp = '\0';
        nrows++;
        line = nl + 1;
    }
    return nrows > 0 ? 0 : -1;
}

static int read_lib_phdrs(ehdr_t *eh, phdr_t *ph, unsigned maxn,
                          unsigned *outn)
{
    long fd = sysc3(SYS_open, (long)LIB_PATH, 0, 0);
    if (fd < 0) return -1;
    if (sysc3(SYS_lseek, fd, 0, SEEK_SET) < 0 ||
        sysc3(SYS_read, fd, (long)eh, (long)sizeof(*eh)) !=
            (long)sizeof(*eh)) { sysc3(SYS_close, fd, 0, 0); return -1; }
    if (eh->e_phentsize != sizeof(phdr_t) || eh->e_phnum == 0 ||
        eh->e_phnum > maxn) { sysc3(SYS_close, fd, 0, 0); return -1; }
    if (sysc3(SYS_lseek, fd, (long)eh->e_phoff, SEEK_SET) < 0 ||
        sysc3(SYS_read, fd, (long)ph,
              (long)(eh->e_phnum * sizeof(phdr_t))) !=
            (long)(eh->e_phnum * sizeof(phdr_t))) {
        sysc3(SYS_close, fd, 0, 0);
        return -1;
    }
    sysc3(SYS_close, fd, 0, 0);
    *outn = eh->e_phnum;
    return 0;
}

void interp_probe_main(uint64_t orig_rsp)
{
    (void)orig_rsp;

    if (holes_add(1) != 0x5A5B)
        fail_n(1, "holes_add(1) != 0x5A5B (relocation/bias wrong)");

    if (read_maps() != 0)
        fail_n(2, "cannot read /proc/self/maps");

    ehdr_t eh;
    phdr_t ph[8];
    unsigned phn = 0;
    if (read_lib_phdrs(&eh, ph, 8, &phn) != 0)
        fail_n(3, "cannot read libholes.so phdrs");

    /* Memory windows (link VA), ascending; find the scripted hole:
     * the largest gap between consecutive windows. */
    uint64_t wlo[8], whi[8];
    unsigned nwin = 0;
    for (unsigned i = 0; i < phn; i++) {
        if (ph[i].p_type != PT_LOAD || ph[i].p_memsz == 0) continue;
        uint64_t lo = align_down(ph[i].p_vaddr);
        uint64_t hi = align_up(ph[i].p_vaddr + ph[i].p_memsz);
        unsigned k = nwin;
        while (k > 0 && wlo[k - 1] > lo) { wlo[k] = wlo[k - 1]; whi[k] = whi[k - 1]; k--; }
        wlo[k] = lo; whi[k] = hi;
        nwin++;
    }
    if (nwin < 2)
        fail_n(4, "layout has no separate segments");
    uint64_t hlo = 0, hhi = 0;
    for (unsigned k = 1; k < nwin; k++)
        if (wlo[k] > whi[k - 1] && wlo[k] - whi[k - 1] > hhi - hlo) {
            hlo = whi[k - 1];
            hhi = wlo[k];
        }
    if (hhi - hlo < PAGE)
        fail_n(5, "no full-page hole in the scripted layout");

    /* bias from the FIRST (lowest-start) maps row of the library. */
    uint64_t min_start = 0;
    int have = 0;
    for (int r = 0; r < nrows; r++) {
        int eq = 1;
        const char *a = rows[r].path, *b = LIB_PATH;
        while (*a && *b && eq) { if (*a != *b) eq = 0; a++; b++; }
        if (eq && *a == '\0' && *b == '\0') {
            if (!have || rows[r].start < min_start) {
                min_start = rows[r].start;
                have = 1;
            }
        }
    }
    if (!have)
        fail_n(6, "no /lib/libholes.so row in maps (path mismatch)");
    uint64_t min_va = wlo[0];
    uint64_t bias = min_start - min_va;

    uint64_t hlo_b = hlo + bias, hhi_b = hhi + bias;
    for (int r = 0; r < nrows; r++) {
        if (rows[r].start < hhi_b && hlo_b < rows[r].end) {
            static char msg[80];
            /* message assembled without printf */
            const char *pfx = "maps row covers the hole";
            char *d = msg;
            for (const char *q = pfx; *q; q++) *d++ = *q;
            *d = '\0';
            fail_n(7, msg);
        }
    }

    put_line("[DYNHOLE-OK]\n", 13);
    exit_raw(0);
}
