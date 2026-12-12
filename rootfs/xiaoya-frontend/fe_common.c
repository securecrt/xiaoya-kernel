#define _GNU_SOURCE
#include "fe_common.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>

static double t0_mono;

double fe_now_mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}
void fe_time_init(void) { t0_mono = fe_now_mono(); }
double fe_elapsed(void) { return fe_now_mono() - t0_mono; }
void fe_log(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    /* The sherpa worker logs too: keep whole lines atomic. */
    flockfile(stdout);
    printf("t=%.2f ", fe_now_mono() - t0_mono);
    vprintf(fmt, ap);
    putchar('\n');
    fflush(stdout);
    funlockfile(stdout);
    va_end(ap);
}
double clampd(double v, double lo, double hi)
{ return v < lo ? lo : (v > hi ? hi : v); }
double soft_knee(double v, double knee, double ceil)
{
    double a = fabs(v);
    if (a <= knee) return v;
    double y = knee + (ceil - knee) * tanh((a - knee) /
                                            (ceil - knee));
    return v < 0 ? -y : y;
}
double rms_db_of(double sumsq, int n)
{ return sumsq > 0 ? 10.0 * log10(sumsq / n) : -120.0; }
