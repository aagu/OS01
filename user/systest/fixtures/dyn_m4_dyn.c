#include <stdint.h>

__thread uint64_t m4_dyn_tdata = 0xAABBCCDDEEFF0011ULL;
__thread uint64_t m4_dyn_tbss;
__thread uint64_t __attribute__((aligned(64))) m4_dyn_align64 = 0xDEADBEEF12345678ULL;

uint64_t m4_dyn_get_tdata(void) { return m4_dyn_tdata; }
void     m4_dyn_set_tdata(uint64_t v) { m4_dyn_tdata = v; }

uint64_t m4_dyn_get_tbss(void) { return m4_dyn_tbss; }
void     m4_dyn_set_tbss(uint64_t v) { m4_dyn_tbss = v; }

uintptr_t m4_dyn_align64_addr(void) { return (uintptr_t)&m4_dyn_align64; }
uint64_t  m4_dyn_get_align64(void) { return m4_dyn_align64; }
void      m4_dyn_set_align64(uint64_t v) { m4_dyn_align64 = v; }
