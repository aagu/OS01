/* libc/math/cos.c — minimal double-precision cos(x) using hardware FP.
 *
 * Self-contained C11 implementation (no external lookup tables):
 * Cody-Waite range reduction by pi/2 into [-pi/4, pi/4], followed by
 * degree-14/15 Taylor polynomials for cos(r) and sin(r).
 */
#include <errno.h>
#include <math.h>
#include <stdint.h>

static double cos_qnan(void)
{
    union { uint64_t u; double d; } v;
    v.u = 0x7ff8000000000000ULL;
    return v.d;
}

static double poly_cos(double r)
{
    double z = r * r;
    /* 1 - z/2! + z^2/4! - ... - z^7/14! */
    return 1.0 + z * (-0.5
        + z * ( 4.16666666666666643537e-02
        + z * (-1.38888888888888894193e-03
        + z * ( 2.48015873015873015873e-05
        + z * (-2.75573192239858925107e-07
        + z * ( 2.08767569878680989792e-09
        + z * (-1.14707455977297247139e-11)))))));
}

static double poly_sin(double r)
{
    double z = r * r;
    /* r * (1 - z/3! + z^2/5! - ... - z^7/15!) */
    return r * (1.0 + z * (-1.66666666666666657415e-01
        + z * ( 8.33333333333333321769e-03
        + z * (-1.98412698412698412698e-04
        + z * ( 2.75573192239858883464e-06
        + z * (-2.50521083854417187751e-08
        + z * ( 1.60590438368216145994e-10
        + z * (-7.64716373181981647590e-13))))))));
}

double cos(double x)
{
    if (isnan(x))
        return x;
    if (isinf(x)) {
        errno = EDOM;
        return cos_qnan();
    }

    /* cos(-x) == cos(x) */
    x = fabs(x);
    if (x == 0.0)
        return 1.0;

    /* Cody-Waite 3-part pi/2 split for accurate reduction across moderate |x|. */
    const double inv_pio2 = 6.36619772367581382433e-01; /* 2/pi */
    const double pio2_1   = 0x1.921fb54400000p+0;
    const double pio2_2   = 0x1.0b4611a600000p-34;
    const double pio2_3   = 0x1.3198a2e037073p-69;

    double kf = floor(x * inv_pio2 + 0.5);
    double r = ((x - kf * pio2_1) - kf * pio2_2) - kf * pio2_3;
    int64_t q = (int64_t)kf;
    int quad = (int)(q & 3);

    switch (quad) {
    case 0:  return  poly_cos(r);
    case 1:  return -poly_sin(r);
    case 2:  return -poly_cos(r);
    default: return  poly_sin(r);
    }
}
