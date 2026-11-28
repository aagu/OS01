// dyn_libc — the T3 shared-libc end-to-end fixture (spec
// 2026-11-28-dyn-libc-x86 §dyn_libc 夹具).
//
// Unlike the T2 fixtures this main is NOT freestanding: it links
// against /lib/libc.so (DT_NEEDED, --dynamic-linker /lib/ld.so) and
// exercises the shared libc at runtime — stdio formatting, heap
// round-trips, string helpers, the environment handoff (the execing
// parent passes OS01_DYNLIBC=<value>; a NULL-envp exec would make the
// getenv assertion vacuous), auxv through the shared __libc_auxv, and
// the file-backed loader evidence.
//
// The loader evidence is the maps-based discriminator chain: for every
// p_filesz > 0 PT_LOAD of /lib/libc.so there must be a PRIVATE maps
// row covering the file window whose offset column equals
// align_down(p_offset); each cross-page BSS tail must show a pathless
// anonymous row covering the tail.  A regression to the T2 anon+read
// scheme loses the path/offset columns and fails here.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/auxv.h>
#include <sys/syscall.h>

#define EXPECTED_ENV_VALUE "dynlibc-e2e-20261128"
#define LIBC_PATH "/lib/libc.so"
#define PAGE 4096ULL

/* ── minimal ELF64 reader for /lib/libc.so (exercises libc paths) ── */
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
#define PF_X 1u
#define PF_W 2u
#define PF_R 4u

static int fail_maps_n = 0;
static int fail_gen_n = 0;

static void maps_fail(const char *what)
{
    printf("[DYNLIBC-MAPS-FAIL-%d] %s\n", ++fail_maps_n, what);
}

static void gen_fail(const char *what)
{
    printf("[DYNLIBC-FAIL-%d] %s\n", ++fail_gen_n, what);
}

static uint64_t align_down(uint64_t v) { return v & ~(PAGE - 1); }
static uint64_t align_up(uint64_t v)
{
    return (v + PAGE - 1) & ~(PAGE - 1);
}

/* ── /proc/self/maps rows (procfs format: start-end perms off dev ino
 *    path; anon rows end right after the inode column) ── */
typedef struct {
    uint64_t start, end, off;
    char perms[8];
    char path[128];
    char raw[160];
} mapsrow_t;

#define MAX_ROWS 96
static mapsrow_t rows[MAX_ROWS];
static int nrows;

static int read_maps(void)
{
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0)
        return -1;
    static char buf[16384];
    size_t got = 0;
    for (;;) {
        ssize_t n = read(fd, buf + got, sizeof(buf) - 1 - got);
        if (n < 0) { close(fd); return -1; }
        if (n == 0) break;
        got += (size_t)n;
        if (got >= sizeof(buf) - 1) break;
    }
    close(fd);
    buf[got] = '\0';

    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (!nl) break;
        *nl = '\0';
        /* start-end perms offset dev inode [path] */
        uint64_t s = 0, e = 0, off = 0;
        unsigned long ino = 0;
        char dev[8];
        if (sscanf(line, "%12lx-%12lx %7s %8lx %7s %8lx",
                   &s, &e, rows[nrows].perms, &off, dev, &ino) == 6) {
            const char *p = line;
            /* advance past the five space separators (start-end counts
             * as ONE field: they are joined by '-'), then to the path */
            int spaces = 0, fields = 0;
            while (*p && fields < 5) {
                if (*p == ' ') { spaces++; if (spaces == 1) fields++; }
                else spaces = 0;
                p++;
            }
            while (*p == ' ') p++;
            snprintf(rows[nrows].path, sizeof(rows[nrows].path), "%s", p);
            snprintf(rows[nrows].raw, sizeof(rows[nrows].raw), "%s", line);
            rows[nrows].start = s;
            rows[nrows].end = e;
            rows[nrows].off = off;
            if (++nrows >= MAX_ROWS) break;
        }
        line = nl + 1;
    }
    return nrows > 0 ? 0 : -1;
}

static int read_libc_phdrs(ehdr_t *eh, phdr_t *ph, unsigned maxn,
                           unsigned *outn)
{
    int fd = open(LIBC_PATH, O_RDONLY);
    if (fd < 0)
        return -1;
    if (read(fd, eh, sizeof(*eh)) != (ssize_t)sizeof(*eh)) {
        close(fd);
        return -1;
    }
    if (eh->e_ident[0] != 0x7f || eh->e_phentsize != sizeof(phdr_t) ||
        eh->e_phnum == 0 || eh->e_phnum > maxn) {
        close(fd);
        return -1;
    }
    if (syscall(SYS_lseek, fd, (long)eh->e_phoff, SEEK_SET) < 0 ||
        read(fd, ph, eh->e_phnum * sizeof(phdr_t)) !=
            (ssize_t)(eh->e_phnum * sizeof(phdr_t))) {
        close(fd);
        return -1;
    }
    close(fd);
    *outn = eh->e_phnum;
    return 0;
}

static void run_maps_evidence(void)
{
    if (read_maps() != 0) {
        maps_fail("cannot read /proc/self/maps");
        return;
    }
    ehdr_t eh;
    phdr_t ph[16];
    unsigned phn = 0;
    if (read_libc_phdrs(&eh, ph, 16, &phn) != 0) {
        maps_fail("cannot parse libc.so phdrs");
        return;
    }

    /* bias from the lowest /lib/libc.so row: lowest row start equals
     * bias + align_down(min p_vaddr). */
    uint64_t min_row_start = 0;
    int have_libc_row = 0;
    for (int i = 0; i < nrows; i++) {
        if (strcmp(rows[i].path, LIBC_PATH) != 0)
            continue;
        if (!have_libc_row || rows[i].start < min_row_start) {
            min_row_start = rows[i].start;
            have_libc_row = 1;
        }
    }
    uint64_t min_va = 0;
    int have_va = 0;
    for (unsigned i = 0; i < phn; i++) {
        if (ph[i].p_type != PT_LOAD || ph[i].p_memsz == 0)
            continue;
        uint64_t lo = align_down(ph[i].p_vaddr);
        if (!have_va || lo < min_va) { min_va = lo; have_va = 1; }
    }
    if (!have_libc_row || !have_va) {
        maps_fail("no libc.so rows in maps");
        for (int i = 0; i < nrows && i < 12; i++)
            printf("[mapsdump] %012llx-%012llx %s %08llx %s\n",
                   (unsigned long long)rows[i].start,
                   (unsigned long long)rows[i].end,
                   rows[i].perms, (unsigned long long)rows[i].off,
                   rows[i].path[0] ? rows[i].path : "<anon>");
        return;
    }
    uint64_t bias = min_row_start - min_va;

    for (unsigned i = 0; i < phn; i++) {
        const phdr_t *l = &ph[i];
        if (l->p_type != PT_LOAD || l->p_memsz == 0)
            continue;
        if (l->p_filesz > 0) {
            uint64_t flo = align_down(l->p_vaddr) + bias;
            uint64_t fhi = align_up(l->p_vaddr + l->p_filesz) + bias;
            uint64_t want_off = align_down(l->p_offset);
            int found = 0;
            for (int r = 0; r < nrows && !found; r++) {
                if (strcmp(rows[r].path, LIBC_PATH) != 0)
                    continue;
                if (strchr(rows[r].perms, 's'))
                    continue;               /* must be PRIVATE */
                if (rows[r].start > flo || rows[r].end < fhi)
                    continue;               /* must cover the window */
                if (rows[r].off != want_off)
                    continue;
                found = 1;
            }
            if (!found) {
                static char msg[128];
                snprintf(msg, sizeof(msg),
                         "LOAD[%u]: no private row covers file window "
                         "[%#llx,%#llx) with offset %#llx",
                         i, (unsigned long long)flo,
                         (unsigned long long)fhi,
                         (unsigned long long)want_off);
                maps_fail(msg);
                continue;
            }
        }
        /* Cross-page BSS tail: an anonymous (pathless, offset 0)
         * private row must cover [fup, mup).  libc.so's current RW
         * segment ends file and memsz on the same page, so this
         * branch stays silent for it; libholes.so (dyn_hole) carries
         * a cross-page BSS and exercises it live. */
        uint64_t fup = align_up(l->p_vaddr + l->p_filesz);
        uint64_t mup = align_up(l->p_vaddr + l->p_memsz);
        if (mup > fup) {
            uint64_t tlo = fup + bias, thi = mup + bias;
            int found = 0;
            for (int r = 0; r < nrows && !found; r++) {
                if (rows[r].path[0] != '\0')
                    continue;
                if (strchr(rows[r].perms, 's'))
                    continue;
                if (rows[r].off != 0)
                    continue;
                if (rows[r].start > tlo || rows[r].end < thi)
                    continue;
                found = 1;
            }
            if (!found) {
                static char msg[96];
                snprintf(msg, sizeof(msg),
                         "LOAD[%u]: no anon row covers BSS tail "
                         "[%#llx,%#llx)", i,
                         (unsigned long long)tlo,
                         (unsigned long long)thi);
                maps_fail(msg);
            }
        }
    }
}

int main(void)
{
    /* 1. stdio formatting through the shared libc. */
    char fmt[64];
    if (snprintf(fmt, sizeof(fmt), "%s=%d/%u", "fmt", -42, 7u) < 0 ||
        strcmp(fmt, "fmt=-42/7") != 0) {
        gen_fail("snprintf");
        return 91;
    }

    /* 2. heap round-trip through the shared malloc. */
    char *p = malloc(200);
    if (!p) { gen_fail("malloc"); return 92; }
    memset(p, 0x5A, 200);
    p = realloc(p, 400);
    if (!p || p[0] != 0x5A || p[199] != 0x5A) {
        gen_fail("realloc");
        return 92;
    }
    for (int i = 200; i < 400; i++) p[i] = (char)i;
    free(p);

    /* 3. string helpers. */
    char buf[32];
    memcpy(buf, "os01-dynamic-libc", 18);
    if (strlen(buf) != 17 || strncmp(buf, "os01", 4) != 0) {
        gen_fail("memcpy/strlen");
        return 93;
    }

    /* 4. environment handoff: the execing parent must have passed the
     *    variable (NULL-envp execs make environ non-NULL too). */
    const char *ev = getenv("OS01_DYNLIBC");
    if (!ev || strcmp(ev, EXPECTED_ENV_VALUE) != 0) {
        gen_fail("getenv(OS01_DYNLIBC) exact value");
        return 94;
    }
    extern char **environ;
    if (!environ || !environ[0] || strcmp(environ[0], "OS01_DYNLIBC="
                                                  EXPECTED_ENV_VALUE) != 0) {
        gen_fail("environ[0]");
        return 94;
    }

    /* 5. auxv through the shared __libc_auxv (csu in libc.so). */
    if (getauxval(6 /* AT_PAGESZ */) != 4096) {
        gen_fail("getauxval(AT_PAGESZ)");
        return 95;
    }

    /* 6. file-backed loader evidence (markers regardless of outcome;
     *    the exit code tells the harness). */
    run_maps_evidence();
    if (fail_maps_n > 0)
        return 96;

    printf("[DYNLIBC-MAPS-OK]\n");
    printf("[DYNLIBC-OK]\n");
    return 0;
}
