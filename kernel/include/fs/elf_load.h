#ifndef _FS_ELF_LOAD_H
#define _FS_ELF_LOAD_H

#include <fs/elf.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Architecture-neutral per-4 KiB PT_LOAD segment loading loop.
 *
 * Walks every PT_LOAD segment, computes 4 KiB page bounds and file-backed
 * byte slices, and delegates page acquisition, byte reading, and optional
 * post-copy page finalization (e.g. in-page relocations, cache cleaning,
 * or deferred mapping) to the caller's callbacks.
 */

struct elf_load_ops {
    /* Acquire (and zero if new) a 4 KiB page for virtual address `va`.
     * Returns 0 and sets *kva_out (kernel-accessible 4 KiB buffer) and
     * *pa_out (physical address, passed to finish_page). */
    int (*acquire_page)(void *ctx, const elf64_phdr_t *ph, uint64_t va,
                        void **kva_out, uint64_t *pa_out);

    /* Read `len` bytes from file offset `off` into `dst`; 0 on success. */
    int (*read)(void *ctx, uint64_t off, void *dst, size_t len);

    /* Optional post-copy hook (may be NULL).  Called after file bytes
     * have been copied into the page.  `va` is the mapped user VA and
     * `link_va` is `va - bias`. */
    int (*finish_page)(void *ctx, const elf64_phdr_t *ph, uint64_t va,
                       uint64_t link_va, void *kva, uint64_t pa);
};

/* Walks phdrs[0..phnum), loading all PT_LOAD segments with `bias`.
 * If non-NULL, *start_code_out and *end_code_out receive the min start
 * and max end of loaded segments (0 if no PT_LOAD). */
int elf_load_segments(const elf64_phdr_t *phdrs, uint16_t phnum,
                      uint64_t bias, const struct elf_load_ops *ops,
                      void *ctx, uint64_t *start_code_out,
                      uint64_t *end_code_out);

#endif /* _FS_ELF_LOAD_H */
