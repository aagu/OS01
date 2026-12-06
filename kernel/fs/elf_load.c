/*
 * Architecture-neutral per-4 KiB PT_LOAD segment loader (see <fs/elf_load.h>).
 */

#include <fs/elf_load.h>
#include <errno.h>

#define ELF_LOAD_PAGE_SIZE 0x1000ULL
#define ELF_LOAD_PAGE_MASK (~(ELF_LOAD_PAGE_SIZE - 1ULL))

int elf_load_segments(const elf64_phdr_t *phdrs, uint16_t phnum,
                      uint64_t bias, const struct elf_load_ops *ops,
                      void *ctx, uint64_t *start_code_out,
                      uint64_t *end_code_out)
{
    if (!phdrs || !ops || !ops->acquire_page || !ops->read)
        return -EINVAL;

    uint64_t start_code = UINT64_MAX;
    uint64_t end_code = 0;

    for (uint16_t i = 0; i < phnum; i++) {
        const elf64_phdr_t *ph = &phdrs[i];
        if (ph->p_type != PT_LOAD)
            continue;

        uint64_t seg_start = bias + ph->p_vaddr;
        uint64_t seg_end = seg_start + ph->p_memsz;
        uint64_t start_page = seg_start & ELF_LOAD_PAGE_MASK;
        uint64_t end_page = (seg_end + ELF_LOAD_PAGE_SIZE - 1ULL) &
                            ELF_LOAD_PAGE_MASK;
        uint64_t file_end = seg_start + ph->p_filesz;

        if (seg_start < start_code)
            start_code = seg_start;
        if (seg_end > end_code)
            end_code = seg_end;

        for (uint64_t pg = start_page; pg < end_page; pg += ELF_LOAD_PAGE_SIZE) {
            void *kva = NULL;
            uint64_t pa = 0;
            int rc = ops->acquire_page(ctx, ph, pg, &kva, &pa);
            if (rc)
                return rc;

            if (ph->p_filesz > 0) {
                uint64_t copy_lo = (seg_start > pg) ? seg_start : pg;
                uint64_t copy_hi = pg + ELF_LOAD_PAGE_SIZE;
                if (copy_hi > file_end)
                    copy_hi = file_end;
                if (copy_lo < copy_hi) {
                    uint64_t file_off = ph->p_offset + (copy_lo - seg_start);
                    size_t len = (size_t)(copy_hi - copy_lo);
                    void *dst = (uint8_t *)kva + (copy_lo - pg);
                    rc = ops->read(ctx, file_off, dst, len);
                    if (rc)
                        return rc;
                }
            }

            if (ops->finish_page) {
                rc = ops->finish_page(ctx, ph, pg, pg - bias, kva, pa);
                if (rc)
                    return rc;
            }
        }
    }

    if (start_code == UINT64_MAX)
        start_code = 0;
    if (start_code_out)
        *start_code_out = start_code;
    if (end_code_out)
        *end_code_out = end_code;
    return 0;
}
