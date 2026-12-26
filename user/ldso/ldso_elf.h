/*
 * ldso_elf.h — freestanding ELF64 declarations for the OS01 dynamic
 * linker (/lib/ld.so).
 *
 * The kernel's kernel/include/fs/elf.h mirrors the structural part of
 * this file (same packed layouts, same tag values); the two exist
 * side by side because ld.so must not include kernel headers.  User
 * fixtures under user/systest/fixtures/ keep their own self-contained
 * copies — the constants here that they duplicate are owned by this
 * header from T2 on.
 */

#ifndef OS01_LDSO_ELF_H
#define OS01_LDSO_ELF_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ── basic ELF64 structures ─────────────────────────────────── */

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} elf64_phdr_t;

typedef struct {
    int64_t  d_tag;
    uint64_t d_val;
} elf64_dyn_t;

typedef struct {
    uint64_t r_offset;
    uint64_t r_info;
    int64_t  r_addend;
} elf64_rela_t;

typedef struct {
    uint32_t st_name;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
    uint64_t st_value;
    uint64_t st_size;
} elf64_sym_t;

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} elf64_ehdr_t;

/* ── program headers ────────────────────────────────────────── */

#define ET_DYN    3U

#define PT_LOAD   1U
#define PT_DYNAMIC 2U
#define PT_INTERP 3U
#define PT_PHDR   6U
#define PT_TLS    7U
#define PT_GNU_RELRO 0x6474e552U

#define PF_X 1U
#define PF_W 2U
#define PF_R 4U

/* ── dynamic tags ───────────────────────────────────────────── */

#define DT_NULL      0
#define DT_NEEDED    1
#define DT_PLTRELSZ  2
#define DT_PLTGOT    3
#define DT_HASH      4
#define DT_STRTAB    5
#define DT_SYMTAB    6
#define DT_RELA      7
#define DT_RELASZ    8
#define DT_RELAENT   9
#define DT_STRSZ     10
#define DT_SYMENT          11
#define DT_INIT            12
#define DT_FINI            13
#define DT_SONAME          14
#define DT_RPATH           15
#define DT_SYMBOLIC        16
#define DT_PLTREL          20
#define DT_DEBUG           21
#define DT_JMPREL          23
#define DT_INIT_ARRAY      25
#define DT_FINI_ARRAY      26
#define DT_INIT_ARRAYSZ    27
#define DT_FINI_ARRAYSZ    28
#define DT_RUNPATH         29
#define DT_FLAGS           30
#define DT_PREINIT_ARRAY   32
#define DT_PREINIT_ARRAYSZ 33
#define DT_GNU_HASH        0x6ffffef5LL
#define DT_VERSYM          0x6ffffff0LL
#define DT_RELACOUNT       0x6ffffff9LL
#define DT_FLAGS_1         0x6ffffffbLL
#define DT_VERDEF          0x6ffffffcLL
#define DT_VERDEFNUM       0x6ffffffdLL
#define DT_VERNEED         0x6ffffffeLL
#define DT_VERNEEDNUM      0x6fffffffLL

#define DF_ORIGIN   0x00000001U
#define DF_SYMBOLIC 0x00000002U
#define DF_BIND_NOW   0x00000008U
#define DF_STATIC_TLS 0x00000010U

/* ── relocations (x86_64 & aarch64) ─────────────────────────── */

#define R_X86_64_NONE       0U
#define R_X86_64_64         1U
#define R_X86_64_COPY       5U
#define R_X86_64_GLOB_DAT   6U
#define R_X86_64_JUMP_SLOT  7U
#define R_X86_64_RELATIVE   8U
#define R_X86_64_DTPMOD64   16U
#define R_X86_64_DTPOFF64   17U
#define R_X86_64_TPOFF64    18U
#define R_X86_64_IRELATIVE  37U

#define R_AARCH64_NONE      0U
#define R_AARCH64_ABS64     257U
#define R_AARCH64_COPY      1024U
#define R_AARCH64_GLOB_DAT  1025U
#define R_AARCH64_JUMP_SLOT 1026U
#define R_AARCH64_RELATIVE  1027U
#define R_AARCH64_TLS_DTPMOD64 1028U
#define R_AARCH64_TLS_DTPREL64 1029U
#define R_AARCH64_TLS_TPREL64  1030U
#define R_AARCH64_TLSDESC      1031U
#define R_AARCH64_IRELATIVE    1032U

#if defined(__aarch64__)
#define LDSO_R_NONE      R_AARCH64_NONE
#define LDSO_R_ABS64     R_AARCH64_ABS64
#define LDSO_R_COPY      R_AARCH64_COPY
#define LDSO_R_GLOB_DAT  R_AARCH64_GLOB_DAT
#define LDSO_R_JUMP_SLOT R_AARCH64_JUMP_SLOT
#define LDSO_R_RELATIVE  R_AARCH64_RELATIVE
#define LDSO_R_TLS_DTPMOD64 R_AARCH64_TLS_DTPMOD64
#define LDSO_R_TLS_DTPOFF64 R_AARCH64_TLS_DTPREL64
#define LDSO_R_TLS_TPOFF64  R_AARCH64_TLS_TPREL64
#define LDSO_R_TLS_DESC     R_AARCH64_TLSDESC
#define LDSO_R_IRELATIVE    R_AARCH64_IRELATIVE
#else
#define LDSO_R_NONE      R_X86_64_NONE
#define LDSO_R_ABS64     R_X86_64_64
#define LDSO_R_COPY      R_X86_64_COPY
#define LDSO_R_GLOB_DAT  R_X86_64_GLOB_DAT
#define LDSO_R_JUMP_SLOT R_X86_64_JUMP_SLOT
#define LDSO_R_RELATIVE  R_X86_64_RELATIVE
#define LDSO_R_TLS_DTPMOD64 R_X86_64_DTPMOD64
#define LDSO_R_TLS_DTPOFF64 R_X86_64_DTPOFF64
#define LDSO_R_TLS_TPOFF64  R_X86_64_TPOFF64
#define LDSO_R_TLS_DESC     0U
#define LDSO_R_IRELATIVE    R_X86_64_IRELATIVE
#endif

#define ELF64_R_SYM(info)  ((uint32_t)((info) >> 32))
#define ELF64_R_TYPE(info) ((uint32_t)((info) & 0xffffffffU))

/* ── symbol table ───────────────────────────────────────────── */

#define STB_LOCAL   0U
#define STB_GLOBAL  1U
#define STB_WEAK    2U
#define ELF64_ST_BIND(info) ((uint32_t)((info) >> 4))

#define STV_DEFAULT   0U
#define STV_INTERNAL  1U
#define STV_HIDDEN    2U
#define STV_PROTECTED 3U
#define ELF64_ST_VISIBILITY(other) ((uint32_t)((other) & 0x3U))

#define SHN_UNDEF 0U
#define SHN_ABS   0xfff1U

/* ── machine / class ────────────────────────────────────────── */

#define EM_X86_64  0x3eU
#define EM_AARCH64 183U
#if defined(__aarch64__)
#define LDSO_EM_MACHINE EM_AARCH64
#else
#define LDSO_EM_MACHINE EM_X86_64
#endif
#define ELFCLASS64 2U
#define ELFDATA2LSB 1U

/* ── auxv (kernel/include/sys/auxv.h values) ────────────────── */

#define AT_PHDR     3UL
#define AT_PHENT    4UL
#define AT_PHNUM    5UL
#define AT_BASE     7UL
#define AT_ENTRY    9UL
#define AT_PAGESZ   6UL
#define AT_SECURE   23UL
#define AT_EXECFN   31UL
#define AT_NULL     0UL

/* ── the T1 interpreter handshake ────────────────────────────────
 * The interpreter signs the alignment pad after AT_NULL with this
 * fixed pair before jumping to the main entry; the T1 main-image
 * fixture (user/systest/fixtures/interp_probe.c) requires it to
 * prove control really passed through /lib/ld.so.  Both sides keep
 * verbatim copies — the values are owned jointly by the two images. */
#define OS01_INTERP_TAG    0x4F5331UL
#define OS01_INTERP_MAGIC  0x4C44534FUL

#endif /* OS01_LDSO_ELF_H */
