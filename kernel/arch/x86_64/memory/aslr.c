#include <arch/x86_64/aslr.h>
#include <arch/x86_64/user_layout.h>
#include <memory/aslr.h>

_Static_assert(X86_USER_MMAP_RND_BASE >= X86_USER_STACK_END,
               "x86_64 ASLR mmap base must sit above user stack");
_Static_assert(X86_USER_MMAP_RND_END < X86_USER_MMAP_MAX_ADDR,
               "x86_64 ASLR window must stay below canonical mmap ceiling");
_Static_assert(X86_USER_MMAP_MAX_ADDR <= X86_USER_ADDR_LIMIT &&
               (X86_USER_MMAP_MAX_ADDR & 0xFFFULL) == 0 &&
               X86_USER_ADDR_LIMIT < 0x0000800000000000ULL,
               "x86_64 mmap ceiling / addr_limit invalid");
_Static_assert(X86_USER_PIE_MAX_END <= X86_USER_HEAP_LIMIT,
               "x86_64 PIE max runtime end must not exceed heap limit");
_Static_assert(X86_USER_STACK_RND_BASE >= X86_USER_STACK_BASE &&
               X86_USER_STACK_RND_END + 0x10000ULL <= X86_USER_MMAP_RND_BASE,
               "x86_64 ASLR stack window invalid");
_Static_assert((X86_USER_INTERP_BIAS_BASE & 0xFFFULL) == 0 &&
               X86_USER_INTERP_BIAS_END > X86_USER_INTERP_BIAS_BASE,
               "x86_64 interpreter bias window invalid");
_Static_assert(X86_USER_STACK_RND_END +
                   (uint64_t)X86_USER_STACK_SIZE <=
               X86_USER_INTERP_BIAS_BASE,
               "x86_64 interpreter window must clear the stack window");
_Static_assert(X86_USER_INTERP_BIAS_BASE >= X86_USER_HEAP_LIMIT,
               "x86_64 interpreter window must be outside the heap range");
_Static_assert(X86_USER_INTERP_BIAS_END + X86_USER_PIE_LINK_END <=
               X86_USER_MMAP_RND_BASE,
               "x86_64 interpreter window must stay below the mmap window");

uint64_t x86_aslr_derive_mmap_base(uint64_t raw_entropy)
{
    return aslr_derive_mmap_base(raw_entropy);
}

int x86_aslr_init_mmap_base(mm_t *mm)
{
    return aslr_init_mmap_base(mm);
}

int x86_aslr_get_pie_bias(uint64_t *out_bias)
{
    return aslr_get_pie_bias(out_bias);
}

int x86_aslr_get_interp_bias(uint64_t *out_bias)
{
    return aslr_get_bias_window(out_bias,
                                X86_USER_INTERP_BIAS_BASE,
                                X86_USER_INTERP_BIAS_BITS);
}

uint64_t x86_aslr_derive_stack_base(uint64_t raw_entropy)
{
    return aslr_derive_stack_base(raw_entropy);
}

int x86_aslr_init_stack_base(mm_t *mm)
{
    return aslr_init_stack_base(mm);
}
