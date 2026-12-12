/*
 * mww_frontend.h - self-written microfrontend for microWakeWord.
 *
 * Streaming 16 kHz int16 PCM in (arbitrary chunk sizes), one
 * 40-channel feature frame out every 10 ms (160 samples), first
 * frame once 480 samples (30 ms window) have been seen.  Frame k
 * covers input samples [160k, 160k+480).
 *
 * Feature scale: identical to the training features.  Training used
 * pymicro-features MicroFrontend() defaults (40 mel channels,
 * 125-7500 Hz, 30 ms window / 10 ms step, PCAN); its output equals
 * the underlying uint16 frontend values times 0.0390625 (1/25.6),
 * i.e. roughly 0..26.  This frontend emits floats on that same
 * scale directly - do NOT multiply by 0.0390625 again.
 *
 * This is an independent reimplementation (Hann window, 512-point
 * FFT, triangular mel filterbank, magnitude-domain noise estimate
 * with even/odd smoothing, spectral subtraction with a 5% floor,
 * PCAN-style gain, log compression with a hard zero threshold),
 * with constants fitted by black-box comparison against the
 * installed pymicro-features package.  It is not bit-exact: on
 * held-out data/test positives it matches pymicro-features with
 * correlation ~0.988 and mean absolute error ~0.42 (feature units,
 * full scale ~26); see mww_frontend_eval.py to reproduce, and the
 * model-detection numbers recorded there / in the commit notes.
 *
 * State (noise estimate) adapts over time exactly like the
 * reference: keep one frontend instance running continuously for
 * a live stream, and mww_fe_reset() only between unrelated clips.
 * Leading silence matters - a clip that starts mid-speech produces
 * different (hotter) early frames than the same speech after
 * silence, in both implementations.
 *
 * No allocation, no globals: the caller owns mww_frontend_t
 * (a few KB, fine on the stack or static).  Not thread-safe per
 * instance; use one instance per stream.
 */
#ifndef MWW_FRONTEND_H
#define MWW_FRONTEND_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MWW_FE_SAMPLE_RATE   16000
#define MWW_FE_WINDOW        480   /* 30 ms */
#define MWW_FE_STEP          160   /* 10 ms */
#define MWW_FE_CHANNELS      40
#define MWW_FE_FFT           512
#define MWW_FE_FB_MAX_WIDTH  64    /* widest mel triangle, FFT bins */

/* Called once per emitted frame; feat[40] is only valid during
 * the call - copy it if it must outlive the callback. */
typedef void (*mww_fe_frame_cb)(void *ctx, const float feat[MWW_FE_CHANNELS]);

typedef struct {
    /* input ring: last MWW_FE_WINDOW samples */
    int16_t ring[MWW_FE_WINDOW];
    int     ring_pos;        /* next write position */
    long    total;           /* samples seen since reset */
    /* adaptive noise estimate, magnitude (sqrt-power) domain */
    float   noise[MWW_FE_CHANNELS];
    /* tables built by mww_fe_init() */
    float   hann[MWW_FE_WINDOW];
    float   tw_re[MWW_FE_FFT / 2];
    float   tw_im[MWW_FE_FFT / 2];
    int     fb_start[MWW_FE_CHANNELS];
    int     fb_count[MWW_FE_CHANNELS];
    float   fb_weight[MWW_FE_CHANNELS][MWW_FE_FB_MAX_WIDTH];
    /* FFT scratch */
    float   fft_re[MWW_FE_FFT];
    float   fft_im[MWW_FE_FFT];
} mww_frontend_t;

/* Build tables and reset state.  Call once per instance. */
void mww_fe_init(mww_frontend_t *fe);

/* Clear stream state (ring + noise estimate), keep tables. */
void mww_fe_reset(mww_frontend_t *fe);

/* Feed n int16 samples (any chunk size, including 1).  cb is
 * invoked synchronously for each completed 10 ms frame.
 * Returns the number of frames emitted. */
int mww_fe_push(mww_frontend_t *fe, const int16_t *samples, int n,
                mww_fe_frame_cb cb, void *ctx);

/* Quantise one feature frame for the int8 streaming model
 * (input [1,3,40], scale 26/255 = 0.10196079, zero-point -128,
 * as in mww-train/models/xiaoya_xiaoya.tflite).  Rounds to
 * nearest and clamps; note the Python eval path truncates
 * instead, a difference of at most 1 LSB. */
static inline void mww_fe_quantize_int8(const float feat[MWW_FE_CHANNELS],
                                        int8_t out[MWW_FE_CHANNELS])
{
    int i;
    for (i = 0; i < MWW_FE_CHANNELS; i++) {
        float q = feat[i] * (255.0f / 26.0f) - 128.0f;
        int v = (int)(q >= 0.0f ? q + 0.5f : q - 0.5f);
        if (v < -128) v = -128;
        if (v > 127)  v = 127;
        out[i] = (int8_t)v;
    }
}

#ifdef __cplusplus
}
#endif
#endif /* MWW_FRONTEND_H */
