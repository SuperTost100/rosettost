/* The host C library's long double results for the transcendental cases in x86sem_cases.c,
 * printed the same way (rounded to double). The x86 lifter computes FSIN, FCOS, FPTAN, FPATAN,
 * F2XM1, FYL2X and FYL2XP1 with these functions, so the lifted output must match this program
 * when it is built for the host by crates/rosettost-cli/tests/e2e_x86_semantics.rs. */
#include <math.h>
#include <stdio.h>
#include <string.h>

static unsigned long long bits(long double v) {
    double d = (double)v;
    unsigned long long u;
    memcpy(&u, &d, 8);
    return u;
}
static void one(const char *name, long double v) { printf("%s=%016llx\n", name, bits(v)); }
static void two(const char *name, long double st0, long double st1) {
    printf("%s=%016llx %016llx\n", name, bits(st0), bits(st1));
}

int main(void) {
    one("fsin_0_5", sinl(0.5L));
    one("fsin_3", sinl(3.0L));
    one("fsin_m1e5", sinl(-1e5L));
    one("fcos_0_5", cosl(0.5L));
    one("fcos_2", cosl(2.0L));
    two("fsincos_0_7", cosl(0.7L), sinl(0.7L));
    two("fptan_0_6", 1.0L, tanl(0.6L));
    one("fpatan_1_m2", atan2l(1.0L, -2.0L));
    one("f2xm1_0_3", expm1l(0.3L * 0.693147180559945309417232121458176568L));
    one("f2xm1_m0_75", expm1l(-0.75L * 0.693147180559945309417232121458176568L));
    one("fyl2x_10_0_5", 0.5L * log2l(10.0L));
    one("fyl2xp1_0_01_2", 2.0L * (log1pl(0.01L) * 1.44269504088896340735992468100189214L));
    return 0;
}
