/* aec-test.c - synthetic echo-cancellation check for the trimmed
 * SpeexDSP build (echo + preprocess only). Host x86_64, same
 * sources as the aarch64 static lib. See README.md / AEC-EVAL.md.
 *
 * Signal model, 16 kHz mono, 20 ms frames (320 samples):
 *   far  = low-passed, amplitude-modulated noise (speech/music-like,
 *          deterministic LCG, no files needed)
 *   echo = far delayed 32 ms, gain 0.35, plus two weaker taps
 *          (+11 ms / 0.12, +37 ms / 0.05) as a crude room tail,
 *          lightly low-passed (speaker/mic colouration)
 *   mic  = echo (+ near-end in the double-talk phase)
 * Filter length 3200 samples = 200 ms tail, so the 32 ms bulk
 * delay sits inside the adaptive filter, as it must on the box.
 *
 * Reports ERLE = 10*log10(P_mic / P_out) over the steady-state
 * window (last 3 s of the far-only phase), for echo-only and for
 * echo+preprocess (residual-echo suppression), then a double-talk
 * phase checking the near-end signal survives (correlation and
 * level ratio vs the clean near signal). Exit 0 iff the
 * echo+preprocess ERLE >= 15 dB and double-talk correlation > 0.7.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "speex/speex_echo.h"
#include "speex/speex_preprocess.h"

#define RATE        16000
#define FRAME       320            /* 20 ms */
#define TAIL        3200           /* 200 ms adaptive filter */
#define FAR_SECS    10
#define DT_SECS     4
#define DELAY       512            /* 32 ms bulk delay */
#define MAXS        (RATE * (FAR_SECS + DT_SECS) + RATE)

static uint32_t lcg = 123456789u;
static float frand(void)           /* uniform in [-1, 1) */
{
    lcg = lcg * 1664525u + 1013904223u;
    return (float)((lcg >> 9) & 0x7fffffu) / 4194304.0f - 1.0f;
}

static int16_t clip16(float v)
{
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)lrintf(v);
}

static float far_buf[MAXS], mic_buf[MAXS], near_buf[MAXS];

static void synth(int total)
{
    float lp = 0.0f, lp2 = 0.0f, echo_lp = 0.0f;
    float nlp = 0.0f;
    int i;
    for (i = 0; i < total; i++) {
        float t = (float)i / RATE;
        /* far-end: gated, modulated, low-passed noise ~ -14 dBFS RMS */
        float gate = (fmodf(t, 1.7f) < 1.25f) ? 1.0f : 0.08f;
        float am = 0.65f + 0.35f * sinf(2.0f * (float)M_PI * 3.1f * t);
        lp += 0.28f * (frand() - lp);
        lp2 += 0.28f * (lp - lp2);
        far_buf[i] = 26000.0f * gate * am * lp2;

        /* echo path: bulk delay + taps, one-pole colouration */
        float e = 0.0f;
        if (i >= DELAY)        e += 0.35f * far_buf[i - DELAY];
        if (i >= DELAY + 176)  e += 0.12f * far_buf[i - DELAY - 176];
        if (i >= DELAY + 592)  e += 0.05f * far_buf[i - DELAY - 592];
        echo_lp += 0.55f * (e - echo_lp);
        mic_buf[i] = echo_lp;

        /* near-end (double-talk phase only): harmonic stack with
         * vibrato + a little breath noise, different LCG stream
         * phase so it is uncorrelated with the far end. */
        float f0 = 130.0f + 18.0f * sinf(2.0f * (float)M_PI * 0.7f * t);
        float ph = 2.0f * (float)M_PI * f0 * t;
        nlp += 0.15f * (frand() - nlp);
        near_buf[i] = 5200.0f * sinf(ph) + 2600.0f * sinf(2.0f * ph)
                    + 1300.0f * sinf(3.0f * ph) + 2600.0f * nlp;
    }
}

/* Run one configuration; returns steady-state ERLE in dB and, when
 * dt_corr/dt_ratio are non-NULL, double-talk metrics. */
static double run(int use_preprocess, double *dt_corr, double *dt_ratio)
{
    int far_n = RATE * FAR_SECS, total = RATE * (FAR_SECS + DT_SECS);
    SpeexEchoState *echo = speex_echo_state_init(FRAME, TAIL);
    SpeexPreprocessState *pre = NULL;
    int rate = RATE, i;
    double p_mic = 0.0, p_out = 0.0;
    int win_start = far_n - 3 * RATE;
    static float out_dt[RATE * DT_SECS];
    int n_dt = 0;

    speex_echo_ctl(echo, SPEEX_ECHO_SET_SAMPLING_RATE, &rate);
    if (use_preprocess) {
        int on = 1, off = 0;
        pre = speex_preprocess_state_init(FRAME, RATE);
        speex_preprocess_ctl(pre, SPEEX_PREPROCESS_SET_ECHO_STATE, echo);
        speex_preprocess_ctl(pre, SPEEX_PREPROCESS_SET_DENOISE, &on);
        speex_preprocess_ctl(pre, SPEEX_PREPROCESS_SET_AGC, &off);
        speex_preprocess_ctl(pre, SPEEX_PREPROCESS_SET_VAD, &off);
    }

    for (i = 0; i + FRAME <= total; i += FRAME) {
        int16_t rec[FRAME], play[FRAME], out[FRAME];
        int j, dt = (i >= far_n);
        for (j = 0; j < FRAME; j++) {
            float m = mic_buf[i + j] + (dt ? near_buf[i + j] : 0.0f);
            rec[j] = clip16(m);
            play[j] = clip16(far_buf[i + j]);
        }
        speex_echo_cancellation(echo, rec, play, out);
        if (pre)
            speex_preprocess_run(pre, out);
        if (!dt && i >= win_start) {
            for (j = 0; j < FRAME; j++) {
                double m = mic_buf[i + j];
                p_mic += m * m;
                p_out += (double)out[j] * out[j];
            }
        }
        if (dt) {
            for (j = 0; j < FRAME; j++)
                out_dt[n_dt++] = out[j];
        }
    }
    if (pre) speex_preprocess_state_destroy(pre);
    speex_echo_state_destroy(echo);
    if (dt_corr || dt_ratio) {
        /* Preprocess overlap-add delays the output, so correlate
         * over a lag search instead of assuming zero lag. Skip
         * the first 1 s (re-adaptation) of the double-talk phase. */
        int lag, best_lag = 0, start = RATE, end = n_dt - FRAME;
        double best = -2.0, s_yy = 0.0, s_xx = 0.0;
        for (lag = -FRAME; lag <= FRAME; lag++) {
            double s_xy = 0.0, a = 0.0, b = 0.0;
            for (i = start; i < end; i++) {
                double x = near_buf[far_n + i - lag], y = out_dt[i];
                s_xy += x * y; a += x * x; b += y * y;
            }
            if (s_xy / sqrt(a * b) > best) {
                best = s_xy / sqrt(a * b); best_lag = lag;
                s_xx = a; s_yy = b;
            }
        }
        printf("  (double-talk best lag %d samples = %.1f ms)\n",
               best_lag, best_lag * 1000.0 / RATE);
        if (dt_corr)  *dt_corr = best;
        if (dt_ratio) *dt_ratio = sqrt(s_yy / s_xx);
    }
    /* Floor at int16 quantisation noise so a fully suppressed
     * residual reports a finite lower bound, not inf. */
    {
        double floor_p = (double)(3 * RATE) * 0.25;
        return 10.0 * log10(p_mic / (p_out > floor_p ? p_out : floor_p));
    }
}

int main(void)
{
    double corr = 0.0, ratio = 0.0, erle_echo, erle_pre;
    synth(RATE * (FAR_SECS + DT_SECS));
    erle_echo = run(0, NULL, NULL);
    erle_pre = run(1, &corr, &ratio);
    printf("synthetic: 16kHz frame=320 tail=3200 (200ms) delay=32ms "
           "echo gain=0.35 + taps 0.12/0.05\n");
    printf("ERLE echo-only        : %6.2f dB (steady state, last 3 s of %d s far-only)\n",
           erle_echo, FAR_SECS);
    printf("ERLE echo+preprocess  : %6.2f dB\n", erle_pre);
    printf("double-talk near corr : %6.3f   level ratio out/near: %.3f\n",
           corr, ratio);
    if (erle_pre >= 15.0 && corr > 0.7) {
        printf("PASS (>=15 dB with preprocess, near-end preserved)\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}
