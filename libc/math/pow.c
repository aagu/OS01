/* libc/math/pow.c — minimal double-precision pow(x, y) using hardware FP.
 *
 * Self-contained C11 implementation:
 * - Full IEEE-754 / C99 special-value handling (0, +-1, +-inf, NaN, neg base)
 * - Fast exact binary exponentiation for small integer exponents
 * - General positive-base path via exp(y * ln(x)) with IEEE-754 exponent
 *   splitting and hi/lo ln(2) reduction.
 */
#include <errno.h>
#include <math.h>
#include <stdint.h>

static double pow_qnan(void)
{
    union { uint64_t u; double d; } v;
    v.u = 0x7ff8000000000000ULL;
    return v.d;
}

static double pow_ldexp(double m, int exp2)
{
    if (m == 0.0 || !isfinite(m))
        return m;
    /* Step in safe chunks of +-1022 to avoid intermediate overflow/underflow. */
    while (exp2 > 1022) {
        m *= 4.49423283715578976932e+307; /* 2^1022 */
        exp2 -= 1022;
        if (isinf(m))
            return m;
    }
    while (exp2 < -1022) {
        m *= 2.22507385850720138309e-308; /* 2^-1022 */
        exp2 += 1022;
        if (m == 0.0)
            return m;
    }
    union { uint64_t u; double d; } scale;
    scale.u = (uint64_t)(exp2 + 1023) << 52;
    return m * scale.d;
}

/* Split finite positive x into x = m * 2^e with m in [sqrt(0.5), sqrt(2)). */
static double pow_ln(double x)
{
    union { double d; uint64_t u; } v;
    v.d = x;
    int e = 0;

    if ((v.u >> 52) == 0) {
        /* Normalize subnormal input. */
        v.d *= 1.8014398509481984e+16; /* 2^54 */
        e -= 54;
    }
    e += (int)((v.u >> 52) & 0x7ffu) - 1023;
    v.u = (v.u & 0x000fffffffffffffULL) | 0x3ff0000000000000ULL;
    double m = v.d;
    if (m >= 1.41421356237309504880) {
        m *= 0.5;
        e += 1;
    }

    /* ln(m) = 2 * atanh(s), s = (m - 1) / (m + 1), |s| < 0.1716 */
    double s = (m - 1.0) / (m + 1.0);
    double s2 = s * s;
    double term = s;
    double sum = s;
    for (int k = 3; k <= 21; k += 2) {
        term *= s2;
        sum += term / (double)k;
    }
    const double ln2_hi = 6.93147180369123816490e-01; /* 0x3fe62e42fee00000 */
    const double ln2_lo = 1.90821492927058770002e-10; /* 0x3dea39ef35793c76 */
    return (double)e * ln2_hi + (2.0 * sum + (double)e * ln2_lo);
}

static double pow_exp(double t)
{
    if (t > 709.78271289338397) {
        errno = ERANGE;
        return HUGE_VAL;
    }
    if (t < -745.13321910194122) {
        errno = ERANGE;
        return 0.0;
    }

    const double inv_ln2 = 1.44269504088896338700e+00;
    const double ln2_hi  = 6.93147180369123816490e-01;
    const double ln2_lo  = 1.90821492927058770002e-10;

    double kf = floor(t * inv_ln2 + 0.5);
    int k = (int)kf;
    double r = (t - kf * ln2_hi) - kf * ln2_lo;

    double term = 1.0;
    double sum = 1.0;
    for (int n = 1; n <= 14; n++) {
        term *= r / (double)n;
        sum += term;
    }
    double res = pow_ldexp(sum, k);
    if (isinf(res) || res == 0.0)
        errno = ERANGE;
    return res;
}

/* Classify finite y: 0 = non-integer, 1 = odd integer, 2 = even integer. */
static int classify_int(double y)
{
    if (!isfinite(y) || floor(y) != y)
        return 0;
    if (fabs(y) >= 9007199254740992.0) /* 2^53: all finite doubles are even */
        return 2;
    double half = y * 0.5;
    return (floor(half) == half) ? 2 : 1;
}

double pow(double x, double y)
{
    /* C99 / IEEE-754 special cases that override NaN. */
    if (y == 0.0)
        return 1.0;
    if (x == 1.0)
        return 1.0;
    if (isnan(x) || isnan(y))
        return x + y;

    if (x == -1.0 && isinf(y))
        return 1.0;

    if (isinf(y)) {
        double ax = fabs(x);
        if (y > 0.0)
            return (ax > 1.0) ? INFINITY : 0.0;
        else
            return (ax > 1.0) ? 0.0 : INFINITY;
    }

    int y_int = classify_int(y);

    if (x == 0.0) {
        int neg_zero = signbit(x);
        if (y > 0.0)
            return (neg_zero && y_int == 1) ? -0.0 : 0.0;
        errno = ERANGE;
        return (neg_zero && y_int == 1) ? -HUGE_VAL : HUGE_VAL;
    }

    if (isinf(x)) {
        if (x > 0.0)
            return (y > 0.0) ? INFINITY : 0.0;
        if (y > 0.0)
            return (y_int == 1) ? -INFINITY : INFINITY;
        return (y_int == 1) ? -0.0 : 0.0;
    }

    int neg_res = 0;
    if (x < 0.0) {
        if (y_int == 0) {
            errno = EDOM;
            return pow_qnan();
        }
        neg_res = (y_int == 1);
        x = -x;
    }

    /* Fast path for small integer exponents (e.g., CFF 10^e, squares, cubes). */
    if (y_int != 0 && fabs(y) <= 1024.0) {
        int e = (int)y;
        int neg_e = (e < 0);
        unsigned int ue = (unsigned int)(neg_e ? -e : e);
        double acc = 1.0;
        double base = x;
        while (ue > 0u) {
            if (ue & 1u)
                acc *= base;
            ue >>= 1;
            if (ue > 0u)
                base *= base;
        }
        double res = neg_e ? (1.0 / acc) : acc;
        if (isinf(res) || res == 0.0)
            errno = ERANGE;
        return neg_res ? -res : res;
    }

    double res = pow_exp(y * pow_ln(x));
    return neg_res ? -res : res;
}
