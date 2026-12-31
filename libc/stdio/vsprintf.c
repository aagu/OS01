#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <stdio/internal.h>
#if !defined(__is_libk)
#include <errno.h>
#endif
#ifndef __is_libk
/* Float-format conversion depends on `double` type support; the libk
 * build uses -mgeneral-regs-only (no FPU/FP registers), so the floatconv
 * paths are compiled out. Kernel console output (color_printk /
 * serial_printk) only needs %s, %d, %u, %x, %lu, %p — no %f / %e / %g. */
#include "floatconv.h"
#endif

int skip_atoi(const char **s)
{
	int i=0;

	while (is_digit(**s))
		i = i*10 + *((*s)++) - '0';
	return i;
}

typedef struct {
	char *dst;
	size_t cap;
	size_t pos;
	size_t total;
} vf_state_t;

/* Checked output primitive: write only when there is room for this char AND
 * the trailing NUL, saturate total at SIZE_MAX, and never write in pure-count
 * mode (cap == 0). */
static void vf_out(vf_state_t *st, char ch)
{
	if (st->total == SIZE_MAX)
		return;
	if (st->cap > 0 && st->pos < st->cap - 1)
		st->dst[st->pos++] = ch;
	++st->total;
}

/* Digit generation for an unsigned magnitude, routed entirely through vf_out.
 * `sign` is the optional leading char ('-','+',' ' or 0). */
static void vf_number(vf_state_t *st, char sign, unsigned long long num, int base,
                      int size, int precision, int type)
{
	char c, tmp[66];
	const char *digits = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
	int i;

	if (type & SMALL) { digits = "0123456789abcdefghijklmnopqrstuvwxyz"; }
	if (type & LEFT) { type &= ~ZEROPAD; }
	if (base < 2 || base > 36)
		return;
	c = (type & ZEROPAD) ? '0' : ' ';
	if (sign) size--;
	if (type & SPECIAL) {
		if (base == 16) size -= 2;
		else if (base == 8) size--;
	}
	i = 0;
	if (num == 0)
		tmp[i++] = '0';
	else while (num != 0)
		tmp[i++] = digits[do_div(num, base)];
	if (i > precision) precision = i;
	size -= precision;
	if (!(type & (ZEROPAD + LEFT)))
		while (size-- > 0)
			vf_out(st, ' ');
	if (sign)
		vf_out(st, sign);
	if (type & SPECIAL) {
		if (base == 8) {
			vf_out(st, '0');
		} else if (base == 16) {
			vf_out(st, '0');
			vf_out(st, digits[33]);
		}
	}
	if (!(type & LEFT))
		while (size-- > 0)
			vf_out(st, c);
	while (i < precision--)
		vf_out(st, '0');
	while (i-- > 0)
		vf_out(st, tmp[i]);
	while (size-- > 0)
		vf_out(st, ' ');
}

static __attribute__((noinline)) void vf_string(vf_state_t *st, const char *s, int field_width,
                                                int precision, int flags)
{
	if (!s) s = "";
	int len = (int)strlen(s);
	if (precision < 0)
		precision = len;
	else if (len > precision)
		len = precision;
	if (!(flags & LEFT))
		while (len < field_width--)
			vf_out(st, ' ');
	for (int i = 0; i < len; i++)
		vf_out(st, *s++);
	while (len < field_width--)
		vf_out(st, ' ');
}

/* VF_INT_ARG / VF_INT_DEREF — va_list ABI shim for vf_int.
 *
 * The two arches have incompatible va_list semantics:
 *
 *   aarch64: __builtin_va_list is a struct (struct { stack; gr_top;
 *     vr_top; }).  Passing va_list by value copies the struct; va_arg(ap, T)
 *     inside vf_int then advances only the LOCAL copy and the caller's
 *     ap is stuck — that's the original "cache 0 size=0" slab bug.
 *     Fix: vf_int takes va_list*; caller passes &ap; va_arg(*ap, T)
 *     advances the caller's ap through the pointer.
 *
 *   x86_64:  __builtin_va_list is __va_list_tag[1] (array of 1 struct).
 *     As a function parameter the array decays to __va_list_tag*.  The
 *     caller's local ap is already that pointer; passing ap to vf_int
 *     gives vf_int va_list (single pointer).  va_arg(ap, T) advances
 *     the caller's ap correctly.
 *
 * VF_INT_DECL chooses the parameter type; VF_INT_ARG chooses the
 * argument expression; VF_INT_DEREF chooses the expression passed
 * to va_arg inside the body.
 */
#if defined __aarch64__
#define VF_INT_DECL  va_list *
#define VF_INT_ARG(ap)  (&(ap))
/* VF_GET_INNER is a single-arg function-like macro so the va_arg macro
 * can be passed a wrapped expression without its own comma scan getting
 * confused by VF_GET_INNER(ap), ...)'s internal structure. */
#define VF_GET_INNER(ap)  (*(ap))
#else
#define VF_INT_DECL  va_list
#define VF_INT_ARG(ap)  (ap)
#define VF_GET_INNER(ap)  (ap)
#endif

static __attribute__((noinline)) void vf_int(vf_state_t *st, VF_INT_DECL ap, int is_ll, int qualifier,
                                             int field_width, int precision, int flags, char fmt_char)
{
	if (fmt_char == 'd' || fmt_char == 'i' || fmt_char == 'u') {
		int is_signed = (flags & SIGN);
		char sign = 0;
		unsigned long long mag;
		if (is_signed) {
			long long sval;
			if (is_ll || qualifier == 'L' || qualifier == 'Z')
				sval = va_arg(VF_GET_INNER(ap), long long);
			else if (qualifier == 'j')
				sval = (long long)va_arg(VF_GET_INNER(ap), intmax_t);
			else if (qualifier == 't')
				sval = (long long)va_arg(VF_GET_INNER(ap), ptrdiff_t);
			else if (qualifier == 'z')
				sval = (long long)va_arg(VF_GET_INNER(ap), ssize_t);
			else if (qualifier == 'l')
				sval = va_arg(VF_GET_INNER(ap), long);
			else
				sval = va_arg(VF_GET_INNER(ap), int);
			if (sval < 0) {
				sign = '-';
				mag = 0 - (unsigned long long)sval;
			} else {
				sign = (flags & PLUS) ? '+' : ((flags & SPACE) ? ' ' : 0);
				mag = (unsigned long long)sval;
			}
		} else {
			if (is_ll || qualifier == 'L' || qualifier == 'Z')
				mag = va_arg(VF_GET_INNER(ap), unsigned long long);
			else if (qualifier == 'j')
				mag = (unsigned long long)va_arg(VF_GET_INNER(ap), uintmax_t);
			else if (qualifier == 't')
				mag = (unsigned long long)(size_t)va_arg(VF_GET_INNER(ap), ptrdiff_t);
			else if (qualifier == 'z')
				mag = (unsigned long long)va_arg(VF_GET_INNER(ap), size_t);
			else if (qualifier == 'l')
				mag = va_arg(VF_GET_INNER(ap), unsigned long);
			else
				mag = va_arg(VF_GET_INNER(ap), unsigned int);
		}
		vf_number(st, sign, mag, 10, field_width, precision, flags);
	} else {
		/* 'o', 'x', 'X' */
		unsigned long long uval;
		if (is_ll || qualifier == 'L' || qualifier == 'Z')
			uval = va_arg(VF_GET_INNER(ap), unsigned long long);
		else if (qualifier == 'j')
			uval = (unsigned long long)va_arg(VF_GET_INNER(ap), uintmax_t);
		else if (qualifier == 't')
			uval = (unsigned long long)(size_t)va_arg(VF_GET_INNER(ap), ptrdiff_t);
		else if (qualifier == 'z')
			uval = (unsigned long long)va_arg(VF_GET_INNER(ap), size_t);
		else if (qualifier == 'l')
			uval = va_arg(VF_GET_INNER(ap), unsigned long);
		else
			uval = va_arg(VF_GET_INNER(ap), unsigned int);
		vf_number(st, 0, uval, (fmt_char == 'o') ? 8 : 16,
		          field_width, precision, flags);
	}
}

#if !defined(__is_libk)
static __attribute__((noinline)) void vf_float(vf_state_t *st, double d, int field_width, int precision,
                                                int flags, char conv)
{
	char *fbuf = (char *)malloc(768);
	if (!fbuf) return;
	char sign = 0;
	size_t flen = floatconv_render(fbuf, 768, d,
					field_width, precision, flags,
					conv, &sign);
	if (flen == SIZE_MAX) {
		free(fbuf);
		return;
	}
	int left = (flags & LEFT) != 0;
	int zeropad = (flags & ZEROPAD) != 0;
	size_t i, written = 0;
	if (sign) {
		vf_out(st, sign);
		written++;
	}
	if (!left && (int)(written + flen) < field_width) {
		char pad = zeropad ? '0' : ' ';
		for (i = written + flen; i < (size_t)field_width; i++)
			vf_out(st, pad);
	}
	for (i = 0; i < flen; i++)
		vf_out(st, fbuf[i]);
	if (left) {
		for (i = written + flen; i < (size_t)field_width; i++)
			vf_out(st, ' ');
	}
	free(fbuf);
}
#endif  /* __is_libk */

size_t vformatter(char *dst, size_t cap, const char *fmt, va_list ap, int perform_assign)
{
	vf_state_t st;
	st.dst = dst;
	st.cap = cap;
	st.pos = 0;
	st.total = 0;

	int flags;
	int field_width;
	int precision;

	int qualifier;          /* 'h','l','L','Z','z' or -1 */
	int is_ll;              /* 'll' (two l) or 'L' -> long long */

	for (; *fmt; fmt++) {
		if (*fmt != '%') {
			vf_out(&st, *fmt);
			continue;
		}

		flags = 0;
	repeat:
		fmt++;
		switch (*fmt) {
			case '-': flags |= LEFT;   goto repeat;
			case '+': flags |= PLUS;   goto repeat;
			case ' ': flags |= SPACE;  goto repeat;
			case '#': flags |= SPECIAL; goto repeat;
			case '0': flags |= ZEROPAD; goto repeat;
		}

		/* field width */
		field_width = -1;
		if (is_digit(*fmt))
			field_width = skip_atoi(&fmt);
		else if (*fmt == '*') {
			fmt++;
			field_width = va_arg(ap, int);
			if (field_width < 0) {
				field_width = -field_width;
				flags |= LEFT;
			}
		}

		/* precision */
		precision = -1;
		if (*fmt == '.') {
			fmt++;
			if (is_digit(*fmt))
				precision = skip_atoi(&fmt);
			else if (*fmt == '*') {
				fmt++;
				precision = va_arg(ap, int);
			}
		if (precision < 0)
			precision = -1; /* -1 => "unspecified"; floats fall back to default,
					   integers treat as no precision */
	}

		/* qualifier */
		qualifier = -1;
		is_ll = 0;
		if (*fmt == 'h' || *fmt == 'l' || *fmt == 'L' || *fmt == 'Z' || *fmt == 'z' || *fmt == 'j' || *fmt == 't') {
			qualifier = *fmt;
			fmt++;
			if (qualifier == 'l' && *fmt == 'l') {
				is_ll = 1;
				fmt++;
			}
		}

		/* 'z' is valid ONLY for the integer conversions and %n.  For any
		 * other conversion the spec is invalid: emit "%z" + the
		 * conversion character literally and consume NO va_arg — the
		 * behaviour this formatter had before 'z' existed.  Consuming an
		 * argument of the wrong type here would silently misalign every
		 * conversion that follows. */
		if ((qualifier == 'z' || qualifier == 'j' || qualifier == 't') && (*fmt == '\0' || !strchr("diouxXn", *fmt))) {
			vf_out(&st, '%');
			vf_out(&st, (char)qualifier);
			if (*fmt)
				vf_out(&st, *fmt);
			else
				fmt--;
			continue;
		}

		switch (*fmt) {
			case 'c': {
				if (!(flags & LEFT))
					while (--field_width > 0)
						vf_out(&st, ' ');
				vf_out(&st, (unsigned char)va_arg(ap, int));
				while (--field_width > 0)
					vf_out(&st, ' ');
				break;
			}

			case 's': {
				const char *s = va_arg(ap, char *);
				vf_string(&st, s, field_width, precision, flags);
				break;
			}

			case 'o':
				flags &= ~SMALL;
				vf_int(&st, VF_INT_ARG(ap), is_ll, qualifier, field_width, precision, flags, 'o');
				break;

			case 'p': {
				if (field_width == -1) {
					field_width = 2 * (int)sizeof(void *);
					flags |= ZEROPAD;
				}
				vf_number(&st, 0,
				          (unsigned long long)(unsigned long)va_arg(ap, void *),
				          16, field_width, precision, flags);
				break;
			}

			case 'x':
				flags |= SMALL;
				/* fall through */
			case 'X':
				vf_int(&st, VF_INT_ARG(ap), is_ll, qualifier, field_width, precision, flags, 'x');
				break;

			case 'd':
			case 'i':
				flags |= SIGN;
				/* fall through */
			case 'u':
				vf_int(&st, VF_INT_ARG(ap), is_ll, qualifier, field_width, precision, flags, 'd');
				break;

			case 'n': {
				if (qualifier == 'z') {
					size_t *zp = va_arg(ap, size_t *);
					if (perform_assign)
						*zp = st.total;
				} else if (qualifier == 'j') {
					intmax_t *jp = va_arg(ap, intmax_t *);
					if (perform_assign)
						*jp = (intmax_t)st.total;
				} else if (qualifier == 't') {
					ptrdiff_t *tp = va_arg(ap, ptrdiff_t *);
					if (perform_assign)
						*tp = (ptrdiff_t)st.total;
				} else if (is_ll || qualifier == 'L' || qualifier == 'Z') {
					long long *ip = va_arg(ap, long long *);
					if (perform_assign)
						*ip = (long long)st.total;
				} else if (qualifier == 'l') {
					long *ip = va_arg(ap, long *);
					if (perform_assign)
						*ip = (long)st.total;
				} else {
					int *ip = va_arg(ap, int *);
					if (perform_assign)
						*ip = (int)st.total;
				}
				break;
			}

			case 'f': case 'F':
			case 'e': case 'E':
			case 'g': case 'G': {
#if !defined(__is_libk)
				/* Float rendering (binary64, double-only). %L* (long double)
				 * is not supported: emit the literal text and do NOT consume.
				 *
				 * libk does not link floatconv_render (it would require `double`
				 * type support in a build with -mgeneral-regs-only,
				 * which clang rejects). Kernel console output doesn't need %f /
				 * %e / %g. */
				char conv = *fmt;
				if (qualifier == 'L') {
					vf_out(&st, '%');
					vf_out(&st, 'L');
					vf_out(&st, conv);
					break;
				}
				double d = va_arg(ap, double);
				vf_float(&st, d, field_width, precision, flags, conv);
				break;
#else
				vf_out(&st, '%');
				vf_out(&st, *fmt);
				break;
#endif
			}

			case 'a': case 'A': {
				/* Hex float: not supported, emit literal text. */
				char conv = *fmt;
				vf_out(&st, '%');
				if (qualifier == 'L')
					vf_out(&st, 'L');
				vf_out(&st, conv);
				break;
			}

			case '%':
				vf_out(&st, '%');
				break;

			case 'm': {
				/* GNU extension: strerror(errno), consuming no argument.
				 * busybox is built with STRERROR_FMT="%m" (include/libbb.h),
				 * so ash's perror-style messages (e.g. `cd`) rely on it.
				 * libk has no universal errno symbol and never formats %m;
				 * keep the literal there to leave the kernel link closed. */
#if !defined(__is_libk)
				vf_string(&st, strerror(errno), field_width, precision, flags);
#else
				vf_out(&st, '%');
				vf_out(&st, 'm');
#endif
				break;
			}

			default:
				vf_out(&st, '%');
				if (*fmt)
					vf_out(&st, *fmt);
				else
					fmt--;
				break;
		}
	}

	if (cap > 0)
		st.dst[st.pos] = '\0';

	if (st.total == SIZE_MAX)
		return SIZE_MAX;
	return st.total;
}

int vsprintf(char * buf, const char *fmt, va_list args)
{
	if (!buf)
		return -1;
	size_t r = vformatter(buf, 4096, fmt, args, 1);
	if (r == SIZE_MAX || r > INT_MAX)
		return -1;
	return (int)r;
}
