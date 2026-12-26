/*
 * Architecture-neutral PIE validator (see <fs/elf_pie.h>).
 *
 * Frame discipline: the kernel audits stack frames at 512 B, so the
 * walk is split into small phases and the RELA records live in a heap
 * chunk instead of on the stack.
 */

#include <fs/elf_pie.h>
#include <errno.h>
#include <memory/slab.h>
#include <string.h>

#define PIE_PAGE      0x1000ULL
#define PIE_PAGE_MASK (~(PIE_PAGE - 1ULL))

static inline bool pie_add_ovf(uint64_t a, uint64_t b, uint64_t *out)
{
    if (a > UINT64_MAX - b)
        return true;
    *out = a + b;
    return false;
}

static inline bool pie_overlap(uint64_t a0, uint64_t a1,
                               uint64_t b0, uint64_t b1)
{
    return a0 < b1 && b0 < a1;
}

/* The PT_LOAD whose file bytes fully contain [va, va + len). */
static int pie_find_load(const elf64_phdr_t *phdrs, uint16_t phnum,
                         uint64_t va, uint64_t len,
                         const elf64_phdr_t **out_ph, uint64_t *out_off)
{
    uint64_t end;
    if (pie_add_ovf(va, len, &end))
        return -ENOEXEC;
    for (uint16_t i = 0; i < phnum; i++) {
        const elf64_phdr_t *ph = &phdrs[i];
        uint64_t seg_end;
        if (ph->p_type != PT_LOAD || ph->p_filesz == 0)
            continue;
        if (pie_add_ovf(ph->p_vaddr, ph->p_filesz, &seg_end))
            continue;
        if (va >= ph->p_vaddr && end <= seg_end) {
            if (out_ph)
                *out_ph = ph;
            if (out_off)
                *out_off = ph->p_offset + (va - ph->p_vaddr);
            return 0;
        }
    }
    return -ENOEXEC;
}

/* True when [va, va + 8) lies inside one writable, non-executable PT_LOAD. */
static bool pie_target_in_rw_nx(const elf64_phdr_t *phdrs, uint16_t phnum,
                                uint64_t va, uint64_t end)
{
    for (uint16_t i = 0; i < phnum; i++) {
        const elf64_phdr_t *ph = &phdrs[i];
        if (ph->p_type != PT_LOAD)
            continue;
        if (!(ph->p_flags & PF_W) || (ph->p_flags & PF_X))
            continue;
        if (va >= ph->p_vaddr && end <= ph->p_vaddr + ph->p_memsz)
            return true;
    }
    return false;
}

/* True when a PT_GNU_RELRO segment lies within the mapped page extent of one
 * writable, non-executable PT_LOAD.  LLD pads PT_GNU_RELRO p_memsz up to the
 * 4 KiB page boundary of its backing RW PT_LOAD so mprotect covers the tail. */
static bool pie_relro_in_rw_nx(const elf64_phdr_t *phdrs, uint16_t phnum,
                               uint64_t va, uint64_t filesz, uint64_t memsz)
{
    uint64_t file_end = 0, mem_end = 0;
    if (pie_add_ovf(va, filesz, &file_end) ||
        pie_add_ovf(va, memsz, &mem_end))
        return false;
    for (uint16_t i = 0; i < phnum; i++) {
        const elf64_phdr_t *ph = &phdrs[i];
        if (ph->p_type != PT_LOAD)
            continue;
        if (!(ph->p_flags & PF_W) || (ph->p_flags & PF_X))
            continue;
        uint64_t load_end = ph->p_vaddr + ph->p_memsz;
        uint64_t page_end = (load_end + 0xFFFULL) & ~0xFFFULL;
        if (page_end < load_end)
            continue;
        if (va >= ph->p_vaddr && file_end <= load_end && mem_end <= page_end)
            return true;
    }
    return false;
}

/* ── phase 1: PT_LOAD geometry and special headers ─────────────────── */

struct pie_layout {
    const elf64_phdr_t *dyn_ph;
    const elf64_phdr_t *interp_ph;
    const elf64_phdr_t *relro_ph;
    uint64_t max_page_end;
};

static int pie_check_load(const struct elf_pie_policy *pol,
                          const elf64_ehdr_t *ehdr, const elf64_phdr_t *phdrs,
                          uint16_t idx, uint64_t file_size,
                          uint64_t ph_table_end, uint32_t *page_count,
                          bool *base_zero, bool *entry_ok,
                          uint64_t *max_page_end)
{
    const elf64_phdr_t *ph = &phdrs[idx];
    if (ph->p_memsz == 0 || ph->p_filesz > ph->p_memsz)
        return -ENOEXEC;
    if ((ph->p_flags & (PF_W | PF_X)) == (PF_W | PF_X))
        return -ENOEXEC;
    if (pol->strict_load_flags &&
        ((ph->p_flags & ~(PF_R | PF_W | PF_X)) || !(ph->p_flags & PF_R)))
        return -ENOEXEC;
    if ((ph->p_offset & (PIE_PAGE - 1)) != (ph->p_vaddr & (PIE_PAGE - 1)))
        return -ENOEXEC;
    if (ph->p_align > 1) {
        if (ph->p_align > pol->max_align || (ph->p_align & (ph->p_align - 1)) ||
            ((ph->p_vaddr ^ ph->p_offset) & (ph->p_align - 1)))
            return -ENOEXEC;
    }

    uint64_t fend, vend, phi;
    if (pie_add_ovf(ph->p_offset, ph->p_filesz, &fend) || fend > file_size ||
        pie_add_ovf(ph->p_vaddr, ph->p_memsz, &vend) ||
        pie_add_ovf(vend, PIE_PAGE - 1, &phi))
        return -ENOEXEC;
    phi &= PIE_PAGE_MASK;
    if (phi > pol->link_end)
        return -ENOEXEC;
    uint64_t plo = ph->p_vaddr & PIE_PAGE_MASK;

    for (uint16_t k = 0; k < idx; k++) {
        const elf64_phdr_t *prev = &phdrs[k];
        if (prev->p_type != PT_LOAD)
            continue;
        uint64_t prev_hi = (prev->p_vaddr + prev->p_memsz + PIE_PAGE - 1) &
                           PIE_PAGE_MASK;
        if (pie_overlap(plo, phi, prev->p_vaddr & PIE_PAGE_MASK, prev_hi))
            return -ENOEXEC;
    }

    uint64_t pages = (phi - plo) / PIE_PAGE;
    if (pages > pol->max_pages - *page_count)
        return -ENOEXEC;
    *page_count += (uint32_t)pages;
    if (phi > *max_page_end)
        *max_page_end = phi;

    if (ph->p_vaddr == 0 && ph->p_offset == 0 && !(ph->p_flags & PF_W) &&
        (ph->p_flags & PF_R) && ph->p_filesz >= ph_table_end)
        *base_zero = true;
    if ((ph->p_flags & PF_X) && ph->p_filesz >= pol->entry_bytes &&
        ehdr->e_entry >= ph->p_vaddr &&
        ehdr->e_entry - ph->p_vaddr <= ph->p_filesz - pol->entry_bytes)
        *entry_ok = true;
    return 0;
}

static int pie_scan_phdrs(const struct elf_pie_policy *pol,
                          const elf64_ehdr_t *ehdr, const elf64_phdr_t *phdrs,
                          uint64_t file_size, bool allow_interp,
                          struct pie_layout *lay)
{
    uint64_t ph_table_sz = (uint64_t)ehdr->e_phnum * sizeof(elf64_phdr_t);
    uint64_t ph_table_end;
    if (pie_add_ovf(ehdr->e_phoff, ph_table_sz, &ph_table_end) ||
        ph_table_end > file_size)
        return -ENOEXEC;

    const elf64_phdr_t *pt_phdr = NULL;
    const elf64_phdr_t *tls_ph = NULL;
    uint32_t loads = 0, page_count = 0;
    bool base_zero = false, entry_ok = false;

    for (uint16_t i = 0; i < ehdr->e_phnum; i++) {
        const elf64_phdr_t *ph = &phdrs[i];
        switch (ph->p_type) {
        case PT_INTERP: {
            uint64_t iend;
            if (!allow_interp || lay->interp_ph || ph->p_filesz < 2 ||
                ph->p_filesz > pol->interp_path_max ||
                ph->p_filesz != ph->p_memsz ||
                pie_add_ovf(ph->p_offset, ph->p_filesz, &iend) ||
                iend > file_size)
                return -ENOEXEC;
            lay->interp_ph = ph;
            break;
        }

        case PT_GNU_RELRO:
            if (lay->relro_ph)
                return -ENOEXEC;
            lay->relro_ph = ph;
            break;
        case PT_TLS:
            if (tls_ph)
                return -ENOEXEC;
            tls_ph = ph;
            break;
        case PT_GNU_STACK:
            if (ph->p_flags & PF_X)
                return -ENOEXEC;
            break;
        case PT_PHDR:
            if (pt_phdr)
                return -ENOEXEC;
            pt_phdr = ph;
            break;
        case PT_DYNAMIC:
            if (lay->dyn_ph)
                return -ENOEXEC;
            lay->dyn_ph = ph;
            break;
        case PT_LOAD:
            if (loads >= ELF_PIE_MAX_LOADS)
                return -ENOEXEC;
            if (pie_check_load(pol, ehdr, phdrs, i, file_size, ph_table_end,
                               &page_count, &base_zero, &entry_ok,
                               &lay->max_page_end))
                return -ENOEXEC;
            loads++;
            break;
        default:
            break;
        }
    }

    if (loads == 0 || !entry_ok || !lay->dyn_ph)
        return -ENOEXEC;
    if (pol->require_base_zero_load && !base_zero)
        return -ENOEXEC;
    if (pt_phdr &&
        (pt_phdr->p_offset != ehdr->e_phoff ||
         pt_phdr->p_vaddr != ehdr->e_phoff ||
         pt_phdr->p_filesz != ph_table_sz || pt_phdr->p_memsz != ph_table_sz))
        return -ENOEXEC;
    if (tls_ph) {
        /* Static PIEs honor pol->reject_tls; dynamic PIEs (PT_INTERP) hand
         * PT_TLS off to /lib/ld.so after basic structural validation. */
        if (!lay->interp_ph) {
            if (pol->reject_tls)
                return -ENOEXEC;
        } else {
            if (tls_ph->p_filesz > tls_ph->p_memsz)
                return -ENOEXEC;
            if (tls_ph->p_align > 1 &&
                (tls_ph->p_align & (tls_ph->p_align - 1)) != 0)
                return -ENOEXEC;
        }
    }
    if (lay->relro_ph) {
        /* Static-PIE has no ld.so to apply RELRO mprotect; reject. */
        if (!lay->interp_ph)
            return -ENOEXEC;
        if (lay->relro_ph->p_memsz == 0 ||
            lay->relro_ph->p_filesz > lay->relro_ph->p_memsz ||
            !pie_relro_in_rw_nx(phdrs, ehdr->e_phnum,
                                lay->relro_ph->p_vaddr,
                                lay->relro_ph->p_filesz,
                                lay->relro_ph->p_memsz))
            return -ENOEXEC;
    }
    return 0;
}

/* ── phase 2: PT_DYNAMIC tag whitelist ─────────────────────────────── */

#define DYN_FLAGS          (1ULL << 0)
#define DYN_FLAGS_1        (1ULL << 1)
#define DYN_RELA           (1ULL << 2)
#define DYN_RELASZ         (1ULL << 3)
#define DYN_RELAENT        (1ULL << 4)
#define DYN_RELACOUNT      (1ULL << 5)
#define DYN_STRTAB         (1ULL << 6)
#define DYN_STRSZ          (1ULL << 7)
#define DYN_SYMTAB         (1ULL << 8)
#define DYN_SYMENT         (1ULL << 9)
#define DYN_HASH           (1ULL << 10)
#define DYN_GNU_HASH       (1ULL << 11)
#define DYN_DEBUG          (1ULL << 12)
#define DYN_JMPREL         (1ULL << 13)
#define DYN_PLTRELSZ       (1ULL << 14)
#define DYN_PLTGOT         (1ULL << 15)
#define DYN_PLTREL         (1ULL << 16)
#define DYN_RPATH          (1ULL << 17)
#define DYN_RUNPATH        (1ULL << 18)
#define DYN_INIT           (1ULL << 19)
#define DYN_FINI           (1ULL << 20)
#define DYN_INIT_ARRAY     (1ULL << 21)
#define DYN_INIT_ARRAYSZ   (1ULL << 22)
#define DYN_FINI_ARRAY     (1ULL << 23)
#define DYN_FINI_ARRAYSZ   (1ULL << 24)
#define DYN_PREINIT_ARRAY  (1ULL << 25)
#define DYN_PREINIT_ARRAYSZ (1ULL << 26)
#define DYN_SYMBOLIC       (1ULL << 27)
#define DYN_VERSYM         (1ULL << 28)
#define DYN_VERDEF         (1ULL << 29)
#define DYN_VERDEFNUM      (1ULL << 30)
#define DYN_VERNEED        (1ULL << 31)
#define DYN_VERNEEDNUM     (1ULL << 32)

#define DYN_INTERP_ONLY_MASK (DYN_JMPREL | DYN_PLTRELSZ | DYN_PLTGOT |      \
                              DYN_PLTREL | DYN_RPATH | DYN_RUNPATH |         \
                              DYN_INIT | DYN_FINI | DYN_INIT_ARRAY |         \
                              DYN_INIT_ARRAYSZ | DYN_FINI_ARRAY |            \
                              DYN_FINI_ARRAYSZ | DYN_PREINIT_ARRAY |         \
                              DYN_PREINIT_ARRAYSZ | DYN_SYMBOLIC |           \
                              DYN_VERSYM | DYN_VERDEF | DYN_VERDEFNUM |      \
                              DYN_VERNEED | DYN_VERNEEDNUM)

struct pie_dyn {
    uint64_t seen;
    uint32_t needed;
    uint64_t rela_va, rela_sz, rela_ent, rela_count;
    uint64_t strtab_va, strsz, symtab_va, syment, hash_va, gnu_hash_va;
    uint64_t jmprel_va, pltrelsz, pltgot_va;
};

/* One tag.  Returns 0, or -ENOEXEC for a tag/value this loader does not
 * implement.  Pointer-valued tags may appear at most once. */
static int pie_dyn_tag(struct pie_dyn *d, bool interp_dyn, int64_t tag,
                       uint64_t val)
{
    uint64_t bit = 0;
    uint64_t *slot = NULL;

    switch (tag) {
    case DT_FLAGS: {
        uint64_t allow = interp_dyn
            ? (uint64_t)(DF_BIND_NOW | DF_SYMBOLIC | DF_ORIGIN | DF_STATIC_TLS)
            : (uint64_t)DF_BIND_NOW;
        if (val & ~allow)
            return -ENOEXEC;
        bit = DYN_FLAGS;
        break;
    }
    case DT_FLAGS_1: {
        /* DF_1_PIE is mandatory; DF_1_NOW/DF_1_ORIGIN ride along on dynamic links. */
        uint64_t allow = interp_dyn
            ? (uint64_t)(DF_1_PIE | DF_1_NOW | DF_1_ORIGIN)
            : (uint64_t)(DF_1_PIE | DF_1_NOW);
        if (!(val & DF_1_PIE) || (val & ~allow))
            return -ENOEXEC;
        bit = DYN_FLAGS_1;
        break;
    }
    case DT_RELA:            bit = DYN_RELA;            slot = &d->rela_va;    break;
    case DT_RELASZ:          bit = DYN_RELASZ;          slot = &d->rela_sz;    break;
    case DT_RELAENT:         bit = DYN_RELAENT;         slot = &d->rela_ent;   break;
    case DT_RELACOUNT:       bit = DYN_RELACOUNT;       slot = &d->rela_count; break;
    case DT_STRTAB:          bit = DYN_STRTAB;          slot = &d->strtab_va;  break;
    case DT_STRSZ:           bit = DYN_STRSZ;           slot = &d->strsz;      break;
    case DT_SYMTAB:          bit = DYN_SYMTAB;          slot = &d->symtab_va;  break;
    case DT_SYMENT:          bit = DYN_SYMENT;          slot = &d->syment;     break;
    case DT_HASH:            bit = DYN_HASH;            slot = &d->hash_va;    break;
    case DT_GNU_HASH:        bit = DYN_GNU_HASH;        slot = &d->gnu_hash_va; break;
    case DT_RPATH:           bit = DYN_RPATH;                                  break;
    case DT_RUNPATH:         bit = DYN_RUNPATH;                                break;
    case DT_INIT:            bit = DYN_INIT;                                   break;
    case DT_FINI:            bit = DYN_FINI;                                   break;
    case DT_INIT_ARRAY:      bit = DYN_INIT_ARRAY;                             break;
    case DT_INIT_ARRAYSZ:    bit = DYN_INIT_ARRAYSZ;                           break;
    case DT_FINI_ARRAY:      bit = DYN_FINI_ARRAY;                             break;
    case DT_FINI_ARRAYSZ:    bit = DYN_FINI_ARRAYSZ;                           break;
    case DT_PREINIT_ARRAY:   bit = DYN_PREINIT_ARRAY;                          break;
    case DT_PREINIT_ARRAYSZ: bit = DYN_PREINIT_ARRAYSZ;                        break;
    case DT_SYMBOLIC:        bit = DYN_SYMBOLIC;                               break;
    case DT_VERSYM:          bit = DYN_VERSYM;                                 break;
    case DT_VERDEF:          bit = DYN_VERDEF;                                 break;
    case DT_VERDEFNUM:       bit = DYN_VERDEFNUM;                              break;
    case DT_VERNEED:         bit = DYN_VERNEED;                                break;
    case DT_VERNEEDNUM:      bit = DYN_VERNEEDNUM;                             break;
    case DT_DEBUG:
        if (val != 0)
            return -ENOEXEC;
        bit = DYN_DEBUG;
        break;
    case DT_NEEDED:
        /* Dependency names belong to ld.so: interpreter mains only. */
        if (!interp_dyn || d->needed >= ELF_PIE_MAX_NEEDED)
            return -ENOEXEC;
        d->needed++;
        return 0;
    case DT_JMPREL:          bit = DYN_JMPREL;          slot = &d->jmprel_va;  break;
    case DT_PLTRELSZ:        bit = DYN_PLTRELSZ;        slot = &d->pltrelsz;   break;
    case DT_PLTGOT:          bit = DYN_PLTGOT;          slot = &d->pltgot_va;  break;
    case DT_PLTREL:
        if (val != DT_RELA)
            return -ENOEXEC;
        bit = DYN_PLTREL;
        break;
    default:
        return -ENOEXEC;
    }
    if ((bit & DYN_INTERP_ONLY_MASK) && !interp_dyn)
        return -ENOEXEC;
    if (d->seen & bit)
        return -ENOEXEC;
    d->seen |= bit;
    if (slot)
        *slot = val;
    return 0;
}

static int pie_scan_dynamic(const elf64_phdr_t *dyn_ph, uint64_t dyn_off,
                            bool interp_dyn, elf_pie_read_fn read, void *ctx,
                            struct pie_dyn *d)
{
    uint64_t n_dyn = dyn_ph->p_filesz / sizeof(elf64_dyn_t);
    bool seen_null = false;

    for (uint64_t base = 0; base < n_dyn && !seen_null; base += 2) {
        elf64_dyn_t chunk[2];
        uint64_t cnt = n_dyn - base > 2 ? 2 : n_dyn - base;
        if (read(ctx, dyn_off + base * sizeof(elf64_dyn_t), chunk,
                 cnt * sizeof(elf64_dyn_t)))
            return -ENOEXEC;
        for (uint64_t j = 0; j < cnt; j++) {
            if (chunk[j].d_tag == DT_NULL) {
                seen_null = true;
                break;
            }
            if (pie_dyn_tag(d, interp_dyn, chunk[j].d_tag, chunk[j].d_val))
                return -ENOEXEC;
        }
    }
    return (seen_null && (d->seen & DYN_FLAGS_1)) ? 0 : -ENOEXEC;
}

/* ── phase 3: relocation table ─────────────────────────────────────── */

struct pie_rela_ctx {
    const struct elf_pie_policy *pol;
    const elf64_phdr_t *phdrs;
    uint16_t phnum;
    bool interp_dyn;
    const struct pie_dyn *dyn;
    uint64_t dyn_lo, dyn_hi, rela_lo, rela_hi, page_end;
    uint64_t guard_lo[3], guard_hi[3];
    unsigned n_guard;
    bool symbolic;
};

static int pie_check_record(struct pie_rela_ctx *rc, const elf64_rela_t *rel,
                            uint64_t idx)
{
    const struct elf_pie_policy *pol = rc->pol;
    uint32_t rtype = ELF64_R_TYPE(rel->r_info);
    uint32_t rsym = ELF64_R_SYM(rel->r_info);
    bool prefix = (rc->dyn->seen & DYN_RELACOUNT) &&
                  idx < rc->dyn->rela_count;
    bool is_glob_or_jmp = (rtype == pol->r_glob_dat ||
                           rtype == pol->r_jump_slot);
    bool is_abs64 = (rtype == pol->r_abs64);
    bool is_copy = (pol->r_copy != 0 && rtype == pol->r_copy);
    bool is_irelative = (pol->r_irelative != 0 && rtype == pol->r_irelative);
    bool is_tls_dtpmod = (pol->r_tls_dtpmod64 != 0 && rtype == pol->r_tls_dtpmod64);
    bool is_tls_dtpoff = (pol->r_tls_dtpoff64 != 0 && rtype == pol->r_tls_dtpoff64);
    bool is_tls_tpoff  = (pol->r_tls_tpoff64  != 0 && rtype == pol->r_tls_tpoff64);
    bool is_tls_desc   = (pol->r_tls_desc     != 0 && rtype == pol->r_tls_desc);

    if (rtype == 0 && pol->allow_reloc_none)
        return (rsym == 0 && !prefix) ? 0 : -ENOEXEC;

    uint64_t target_len = 8ULL;
    bool need_align8 = true;
    bool check_addend_range = false;

    if (rc->interp_dyn && is_glob_or_jmp) {
        if (rsym == 0 || rel->r_addend != 0)
            return -ENOEXEC;
        rc->symbolic = true;
    } else if (rc->interp_dyn && is_abs64) {
        /* ld.so writes S + A (any signed addend allowed). */
        if (rsym == 0)
            return -ENOEXEC;
        rc->symbolic = true;
    } else if (rc->interp_dyn && is_copy) {
        /* ld.so copies st_size bytes into [r_offset, +st_size); globals may be
         * 1/2/4-byte aligned so do not require 8-byte alignment here. */
        if (rsym == 0 || rel->r_addend != 0)
            return -ENOEXEC;
        rc->symbolic = true;
        target_len = 1ULL;
        need_align8 = false;
    } else if (rc->interp_dyn && is_irelative) {
        /* Resolver VA is image-relative in r_addend; ld.so verifies PF_X. */
        if (rsym != 0)
            return -ENOEXEC;
        check_addend_range = true;
    } else if (rc->interp_dyn && is_tls_dtpmod) {
        if (rel->r_addend != 0)
            return -ENOEXEC;
        if (rsym != 0)
            rc->symbolic = true;
    } else if (rc->interp_dyn && (is_tls_dtpoff || is_tls_tpoff)) {
        if (rsym != 0)
            rc->symbolic = true;
    } else if (rc->interp_dyn && is_tls_desc) {
        if (rsym != 0)
            rc->symbolic = true;
        target_len = 16ULL;
    } else if (rtype == pol->r_relative && rsym == 0) {
        check_addend_range = true;
    } else {
        return -ENOEXEC;
    }
    /* RELACOUNT prefix (glibc do-rel.h): the first N are RELATIVE. */
    if (rc->interp_dyn && prefix && rtype != pol->r_relative)
        return -ENOEXEC;

    uint64_t tend;
    if ((need_align8 && (rel->r_offset & 7ULL)) ||
        pie_add_ovf(rel->r_offset, target_len, &tend))
        return -ENOEXEC;
    if (check_addend_range &&
        (rel->r_addend < 0 || (uint64_t)rel->r_addend > rc->page_end))
        return -ENOEXEC;
    if (pie_overlap(rel->r_offset, tend, rc->dyn_lo, rc->dyn_hi) ||
        pie_overlap(rel->r_offset, tend, rc->rela_lo, rc->rela_hi))
        return -ENOEXEC;
    for (unsigned g = 0; g < rc->n_guard; g++)
        if (pie_overlap(rel->r_offset, tend, rc->guard_lo[g], rc->guard_hi[g]))
            return -ENOEXEC;
    if (!pie_target_in_rw_nx(rc->phdrs, rc->phnum, rel->r_offset, tend))
        return -ENOEXEC;
    return 0;
}

/* The write-guard intervals: metadata the loader still reads after the
 * kernel applied RELATIVE records. */
static int pie_add_guards(struct pie_rela_ctx *rc)
{
    const struct pie_dyn *d = rc->dyn;
    if (!rc->interp_dyn)
        return 0;
    if ((d->seen & (DYN_JMPREL | DYN_PLTRELSZ)) ==
            (DYN_JMPREL | DYN_PLTRELSZ) && d->pltrelsz > 0) {
        if (pie_add_ovf(d->jmprel_va, d->pltrelsz, &rc->guard_hi[rc->n_guard]))
            return -ENOEXEC;
        rc->guard_lo[rc->n_guard++] = d->jmprel_va;
    }
    if ((d->seen & (DYN_STRTAB | DYN_STRSZ)) == (DYN_STRTAB | DYN_STRSZ) &&
        d->strsz > 0) {
        if (pie_add_ovf(d->strtab_va, d->strsz, &rc->guard_hi[rc->n_guard]))
            return -ENOEXEC;
        rc->guard_lo[rc->n_guard++] = d->strtab_va;
    }
    if (d->seen & DYN_PLTGOT) {
        if (pie_add_ovf(d->pltgot_va, 24, &rc->guard_hi[rc->n_guard]))
            return -ENOEXEC;
        rc->guard_lo[rc->n_guard++] = d->pltgot_va;
    }
    return 0;
}

static int pie_walk_rela(struct pie_rela_ctx *rc, uint64_t n_rela,
                         uint64_t rela_off, elf_pie_read_fn read,
                         elf_pie_rela_sink_fn sink, void *ctx)
{
    elf64_rela_t *buf = kmalloc(ELF_PIE_RELA_CHUNK * sizeof(*buf));
    if (!buf)
        return -ENOMEM;
    int rc_out = 0;

    for (uint64_t first = 0; first < n_rela && !rc_out;
         first += ELF_PIE_RELA_CHUNK) {
        uint64_t cnt = n_rela - first > ELF_PIE_RELA_CHUNK
                           ? ELF_PIE_RELA_CHUNK : n_rela - first;
        if (read(ctx, rela_off + first * sizeof(*buf), buf,
                 cnt * sizeof(*buf))) {
            rc_out = -ENOEXEC;
            break;
        }
        for (uint64_t j = 0; j < cnt && !rc_out; j++)
            rc_out = pie_check_record(rc, &buf[j], first + j);
        if (!rc_out && sink)
            rc_out = sink(ctx, (uint32_t)first, buf, (uint32_t)cnt,
                          (uint32_t)n_rela);
    }
    kfree(buf);
    return rc_out;
}

static int pie_check_rela(const struct elf_pie_policy *pol,
                          const elf64_ehdr_t *ehdr, const elf64_phdr_t *phdrs,
                          const struct pie_layout *lay,
                          const struct pie_dyn *d, bool interp_dyn,
                          elf_pie_read_fn read, elf_pie_rela_sink_fn sink,
                          void *ctx, struct elf_pie_info *out,
                          bool *symbolic)
{
    const uint64_t all = DYN_RELA | DYN_RELASZ | DYN_RELAENT;
    uint64_t have = d->seen & all;
    if (have != 0 && have != all)
        return -ENOEXEC;
    if (have == 0)
        return (d->seen & DYN_RELACOUNT) ? -ENOEXEC : 0;
    if (d->rela_ent != sizeof(elf64_rela_t) ||
        (d->rela_sz % sizeof(elf64_rela_t)) != 0)
        return -ENOEXEC;

    uint64_t n_rela = d->rela_sz / sizeof(elf64_rela_t);
    if (n_rela > ELF_PIE_MAX_RELA)
        return -ENOEXEC;
    if (d->seen & DYN_RELACOUNT) {
        /* Prefix semantics with an interpreter, exact count otherwise. */
        if (interp_dyn ? d->rela_count > n_rela : d->rela_count != n_rela)
            return -ENOEXEC;
    }
    if (n_rela == 0)
        return 0;

    struct pie_rela_ctx rc = {
        .pol = pol, .phdrs = phdrs, .phnum = ehdr->e_phnum,
        .interp_dyn = interp_dyn, .dyn = d,
        .dyn_lo = lay->dyn_ph->p_vaddr,
        .dyn_hi = lay->dyn_ph->p_vaddr + lay->dyn_ph->p_filesz,
        .rela_lo = d->rela_va, .page_end = lay->max_page_end,
    };
    uint64_t rela_off = 0;
    if ((d->rela_va & 7ULL) || pie_add_ovf(d->rela_va, d->rela_sz, &rc.rela_hi) ||
        pie_overlap(rc.rela_lo, rc.rela_hi, rc.dyn_lo, rc.dyn_hi) ||
        pie_find_load(phdrs, ehdr->e_phnum, d->rela_va, d->rela_sz, NULL,
                      &rela_off) ||
        pie_add_guards(&rc))
        return -ENOEXEC;

    int err = pie_walk_rela(&rc, n_rela, rela_off, read, sink, ctx);
    if (err)
        return err;
    *symbolic = rc.symbolic;
    out->rela_file_off = rela_off;
    out->rela_count = (uint32_t)n_rela;
    return 0;
}

/* ── phase 4: SYMTAB/HASH position rule ────────────────────────────── */

static int pie_gnu_hash_in_ro(const elf64_phdr_t *phdrs, uint16_t phnum,
                              uint64_t gnu_hash_va, elf_pie_read_fn read,
                              void *ctx, uint64_t *out_nsyms)
{
    if (gnu_hash_va == 0 || (gnu_hash_va & 7ULL) != 0)
        return -ENOEXEC;

    const elf64_phdr_t *cov = NULL;
    uint64_t hdr_off = 0;
    uint32_t hdr[4];
    if (pie_find_load(phdrs, phnum, gnu_hash_va, sizeof(hdr), &cov, &hdr_off) ||
        (cov->p_flags & PF_W) || read(ctx, hdr_off, hdr, sizeof(hdr)))
        return -ENOEXEC;

    uint64_t nbuckets = hdr[0];
    uint64_t symoffset = hdr[1];
    uint64_t bloom_size = hdr[2];
    uint32_t bloom_shift = hdr[3];
    if (nbuckets == 0 || nbuckets > ELF_PIE_MAX_RELA ||
        symoffset == 0 || symoffset > ELF_PIE_MAX_RELA ||
        bloom_size == 0 || bloom_size > ELF_PIE_MAX_RELA ||
        (bloom_size & (bloom_size - 1ULL)) != 0 || bloom_shift >= 64U)
        return -ENOEXEC;

    uint64_t bloom_bytes = bloom_size * 8ULL;
    uint64_t buckets_bytes = nbuckets * 4ULL;
    uint64_t prefix_sz = 16ULL + bloom_bytes + buckets_bytes;
    uint64_t prefix_end = 0;
    if (pie_add_ovf(gnu_hash_va, prefix_sz, &prefix_end))
        return -ENOEXEC;

    uint64_t base_off = 0;
    if (pie_find_load(phdrs, phnum, gnu_hash_va, prefix_sz, &cov, &base_off) ||
        (cov->p_flags & PF_W))
        return -ENOEXEC;

    uint64_t buckets_off = base_off + 16ULL + bloom_bytes;
    uint64_t max_sym = 0;
    uint32_t buf[64];
    for (uint64_t done = 0; done < nbuckets; ) {
        uint64_t cnt = nbuckets - done;
        if (cnt > 64ULL)
            cnt = 64ULL;
        if (read(ctx, buckets_off + done * 4ULL, buf, cnt * 4ULL))
            return -ENOEXEC;
        for (uint64_t i = 0; i < cnt; i++) {
            uint64_t b = buf[i];
            if (b == 0)
                continue;
            if (b < symoffset || b >= ELF_PIE_MAX_RELA)
                return -ENOEXEC;
            if (b > max_sym)
                max_sym = b;
        }
        done += cnt;
    }

    if (max_sym == 0) {
        *out_nsyms = symoffset;
        return 0;
    }

    uint64_t chain_rel = (max_sym - symoffset) * 4ULL;
    uint64_t chain_start_sz = 0;
    if (pie_add_ovf(prefix_sz, chain_rel, &chain_start_sz))
        return -ENOEXEC;

    uint64_t seg_off_in_load = gnu_hash_va - cov->p_vaddr;
    if (seg_off_in_load + chain_start_sz >= cov->p_filesz)
        return -ENOEXEC;

    uint64_t rem_bytes = cov->p_filesz - (seg_off_in_load + chain_start_sz);
    uint64_t max_walk = rem_bytes / 4ULL;
    uint64_t cap_walk = ELF_PIE_MAX_RELA - max_sym;
    if (max_walk > cap_walk)
        max_walk = cap_walk;
    if (max_walk == 0)
        return -ENOEXEC;

    uint64_t chain_off = base_off + chain_start_sz;
    bool found_end = false;
    uint64_t walked = 0;
    while (walked < max_walk && !found_end) {
        uint64_t cnt = max_walk - walked;
        if (cnt > 64ULL)
            cnt = 64ULL;
        if (read(ctx, chain_off + walked * 4ULL, buf, cnt * 4ULL))
            return -ENOEXEC;
        for (uint64_t i = 0; i < cnt; i++) {
            if (buf[i] & 1U) {
                walked += i;
                found_end = true;
                break;
            }
        }
        if (!found_end)
            walked += cnt;
    }
    if (!found_end)
        return -ENOEXEC;

    uint64_t gnu_nsyms = max_sym + walked + 1ULL;
    uint64_t total_sz = prefix_sz + (gnu_nsyms - symoffset) * 4ULL;
    if (pie_find_load(phdrs, phnum, gnu_hash_va, total_sz, &cov, NULL) ||
        (cov->p_flags & PF_W))
        return -ENOEXEC;

    *out_nsyms = gnu_nsyms;
    return 0;
}

/* The kernel writes RELATIVE targets before ld.so runs, so the tables
 * ld.so will read must live in readable non-writable PT_LOADs.  The hash
 * extent comes from DT_HASH and/or DT_GNU_HASH. */
static int pie_tables_in_ro(const elf64_phdr_t *phdrs, uint16_t phnum,
                            const struct pie_dyn *d, elf_pie_read_fn read,
                            void *ctx)
{
    if (!(d->seen & DYN_SYMTAB) || d->symtab_va == 0 || d->syment != 24)
        return -ENOEXEC;
    if (!(d->seen & (DYN_HASH | DYN_GNU_HASH)))
        return -ENOEXEC;

    uint64_t nsyms = 0;
    const elf64_phdr_t *cov = NULL;

    if (d->seen & DYN_HASH) {
        if (d->hash_va == 0)
            return -ENOEXEC;
        uint64_t hash_off = 0;
        uint32_t hh[2];
        if (pie_find_load(phdrs, phnum, d->hash_va, sizeof(hh), NULL,
                          &hash_off) ||
            read(ctx, hash_off, hh, sizeof(hh)))
            return -ENOEXEC;

        uint64_t nbucket = hh[0], nchain = hh[1];
        if (nbucket == 0 || nchain == 0 || nbucket > ELF_PIE_MAX_RELA ||
            nchain > ELF_PIE_MAX_RELA)
            return -ENOEXEC;
        uint64_t hash_sz = (2ULL + nbucket + nchain) * 4ULL;
        if (pie_find_load(phdrs, phnum, d->hash_va, hash_sz, &cov, NULL) ||
            (cov->p_flags & PF_W))
            return -ENOEXEC;
        nsyms = nchain;
    }

    if (d->seen & DYN_GNU_HASH) {
        uint64_t gnu_nsyms = 0;
        if (pie_gnu_hash_in_ro(phdrs, phnum, d->gnu_hash_va, read, ctx,
                               &gnu_nsyms))
            return -ENOEXEC;
        if (gnu_nsyms > nsyms)
            nsyms = gnu_nsyms;
    }

    if (nsyms == 0)
        return -ENOEXEC;
    uint64_t symtab_sz = nsyms * d->syment;
    if (pie_find_load(phdrs, phnum, d->symtab_va, symtab_sz, &cov, NULL) ||
        (cov->p_flags & PF_W))
        return -ENOEXEC;
    return 0;
}

/* ── entry point ───────────────────────────────────────────────────── */

static int pie_check_header(const struct elf_pie_policy *pol,
                            const elf64_ehdr_t *ehdr)
{
    if (ehdr->e_ident[EI_MAG0] != ELFMAG0 ||
        ehdr->e_ident[EI_MAG1] != ELFMAG1 ||
        ehdr->e_ident[EI_MAG2] != ELFMAG2 ||
        ehdr->e_ident[EI_MAG3] != ELFMAG3 ||
        ehdr->e_ident[EI_CLASS] != ELFCLASS64 ||
        ehdr->e_ident[EI_DATA] != ELFDATA2LSB ||
        ehdr->e_machine != pol->machine || ehdr->e_type != ET_DYN)
        return -ENOEXEC;
    if (ehdr->e_ehsize != sizeof(elf64_ehdr_t) ||
        ehdr->e_phentsize != sizeof(elf64_phdr_t) || ehdr->e_phnum == 0 ||
        ehdr->e_phnum > pol->max_phnum ||
        ehdr->e_phoff < sizeof(elf64_ehdr_t) || (ehdr->e_phoff & 7ULL))
        return -ENOEXEC;
    return 0;
}

/* PT_DYNAMIC must be a well-formed table inside one RW/NX file-backed
 * PT_LOAD at the matching file offset.  Returns its file offset in *off. */
static int pie_check_dyn_segment(const struct elf_pie_policy *pol,
                                 const elf64_phdr_t *phdrs, uint16_t phnum,
                                 const elf64_phdr_t *dyn, uint64_t file_size,
                                 uint64_t *off)
{
    const elf64_phdr_t *seg = NULL;
    uint64_t n_dyn = dyn->p_filesz / sizeof(elf64_dyn_t);
    uint64_t dend;

    if ((dyn->p_vaddr & 7ULL) || (dyn->p_offset & 7ULL) ||
        dyn->p_filesz != dyn->p_memsz || dyn->p_filesz < sizeof(elf64_dyn_t) ||
        (dyn->p_filesz % sizeof(elf64_dyn_t)) || n_dyn > pol->max_dyn ||
        pie_add_ovf(dyn->p_offset, dyn->p_filesz, &dend) || dend > file_size)
        return -ENOEXEC;
    if (pie_find_load(phdrs, phnum, dyn->p_vaddr, dyn->p_filesz, &seg, off) ||
        *off != dyn->p_offset || !(seg->p_flags & PF_W) ||
        (seg->p_flags & PF_X))
        return -ENOEXEC;
    return 0;
}

int elf_pie_validate(const struct elf_pie_policy *pol,
                     const elf64_ehdr_t *ehdr, const elf64_phdr_t *phdrs,
                     uint64_t file_size, bool allow_interp,
                     elf_pie_read_fn read, elf_pie_rela_sink_fn sink,
                     void *ctx, struct elf_pie_info *out)
{
    if (!pol || !ehdr || !phdrs || !read || !out)
        return -ENOEXEC;
    memset(out, 0, sizeof(*out));

    struct pie_layout lay = { 0 };
    struct pie_dyn dyn = { 0 };
    uint64_t dyn_off = 0;
    bool symbolic = false;

    if (pie_check_header(pol, ehdr) ||
        pie_scan_phdrs(pol, ehdr, phdrs, file_size, allow_interp, &lay) ||
        pie_check_dyn_segment(pol, phdrs, ehdr->e_phnum, lay.dyn_ph,
                              file_size, &dyn_off))
        return -ENOEXEC;

    const bool interp_dyn = lay.interp_ph != NULL;
    int rc = pie_scan_dynamic(lay.dyn_ph, dyn_off, interp_dyn, read, ctx, &dyn);
    if (rc)
        return rc;
    rc = pie_check_rela(pol, ehdr, phdrs, &lay, &dyn, interp_dyn, read, sink,
                        ctx, out, &symbolic);
    if (rc)
        return rc;

    if (interp_dyn &&
        (dyn.needed > 0 || symbolic ||
         ((dyn.seen & (DYN_JMPREL | DYN_PLTRELSZ)) ==
              (DYN_JMPREL | DYN_PLTRELSZ) && dyn.pltrelsz > 0))) {
        rc = pie_tables_in_ro(phdrs, ehdr->e_phnum, &dyn, read, ctx);
        if (rc)
            return rc;
    }

    out->image_page_end = lay.max_page_end;
    out->has_interp = interp_dyn;
    if (interp_dyn) {
        out->interp_offset = lay.interp_ph->p_offset;
        out->interp_filesz = lay.interp_ph->p_filesz;
    }
    if (lay.relro_ph != NULL) {
        out->has_relro = true;
        out->relro_vaddr = lay.relro_ph->p_vaddr;
        out->relro_memsz = lay.relro_ph->p_memsz;
    }
    return 0;
}
