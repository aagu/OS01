// holes_lib — the T3 page-hole fixture library (spec
// 2026-11-28-dyn-libc-x86 §dyn_hole 夹具).
//
// Built with the custom libholes.ld script so the link layout is
// deterministic: an R segment (dyn tables + GOT), then a FULL PAGE
// hole no PT_LOAD covers, then the RX text, then the RW data whose
// .bss crosses at least one page boundary (the anon-tail shape
// libc.so happens not to exercise).  holes_add reads holes_data so
// the library carries its own GLOB_DAT relocation — ld.so must apply
// it for the function to return the right value.
int holes_data = 0x5A5A;
long holes_bss[1024]; /* 8 KiB: crosses a page edge after the 8-byte data */

int holes_add(int x)
{
    holes_bss[0] = x; /* keep the BSS live */
    return x + holes_data;
}
