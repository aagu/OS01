#ifndef _FS_ELF_PIE_H
#define _FS_ELF_PIE_H

#include <fs/elf.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Architecture-neutral ET_DYN (PIE) validation.
 *
 * One validator owns every PT_LOAD geometry rule, the PT_DYNAMIC tag
 * whitelist, the relocation-record rules (RELATIVE targets must land in
 * RW/NX file-backed segments and avoid the metadata ld.so still reads)
 * and the interpreter SYMTAB/HASH position rule.  The ports only supply
 * what genuinely differs:
 *
 *   - a policy (machine, link-window end, the relocation type numbers),
 *   - a byte reader (VFS node on x86_64, memory image on aarch64),
 *   - an optional sink that receives each validated RELA chunk, so a
 *     port that applies relocations later keeps the bytes it validated.
 *
 * The function is pure with respect to the image: no mapping, no page
 * allocation.  It allocates one heap RELA chunk while walking records.
 */

#define ELF_PIE_MAX_LOADS   32U
#define ELF_PIE_MAX_RELA    65536U
#define ELF_PIE_MAX_NEEDED  64U
#define ELF_PIE_RELA_CHUNK  256U

struct elf_pie_policy {
    uint16_t machine;               /* EM_* */
    uint16_t max_phnum;
    uint32_t max_dyn;               /* max PT_DYNAMIC entries */
    uint32_t max_pages;             /* resident-page budget, UINT32_MAX = none */
    uint32_t entry_bytes;           /* file-backed bytes required at e_entry */
    uint32_t interp_path_max;       /* PT_INTERP p_filesz cap (incl. NUL) */
    uint64_t link_end;              /* exclusive end of the link window */
    uint64_t max_align;             /* largest accepted p_align */
    uint32_t r_relative;            /* R_*_RELATIVE */
    uint32_t r_abs64;
    uint32_t r_glob_dat;
    uint32_t r_jump_slot;
    uint32_t r_copy;
    uint32_t r_irelative;
    uint32_t r_tls_dtpmod64;
    uint32_t r_tls_dtpoff64;
    uint32_t r_tls_tpoff64;
    uint32_t r_tls_desc;
    bool     require_base_zero_load;/* a RO PT_LOAD at vaddr 0 covers the phdrs */
    bool     strict_load_flags;     /* PF_R mandatory, no bits beyond RWX */
    bool     allow_reloc_none;      /* type 0 records are skipped */
    bool     reject_tls;            /* PT_TLS is -ENOEXEC */
};

struct elf_pie_info {
    uint64_t image_page_end;        /* ALIGN_UP(max(p_vaddr + p_memsz)) */
    bool     has_interp;
    uint64_t interp_offset;         /* file offset of the NUL-terminated path */
    uint64_t interp_filesz;         /* path bytes including the NUL */
    uint64_t rela_file_off;         /* file offset of the RELA table */
    uint32_t rela_count;
    bool     has_relro;
    uint64_t relro_vaddr;
    uint64_t relro_memsz;
};

/* Copies [off, off + len) of the image into dst; 0 on success. */
typedef int (*elf_pie_read_fn)(void *ctx, uint64_t off, void *dst,
                               uint64_t len);

/* Receives validated records [first, first + n) of `total`, in order.
 * A nonzero return aborts validation and is returned unchanged. */
typedef int (*elf_pie_rela_sink_fn)(void *ctx, uint32_t first,
                                    const elf64_rela_t *recs, uint32_t n,
                                    uint32_t total);

/* Returns 0, -ENOEXEC (rejected image), or -ENOMEM (chunk allocation or
 * a sink failure).  *out is zeroed first.  `sink` may be NULL. */
int elf_pie_validate(const struct elf_pie_policy *policy,
                     const elf64_ehdr_t *ehdr, const elf64_phdr_t *phdrs,
                     uint64_t file_size, bool allow_interp,
                     elf_pie_read_fn read, elf_pie_rela_sink_fn sink,
                     void *ctx, struct elf_pie_info *out);

#endif /* _FS_ELF_PIE_H */
