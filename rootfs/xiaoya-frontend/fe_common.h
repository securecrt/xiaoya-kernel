/* fe_common.h - shared frame constants, clock and logging for
 * the wake audio frontend modules (AUDIO-FRONTEND.md 8.7 step 1:
 * split files, no behaviour change).
 *
 * Frame clock is still the current 20 ms / 320-sample frame.
 * The 10 ms unification in 8.7 belongs to a later step; step 1
 * only moves code behind module boundaries. */
#ifndef FE_COMMON_H
#define FE_COMMON_H

#define RATE         16000
#define CHANNELS     4
#define REF_CHANNELS 2
#define REF_RATE     48000   /* loopback rate; decimated 3:1 */
#define FRAME        320     /* 20 ms */

double fe_now_mono(void);
/* Start the elapsed-time origin used by fe_log/fe_elapsed. */
void fe_time_init(void);
double fe_elapsed(void);
void fe_log(const char *fmt, ...);
double clampd(double v, double lo, double hi);
/* Soft-knee limiter: identity below knee, then
 * knee + (ceil-knee)*tanh((|v|-knee)/(ceil-knee)) with sign
 * preserved -- unit slope at the knee, asymptote at ceil,
 * so no input level hard-clips. Used by the mww feed
 * (knee 0.732 FS, ceil 1.0) and IPC audio (24000/32767). */
double soft_knee(double v, double knee, double ceil);
double rms_db_of(double sumsq, int n);

#endif
