/*
 * sin, cos and atan2 for the game's logic (the enemies' circles and aim,
 * the weapons' angles), the same on every machine: netplay's copies of the
 * game must come out bit for bit alike on Linux and Windows, whose libms
 * can differ in the last bit.  fdlibm's kernels (Sun Microsystems, 1993:
 * "Permission to use, copy, modify, and distribute this software is freely
 * granted, provided that this notice is preserved"), in plain double
 * arithmetic, for the small angles the game uses.
 */
#include "zc210_int.h"
#include <math.h>

static const double
    S1 = -1.66666666666666324348e-01, S2 = 8.33333333332248946124e-03,
    S3 = -1.98412698298579493134e-04, S4 = 2.75573137070700676789e-06,
    S5 = -2.50507602534068634195e-08, S6 = 1.58969099521155010221e-10,
    C1 = 4.16666666666666019037e-02, C2 = -1.38888888888741095749e-03,
    C3 = 2.48015872894767294178e-05, C4 = -2.75573143513906633035e-07,
    C5 = 2.08757232129817482790e-09, C6 = -1.13596475577881948265e-11,
    invpio2 = 6.36619772367581382433e-01,
    pio2_1 = 1.57079632673412561417e+00, pio2_1t = 6.07710050650619224932e-11;

static double k_sin(double x)
{
    double z = x * x, v = z * x;
    double r = S2 + z * (S3 + z * (S4 + z * (S5 + z * S6)));
    return x + v * (S1 + z * r);
}

static double k_cos(double x)
{
    double z = x * x;
    double r = z * (C1 + z * (C2 + z * (C3 + z * (C4 + z * (C5 + z * C6)))));
    return 1.0 - (0.5 * z - z * r);
}

/* x - k pi/2, |result| <= pi/4; the quadrant */
static double reduce(double x, int *n)
{
    double k = floor(x * invpio2 + 0.5);
    *n = (int)((long long)k & 3);
    return (x - k * pio2_1) - k * pio2_1t;
}

double zc_sin(double x)
{
    int n;
    double r = reduce(x, &n);
    switch (n) {
    case 0:  return k_sin(r);
    case 1:  return k_cos(r);
    case 2:  return -k_sin(r);
    default: return -k_cos(r);
    }
}

double zc_cos(double x)
{
    int n;
    double r = reduce(x, &n);
    switch (n) {
    case 0:  return k_cos(r);
    case 1:  return -k_sin(r);
    case 2:  return -k_cos(r);
    default: return k_sin(r);
    }
}

static const double atanhi[4] = {
    4.63647609000806093515e-01, 7.85398163397448278999e-01,
    9.82793723247329054082e-01, 1.57079632679489655800e+00,
};
static const double atanlo[4] = {
    2.26987774529616870924e-17, 3.06161699786838301793e-17,
    1.39033110312309984516e-17, 6.12323399573676603587e-17,
};
static const double aT[11] = {
    3.33333333333329318027e-01, -1.99999999998764832476e-01,
    1.42857142725034663711e-01, -1.11111104054623557880e-01,
    9.09088713343650656196e-02, -7.69187620504482999495e-02,
    6.66107313738753120669e-02, -5.83357013379057348645e-02,
    4.97687799461593236017e-02, -3.65315727442169155270e-02,
    1.62858201153657823623e-02,
};

static double zc_atan(double x)
{
    bool neg = x < 0;
    double ax = neg ? -x : x;
    int id;
    if (ax < 0.4375) {
        id = -1;
    } else if (ax < 0.6875) {
        id = 0;
        ax = (2.0 * ax - 1.0) / (2.0 + ax);
    } else if (ax < 1.1875) {
        id = 1;
        ax = (ax - 1.0) / (ax + 1.0);
    } else if (ax < 2.4375) {
        id = 2;
        ax = (ax - 1.5) / (1.0 + 1.5 * ax);
    } else {
        id = 3;
        ax = -1.0 / ax;
    }
    double z = ax * ax, w = z * z;
    double s1 = z * (aT[0] + w * (aT[2] + w * (aT[4] + w * (aT[6] + w * (aT[8] + w * aT[10])))));
    double s2 = w * (aT[1] + w * (aT[3] + w * (aT[5] + w * (aT[7] + w * aT[9]))));
    double r;
    if (id < 0)
        r = ax - ax * (s1 + s2);
    else
        r = atanhi[id] - ((ax * (s1 + s2) - atanlo[id]) - ax);
    return neg ? -r : r;
}

double zc_atan2(double y, double x)
{
    const double pi = 3.14159265358979311600e+00, pi_o_2 = 1.57079632679489655800e+00;
    if (x == 0.0) {
        if (y == 0.0)
            return 0.0;
        return y > 0 ? pi_o_2 : -pi_o_2;
    }
    double a = zc_atan(y / x);
    if (x > 0)
        return a;
    return y >= 0 ? a + pi : a - pi;
}
