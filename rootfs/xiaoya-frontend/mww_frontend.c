/*
 * mww_frontend.c - see mww_frontend.h for the contract, feature
 * scale, and measured agreement with pymicro-features.
 *
 * Pipeline (all constants below were fitted by black-box numeric
 * comparison against the installed pymicro-features package on
 * mww-train/data/test clips plus synthetic probes; no reference
 * source was used):
 *
 *   480-sample periodic Hann window, hop 160
 *   512-point FFT, power spectrum
 *   40 triangular mel filters, 125-7500 Hz (HTK mel scale),
 *     weights linear in Hz between exact mel-spaced points
 *   per-channel noise estimate M smoothed in the magnitude
 *     domain:  M += alpha * (sqrt(P) - M),
 *     alpha = 0.030 (even channels) / 0.075 (odd channels)
 *   spectral subtraction with floor:
 *     y = max(P - M^2, 0.05 * P)
 *   PCAN-style gain + log compression:
 *     v = 2.8 * ln(y) - 2.66 * ln(M^2 + 5623.4) + 8.7
 *   hard zero below v = 7 (the reference output is exactly 0
 *     for ~68% of speech bins and jumps to >= 5.195 when
 *     nonzero; a threshold near 7 on this fitted scale best
 *     reproduces that sparsity), clamp above at 26.
 *
 * P is in raw int16^2 FFT-power units (no normalisation), which
 * is what the fitted offset 5623.4 and constant 8.7 refer to.
 * Do not rescale the input without refitting: PCAN makes the
 * output only weakly level-dependent, but the offset term is
 * calibrated for int16 sample values.
 */
#include "mww_frontend.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FE_ALPHA_EVEN   0.030f
#define FE_ALPHA_ODD    0.075f
#define FE_FLOOR        0.05f
#define FE_LOG_A        2.8f
#define FE_LOG_B        2.66f     /* 2.8 * PCAN strength 0.95 */
#define FE_PCAN_OFFSET  5623.4f
#define FE_LOG_C        8.7f
#define FE_ZERO_THRESH  7.0f
#define FE_MAX          26.0f
#define FE_FMIN         125.0
#define FE_FMAX         7500.0

static double hz_to_mel(double f)  { return 2595.0 * log10(1.0 + f / 700.0); }
static double mel_to_hz(double m)  { return 700.0 * (pow(10.0, m / 2595.0) - 1.0); }

/* Fast natural log for positive floats (feature path only):
 * exponent/mantissa split + atanh series on [sqrt(1/2), sqrt(2)).
 * Max error ~1e-5 relative, far below the fitted-constant
 * uncertainty; replaces 80 logf() calls per second. */
static float fe_logf(float x)
{
    union { float f; uint32_t u; } v = { x };
    int e = (int)((v.u >> 23) & 0xff) - 127;
    float m, t, t2;
    v.u = (v.u & 0x007fffffu) | 0x3f800000u;   /* m in [1,2) */
    m = v.f;
    if (m > 1.41421356f) { m *= 0.5f; e++; }    /* m in [0.707,1.414) */
    t = (m - 1.0f) / (m + 1.0f);
    t2 = t * t;
    return 0.69314718f * (float)e
         + 2.0f * t * (1.0f + t2 * (0.33333333f + t2 * (0.2f + t2 * 0.14285714f)));
}

void mww_fe_init(mww_frontend_t *fe)
{
    int i, j, k;
    double mel_lo = hz_to_mel(FE_FMIN), mel_hi = hz_to_mel(FE_FMAX);
    double pts[MWW_FE_CHANNELS + 2];

    for (i = 0; i < MWW_FE_WINDOW; i++)
        fe->hann[i] = (float)(0.5 - 0.5 * cos(2.0 * M_PI * i / MWW_FE_WINDOW));

    for (i = 0; i < MWW_FE_FFT / 2; i++) {
        double a = -2.0 * M_PI * i / MWW_FE_FFT;
        fe->tw_re[i] = (float)cos(a);
        fe->tw_im[i] = (float)sin(a);
    }

    for (i = 0; i < MWW_FE_CHANNELS + 2; i++)
        pts[i] = mel_to_hz(mel_lo + (mel_hi - mel_lo) * i / (MWW_FE_CHANNELS + 1));

    for (j = 0; j < MWW_FE_CHANNELS; j++) {
        double lo = pts[j], ctr = pts[j + 1], hi = pts[j + 2];
        int start = -1, count = 0;
        for (k = 0; k <= MWW_FE_FFT / 2; k++) {
            double f = (double)k * MWW_FE_SAMPLE_RATE / MWW_FE_FFT;
            double w;
            if (f <= lo || f >= hi)
                continue;
            w = (f < ctr) ? (f - lo) / (ctr - lo) : (hi - f) / (hi - ctr);
            if (w <= 0.0)
                continue;
            if (start < 0)
                start = k;
            if (count < MWW_FE_FB_MAX_WIDTH && k == start + count)
                fe->fb_weight[j][count++] = (float)w;
        }
        fe->fb_start[j] = (start < 0) ? 0 : start;
        fe->fb_count[j] = count;
    }

    mww_fe_reset(fe);
}

void mww_fe_reset(mww_frontend_t *fe)
{
    memset(fe->ring, 0, sizeof(fe->ring));
    memset(fe->noise, 0, sizeof(fe->noise));
    fe->ring_pos = 0;
    fe->total = 0;
}

/* Iterative radix-2 FFT of length n (256 or 512), in place. */
static void fe_fft_n(mww_frontend_t *fe, int n)
{
    int i, j, len;
    for (i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            float tr = fe->fft_re[i], ti = fe->fft_im[i];
            fe->fft_re[i] = fe->fft_re[j]; fe->fft_im[i] = fe->fft_im[j];
            fe->fft_re[j] = tr;            fe->fft_im[j] = ti;
        }
    }
    for (len = 2; len <= n; len <<= 1) {
        int half = len >> 1;
        int step = MWW_FE_FFT / len;
        int base, k;
        for (base = 0; base < n; base += len) {
            for (k = 0; k < half; k++) {
                float wr = fe->tw_re[k * step];
                float wi = fe->tw_im[k * step];
                int a = base + k, b = base + k + half;
                float br = fe->fft_re[b] * wr - fe->fft_im[b] * wi;
                float bi = fe->fft_re[b] * wi + fe->fft_im[b] * wr;
                fe->fft_re[b] = fe->fft_re[a] - br;
                fe->fft_im[b] = fe->fft_im[a] - bi;
                fe->fft_re[a] += br;
                fe->fft_im[a] += bi;
            }
        }
    }
}

static void fe_emit_frame(mww_frontend_t *fe, mww_fe_frame_cb cb, void *ctx)
{
    float power[MWW_FE_FFT / 2 + 1];
    float feat[MWW_FE_CHANNELS];
    int i, j, k;

    /* Real-input FFT via even/odd packing into a 256-point
     * complex FFT (half the butterflies of the naive 512):
     * z[n] = x[2n] + i*x[2n+1], then split E/O spectra and
     * recombine X[k] = E[k] + W512^k * O[k] for k = 0..256.
     * ring[] holds the last WINDOW samples in linear order. */
    for (i = 0; i < MWW_FE_FFT / 2; i++) {
        int e = 2 * i, o = 2 * i + 1;
        fe->fft_re[i] = (e < MWW_FE_WINDOW) ? fe->ring[e] * fe->hann[e] : 0.0f;
        fe->fft_im[i] = (o < MWW_FE_WINDOW) ? fe->ring[o] * fe->hann[o] : 0.0f;
    }
    fe_fft_n(fe, MWW_FE_FFT / 2);
    for (k = 0; k <= MWW_FE_FFT / 2; k++) {
        int km = (MWW_FE_FFT / 2 - k) & (MWW_FE_FFT / 2 - 1);
        float zr = fe->fft_re[k & (MWW_FE_FFT / 2 - 1)];
        float zi = fe->fft_im[k & (MWW_FE_FFT / 2 - 1)];
        float mr = fe->fft_re[km], mi = -fe->fft_im[km]; /* conj(Z[-k]) */
        float er = 0.5f * (zr + mr), ei = 0.5f * (zi + mi);
        float orr = 0.5f * (zi - mi), oi = -0.5f * (zr - mr);
        float wr = (k < MWW_FE_FFT / 2) ? fe->tw_re[k] : -1.0f;
        float wi = (k < MWW_FE_FFT / 2) ? fe->tw_im[k] : 0.0f;
        float xr = er + orr * wr - oi * wi;
        float xi = ei + orr * wi + oi * wr;
        power[k] = xr * xr + xi * xi;
    }

    for (j = 0; j < MWW_FE_CHANNELS; j++) {
        float p = 0.0f, m, alpha, y, v;
        int start = fe->fb_start[j], count = fe->fb_count[j];
        for (k = 0; k < count; k++)
            p += fe->fb_weight[j][k] * power[start + k];

        m = sqrtf(p);
        alpha = (j & 1) ? FE_ALPHA_ODD : FE_ALPHA_EVEN;
        fe->noise[j] += alpha * (m - fe->noise[j]);

        y = p - fe->noise[j] * fe->noise[j];
        if (y < FE_FLOOR * p)
            y = FE_FLOOR * p;
        if (y <= 0.0f) {
            feat[j] = 0.0f;
            continue;
        }
        v = FE_LOG_A * fe_logf(y)
          - FE_LOG_B * fe_logf(fe->noise[j] * fe->noise[j] + FE_PCAN_OFFSET)
          + FE_LOG_C;
        if (v < FE_ZERO_THRESH)
            v = 0.0f;
        else if (v > FE_MAX)
            v = FE_MAX;
        feat[j] = v;
    }
    if (cb)
        cb(ctx, feat);
}

int mww_fe_push(mww_frontend_t *fe, const int16_t *samples, int n,
                mww_fe_frame_cb cb, void *ctx)
{
    int emitted = 0;
    /* ring[] is a linear history of the last WINDOW samples;
     * ring_pos counts samples staged toward the next frame
     * (already copied into the tail after the memmove). */
    while (n > 0) {
        if (fe->total < MWW_FE_WINDOW) {
            int take = MWW_FE_WINDOW - (int)fe->total;
            if (take > n) take = n;
            memcpy(fe->ring + fe->total, samples, take * sizeof(int16_t));
            fe->total += take; samples += take; n -= take;
            if (fe->total == MWW_FE_WINDOW) {
                fe_emit_frame(fe, cb, ctx);
                emitted++;
                fe->ring_pos = 0;
            }
            continue;
        }
        if (fe->ring_pos == 0)
            memmove(fe->ring, fe->ring + MWW_FE_STEP,
                    (MWW_FE_WINDOW - MWW_FE_STEP) * sizeof(int16_t));
        {
            int take = MWW_FE_STEP - fe->ring_pos;
            if (take > n) take = n;
            memcpy(fe->ring + (MWW_FE_WINDOW - MWW_FE_STEP) + fe->ring_pos,
                   samples, take * sizeof(int16_t));
            fe->ring_pos += take; fe->total += take;
            samples += take; n -= take;
            if (fe->ring_pos == MWW_FE_STEP) {
                fe->ring_pos = 0;
                fe_emit_frame(fe, cb, ctx);
                emitted++;
            }
        }
    }
    return emitted;
}
