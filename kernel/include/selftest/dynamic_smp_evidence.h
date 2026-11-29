#ifndef KERNEL_SELFTEST_DYNAMIC_SMP_EVIDENCE_H
#define KERNEL_SELFTEST_DYNAMIC_SMP_EVIDENCE_H

/* Dynamic-SMP /proc/stat acceptance helper (remove-nr-cpus P4 Task 12b,
 * spec §4.1 row 3).
 *
 * The 65-core acceptance reads the REAL /proc/stat file interface to EOF
 * and requires one cpuN: record for every published CPU with the final
 * record being cpu<num_cpus-1>.  It is shared verbatim by the x86 late
 * case (kernel/selftest/test_dynamic_smp.c) and the aarch64 MODE=smp
 * producer (kernel/selftest/test_aarch64_scheduler.c).
 *
 * The parse half is pure so the same decision runs in the guest and in
 * any host fixture; the read half is a thin consumer of the per-file
 * snapshot hooks (vfs_file_open/read/release) — exactly the interface
 * user space goes through, not the legacy per-read node hook.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <fs/file.h>
#include <fs/vfs.h>

/* Return 0 iff `buf` (the full /proc/stat snapshot) carries exactly
 * `ncpu` per-CPU records, in ascending order 0..ncpu-1, each shaped
 * "cpu<digits>:"; the last record is therefore cpu<ncpu-1>:.  Any
 * missing/duplicate/out-of-order record, non-digit CPU id, or missing
 * colon is a hard failure. */
static inline int dynamic_smp_procstat_check(const char *buf, size_t len,
                                             uint32_t ncpu)
{
    if (!buf || ncpu == 0)
        return -1;

    uint32_t expect = 0;
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && buf[i] != '\n')
            i++;
        size_t end = i;              /* first byte past the line content */
        if (i < len)
            i++;                     /* skip '\n' */

        if (end - start >= 4 && memcmp(buf + start, "cpu", 3) == 0) {
            size_t p = start + 3;
            uint32_t value = 0;
            size_t digits = 0;
            while (p < end && buf[p] >= '0' && buf[p] <= '9') {
                value = value * 10u + (uint32_t)(buf[p] - '0');
                p++;
                digits++;
            }
            if (digits == 0 || p >= end || buf[p] != ':')
                return -1;
            if (value != expect)
                return -1;
            expect++;
        }
    }
    return expect == ncpu ? 0 : -1;
}

/* Read /proc/stat through the real per-file interface to EOF into the
 * caller's buffer.  Returns 0 with *out_len set, or -1 on lookup/open/
 * read failure or when `cap` cannot hold the complete snapshot. */
static inline int dynamic_smp_read_procstat(char *buf, size_t cap,
                                            size_t *out_len)
{
    if (!buf || cap == 0 || !out_len)
        return -1;

    vfs_node_t *node = vfs_lookup("/proc/stat");
    if (!node)
        return -1;

    file_t f;
    memset(&f, 0, sizeof(f));
    f.type = FD_VFS;
    f.node = node;

    int rc = vfs_file_open(&f);
    if (rc != 0) {
        vfs_node_put(node);
        return -1;
    }

    size_t off = 0;
    for (;;) {
        if (off + 1 >= cap) {
            vfs_file_release(&f);
            vfs_node_put(node);
            return -1;
        }
        int64_t n = vfs_file_read(&f, off, cap - off - 1, buf + off);
        if (n < 0) {
            vfs_file_release(&f);
            vfs_node_put(node);
            return -1;
        }
        if (n == 0)
            break;
        off += (size_t)n;
    }

    vfs_file_release(&f);
    vfs_node_put(node);
    buf[off] = '\0';
    *out_len = off;
    return 0;
}

#endif /* KERNEL_SELFTEST_DYNAMIC_SMP_EVIDENCE_H */
