/* Private compatibility header for vendored musl 1.2.5 TRE regex engine.
 * Lives in libc/regex/ and is NEVER installed into sysroot/usr/include/. */
#ifndef _OS01_MUSL_TRE_COMPAT_H
#define _OS01_MUSL_TRE_COMPAT_H 1

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Wide character / codepoint types private to TRE. */
typedef int32_t tre_char_t;
typedef uint32_t tre_cint_t;
typedef unsigned int tre_ctype_t;

#define TRE_CHAR_MAX 0x10ffff

/* Strict RFC 3629 UTF-8 decoder matching musl's mbtowc() return contract:
 *   - s == NULL          -> 0 (stateless encoding)
 *   - n == 0             -> -1 (incomplete)
 *   - *s == '\0'         -> *pwc = 0, return 0
 *   - valid 1..4B UTF-8  -> *pwc = codepoint, return length (1..4)
 *   - invalid / overlong / surrogate / >0x10FFFF / truncated -> -1
 *
 * NOTE: regcomp.c passes n = (size_t)-1 for NUL-terminated patterns.
 * Never check `n < 4` before inspecting the lead byte and each continuation
 * byte: a NUL byte (0x00) fails `(b & 0xC0) == 0x80` and halts safely. */
static inline int os01_tre_mbtowc(tre_char_t *pwc, const char *s, size_t n)
{
    if (!s)
        return 0;
    if (n == 0)
        return -1;

    unsigned char b0 = (unsigned char)s[0];
    if (b0 == 0) {
        if (pwc)
            *pwc = 0;
        return 0;
    }
    if (b0 < 0x80) {
        if (pwc)
            *pwc = (tre_char_t)b0;
        return 1;
    }
    if (b0 < 0xC2)
        return -1; /* continuation byte or overlong 2-byte lead (0xC0, 0xC1) */

    if (b0 < 0xE0) {
        if (n < 2)
            return -1;
        unsigned char b1 = (unsigned char)s[1];
        if ((b1 & 0xC0) != 0x80)
            return -1;
        uint32_t cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(b1 & 0x3F);
        if (pwc)
            *pwc = (tre_char_t)cp;
        return 2;
    }
    if (b0 < 0xF0) {
        if (n < 3)
            return -1;
        unsigned char b1 = (unsigned char)s[1];
        if ((b1 & 0xC0) != 0x80)
            return -1;
        unsigned char b2 = (unsigned char)s[2];
        if ((b2 & 0xC0) != 0x80)
            return -1;
        uint32_t cp = ((uint32_t)(b0 & 0x0F) << 12) |
                      ((uint32_t)(b1 & 0x3F) << 6) |
                      (uint32_t)(b2 & 0x3F);
        if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))
            return -1; /* overlong or UTF-16 surrogate */
        if (pwc)
            *pwc = (tre_char_t)cp;
        return 3;
    }
    if (b0 <= 0xF4) {
        if (n < 4)
            return -1;
        unsigned char b1 = (unsigned char)s[1];
        if ((b1 & 0xC0) != 0x80)
            return -1;
        unsigned char b2 = (unsigned char)s[2];
        if ((b2 & 0xC0) != 0x80)
            return -1;
        unsigned char b3 = (unsigned char)s[3];
        if ((b3 & 0xC0) != 0x80)
            return -1;
        uint32_t cp = ((uint32_t)(b0 & 0x07) << 18) |
                      ((uint32_t)(b1 & 0x3F) << 12) |
                      ((uint32_t)(b2 & 0x3F) << 6) |
                      (uint32_t)(b3 & 0x3F);
        if (cp < 0x10000 || cp > 0x10FFFF)
            return -1; /* overlong or above Unicode max */
        if (pwc)
            *pwc = (tre_char_t)cp;
        return 4;
    }
    return -1;
}

#undef mbtowc
#define mbtowc os01_tre_mbtowc
#define tre_mbrtowc(pwc, s, n, ps) (os01_tre_mbtowc((pwc), (s), (n)))

/* ASCII / C.UTF-8 character classification and case folding. */
static inline int os01_tre_isalnum(tre_cint_t c)  { return c < 128 ? isalnum((int)c)  : 0; }
static inline int os01_tre_isalpha(tre_cint_t c)  { return c < 128 ? isalpha((int)c)  : 0; }
static inline int os01_tre_isblank(tre_cint_t c)  { return c < 128 ? isblank((int)c)  : 0; }
static inline int os01_tre_iscntrl(tre_cint_t c)  { return c < 128 ? iscntrl((int)c)  : 0; }
static inline int os01_tre_isdigit(tre_cint_t c)  { return c < 128 ? isdigit((int)c)  : 0; }
static inline int os01_tre_isgraph(tre_cint_t c)  { return c < 128 ? isgraph((int)c)  : 0; }
static inline int os01_tre_islower(tre_cint_t c)  { return c < 128 ? islower((int)c)  : 0; }
static inline int os01_tre_isprint(tre_cint_t c)  { return c < 128 ? isprint((int)c)  : 0; }
static inline int os01_tre_ispunct(tre_cint_t c)  { return c < 128 ? ispunct((int)c)  : 0; }
static inline int os01_tre_isspace(tre_cint_t c)  { return c < 128 ? isspace((int)c)  : 0; }
static inline int os01_tre_isupper(tre_cint_t c)  { return c < 128 ? isupper((int)c)  : 0; }
static inline int os01_tre_isxdigit(tre_cint_t c) { return c < 128 ? isxdigit((int)c) : 0; }

static inline tre_cint_t os01_tre_tolower(tre_cint_t c)
{
    return c < 128 ? (tre_cint_t)tolower((int)c) : c;
}

static inline tre_cint_t os01_tre_toupper(tre_cint_t c)
{
    return c < 128 ? (tre_cint_t)toupper((int)c) : c;
}

enum {
    OS01_WCTYPE_NONE   = 0,
    OS01_WCTYPE_ALNUM  = 1,
    OS01_WCTYPE_ALPHA  = 2,
    OS01_WCTYPE_BLANK  = 3,
    OS01_WCTYPE_CNTRL  = 4,
    OS01_WCTYPE_DIGIT  = 5,
    OS01_WCTYPE_GRAPH  = 6,
    OS01_WCTYPE_LOWER  = 7,
    OS01_WCTYPE_PRINT  = 8,
    OS01_WCTYPE_PUNCT  = 9,
    OS01_WCTYPE_SPACE  = 10,
    OS01_WCTYPE_UPPER  = 11,
    OS01_WCTYPE_XDIGIT = 12
};

static inline tre_ctype_t os01_tre_ctype(const char *name)
{
    if (!name) return OS01_WCTYPE_NONE;
    if (strcmp(name, "alnum")  == 0) return OS01_WCTYPE_ALNUM;
    if (strcmp(name, "alpha")  == 0) return OS01_WCTYPE_ALPHA;
    if (strcmp(name, "blank")  == 0) return OS01_WCTYPE_BLANK;
    if (strcmp(name, "cntrl")  == 0) return OS01_WCTYPE_CNTRL;
    if (strcmp(name, "digit")  == 0) return OS01_WCTYPE_DIGIT;
    if (strcmp(name, "graph")  == 0) return OS01_WCTYPE_GRAPH;
    if (strcmp(name, "lower")  == 0) return OS01_WCTYPE_LOWER;
    if (strcmp(name, "print")  == 0) return OS01_WCTYPE_PRINT;
    if (strcmp(name, "punct")  == 0) return OS01_WCTYPE_PUNCT;
    if (strcmp(name, "space")  == 0) return OS01_WCTYPE_SPACE;
    if (strcmp(name, "upper")  == 0) return OS01_WCTYPE_UPPER;
    if (strcmp(name, "xdigit") == 0) return OS01_WCTYPE_XDIGIT;
    return OS01_WCTYPE_NONE;
}

static inline int os01_tre_isctype(tre_cint_t c, tre_ctype_t cls)
{
    switch (cls) {
    case OS01_WCTYPE_ALNUM:  return os01_tre_isalnum(c);
    case OS01_WCTYPE_ALPHA:  return os01_tre_isalpha(c);
    case OS01_WCTYPE_BLANK:  return os01_tre_isblank(c);
    case OS01_WCTYPE_CNTRL:  return os01_tre_iscntrl(c);
    case OS01_WCTYPE_DIGIT:  return os01_tre_isdigit(c);
    case OS01_WCTYPE_GRAPH:  return os01_tre_isgraph(c);
    case OS01_WCTYPE_LOWER:  return os01_tre_islower(c);
    case OS01_WCTYPE_PRINT:  return os01_tre_isprint(c);
    case OS01_WCTYPE_PUNCT:  return os01_tre_ispunct(c);
    case OS01_WCTYPE_SPACE:  return os01_tre_isspace(c);
    case OS01_WCTYPE_UPPER:  return os01_tre_isupper(c);
    case OS01_WCTYPE_XDIGIT: return os01_tre_isxdigit(c);
    default:                 return 0;
    }
}

#define tre_isalnum  os01_tre_isalnum
#define tre_isalpha  os01_tre_isalpha
#define tre_isblank  os01_tre_isblank
#define tre_iscntrl  os01_tre_iscntrl
#define tre_isdigit  os01_tre_isdigit
#define tre_isgraph  os01_tre_isgraph
#define tre_islower  os01_tre_islower
#define tre_isprint  os01_tre_isprint
#define tre_ispunct  os01_tre_ispunct
#define tre_isspace  os01_tre_isspace
#define tre_isupper  os01_tre_isupper
#define tre_isxdigit os01_tre_isxdigit

#define tre_tolower  os01_tre_tolower
#define tre_toupper  os01_tre_toupper
#define tre_ctype    os01_tre_ctype
#define tre_isctype  os01_tre_isctype

#ifndef hidden
#define hidden __attribute__((visibility("hidden")))
#endif

#endif
