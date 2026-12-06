#include <memory/user_stack_build.h>
#include <memory/uaccess.h>
#include <errno.h>
#include <string.h>
#include <sys/auxv.h>

int user_stack_args_count(const char *const *argv, const char *const *envp,
                          int *argc, int *envc)
{
    int ac = 0, ec = 0;
    while (argv != NULL && argv[ac] != NULL)
        ac++;
    while (envp != NULL && envp[ec] != NULL)
        ec++;
    if (ac + ec > USER_STACK_MAX_ARGS)
        return -E2BIG;
    *argc = ac;
    *envc = ec;
    return 0;
}

int user_stack_check_args(const char *const *argv, const char *const *envp,
                          int argc, int envc)
{
    size_t total = 0;

    for (int v = 0; v < 2; v++) {
        const char *const *vec = v ? envp : argv;
        int n = v ? envc : argc;
        for (int i = 0; i < n; i++) {
            if (!vec || !vec[i])
                return -EFAULT;
            size_t len = strlen(vec[i]) + 1;
            if (len > MAX_ARG_STRLEN || len > (size_t)MAX_ARG_TOTAL - total)
                return -E2BIG;
            total += len;
        }
    }
    return 0;
}

static int put(user_stack_write_fn write, void *ctx, uint64_t dst,
               const void *src, size_t len)
{
    return write ? write(ctx, dst, src, len) : 0;
}

static int put_word(user_stack_write_fn write, void *ctx, uint64_t dst,
                    uint64_t value)
{
    return put(write, ctx, dst, &value, sizeof(value));
}

/* Writes the strings of one vector, descending from *cursor. */
static int put_strings(user_stack_write_fn write, void *ctx,
                       const char *const *vec, int n, uint64_t *cursor)
{
    for (int i = 0; i < n; i++) {
        size_t len = strlen(vec[i]) + 1;
        *cursor -= len;
        int rc = put(write, ctx, *cursor, vec[i], len);
        if (rc)
            return rc;
    }
    return 0;
}

/* Writes one pointer vector; the string addresses repeat the descending
 * order used by put_strings, so no address table is kept. */
static int put_vector(user_stack_write_fn write, void *ctx,
                      const char *const *vec, int n, uint64_t *str_cursor,
                      uint64_t slot)
{
    for (int i = 0; i < n; i++) {
        *str_cursor -= strlen(vec[i]) + 1;
        int rc = put_word(write, ctx, slot + (uint64_t)i * 8, *str_cursor);
        if (rc)
            return rc;
    }
    return put_word(write, ctx, slot + (uint64_t)n * 8, 0);
}

static int put_auxv(const struct user_stack_spec *s, user_stack_write_fn write,
                    void *ctx, uint64_t at, uint64_t random_addr,
                    uint64_t platform_addr)
{
    int rc = 0;
    for (unsigned i = 0; i < s->auxv_count && !rc; i++, at += 16) {
        rc = put_word(write, ctx, at, s->auxv[i].type);
        if (!rc)
            rc = put_word(write, ctx, at + 8, s->auxv[i].value);
    }
    if (!rc && s->platform_size) {
        rc = put_word(write, ctx, at, AT_PLATFORM);
        if (!rc)
            rc = put_word(write, ctx, at + 8, platform_addr);
        at += 16;
    }
    if (!rc)
        rc = put_word(write, ctx, at, AT_RANDOM);
    if (!rc)
        rc = put_word(write, ctx, at + 8, random_addr);
    if (!rc)
        rc = put_word(write, ctx, at + 16, AT_NULL);
    if (!rc)
        rc = put_word(write, ctx, at + 24, 0);
    return rc;
}

int user_stack_build(const struct user_stack_spec *s,
                     user_stack_write_fn write, void *ctx,
                     struct user_stack_frame *out)
{
    static const uint8_t zeros[32];
    int argc, envc;

    if (!s || !out || s->trailing_zero_words > 2 ||
        (s->platform_size && !s->platform) || (write && !s->random))
        return -EINVAL;
    int rc = user_stack_args_count(s->argv, s->envp, &argc, &envc);
    if (!rc)
        rc = user_stack_check_args(s->argv, s->envp, argc, envc);
    if (rc)
        return rc;

    /* Size pass: every quantity below is fixed by the inputs, so the
     * capacity verdict exists before the first byte is written. */
    uint64_t str_bytes = 0;
    for (int v = 0; v < 2; v++)
        for (int i = 0; i < (v ? envc : argc); i++)
            str_bytes += strlen((v ? s->envp : s->argv)[i]) + 1;

    uint64_t cur = (s->top - str_bytes) & ~15ULL;
    uint64_t random_addr = (cur - 16) & ~15ULL;
    cur = random_addr - s->platform_size;
    uint64_t platform_addr = cur;
    uint64_t pairs = (uint64_t)s->auxv_count + (s->platform_size ? 1 : 0) + 2;
    uint64_t aux_bytes = pairs * 16;
    uint64_t meta = ((uint64_t)argc + envc + 3) * 8;
    uint64_t zero_words = (uint64_t)s->trailing_zero_words * 8;
    uint64_t pad = (cur - zero_words - aux_bytes - meta) & 15ULL;
    uint64_t gap = pad + zero_words;
    uint64_t auxv_at = cur - gap - aux_bytes;
    uint64_t envp_at = auxv_at - ((uint64_t)envc + 1) * 8;
    uint64_t argv_at = envp_at - ((uint64_t)argc + 1) * 8;
    uint64_t sp = argv_at - 8;

    if (s->top < str_bytes + 16 || sp > s->top || sp < s->floor)
        return -E2BIG;
    if (!write) {
        out->sp = sp;
        out->argv_ptr = argv_at;
        out->envp_ptr = envp_at;
        out->argc = argc;
        out->envc = envc;
        return 0;
    }

    uint64_t strs = s->top;
    rc = put_strings(write, ctx, s->argv, argc, &strs);
    if (!rc)
        rc = put_strings(write, ctx, s->envp, envc, &strs);
    if (!rc)
        rc = put(write, ctx, random_addr, s->random, 16);
    if (!rc && s->platform_size)
        rc = put(write, ctx, platform_addr, s->platform, s->platform_size);
    if (!rc && gap)
        rc = put(write, ctx, cur - gap, zeros, gap);
    if (!rc)
        rc = put_auxv(s, write, ctx, auxv_at, random_addr, platform_addr);
    if (!rc) {
        strs = s->top;
        rc = put_vector(write, ctx, s->argv, argc, &strs, argv_at);
        if (!rc)
            rc = put_vector(write, ctx, s->envp, envc, &strs, envp_at);
    }
    if (!rc)
        rc = put_word(write, ctx, sp, (uint64_t)argc);
    if (rc)
        return rc;

    out->sp = sp;
    out->argv_ptr = argv_at;
    out->envp_ptr = envp_at;
    out->argc = argc;
    out->envc = envc;
    return 0;
}
