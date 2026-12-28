/* libc/math/acos.c — minimal double-precision acos(x) using hardware FP.
 *
 * Self-contained C11 implementation:
 * - |x| <= 0.5: pi/2 - asin(x) via minimax/Taylor series on [0, 0.5]
 * - x >  0.5:   2 * asin(sqrt((1 - x) / 2))
 * - x < -0.5:   pi - 2 * asin(sqrt((1 + x) / 2))
 */
#include <errno.h>
#include <math.h>
#include <stdint.h>

static double acos_qnan(void)
{
    union { uint64_t u; double d; } v;
    v.u = 0x7ff8000000000000ULL;
    return v.d;
}

/* Accurate asin(u) for |u| <= 0.5: u + u^3 * P(u^2) using the exact
 * Taylor coefficients (2n)! / (4^n (n!)^2 (2n+1)) up to u^31, which
 * converges to full IEEE-754 double precision for u^2 <= 0.25. */
static double asin_small(double u)
{
    double z = u * u;
    double term = u;
    double sum = u;
    for (int n = 1; n <= 28; n++) {
        double dn = (double)n;
        term *= z * ((2.0 * dn - 1.0) * (2.0 * dn - 1.0))
                  / ((2.0 * dn) * (2.0 * dn + 1.0));
        sum += term;
    }
    return sum;
}

double acos(double x)
{
    const double pi_hi   = 3.14159265358979311600e+00; /* 0x400921fb54442d18 */
    const double pi_lo   = 1.22464679914735317723e-16; /* 0x3ca1a62633145c07 */
    const double pio2_hi = 1.57079632679489655800e+00; /* 0x3ff921fb54442d18 */
    const double pio2_lo = 6.12323399573676588613e-17; /* 0x3c91a62633145c07 */

    if (isnan(x))
        return x;
    if (x > 1.0 || x < -1.0) {
        errno = EDOM;
        return acos_qnan();
    }
    if (x == 1.0)
        return 0.0;
    if (x == -1.0)
        return pi_hi + pi_lo;

    double ax = fabs(x);
    if (ax <= 0.5)
        return pio2_hi - (asin_small(x) - pio2_lo);

    if (x > 0.5) {
        double s = sqrt(0.5 * (1.0 - x));
        return 2.0 * asin_small(s);
    }

    double s = sqrt(0.5 * (1.0 + x));
    return pi_hi - (2.0 * asin_small(s) - pi_lo);
}
