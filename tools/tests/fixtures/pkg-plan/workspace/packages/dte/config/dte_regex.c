/*
 * config/dte/dte_regex.c — Self-contained POSIX ERE/BRE regex engine for dte on OS01.
 *
 * Supports REG_EXTENDED, REG_ICASE, REG_NEWLINE, REG_NOSUB, REG_NOTBOL,
 * REG_NOTEOL, REG_STARTEND, capture groups, alternation, bounded/unbounded
 * quantifiers, bracket expressions with POSIX character classes, word
 * boundary assertions (\<, \>, \b, \B), shorthand classes (\d, \w, \s),
 * and backreferences (\1..\9).
 */

#include "regex.h"
#include <ctype.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define DTE_RE_MAX_GROUPS 32
#define DTE_RE_MAX_STEPS  2000000
#define DTE_RE_MAX_DEPTH  256
#define DTE_RE_INF        INT_MAX

typedef struct {
    uint8_t bits[32]; /* 256-bit ASCII/byte bitmap */
    bool negated;
} CharClass;

typedef enum {
    RE_EMPTY = 0,
    RE_LITERAL,
    RE_ANY,
    RE_CLASS,
    RE_BOL,
    RE_EOL,
    RE_WORDB_START, /* \< */
    RE_WORDB_END,   /* \> */
    RE_WORDB,       /* \b */
    RE_NOT_WORDB,   /* \B */
    RE_BACKREF,     /* \1..\9 */
    RE_SEQ,
    RE_ALT,
    RE_REPEAT,
    RE_GROUP,
} NodeKind;

typedef struct ReNode ReNode;

struct ReNode {
    NodeKind kind;
    union {
        unsigned char ch;
        CharClass *cc;
        int backref;
        struct {
            ReNode **items;
            size_t count;
            size_t cap;
        } list;
        struct {
            ReNode *child;
            int min;
            int max;
        } rep;
        struct {
            ReNode *child;
            int index; /* 1-based capture group index */
        } grp;
    } u;
};

typedef struct {
    ReNode *root;
    int cflags;
    int ngroups;
} ReProg;

typedef struct {
    const char *p;
    int cflags;
    int ngroups;
    int err;
    int depth;
} Parser;

static inline unsigned char fold_byte(unsigned char c, int cflags)
{
    if ((cflags & REG_ICASE) && c >= 'A' && c <= 'Z') {
        return (unsigned char)(c + ('a' - 'A'));
    }
    return c;
}

static inline bool is_word_byte(unsigned char c)
{
    return (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') ||
           c == '_';
}

static void cc_set(CharClass *cc, unsigned char c)
{
    cc->bits[c >> 3] |= (uint8_t)(1u << (c & 7));
}

static bool cc_test_raw(const CharClass *cc, unsigned char c)
{
    return (cc->bits[c >> 3] & (uint8_t)(1u << (c & 7))) != 0;
}

static bool cc_match(const CharClass *cc, unsigned char c, int cflags)
{
    bool hit = cc_test_raw(cc, c);
    if (!hit && (cflags & REG_ICASE)) {
        if (c >= 'A' && c <= 'Z') {
            hit = cc_test_raw(cc, (unsigned char)(c + ('a' - 'A')));
        } else if (c >= 'a' && c <= 'z') {
            hit = cc_test_raw(cc, (unsigned char)(c - ('a' - 'A')));
        }
    }
    if (cc->negated) {
        if ((cflags & REG_NEWLINE) && c == '\n') {
            return false;
        }
        return !hit;
    }
    return hit;
}

static void cc_add_range(CharClass *cc, unsigned char lo, unsigned char hi)
{
    for (unsigned int c = lo; c <= hi; c++) {
        cc_set(cc, (unsigned char)c);
    }
}

static bool cc_add_posix_class(CharClass *cc, const char *name, size_t len)
{
    for (int c = 0; c < 256; c++) {
        bool ok = false;
        if (len == 5 && memcmp(name, "alnum", 5) == 0) ok = isalnum(c) != 0;
        else if (len == 5 && memcmp(name, "alpha", 5) == 0) ok = isalpha(c) != 0;
        else if (len == 5 && memcmp(name, "blank", 5) == 0) ok = (c == ' ' || c == '\t');
        else if (len == 5 && memcmp(name, "cntrl", 5) == 0) ok = iscntrl(c) != 0;
        else if (len == 5 && memcmp(name, "digit", 5) == 0) ok = isdigit(c) != 0;
        else if (len == 5 && memcmp(name, "graph", 5) == 0) ok = isgraph(c) != 0;
        else if (len == 5 && memcmp(name, "lower", 5) == 0) ok = islower(c) != 0;
        else if (len == 5 && memcmp(name, "print", 5) == 0) ok = isprint(c) != 0;
        else if (len == 5 && memcmp(name, "punct", 5) == 0) ok = ispunct(c) != 0;
        else if (len == 5 && memcmp(name, "space", 5) == 0) ok = isspace(c) != 0;
        else if (len == 5 && memcmp(name, "upper", 5) == 0) ok = isupper(c) != 0;
        else if (len == 6 && memcmp(name, "xdigit", 6) == 0) ok = isxdigit(c) != 0;
        else return false;

        if (ok) {
            cc_set(cc, (unsigned char)c);
        }
    }
    return true;
}

static ReNode *node_new(NodeKind kind)
{
    ReNode *n = (ReNode *)calloc(1, sizeof(*n));
    if (n) {
        n->kind = kind;
    }
    return n;
}

static void node_free(ReNode *n)
{
    if (!n) {
        return;
    }
    switch (n->kind) {
    case RE_CLASS:
        free(n->u.cc);
        break;
    case RE_SEQ:
    case RE_ALT:
        for (size_t i = 0; i < n->u.list.count; i++) {
            node_free(n->u.list.items[i]);
        }
        free(n->u.list.items);
        break;
    case RE_REPEAT:
        node_free(n->u.rep.child);
        break;
    case RE_GROUP:
        node_free(n->u.grp.child);
        break;
    default:
        break;
    }
    free(n);
}

static bool list_push(ReNode *list, ReNode *item)
{
    if (!item) {
        return false;
    }
    if (list->u.list.count == list->u.list.cap) {
        size_t ncap = list->u.list.cap ? list->u.list.cap * 2 : 4;
        ReNode **nitems = (ReNode **)realloc(list->u.list.items, ncap * sizeof(*nitems));
        if (!nitems) {
            node_free(item);
            return false;
        }
        list->u.list.items = nitems;
        list->u.list.cap = ncap;
    }
    list->u.list.items[list->u.list.count++] = item;
    return true;
}

static ReNode *make_shorthand_class(char code)
{
    CharClass *cc = (CharClass *)calloc(1, sizeof(*cc));
    if (!cc) {
        return NULL;
    }
    bool neg = false;
    switch (code) {
    case 'D': neg = true; /* fallthrough */
    case 'd': cc_add_range(cc, '0', '9'); break;
    case 'W': neg = true; /* fallthrough */
    case 'w':
        cc_add_range(cc, 'a', 'z');
        cc_add_range(cc, 'A', 'Z');
        cc_add_range(cc, '0', '9');
        cc_set(cc, '_');
        break;
    case 'S': neg = true; /* fallthrough */
    case 's':
        cc_set(cc, ' ');
        cc_set(cc, '\t');
        cc_set(cc, '\n');
        cc_set(cc, '\r');
        cc_set(cc, '\f');
        cc_set(cc, '\v');
        break;
    default:
        free(cc);
        return NULL;
    }
    cc->negated = neg;
    ReNode *n = node_new(RE_CLASS);
    if (!n) {
        free(cc);
        return NULL;
    }
    n->u.cc = cc;
    return n;
}

static ReNode *parse_expr(Parser *ps);

static ReNode *parse_bracket(Parser *ps)
{
    /* Current char is '['; advance past it. */
    ps->p++;
    CharClass *cc = (CharClass *)calloc(1, sizeof(*cc));
    if (!cc) {
        ps->err = REG_ESPACE;
        return NULL;
    }
    if (*ps->p == '^') {
        cc->negated = true;
        ps->p++;
    }
    bool first = true;
    while (*ps->p != '\0') {
        if (*ps->p == ']' && !first) {
            ps->p++;
            ReNode *n = node_new(RE_CLASS);
            if (!n) {
                free(cc);
                ps->err = REG_ESPACE;
                return NULL;
            }
            n->u.cc = cc;
            return n;
        }
        first = false;

        /* POSIX character class [:name:] */
        if (ps->p[0] == '[' && ps->p[1] == ':') {
            const char *start = ps->p + 2;
            const char *end = start;
            while (*end && !(end[0] == ':' && end[1] == ']')) {
                end++;
            }
            if (end[0] != ':' || end[1] != ']') {
                free(cc);
                ps->err = REG_EBRACK;
                return NULL;
            }
            if (!cc_add_posix_class(cc, start, (size_t)(end - start))) {
                free(cc);
                ps->err = REG_ECTYPE;
                return NULL;
            }
            ps->p = end + 2;
            continue;
        }

        unsigned char lo = (unsigned char)*ps->p++;
        if (lo == '\\' && *ps->p != '\0') {
            if (*ps->p == 't') { lo = '\t'; ps->p++; }
            else if (*ps->p == 'n') { lo = '\n'; ps->p++; }
            else if (*ps->p == 'r') { lo = '\r'; ps->p++; }
            else if (*ps->p == 'f') { lo = '\f'; ps->p++; }
            else if (*ps->p == 'v') { lo = '\v'; ps->p++; }
            /* Otherwise in POSIX bracket expressions '\' is literal. */
        }

        if (ps->p[0] == '-' && ps->p[1] != '\0' && ps->p[1] != ']') {
            ps->p++; /* skip '-' */
            unsigned char hi = (unsigned char)*ps->p++;
            if (hi == '\\' && *ps->p != '\0') {
                if (*ps->p == 't') { hi = '\t'; ps->p++; }
                else if (*ps->p == 'n') { hi = '\n'; ps->p++; }
                else if (*ps->p == 'r') { hi = '\r'; ps->p++; }
                else if (*ps->p == 'f') { hi = '\f'; ps->p++; }
                else if (*ps->p == 'v') { hi = '\v'; ps->p++; }
            }
            if (lo > hi) {
                free(cc);
                ps->err = REG_ERANGE;
                return NULL;
            }
            cc_add_range(cc, lo, hi);
        } else {
            cc_set(cc, lo);
        }
    }

    free(cc);
    ps->err = REG_EBRACK;
    return NULL;
}

static bool parse_bound(Parser *ps, bool ere, int *out_min, int *out_max)
{
    /* Positioned right after '{' (ERE) or '\{' (BRE). */
    const char *p = ps->p;
    if (!isdigit((unsigned char)*p)) {
        ps->err = REG_BADBR;
        return false;
    }
    long minv = 0;
    while (isdigit((unsigned char)*p)) {
        minv = minv * 10 + (*p - '0');
        if (minv > 32767) {
            ps->err = REG_BADBR;
            return false;
        }
        p++;
    }
    long maxv = minv;
    if (*p == ',') {
        p++;
        if ((ere && *p == '}') || (!ere && p[0] == '\\' && p[1] == '}')) {
            maxv = DTE_RE_INF;
        } else if (isdigit((unsigned char)*p)) {
            maxv = 0;
            while (isdigit((unsigned char)*p)) {
                maxv = maxv * 10 + (*p - '0');
                if (maxv > 32767) {
                    ps->err = REG_BADBR;
                    return false;
                }
                p++;
            }
            if (maxv < minv) {
                ps->err = REG_BADBR;
                return false;
            }
        } else {
            ps->err = REG_BADBR;
            return false;
        }
    }
    if (ere) {
        if (*p != '}') {
            ps->err = REG_EBRACE;
            return false;
        }
        p++;
    } else {
        if (p[0] != '\\' || p[1] != '}') {
            ps->err = REG_EBRACE;
            return false;
        }
        p += 2;
    }
    ps->p = p;
    *out_min = (int)minv;
    *out_max = (int)maxv;
    return true;
}

static ReNode *parse_atom(Parser *ps)
{
    bool ere = (ps->cflags & REG_EXTENDED) != 0;
    char c = *ps->p;

    if (c == '\0') {
        return NULL;
    }
    if (c == '.') {
        ps->p++;
        ReNode *n = node_new(RE_ANY);
        if (!n) ps->err = REG_ESPACE;
        return n;
    }
    if (c == '^') {
        ps->p++;
        ReNode *n = node_new(RE_BOL);
        if (!n) ps->err = REG_ESPACE;
        return n;
    }
    if (c == '$') {
        ps->p++;
        ReNode *n = node_new(RE_EOL);
        if (!n) ps->err = REG_ESPACE;
        return n;
    }
    if (c == '[') {
        return parse_bracket(ps);
    }
    if (ere && c == '(') {
        if (++ps->depth > DTE_RE_MAX_DEPTH) {
            ps->err = REG_ESPACE;
            return NULL;
        }
        ps->p++;
        int idx = 0;
        if (ps->ngroups < DTE_RE_MAX_GROUPS) {
            idx = ++ps->ngroups;
        }
        ReNode *inner = parse_expr(ps);
        ps->depth--;
        if (ps->err) {
            node_free(inner);
            return NULL;
        }
        if (*ps->p != ')') {
            node_free(inner);
            ps->err = REG_EPAREN;
            return NULL;
        }
        ps->p++;
        if (idx == 0) {
            return inner;
        }
        ReNode *g = node_new(RE_GROUP);
        if (!g) {
            node_free(inner);
            ps->err = REG_ESPACE;
            return NULL;
        }
        g->u.grp.child = inner;
        g->u.grp.index = idx;
        return g;
    }
    if (ere && (c == '*' || c == '+' || c == '?')) {
        ps->err = REG_BADRPT;
        return NULL;
    }
    if (c == '\\') {
        ps->p++;
        char esc = *ps->p;
        if (esc == '\0') {
            ps->err = REG_EESCAPE;
            return NULL;
        }
        if (!ere && esc == '(') {
            if (++ps->depth > DTE_RE_MAX_DEPTH) {
                ps->err = REG_ESPACE;
                return NULL;
            }
            ps->p++;
            int idx = 0;
            if (ps->ngroups < DTE_RE_MAX_GROUPS) {
                idx = ++ps->ngroups;
            }
            ReNode *inner = parse_expr(ps);
            ps->depth--;
            if (ps->err) {
                node_free(inner);
                return NULL;
            }
            if (ps->p[0] != '\\' || ps->p[1] != ')') {
                node_free(inner);
                ps->err = REG_EPAREN;
                return NULL;
            }
            ps->p += 2;
            if (idx == 0) {
                return inner;
            }
            ReNode *g = node_new(RE_GROUP);
            if (!g) {
                node_free(inner);
                ps->err = REG_ESPACE;
                return NULL;
            }
            g->u.grp.child = inner;
            g->u.grp.index = idx;
            return g;
        }
        ps->p++;
        if (esc == '<') {
            ReNode *n = node_new(RE_WORDB_START);
            if (!n) ps->err = REG_ESPACE;
            return n;
        }
        if (esc == '>') {
            ReNode *n = node_new(RE_WORDB_END);
            if (!n) ps->err = REG_ESPACE;
            return n;
        }
        if (esc == 'b') {
            ReNode *n = node_new(RE_WORDB);
            if (!n) ps->err = REG_ESPACE;
            return n;
        }
        if (esc == 'B') {
            ReNode *n = node_new(RE_NOT_WORDB);
            if (!n) ps->err = REG_ESPACE;
            return n;
        }
        if (esc == 'd' || esc == 'D' || esc == 'w' || esc == 'W' || esc == 's' || esc == 'S') {
            ReNode *n = make_shorthand_class(esc);
            if (!n) ps->err = REG_ESPACE;
            return n;
        }
        if (esc >= '1' && esc <= '9') {
            int ref = esc - '0';
            if (ref > ps->ngroups) {
                ps->err = REG_ESUBREG;
                return NULL;
            }
            ReNode *n = node_new(RE_BACKREF);
            if (!n) ps->err = REG_ESPACE;
            else n->u.backref = ref;
            return n;
        }
        unsigned char lit = (unsigned char)esc;
        if (esc == 't') lit = '\t';
        else if (esc == 'n') lit = '\n';
        else if (esc == 'r') lit = '\r';
        else if (esc == 'f') lit = '\f';
        else if (esc == 'v') lit = '\v';
        ReNode *n = node_new(RE_LITERAL);
        if (!n) ps->err = REG_ESPACE;
        else n->u.ch = lit;
        return n;
    }

    ps->p++;
    ReNode *n = node_new(RE_LITERAL);
    if (!n) ps->err = REG_ESPACE;
    else n->u.ch = (unsigned char)c;
    return n;
}

static ReNode *parse_quantified(Parser *ps)
{
    ReNode *atom = parse_atom(ps);
    if (!atom || ps->err) {
        return atom;
    }

    bool ere = (ps->cflags & REG_EXTENDED) != 0;
    for (;;) {
        int minv = 0, maxv = 0;
        if (*ps->p == '*') {
            ps->p++;
            minv = 0;
            maxv = DTE_RE_INF;
        } else if (ere && *ps->p == '+') {
            ps->p++;
            minv = 1;
            maxv = DTE_RE_INF;
        } else if (ere && *ps->p == '?') {
            ps->p++;
            minv = 0;
            maxv = 1;
        } else if (ere && *ps->p == '{') {
            const char *saved = ps->p;
            ps->p++;
            if (!parse_bound(ps, true, &minv, &maxv)) {
                /* If it wasn't a digit after '{', treat '{' as literal in some EREs?
                 * POSIX says invalid bound is REG_BADBR/REG_EBRACE, except if followed by
                 * non-digit/non-closing; keep strict error if digit was present. */
                if (!isdigit((unsigned char)saved[1])) {
                    ps->err = 0;
                    ps->p = saved;
                    break;
                }
                node_free(atom);
                return NULL;
            }
        } else if (!ere && ps->p[0] == '\\' && ps->p[1] == '+') {
            ps->p += 2;
            minv = 1;
            maxv = DTE_RE_INF;
        } else if (!ere && ps->p[0] == '\\' && ps->p[1] == '?') {
            ps->p += 2;
            minv = 0;
            maxv = 1;
        } else if (!ere && ps->p[0] == '\\' && ps->p[1] == '{') {
            ps->p += 2;
            if (!parse_bound(ps, false, &minv, &maxv)) {
                node_free(atom);
                return NULL;
            }
        } else {
            break;
        }

        if (atom->kind == RE_BOL || atom->kind == RE_EOL ||
            atom->kind == RE_WORDB_START || atom->kind == RE_WORDB_END ||
            atom->kind == RE_WORDB || atom->kind == RE_NOT_WORDB) {
            /* Quantifying a zero-width assertion is a no-op if min==0 or self if min>=1. */
            if (minv == 0) {
                node_free(atom);
                atom = node_new(RE_EMPTY);
                if (!atom) {
                    ps->err = REG_ESPACE;
                    return NULL;
                }
            }
            continue;
        }

        ReNode *rep = node_new(RE_REPEAT);
        if (!rep) {
            node_free(atom);
            ps->err = REG_ESPACE;
            return NULL;
        }
        rep->u.rep.child = atom;
        rep->u.rep.min = minv;
        rep->u.rep.max = maxv;
        atom = rep;
    }

    return atom;
}

static ReNode *parse_branch(Parser *ps)
{
    bool ere = (ps->cflags & REG_EXTENDED) != 0;
    ReNode *seq = node_new(RE_SEQ);
    if (!seq) {
        ps->err = REG_ESPACE;
        return NULL;
    }

    while (*ps->p != '\0') {
        if (ere && (*ps->p == '|' || *ps->p == ')')) {
            break;
        }
        if (!ere && ps->p[0] == '\\' && (ps->p[1] == '|' || ps->p[1] == ')')) {
            break;
        }
        ReNode *item = parse_quantified(ps);
        if (ps->err) {
            node_free(item);
            node_free(seq);
            return NULL;
        }
        if (!list_push(seq, item)) {
            node_free(seq);
            ps->err = REG_ESPACE;
            return NULL;
        }
    }

    if (seq->u.list.count == 0) {
        node_free(seq);
        ReNode *e = node_new(RE_EMPTY);
        if (!e) ps->err = REG_ESPACE;
        return e;
    }
    if (seq->u.list.count == 1) {
        ReNode *only = seq->u.list.items[0];
        free(seq->u.list.items);
        free(seq);
        return only;
    }
    return seq;
}

static ReNode *parse_expr(Parser *ps)
{
    bool ere = (ps->cflags & REG_EXTENDED) != 0;
    ReNode *first = parse_branch(ps);
    if (ps->err) {
        node_free(first);
        return NULL;
    }

    bool has_alt = (ere && *ps->p == '|') || (!ere && ps->p[0] == '\\' && ps->p[1] == '|');
    if (!has_alt) {
        return first;
    }

    ReNode *alt = node_new(RE_ALT);
    if (!alt || !list_push(alt, first)) {
        node_free(alt);
        if (!alt) node_free(first);
        ps->err = REG_ESPACE;
        return NULL;
    }

    while ((ere && *ps->p == '|') || (!ere && ps->p[0] == '\\' && ps->p[1] == '|')) {
        ps->p += ere ? 1 : 2;
        ReNode *br = parse_branch(ps);
        if (ps->err || !list_push(alt, br)) {
            node_free(alt);
            if (ps->err) node_free(br);
            else ps->err = REG_ESPACE;
            return NULL;
        }
    }
    return alt;
}

/* ── Execution engine (continuation-passing backtracking matcher) ── */

typedef struct {
    const unsigned char *buf;
    size_t start;
    size_t end;
    int cflags;
    int eflags;
    int ngroups;
    int steps;
    regoff_t so[DTE_RE_MAX_GROUPS + 1];
    regoff_t eo[DTE_RE_MAX_GROUPS + 1];
} MatchCtx;

typedef struct Cont Cont;
struct Cont {
    const ReNode *seq_node;
    size_t seq_idx;
    const Cont *next;
    int close_group; /* >0 means this continuation closes capture group `close_group` */
};

static bool eval_cont(MatchCtx *ctx, const Cont *k, size_t pos);
static bool eval_node(MatchCtx *ctx, const ReNode *node, size_t pos, const Cont *k);

static bool eval_repeat(MatchCtx *ctx, const ReNode *rep, int count, size_t pos, const Cont *k);

typedef struct {
    const ReNode *rep;
    int next_count;
    size_t prev_pos;
    const Cont *after_rep;
} RepFrame;

/* Helper continuation for repeating child once and continuing repeat loop. */
typedef struct RepCont RepCont;
struct RepCont {
    Cont base;
    const ReNode *rep;
    int next_count;
    size_t prev_pos;
    const Cont *after_rep;
};

/* Sentinel seq_node address to distinguish RepCont from normal Cont. */
static const ReNode REP_CONT_SENTINEL = { .kind = RE_EMPTY };

static bool eval_cont(MatchCtx *ctx, const Cont *k, size_t pos)
{
    if (++ctx->steps > DTE_RE_MAX_STEPS) {
        return false;
    }
    if (!k) {
        ctx->eo[0] = (regoff_t)pos;
        return true;
    }
    if (k->close_group > 0) {
        int g = k->close_group;
        regoff_t saved_eo = ctx->eo[g];
        ctx->eo[g] = (regoff_t)pos;
        if (eval_cont(ctx, k->next, pos)) {
            return true;
        }
        ctx->eo[g] = saved_eo;
        return false;
    }
    if (k->seq_node == &REP_CONT_SENTINEL) {
        const RepCont *rk = (const RepCont *)k;
        /* Prevent infinite zero-width repetition once minimum is satisfied. */
        if (pos == rk->prev_pos && rk->next_count > rk->rep->u.rep.min) {
            return eval_cont(ctx, rk->after_rep, pos);
        }
        return eval_repeat(ctx, rk->rep, rk->next_count, pos, rk->after_rep);
    }
    const ReNode *seq = k->seq_node;
    if (k->seq_idx >= seq->u.list.count) {
        return eval_cont(ctx, k->next, pos);
    }
    Cont next_k = {
        .seq_node = seq,
        .seq_idx = k->seq_idx + 1,
        .next = k->next,
        .close_group = 0,
    };
    return eval_node(ctx, seq->u.list.items[k->seq_idx], pos, &next_k);
}

static bool eval_repeat(MatchCtx *ctx, const ReNode *rep, int count, size_t pos, const Cont *k)
{
    if (++ctx->steps > DTE_RE_MAX_STEPS) {
        return false;
    }
    if (count < rep->u.rep.min) {
        RepCont rk = {
            .base = { .seq_node = &REP_CONT_SENTINEL, .seq_idx = 0, .next = NULL, .close_group = 0 },
            .rep = rep,
            .next_count = count + 1,
            .prev_pos = pos,
            .after_rep = k,
        };
        return eval_node(ctx, rep->u.rep.child, pos, &rk.base);
    }
    if (count < rep->u.rep.max) {
        /* Greedy: try matching one more repetition first, then fall back to k. */
        RepCont rk = {
            .base = { .seq_node = &REP_CONT_SENTINEL, .seq_idx = 0, .next = NULL, .close_group = 0 },
            .rep = rep,
            .next_count = count + 1,
            .prev_pos = pos,
            .after_rep = k,
        };
        if (eval_node(ctx, rep->u.rep.child, pos, &rk.base)) {
            return true;
        }
    }
    return eval_cont(ctx, k, pos);
}

static bool eval_node(MatchCtx *ctx, const ReNode *node, size_t pos, const Cont *k)
{
    if (++ctx->steps > DTE_RE_MAX_STEPS) {
        return false;
    }
    switch (node->kind) {
    case RE_EMPTY:
        return eval_cont(ctx, k, pos);

    case RE_LITERAL:
        if (pos >= ctx->end) {
            return false;
        }
        if (fold_byte(ctx->buf[pos], ctx->cflags) != fold_byte(node->u.ch, ctx->cflags)) {
            return false;
        }
        return eval_cont(ctx, k, pos + 1);

    case RE_ANY:
        if (pos >= ctx->end) {
            return false;
        }
        if ((ctx->cflags & REG_NEWLINE) && ctx->buf[pos] == '\n') {
            return false;
        }
        return eval_cont(ctx, k, pos + 1);

    case RE_CLASS:
        if (pos >= ctx->end) {
            return false;
        }
        if (!cc_match(node->u.cc, ctx->buf[pos], ctx->cflags)) {
            return false;
        }
        return eval_cont(ctx, k, pos + 1);

    case RE_BOL: {
        bool at_bol = false;
        if (pos == ctx->start) {
            at_bol = (ctx->eflags & REG_NOTBOL) == 0;
        } else if ((ctx->cflags & REG_NEWLINE) && ctx->buf[pos - 1] == '\n') {
            at_bol = true;
        }
        return at_bol ? eval_cont(ctx, k, pos) : false;
    }

    case RE_EOL: {
        bool at_eol = false;
        if (pos == ctx->end) {
            at_eol = (ctx->eflags & REG_NOTEOL) == 0;
        } else if ((ctx->cflags & REG_NEWLINE) && ctx->buf[pos] == '\n') {
            at_eol = true;
        }
        return at_eol ? eval_cont(ctx, k, pos) : false;
    }

    case RE_WORDB_START: {
        bool prev_w = (pos > ctx->start) && is_word_byte(ctx->buf[pos - 1]);
        bool cur_w = (pos < ctx->end) && is_word_byte(ctx->buf[pos]);
        return (!prev_w && cur_w) ? eval_cont(ctx, k, pos) : false;
    }

    case RE_WORDB_END: {
        bool prev_w = (pos > ctx->start) && is_word_byte(ctx->buf[pos - 1]);
        bool cur_w = (pos < ctx->end) && is_word_byte(ctx->buf[pos]);
        return (prev_w && !cur_w) ? eval_cont(ctx, k, pos) : false;
    }

    case RE_WORDB: {
        bool prev_w = (pos > ctx->start) && is_word_byte(ctx->buf[pos - 1]);
        bool cur_w = (pos < ctx->end) && is_word_byte(ctx->buf[pos]);
        return (prev_w != cur_w) ? eval_cont(ctx, k, pos) : false;
    }

    case RE_NOT_WORDB: {
        bool prev_w = (pos > ctx->start) && is_word_byte(ctx->buf[pos - 1]);
        bool cur_w = (pos < ctx->end) && is_word_byte(ctx->buf[pos]);
        return (prev_w == cur_w) ? eval_cont(ctx, k, pos) : false;
    }

    case RE_BACKREF: {
        int g = node->u.backref;
        if (g <= 0 || g > ctx->ngroups || ctx->so[g] < 0 || ctx->eo[g] < 0) {
            return false;
        }
        size_t gstart = (size_t)ctx->so[g];
        size_t glen = (size_t)(ctx->eo[g] - ctx->so[g]);
        if (pos + glen > ctx->end) {
            return false;
        }
        for (size_t i = 0; i < glen; i++) {
            if (fold_byte(ctx->buf[pos + i], ctx->cflags) !=
                fold_byte(ctx->buf[gstart + i], ctx->cflags)) {
                return false;
            }
        }
        return eval_cont(ctx, k, pos + glen);
    }

    case RE_SEQ: {
        Cont seq_k = {
            .seq_node = node,
            .seq_idx = 0,
            .next = k,
            .close_group = 0,
        };
        return eval_cont(ctx, &seq_k, pos);
    }

    case RE_ALT:
        for (size_t i = 0; i < node->u.list.count; i++) {
            if (eval_node(ctx, node->u.list.items[i], pos, k)) {
                return true;
            }
        }
        return false;

    case RE_REPEAT:
        return eval_repeat(ctx, node, 0, pos, k);

    case RE_GROUP: {
        int g = node->u.grp.index;
        regoff_t saved_so = ctx->so[g];
        regoff_t saved_eo = ctx->eo[g];
        ctx->so[g] = (regoff_t)pos;
        ctx->eo[g] = -1;
        Cont close_k = {
            .seq_node = NULL,
            .seq_idx = 0,
            .next = k,
            .close_group = g,
        };
        if (eval_node(ctx, node->u.grp.child, pos, &close_k)) {
            return true;
        }
        ctx->so[g] = saved_so;
        ctx->eo[g] = saved_eo;
        return false;
    }
    }
    return false;
}

int regcomp(regex_t *preg, const char *pattern, int cflags)
{
    if (!preg || !pattern) {
        return REG_BADPAT;
    }
    preg->re_nsub = 0;
    preg->__dte_re_impl = NULL;

    Parser ps = {
        .p = pattern,
        .cflags = cflags,
        .ngroups = 0,
        .err = 0,
        .depth = 0,
    };

    ReNode *root = parse_expr(&ps);
    if (ps.err) {
        node_free(root);
        return ps.err;
    }
    if (*ps.p != '\0') {
        node_free(root);
        return (*ps.p == ')') ? REG_EPAREN : REG_BADPAT;
    }

    ReProg *prog = (ReProg *)malloc(sizeof(*prog));
    if (!prog) {
        node_free(root);
        return REG_ESPACE;
    }
    prog->root = root;
    prog->cflags = cflags;
    prog->ngroups = ps.ngroups;

    preg->re_nsub = (size_t)ps.ngroups;
    preg->__dte_re_impl = prog;
    return 0;
}

int regexec(const regex_t *preg, const char *string, size_t nmatch,
            regmatch_t pmatch[], int eflags)
{
    if (!preg || !preg->__dte_re_impl || !string) {
        return REG_NOMATCH;
    }
    const ReProg *prog = (const ReProg *)preg->__dte_re_impl;
    size_t start = 0;
    size_t end = 0;
    if (eflags & REG_STARTEND) {
        if (!pmatch || pmatch[0].rm_so < 0 || pmatch[0].rm_eo < pmatch[0].rm_so) {
            return REG_NOMATCH;
        }
        start = (size_t)pmatch[0].rm_so;
        end = (size_t)pmatch[0].rm_eo;
    } else {
        end = strlen(string);
    }

    MatchCtx ctx;
    ctx.buf = (const unsigned char *)string;
    ctx.start = start;
    ctx.end = end;
    ctx.cflags = prog->cflags;
    ctx.eflags = eflags;
    ctx.ngroups = prog->ngroups;

    for (size_t pos = start; pos <= end; pos++) {
        ctx.steps = 0;
        for (int i = 0; i <= prog->ngroups; i++) {
            ctx.so[i] = -1;
            ctx.eo[i] = -1;
        }
        ctx.so[0] = (regoff_t)pos;
        if (eval_node(&ctx, prog->root, pos, NULL)) {
            if (!(prog->cflags & REG_NOSUB) && pmatch && nmatch > 0) {
                for (size_t i = 0; i < nmatch; i++) {
                    if ((int)i <= prog->ngroups) {
                        pmatch[i].rm_so = ctx.so[i];
                        pmatch[i].rm_eo = ctx.eo[i];
                    } else {
                        pmatch[i].rm_so = -1;
                        pmatch[i].rm_eo = -1;
                    }
                }
            }
            return 0;
        }
    }

    return REG_NOMATCH;
}

size_t regerror(int errcode, const regex_t *preg, char *errbuf, size_t errbuf_size)
{
    (void)preg;
    const char *msg;
    switch (errcode) {
    case 0:            msg = "Success"; break;
    case REG_NOMATCH:  msg = "No match"; break;
    case REG_BADPAT:   msg = "Invalid regular expression"; break;
    case REG_ECOLLATE: msg = "Invalid collating element"; break;
    case REG_ECTYPE:   msg = "Invalid character class name"; break;
    case REG_EESCAPE:  msg = "Trailing backslash"; break;
    case REG_ESUBREG:  msg = "Invalid back reference"; break;
    case REG_EBRACK:   msg = "Unmatched [ or [^"; break;
    case REG_EPAREN:   msg = "Unmatched ( or \\("; break;
    case REG_EBRACE:   msg = "Unmatched { or \\{"; break;
    case REG_BADBR:    msg = "Invalid content of \\{\\}"; break;
    case REG_ERANGE:   msg = "Invalid range end"; break;
    case REG_ESPACE:   msg = "Memory exhausted"; break;
    case REG_BADRPT:   msg = "Invalid preceding regular expression"; break;
    default:           msg = "Unknown regular expression error"; break;
    }
    size_t len = strlen(msg) + 1;
    if (errbuf && errbuf_size > 0) {
        size_t copy = len < errbuf_size ? len - 1 : errbuf_size - 1;
        memcpy(errbuf, msg, copy);
        errbuf[copy] = '\0';
    }
    return len;
}

void regfree(regex_t *preg)
{
    if (!preg || !preg->__dte_re_impl) {
        return;
    }
    ReProg *prog = (ReProg *)preg->__dte_re_impl;
    node_free(prog->root);
    free(prog);
    preg->__dte_re_impl = NULL;
    preg->re_nsub = 0;
}
