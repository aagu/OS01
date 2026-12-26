#include <arch/x86_64/elf_pie.h>
#include <arch/x86_64/elf_image.h>
#include <arch/x86_64/user_layout.h>
#include <fs/elf_pie.h>
#include <fs/vfs.h>
#include <memory/slab.h>
#include <errno.h>
#include <string.h>

/* The shared validator (kernel/fs/elf_pie.c) owns every PIE rule; this
 * file only binds it to the x86_64 policy and a VFS reader, and keeps
 * the validated RELA records for the loader's later apply pass. */

static const struct elf_pie_policy x86_pie_policy = {
    .machine = EM_X86_64,
    .max_phnum = X86_ELF_PIE_MAX_PHDRS,
    .max_dyn = X86_ELF_PIE_MAX_DYN,
    .max_pages = UINT32_MAX,
    .entry_bytes = 1,
    .interp_path_max = X86_ELF_INTERP_PATH_MAX,
    .link_end = X86_USER_PIE_LINK_END,
    .max_align = 0x1000ULL,
    .r_relative = R_X86_64_RELATIVE,
    .r_abs64 = R_X86_64_64,
    .r_glob_dat = R_X86_64_GLOB_DAT,
    .r_jump_slot = R_X86_64_JUMP_SLOT,
    .r_copy = R_X86_64_COPY,
    .r_irelative = R_X86_64_IRELATIVE,
    .r_tls_dtpmod64 = R_X86_64_DTPMOD64,
    .r_tls_dtpoff64 = R_X86_64_DTPOFF64,
    .r_tls_tpoff64 = R_X86_64_TPOFF64,
    .r_tls_desc = 0,
    .require_base_zero_load = true,
};

void x86_elf_pie_dispose(x86_elf_pie_t *pie)
{
    if (!pie)
        return;
    if (pie->chunks) {
        for (uint32_t i = 0; i < pie->chunk_count; i++) {
            if (pie->chunks[i])
                kfree(pie->chunks[i]);
        }
        kfree(pie->chunks);
    }
    memset(pie, 0, sizeof(*pie));
}

struct x86_pie_ctx {
    vfs_node_t *node;
    x86_elf_pie_t *pie;
};

static int x86_pie_read(void *ctx, uint64_t off, void *dst, uint64_t len)
{
    int r = vfs_read(((struct x86_pie_ctx *)ctx)->node, off, len, dst);
    return (r < 0 || (uint64_t)r != len) ? -EIO : 0;
}

static int x86_pie_keep(void *ctx, uint32_t first, const elf64_rela_t *recs,
                        uint32_t n, uint32_t total)
{
    x86_elf_pie_t *pie = ((struct x86_pie_ctx *)ctx)->pie;
    if (first == 0) {
        uint32_t chunks = (total + X86_ELF_PIE_RELA_CHUNK - 1U) /
                          X86_ELF_PIE_RELA_CHUNK;
        pie->chunks = kmalloc(chunks * sizeof(*pie->chunks));
        if (!pie->chunks)
            return -ENOMEM;
        memset(pie->chunks, 0, chunks * sizeof(*pie->chunks));
        pie->chunk_count = chunks;
    }
    x86_elf_pie_rela_chunk_t *chk = kmalloc(sizeof(*chk));
    if (!chk)
        return -ENOMEM;
    chk->count = n;
    memcpy(chk->items, recs, (size_t)n * sizeof(*recs));
    pie->chunks[first / X86_ELF_PIE_RELA_CHUNK] = chk;
    return 0;
}

int x86_elf_pie_prepare(vfs_node_t *node,
                        const elf64_ehdr_t *ehdr,
                        const elf64_phdr_t *phdrs,
                        uint64_t file_size,
                        bool allow_interp,
                        x86_elf_pie_t *out_pie)
{
    struct elf_pie_info info;
    struct x86_pie_ctx ctx = { .node = node, .pie = out_pie };

    if (!node || !ehdr || !phdrs || !out_pie)
        return -ENOEXEC;
    memset(out_pie, 0, sizeof(*out_pie));

    int rc = elf_pie_validate(&x86_pie_policy, ehdr, phdrs, file_size,
                              allow_interp, x86_pie_read, x86_pie_keep, &ctx,
                              &info);
    if (rc) {
        /* The caller's failure path only frees the phdr array. */
        x86_elf_pie_dispose(out_pie);
        return rc;
    }
    out_pie->link_phdr_vaddr = ehdr->e_phoff;
    out_pie->image_page_end = info.image_page_end;
    out_pie->has_interp = info.has_interp;
    out_pie->interp_offset = info.interp_offset;
    out_pie->interp_filesz = info.interp_filesz;
    out_pie->has_relro = info.has_relro;
    out_pie->relro_vaddr = info.relro_vaddr;
    out_pie->relro_memsz = info.relro_memsz;
    out_pie->rela_count = info.rela_count;
    return 0;
}
