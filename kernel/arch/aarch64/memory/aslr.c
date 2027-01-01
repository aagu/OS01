/* AArch64 ASLR layout contract checks (implementation is arch-neutral). */
#include <arch/aarch64/user_layout.h>
#include <stdint.h>

_Static_assert(AARCH64_USER_MMAP_RND_BASE >= AARCH64_USER_MMAP_FLOOR,
               "aarch64 ASLR mmap base must sit at or above USER_VM_MMAP_BASE");
_Static_assert(AARCH64_USER_MMAP_RND_END < AARCH64_USER_LIMIT,
               "aarch64 ASLR mmap window must stay below AARCH64_USER_LIMIT");
_Static_assert(AARCH64_USER_STACK_RND_BASE >= AARCH64_USER_STACK_BASE &&
               AARCH64_USER_STACK_RND_END +
               (uint64_t)AARCH64_PRODUCT_STACK_PAGES * UINT64_C(4096) <=
               AARCH64_USER_MMAP_FLOOR,
               "aarch64 ASLR stack window must stay below USER_VM_MMAP_BASE");
_Static_assert(AARCH64_USER_PIE_MAX_END <= AARCH64_USER_STACK_GUARD,
               "aarch64 PIE max runtime end must not exceed heap limit");
_Static_assert((AARCH64_USER_INTERP_BIAS_BASE & 0xFFFULL) == 0 &&
               AARCH64_USER_INTERP_BIAS_END > AARCH64_USER_INTERP_BIAS_BASE,
               "aarch64 interpreter bias window invalid");
_Static_assert(AARCH64_USER_STACK_RND_END +
               (uint64_t)AARCH64_PRODUCT_STACK_PAGES * 4096ULL <=
               AARCH64_USER_INTERP_BIAS_BASE,
               "aarch64 interpreter window must clear the stack window");
_Static_assert(AARCH64_USER_INTERP_BIAS_END + AARCH64_USER_PIE_LINK_END <=
               AARCH64_USER_MMAP_FLOOR,
               "aarch64 interpreter window must stay below mmap floor");
