#ifndef _KERNEL_MEMORY_USER_STACK_BUILD_H
#define _KERNEL_MEMORY_USER_STACK_BUILD_H

/*
 * Architecture-neutral SysV initial user-stack builder.
 *
 * Layout, high to low address:
 *
 *   argv strings, envp strings | AT_RANDOM payload (16 B, aligned) |
 *   AT_PLATFORM payload | zero gap | auxv pairs ... AT_PLATFORM,
 *   AT_RANDOM, AT_NULL | envp[] NULL | argv[] NULL | argc   <- sp
 *
 * The envp terminator is strictly adjacent to the first auxv pair, the
 * zero gap (alignment pad + trailing_zero_words) sits above AT_NULL and
 * sp is 16-byte aligned.  Every destination byte goes through the
 * caller's bounded writer, so the builder never forms a pointer into
 * the user stack.  The same routine, called with write == NULL, is the
 * capacity check: it computes the frame without touching memory.
 */

#include <stddef.h>
#include <stdint.h>

/* argc + envc cap (shared by every exec path). */
#define USER_STACK_MAX_ARGS 128

struct user_stack_auxv {
    uint64_t type;
    uint64_t value;
};

struct user_stack_spec {
    uint64_t top;                  /* frame ends below this address */
    uint64_t floor;                /* frame may not reach below this */
    const char *const *argv;       /* NULL-terminated, may be NULL */
    const char *const *envp;
    const char *platform;          /* optional AT_PLATFORM payload */
    size_t platform_size;          /* bytes incl. NUL; 0 = no AT_PLATFORM */
    const uint8_t *random;         /* 16 bytes; may be NULL when write == NULL */
    const struct user_stack_auxv *auxv;   /* ports' pairs, kept in order */
    unsigned auxv_count;
    unsigned trailing_zero_words;  /* 0..2 zero words after AT_NULL */
};

struct user_stack_frame {
    uint64_t sp;
    uint64_t argv_ptr;             /* &argv[0] */
    uint64_t envp_ptr;             /* &envp[0] */
    int argc;
    int envc;
};

typedef int (*user_stack_write_fn)(void *ctx, uint64_t dst, const void *src,
                                   size_t len);

/* Counts both vectors; -E2BIG past USER_STACK_MAX_ARGS combined. */
int user_stack_args_count(const char *const *argv, const char *const *envp,
                          int *argc, int *envc);

/* Per-string (MAX_ARG_STRLEN) and combined (MAX_ARG_TOTAL) byte caps.
 * -E2BIG on violation, -EFAULT on a NULL element inside the counts. */
int user_stack_check_args(const char *const *argv, const char *const *envp,
                          int argc, int envc);

/* Builds (or, with write == NULL, sizes) the frame.  Returns 0,
 * -E2BIG (does not fit above spec->floor or caps exceeded), -EINVAL
 * (bad spec) or the writer's error.  *out is published only on success. */
int user_stack_build(const struct user_stack_spec *spec,
                     user_stack_write_fn write, void *ctx,
                     struct user_stack_frame *out);

#endif /* _KERNEL_MEMORY_USER_STACK_BUILD_H */
