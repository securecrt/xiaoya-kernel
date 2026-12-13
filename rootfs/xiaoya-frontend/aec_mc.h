/* aec_mc.h - per-mic multi-channel AEC + per-mic preprocess.
 *
 * 8.7 step 2: AEC moves BEFORE the beamformer, matching the
 * stock chain (8.3): capture 4 mics (4.5x pre-gain, HP, notch)
 * -> speex_echo_state_init_mc(frame=256, tail, nb_mic=4,
 * nb_speakers=2) -> one Speex preprocess per mic (residual
 * echo suppress -40/-15 dB, NS floor -5 dB) -> beam/selector.
 * The old beam-then-mono-AEC path and the standalone mono NS
 * are deleted; there is exactly one denoise pass per mic, on
 * the only path, always running (stock first-stage NS is
 * always on; the echo canceller also runs on silent reference,
 * where far=0 makes it an identity apart from its DC notch /
 * pre-emphasis pair and adaptation is frozen by Syy=0).
 *
 * Reference channels: stock feeds 2 references (ch6-7) into
 * the joint filter (libr2aec ZAec_Malloc init_mc(256,1024,
 * micNum,refNum), device.cfg ref.mics=6,7). Ours now does
 * the same with the hw:0,4 L/R loopback pair kept separate
 * (capture.c per-channel HP+FIR); the earlier mono mix was
 * a self-invented deviation. Mono content makes L==R, which
 * the joint MDF handles as one effective source; stereo
 * content keeps both paths modelled.
 *
 * Silent-reference shortcut (stock ZAec_Process): a block
 * whose reference samples are all exactly zero skips
 * echo_cancellation entirely and runs preprocess with
 * aecFlag=0 (NS only, no residual suppression from a stale
 * spectrum). Any non-zero reference sample -> full AEC +
 * residual suppression. Nothing freezes: the filter simply
 * is not stepped on digital silence, exactly as stock.
 *
 * Tail: stock tail=1024 (64 ms) with its reference in the
 * same 48k stream as the mics. Our loopback/mic pair has a
 * measured 49 ms bulk delay; capture pairs the reference
 * 40 ms early (ref_delay) so echo onset sits +9 ms into the
 * tail. The tail therefore has to cover onset+reverb from
 * that shifted origin: default 96 ms (1536 = 6x256) keeps
 * the previously measured ~100 ms window (ref+40..136 ms).
 * Offline synthetic (4 mics, taps to +75 ms past onset):
 * tail1024 per-mic ERLE 23.5-25.6 dB, tail1536 43.1-44.1 dB.
 *
 * Framing: the frontend frame stays 320 samples (20 ms);
 * the AEC block is 256 (16 ms, stock). A sample queue
 * re-blocks 320->256->320 with a fixed 192-sample prime
 * (max 320k mod 256 deficit), so output sample order is
 * preserved with constant latency: 192 queue + 256
 * preprocess (measured exactly one frame) = 448 samples
 * (28 ms) when preprocess is on, 192 when off. Delayed raw
 * mic + delayed reference frames are emitted alongside so
 * ERLE accounting and the AEC dump compare time-aligned
 * signals. Beam/selector state never feeds back into this
 * module: AEC input is always the per-mic conditioned
 * signal, so steering/selection can move during playback
 * without changing the echo-path definition (8.5).
 *
 * Staging gain ranging (11.6): SpeexDSP takes s16, stock
 * feeds float with no clamp, so near speech (conditioned
 * 4.5x peak > 1.0 FS, raw peak > -13.06 dBFS) clipped
 * before the AEC. A fixed 1/8 headroom staging was measured
 * to wreck far-field NS (Speex preprocess is absolute-scale
 * sensitive: far3m mww detect frames 148 -> 55 at 1/2
 * staging, 0 at 1/8), so the common mic+reference staging
 * scale ranges instead: 1.0 normally (far-field operating
 * point unchanged), stepping down x1/4 in the very block
 * whose staged peak would exceed 0.9 FS, and back up x4
 * after 2 s of staged peak below 0.05 FS (25 dB hysteresis
 * band, no oscillation). Mic and reference always share
 * the scale, preserving their relative gain (stock
 * +13.06 dB); the output is scaled back by 1/scale, so
 * downstream levels are scale-independent. The echo filter
 * is invariant under a common input scale; only the
 * preprocess noise estimate re-adapts after a step, which
 * happens exactly when the level regime changed anyway.
 *
 * Per-mic residual: stock preprocess_run(state,buf,mic_idx,
 * aecFlag) takes the residual spectrum per mic. Upstream
 * Speex get_residual is not multi-channel aware, so our
 * SpeexDSP build carries rootfs/aec/patches/
 * per-mic-residual.patch (last_y per channel +
 * SPEEX_PREPROCESS_SET_ECHO_CHANNEL); each preprocess here
 * is bound to its own mic index.
 */
#ifndef AEC_MC_H
#define AEC_MC_H

#include <stdint.h>
#include <speex/speex_echo.h>
#include <speex/speex_preprocess.h>
#include "fe_common.h"

#define AEC_FRAME 256                /* stock AEC block, 16 ms */
#define AEC_MICS CHANNELS            /* 4 */
#define AEC_REFS REF_CHANNELS        /* stock 2 references */
#define AEC_QUEUE_LATENCY 192        /* max 320k mod 256 deficit */
#define AEC_PRE_LATENCY AEC_FRAME    /* preprocess: 1 frame */
#define REF_HOLD_FRAMES 500          /* playback considered
                                        active 10 s past last
                                        reference energy (status
                                        only; AEC itself never
                                        gates, and nothing in
                                        the frontend freezes on
                                        playback - 8.5) */
#define AEC_STAGE_DOWN_PEAK 0.9   /* staged peak: step down */
#define AEC_STAGE_UP_PEAK   0.05  /* staged peak: quiet */
#define AEC_STAGE_UP_BLOCKS 125   /* 2 s of idle quiet to step back up to 1.0 */
#define AEC_STAGE_SESSION   0.25  /* deterministic session scale: gives 12 dB
                                   * headroom for vol=220 (peak ~1.64FS) from
                                   * the very first syllable with zero mid-word
                                   * step-down transients */
#define AEC_STAGE_MIN       (1.0 / 64.0)
#define REF_ACTIVE_DB (-78.0)        /* loopback silence is
                                        digital zero; anything
                                        above this is playback */

typedef struct {
    int use_ns;             /* per-mic preprocess as NS */
    int use_preprocess;     /* per-mic preprocess w/ residual */
    int denoise;            /* MUST stay on when preprocess is
                             * used for residual suppression:
                             * speex gates residual gain by
                             * denoise_enabled (off was the
                             * 2026-12-11 self-interrupt root
                             * cause) */
    int echo_suppress;        /* stock -40 */
    int echo_suppress_active; /* stock -15 */
    int noise_suppress;       /* stock NS floor -5 */
    int tail_samples;
} aec_mc_config_t;

typedef struct {
    aec_mc_config_t cfg;
    SpeexEchoState *echo_st;
    SpeexPreprocessState *pre_st[AEC_MICS];
    int pre_enabled;
    int pre_echo_bound; /* preprocess echo_state currently
                           bound (0 during silent-ref blocks) */
    int active;        /* echo state created and reference open */
    int engaged;       /* reference active within hold window */
    double stage_scale;     /* current staging scale (<=1) */
    int stage_quiet_blocks; /* quiet blocks at this scale */
    int stage_locked;       /* 1 during IPC_MODE_SESSION: never step up */
    double lin_erle_ema;    /* asymmetric EMA of pure linear AEC ERLE (dB) */
    int dyn_es;             /* current dynamic SPEEX_PREPROCESS_SET_ECHO_SUPPRESS */
    int dyn_es_active;      /* current dynamic SPEEX_PREPROCESS_SET_ECHO_SUPPRESS_ACTIVE */
    int dyn_es_logged;      /* last logged dyn_es to keep logs concise */
    int ref_hold;      /* frames of engagement left */
    long frames, bypass_frames, ref_active_frames;
    long aec_blocks, queue_underruns;
    /* cumulative ERLE accounting over ref-active frames,
     * per-mic sums (raw delayed vs clean, time-aligned) */
    double cum_raw_ss, cum_clean_ss;
    long cum_frames;
    /* 320<->256 re-blocking queues (interleaved mics) */
    float in_ch[(FRAME + AEC_FRAME) * AEC_MICS];
    float in_ref[(FRAME + AEC_FRAME) * AEC_REFS];
    int in_len;                     /* samples per channel */
    float out_ch[(FRAME + AEC_FRAME) * AEC_MICS];
    int out_len;
    /* time-aligned delayed raw/ref for ERLE + dump */
    float raw_ch[(FRAME + AEC_QUEUE_LATENCY + AEC_PRE_LATENCY)
                 * AEC_MICS];
    float ref_dly[(FRAME + AEC_QUEUE_LATENCY + AEC_PRE_LATENCY)
                  * AEC_REFS];
    int raw_len;                    /* samples per channel */
} aec_mc_t;

void aec_mc_init(aec_mc_t *a, const aec_mc_config_t *cfg);
/* (Re)create echo state + per-mic preprocess + queues.
 * 0 ok, -1 failed (caller degrades to preprocess-only). */
int aec_mc_start(aec_mc_t *a);
/* (Re)create per-mic preprocess only (no echo state: NS
 * path when AEC is off/unavailable) + queues. */
void aec_mc_pre_init(aec_mc_t *a);
void aec_mc_destroy(aec_mc_t *a);
void aec_mc_set_session(aec_mc_t *a, int in_session);
/* Reference-activity update (playback flag for status; does not gate AEC or beam). Returns 1 when
 * this frame's reference carries energy. */
int aec_mc_ref_update(aec_mc_t *a, double ref_rms_db);
/* One frontend frame: ch_frame in (FRAME x AEC_MICS),
 * ref_interleaved in (FRAME x AEC_REFS), clean_ch out
 * (interleaved, delayed AEC latency), plus time-aligned
 * raw_ch/ref_dly (ref_dly FRAME x AEC_REFS) for ERLE/dump. */
void aec_mc_process(aec_mc_t *a, const float *ch_frame,
                    const float *ref_interleaved, double aec_gain,
                    double ref_gain, double ref_rms_db,
                    double raw_rms_db, float *clean_ch,
                    float *raw_ch_out, float *ref_dly_out,
                    int *aec_ran, int *ns_ran);
/* Cumulative ERLE accounting for one processed frame.
 * ref_energy must be judged on the delayed reference so it
 * lines up with the clean output. */
void aec_mc_account(aec_mc_t *a, int aec_ran, int ref_energy,
                    double raw_sumsq, double clean_sumsq);
double aec_mc_erle_cum_db(const aec_mc_t *a);
/* Stage one FS-float sample to s16 at gain x scale. */
int16_t aec_mc_stage_s16(double v, double gain, double scale);

#endif
