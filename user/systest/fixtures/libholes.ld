/* libholes.ld — deterministic layout for the page-hole fixture.
 *
 * Explicit PHDRS make three separate PT_LOADs; the location-counter
 * jumps between them belong to NO segment, so the page in each jump
 * is a genuine unmapped hole (lld's default grouping keeps successive
 * segments contiguous — the review round pinned that
 * -z separate-loadable-segments alone does NOT create holes).
 * p_offset ≡ p_vaddr (mod 4096) is lld's invariant for separate
 * PT_LOADs with max-page-size=4096; DT_HASH stays in the R segment
 * (the loader's position rule).
 */
PHDRS {
    ro   PT_LOAD FLAGS(4); /* R  */
    text PT_LOAD FLAGS(5); /* RX */
    data PT_LOAD FLAGS(6); /* RW */
    /* With PHDRS present lld emits ONLY the declared headers — an
     * undeclared .dynamic produces a shared object with NO PT_DYNAMIC
     * program header (3 phdrs total), which the loader's shape
     * validation rejects before anything else. */
    dyn  PT_DYNAMIC;
}
SECTIONS {
    . = 0x10000;
    .hash    : { *(.hash) } :ro
    .dynsym  : { *(.dynsym) } :ro
    .dynstr  : { *(.dynstr) } :ro
    .rela.dyn : { *(.rela.dyn) *(.rela.*) } :ro
    .dynamic : { *(.dynamic) } :ro :dyn
    . = ALIGN(0x1000);
    . += 0x1000;                    /* ← the page hole */
    .text    : ALIGN(0x1000) { *(.text*) *(.plt*) } :text
    . = ALIGN(0x1000);
    . += 0x1000;                    /* ← second hole before data */
    /* .got MUST live in the WRITABLE segment: the loader applies
     * GLOB_DAT/JUMP_SLOT records in place, and its relocation-target
     * rule (like the kernel's) requires the target inside a writable
     * PT_LOAD — a read-only .got makes the load fail with exit 98. */
    .data    : ALIGN(0x1000) { *(.data*) *(.got) *(.got.plt) } :data
    .bss     : ALIGN(0x1000) { *(.bss*) *(COMMON) } :data
    /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) *(.gnu_property*) }
}
