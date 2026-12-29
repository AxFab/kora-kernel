/*
 *      This file is part of the KoraOS project.
 *  Copyright (C) 2015  <Fabien Bavent>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU Affero General Public License as
 *  published by the Free Software Foundation, either version 3 of the
 *  License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Affero General Public License for more details.
 *
 *  You should have received a copy of the GNU Affero General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 *   - - - - - - - - - - - - - - -
 *
 * The mathematical functions, and the FPU with several threads and processes.
 *
 * On Kora it's started by `scripts/test-libm.sh`, and by the name `test-libm` on
 * the terminal. It runs on Linux too: `cc -std=c11 tests/libm/libm.c -lm -lpthread`.
 * It starts itself again by system() for the processes. The programs given as
 * arguments, such as `test-double` and `test-float` of openlibm, are run at the end.
 */
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

#define WORKERS 4

/* Only a constant with GCC and glibc */
#ifdef __GLIBC__
# undef FLT_ROUNDS
# define FLT_ROUNDS (fegetround() == FE_TONEAREST ? 1 : fegetround() == FE_UPWARD ? 2 : fegetround() == FE_DOWNWARD ? 3 : 0)
#endif

/* The kernel gives us no argument, so those can be chosen when we compile */
#ifndef PROGRAMS
# define PROGRAMS NULL
#endif
static const char *programs[] = { PROGRAMS, NULL };

static int total, failed;
static volatile sig_atomic_t signals;
static double expected[WORKERS];

static void report(const char *name, int success)
{
    ++total;
    if (!success)
        ++failed;
    printf("%s libm: %s\n", success ? "[ OK ]" : "[FAIL]", name);
    fflush(stdout);
}

/* Is it the right value, except for the last bits? */
static int near(double value, double result)
{
    return fabs(value - result) <= fabs(result) * 4 * DBL_EPSILON;
}

/* The result depends on all the steps, and on the registers */
static double compute(int seed, int count)
{
    double sum = seed, x = seed + 0.5;
    for (int i = 0; i < count; ++i) {
        x = fmod(x * 1.37 + 0.11, 20.0) + 0.01;
        sum += sin(x) * cos(sum) + sqrt(x) * exp(-x) + log(x) + pow(x, 0.3) + atan2(x, sum + 1.0);
        sum = remainder(sum, 1000.0);
    }
    return sum;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=- */

static void check_functions(void)
{
    volatile double zero = 0.0, one = 1.0, two = 2.0;
    int exp, quo;
    double part;
    report("sqrt", sqrt(two) == 1.4142135623730951 && sqrt(one * 1e100) == 1e50 && isnan(sqrt(-one)));
    int success = near(sin(one), 0.84147098480789651) && near(cos(one), 0.54030230586813972);
    success = success && near(tan(one), 1.5574077246549022) && near(sin(one * 1e22), -0.85220084976718880);
    report("sin, cos, tan", success);
    success = near(asin(one / 2), 0.52359877559829887) && near(acos(one / 2), 1.0471975511965979);
    success = success && near(atan(one), 0.78539816339744831) && near(atan2(-one, -one), -2.3561944901923449);
    report("asin, acos, atan, atan2", success);
    success = near(exp2(one * 10), 1024.0) && near(log2(one * 1024), 10.0) && near(log(two), 0.69314718055994531);
    success = success && near(log10(one * 1000), 3.0) && near(expm1(one), 1.7182818284590452);
    report("exp2, log2, log, log10, expm1", success);
    success = near(pow(two, 0.5), 1.4142135623730951) && pow(-two, 3.0) == -8.0 && pow(zero, 0.0) == 1.0;
    report("pow", success && isnan(pow(-two, 0.5)) && near(cbrt(one * 27), 3.0) && near(hypot(3.0, 4.0 * one), 5.0));
    success = near(sinh(one), 1.1752011936438015) && near(cosh(one), 1.5430806348152438) && near(tanh(one), 0.76159415595576489);
    report("sinh, cosh, tanh", success);
    success = near(erf(one), 0.84270079294971487) && near(tgamma(one * 5), 24.0) && near(lgamma(one * 10), 12.801827480081469);
    report("erf, tgamma, lgamma", success);
    success = floor(-one * 1.5) == -2.0 && ceil(-one * 1.5) == -1.0 && trunc(-one * 1.5) == -1.0 && round(-one * 1.5) == -2.0;
    success = success && rint(one * 2.5) == 2.0 && lround(one * 2.5) == 3 && llrint(one * 1e15) == 1000000000000000LL;
    report("floor, ceil, trunc, round, rint", success);
    success = frexp(one * 24, &exp) == 0.75 && exp == 5 && ldexp(one * 0.75, 5) == 24.0 && modf(one * 2.25, &part) == 0.25;
    success = success && part == 2.0 && ilogb(zero) == FP_ILOGB0 && ilogb(one * 9) == 3 && fmod(one * 7, 4.0) == 3.0;
    report("frexp, ldexp, modf, ilogb, fmod", success);
    // QEMU 8.2 only gives the last bit of the quotient (instruction FPREM1)
    success = remquo(one * 5, 2.0, &quo) == 1.0 && (quo & 7) == 2;
    report("remquo", success && remquo(-one * 7, 2.0, &quo) == 1.0 && (quo & 7) == 4);
    volatile float root = sqrtf(2.0f * (float)one); // Without the precision of a register
    success = root == 1.41421356f && fabsf(sinf((float)one) - 0.841470985f) < 1e-7f;
    success = success && fabsl(sinl(one) - 0.841470984807896506652L) < 1e-18L && fabsl(expl(one) - 2.71828182845904523536L) < 1e-18L;
    report("float and long double", success);
    success = isinf(one / zero) && isinf((long double)one / zero) && isnan((long double)zero / zero) && !isnan(one / zero);
    success = success && isfinite((long double)one) && !isfinite((long double)one / zero) && isnormal((long double)one);
    success = success && fpclassify(zero) == FP_ZERO && fpclassify(DBL_MIN / two) == FP_SUBNORMAL && fpclassify(one) == FP_NORMAL;
    success = success && fpclassify(one / zero) == FP_INFINITE && fpclassify(zero / zero) == FP_NAN && signbit(-zero);
    report("isinf, isnan, fpclassify", success);
}

static void check_environment(void)
{
    volatile double zero = 0.0, one = 1.0, three = 3.0;
    fenv_t env;
    feclearexcept(FE_ALL_EXCEPT);
    volatile double value = one / zero;
    int success = value > 1.0 && fetestexcept(FE_DIVBYZERO | FE_INVALID) == FE_DIVBYZERO;
    value = zero / zero;
    success = success && fetestexcept(FE_INVALID) && feclearexcept(FE_ALL_EXCEPT) == 0 && fetestexcept(FE_ALL_EXCEPT) == 0;
    report("exceptions of <fenv.h>", success);

    success = FLT_ROUNDS == 1 && fesetround(FE_UPWARD) == 0 && fegetround() == FE_UPWARD && FLT_ROUNDS == 2;
    volatile double up = one / three;
    success = success && rint(one * 2.1) == 3.0 && fesetround(FE_DOWNWARD) == 0 && FLT_ROUNDS == 3;
    volatile double down = one / three;
    success = success && rint(one * 2.9) == 2.0 && down < up && fesetround(FE_TOWARDZERO) == 0 && FLT_ROUNDS == 0;
    report("rounding modes", success);
    success = fegetenv(&env) == 0 && fesetenv(FE_DFL_ENV) == 0 && fegetround() == FE_TONEAREST;
    success = success && fesetenv(&env) == 0 && fegetround() == FE_TOWARDZERO && fesetenv(FE_DFL_ENV) == 0;
    report("fegetenv, fesetenv", success);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=- */

static int thread_compute(void *arg)
{
    int id = (int)(size_t)arg;
    for (int i = 0; i < 10; ++i) {
        if (compute(id, 20000) != expected[id])
            return 1;
        thrd_yield();
    }
    return 0;
}

static void on_signal(int signum)
{
    signal(signum, on_signal);
    // Use the registers, with another rounding mode
    fesetround(FE_UPWARD);
    if (compute(3, 10) != 0.0)
        ++signals;
}

/* One process of a pipeline: they all compute, and each one tells it to the next */
static int worker(int id)
{
    int lines = 0;
    char buf[32];
    double first = compute(id, 20000);
    int success = 1;
    for (int i = 0; i < 10; ++i)
        success = success && compute(id, 20000) == first;
    // The first one doesn't have any input
    while (id != 0 && fgets(buf, sizeof(buf), stdin) != NULL) {
        lines++;
        if (id != WORKERS - 1)
            printf("%s", buf);
    }
    if (id == WORKERS - 1)
        return success && lines == id ? 42 : 1;
    if (success)
        printf("%d %.17g\n", id, first);
    return 0;
}

static void check_tasks(const char *self)
{
    thrd_t threads[WORKERS];
    char cmd[256];
    int code, success = 1;
    for (int i = 0; i < WORKERS; ++i)
        expected[i] = compute(i, 20000);
    for (int i = 0; i < WORKERS; ++i)
        success = thrd_create(&threads[i], thread_compute, (void *)(size_t)i) == thrd_success && success;
    success = compute(1, 20000) == expected[1] && success;
    for (int i = 0; i < WORKERS; ++i)
        success = thrd_join(threads[i], &code) == thrd_success && code == 0 && success;
    report("several threads compute at once", success);

    cmd[0] = '\0';
    for (int i = 0; i < WORKERS; ++i)
        sprintf(cmd + strlen(cmd), "%s%s worker %d", i == 0 ? "" : " | ", self, i);
    report("several processes compute at once", system(cmd) >> 8 == 42);

    signal(SIGINT, on_signal);
    double before = 1.0, sum = 0.0;
    for (int i = 0; i < 100; ++i) {
        before = before * 1.01;
        raise(SIGINT);
        sum += before;
    }
    signal(SIGINT, SIG_DFL);
    success = signals == 100 && fegetround() == FE_TONEAREST;
    double again = 0.0;
    for (int i = 0; i < 100; ++i)
        again += pow(1.01, i + 1);
    report("compute around a signal", success && fabs(sum - again) < 1e-9);
}

int main(int argc, char **argv)
{
    if (argc > 2 && strcmp(argv[1], "worker") == 0)
        return worker(atoi(argv[2]));

    check_functions();
    check_environment();
    check_tasks(argv[0]);
    for (int i = 1; i < argc; ++i)
        report(argv[i], system(argv[i]) == 0);
    for (int i = 0; argc < 2 && programs[i] != NULL; ++i)
        report(programs[i], system(programs[i]) == 0);
    printf("[DONE] %s: %d checks, %d failed\n", failed ? "failure" : "success", total, failed);
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
