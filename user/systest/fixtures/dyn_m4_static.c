#include <stdint.h>

__thread uint64_t m4_static_tdata = 0x1122334455667788ULL;
__thread uint64_t m4_static_tbss;
__thread uint64_t __attribute__((aligned(64))) m4_static_align64 = 0xCAFEBABE00000042ULL;

uint64_t m4_static_get_tdata(void) { return m4_static_tdata; }
void     m4_static_set_tdata(uint64_t v) { m4_static_tdata = v; }

uint64_t m4_static_get_tbss(void) { return m4_static_tbss; }
void     m4_static_set_tbss(uint64_t v) { m4_static_tbss = v; }

uintptr_t m4_static_align64_addr(void) { return (uintptr_t)&m4_static_align64; }
uint64_t  m4_static_get_align64(void) { return m4_static_align64; }
void      m4_static_set_align64(uint64_t v) { m4_static_align64 = v; }
