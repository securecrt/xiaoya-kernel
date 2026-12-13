/* aec_mc.c - see aec_mc.h. Per-mic multi-channel AEC
 * (echo_state_init_mc 4 mic x 2 ref, frame 256) + per-mic
 * preprocess, before the beamformer (8.7 step 2). */
#include "aec_mc.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

void aec_mc_init(aec_mc_t *a, const aec_mc_config_t *cfg)
{
    memset(a, 0, sizeof *a);
    a->cfg = *cfg;
    a->pre_enabled = cfg->use_preprocess || cfg->use_ns;
}

static void aec_destroy_states(aec_mc_t *a)
{
    for (int c = 0; c < AEC_MICS; c++)
        if (a->pre_st[c]) {
            speex_preprocess_state_destroy(a->pre_st[c]);
            a->pre_st[c] = NULL;
        }
    if (a->echo_st) {
        speex_echo_state_destroy(a->echo_st);
        a->echo_st = NULL;
    }
}

static void aec_reset_queues(aec_mc_t *a)
{
    a->stage_scale = a->stage_locked ? AEC_STAGE_SESSION : 1.0;
    a->stage_quiet_blocks = 0;
    a->lin_erle_ema = 0.0;
    a->dyn_es = a->cfg.echo_suppress;
    a->dyn_es_active = a->cfg.echo_suppress_active;
    a->dyn_es_logged = a->cfg.echo_suppress;
    a->in_len = 0;
    memset(a->out_ch, 0, sizeof a->out_ch);
    a->out_len = AEC_QUEUE_LATENCY;
    memset(a->raw_ch, 0, sizeof a->raw_ch);
    memset(a->ref_dly, 0, sizeof a->ref_dly);
    a->raw_len = AEC_QUEUE_LATENCY +
                 (a->pre_enabled ? AEC_PRE_LATENCY : 0);
}

static void aec_create_pre(aec_mc_t *a, int with_echo)
{
    for (int c = 0; c < AEC_MICS; c++) {
        if (a->pre_st[c]) {
            speex_preprocess_state_destroy(a->pre_st[c]);
            a->pre_st[c] = NULL;
        }
        if (!a->pre_enabled) continue;
        a->pre_st[c] = speex_preprocess_state_init(AEC_FRAME, RATE);
        if (!a->pre_st[c]) continue;
        int v;
        v = a->cfg.use_preprocess ? a->cfg.denoise : 1;
        speex_preprocess_ctl(a->pre_st[c],
                             SPEEX_PREPROCESS_SET_DENOISE, &v);
        v = 0;
        speex_preprocess_ctl(a->pre_st[c],
                             SPEEX_PREPROCESS_SET_AGC, &v);
        speex_preprocess_ctl(a->pre_st[c],
                             SPEEX_PREPROCESS_SET_VAD, &v);
        v = a->cfg.noise_suppress;
        speex_preprocess_ctl(a->pre_st[c],
                             SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &v);
        v = a->cfg.echo_suppress;
        speex_preprocess_ctl(a->pre_st[c],
                             SPEEX_PREPROCESS_SET_ECHO_SUPPRESS, &v);
        v = a->cfg.echo_suppress_active;
        speex_preprocess_ctl(a->pre_st[c],
            SPEEX_PREPROCESS_SET_ECHO_SUPPRESS_ACTIVE, &v);
        /* stock literal-pool defaults, locked explicitly so a
         * Speex version change cannot drift them:
         * speech_prob start/continue 0.35/0.20, agc_level
         * 8000 (AGC off, unused) -- libr2aec 0xcc90/0xcc98 */
        v = 35;
        speex_preprocess_ctl(a->pre_st[c],
                             SPEEX_PREPROCESS_SET_PROB_START, &v);
        v = 20;
        speex_preprocess_ctl(a->pre_st[c],
                             SPEEX_PREPROCESS_SET_PROB_CONTINUE, &v);
        v = 8000;
        speex_preprocess_ctl(a->pre_st[c],
                             SPEEX_PREPROCESS_SET_AGC_LEVEL, &v);
        /* per-mic residual spectrum (stock mic_idx) */
        v = c;
        speex_preprocess_ctl(a->pre_st[c],
                             SPEEX_PREPROCESS_SET_ECHO_CHANNEL, &v);
        if (with_echo && a->cfg.use_preprocess && a->echo_st)
            speex_preprocess_ctl(a->pre_st[c],
                                 SPEEX_PREPROCESS_SET_ECHO_STATE,
                                 a->echo_st);
    }
}

int aec_mc_start(aec_mc_t *a)
{
    aec_destroy_states(a);
    a->echo_st = speex_echo_state_init_mc(AEC_FRAME,
                                          a->cfg.tail_samples,
                                          AEC_MICS, AEC_REFS);
    if (!a->echo_st) {
        aec_create_pre(a, 0);
        aec_reset_queues(a);
        return -1;
    }
    int rate = RATE;
    speex_echo_ctl(a->echo_st, SPEEX_ECHO_SET_SAMPLING_RATE, &rate);
    aec_create_pre(a, 1);
    a->pre_echo_bound = a->cfg.use_preprocess ? 1 : 0;
    aec_reset_queues(a);
    return 0;
}

void aec_mc_pre_init(aec_mc_t *a)
{
    aec_destroy_states(a);
    aec_create_pre(a, 0);
    a->pre_echo_bound = 0;
    aec_reset_queues(a);
}

void aec_mc_destroy(aec_mc_t *a)
{
    aec_destroy_states(a);
}

void aec_mc_set_session(aec_mc_t *a, int in_session)
{
    a->stage_locked = in_session ? 1 : 0;
    a->stage_quiet_blocks = 0;
    if (in_session && a->stage_scale > AEC_STAGE_SESSION) {
        a->stage_scale = AEC_STAGE_SESSION;
        fe_log("AEC_STAGE scale=%.4f (session lock)", a->stage_scale);
    }
}

int16_t aec_mc_stage_s16(double v, double gain, double scale)
{
    double s = v * gain * scale * 32768.0;
    if (s > 32767.0) s = 32767.0;
    if (s < -32768.0) s = -32768.0;
    return (int16_t)lrint(s);
}

int aec_mc_ref_update(aec_mc_t *a, double ref_rms_db)
{
    int ref_energy = a->active && ref_rms_db > REF_ACTIVE_DB;
    if (ref_energy) {
        a->ref_hold = REF_HOLD_FRAMES;
        a->ref_active_frames++;
    } else if (a->ref_hold > 0) {
        a->ref_hold--;
    }
    return ref_energy;
}

/* One 256-sample AEC block: interleaved mics in, cleaned
 * interleaved mics appended to the output queue. Without an
 * echo state this is per-mic preprocess only (or passthrough
 * when preprocess is disabled). */
static void aec_block(aec_mc_t *a, double aec_gain, double ref_gain)
{
    static int16_t mic_s16[AEC_FRAME * AEC_MICS];
    static int16_t out_s16[AEC_FRAME * AEC_MICS];
    static int16_t ref_s16[AEC_FRAME * AEC_REFS];
    /* Gain ranging (aec_mc.h): judge this block's staged
     * mic peak before staging it, so the block that would
     * clip is already staged at the lower scale. Mic only:
     * the loopback reference is FS-bounded by construction
     * (its staging clip is at most the top fraction of a
     * full-scale peak), while the 4.5x conditioned mic is
     * not -- and stepping down for a reference peak would
     * move the NS operating point for no mic benefit. Loud
     * playback still steps down via the echo in the mic. */
    double peak = 0;
    for (int i = 0; i < AEC_FRAME; i++)
        for (int c = 0; c < AEC_MICS; c++) {
            double m = fabs((double)a->in_ch[i * AEC_MICS + c])
                       * aec_gain;
            if (m > peak) peak = m;
        }
    while (peak * a->stage_scale > AEC_STAGE_DOWN_PEAK &&
           a->stage_scale > AEC_STAGE_MIN) {
        a->stage_scale /= 4.0;
        a->stage_quiet_blocks = 0;
        fe_log("AEC_STAGE scale=%.4f peak=%.2fFS (step down)",
               a->stage_scale, peak);
    }
    /* stock scale never changes; our staging step-up must at
     * least never land mid-playback (preprocess absolute-
     * scale estimates would mismatch the residual spectrum):
     * quiet only counts on all-zero reference blocks */
    /* Judge silence on the staged reference, as the
     * canceller shortcut below does: the ref high-pass
     * tail decays into float denormals and never reaches
     * exact zero while the playback stream stays open, so
     * an exact-zero test would latch a stepped-down scale
     * forever. Below half an s16 LSB at the current scale
     * the staged reference is all zeros. */
    int ref_zero = 1;
    for (int i = 0; i < AEC_FRAME * AEC_REFS; i++)
        if (fabs((double)a->in_ref[i]) * ref_gain *
                a->stage_scale >= 0.5 / 32767.0) {
            ref_zero = 0; break;
        }
    if (!a->stage_locked && a->stage_scale < 1.0 && ref_zero &&
        peak * a->stage_scale < AEC_STAGE_UP_PEAK) {
        if (++a->stage_quiet_blocks >= AEC_STAGE_UP_BLOCKS) {
            a->stage_scale *= 4.0;
            a->stage_quiet_blocks = 0;
            fe_log("AEC_STAGE scale=%.4f peak=%.4fFS (step up)",
                   a->stage_scale, peak);
        }
    } else {
        a->stage_quiet_blocks = 0;
    }
    double scale = a->stage_scale;
    for (int i = 0; i < AEC_FRAME * AEC_REFS; i++)
        ref_s16[i] = aec_mc_stage_s16(a->in_ref[i], ref_gain,
                                      scale);
    for (int i = 0; i < AEC_FRAME; i++)
        for (int c = 0; c < AEC_MICS; c++)
            mic_s16[i * AEC_MICS + c] =
                aec_mc_stage_s16(a->in_ch[i * AEC_MICS + c],
                                 aec_gain, scale);
    /* stock silent-reference shortcut (ZAec_Process): all
     * reference samples exactly zero -> skip the canceller
     * and run preprocess aecFlag=0 (NS only). Judged on the
     * staged reference, as stock judges its float buffer. */
    int staged_ref_zero = 1;
    for (int i = 0; i < AEC_FRAME * AEC_REFS; i++)
        if (ref_s16[i] != 0) { staged_ref_zero = 0; break; }
    if (a->active && a->echo_st && !staged_ref_zero) {
        if (!a->pre_echo_bound && a->cfg.use_preprocess) {
            for (int c = 0; c < AEC_MICS; c++)
                if (a->pre_st[c])
                    speex_preprocess_ctl(
                        a->pre_st[c],
                        SPEEX_PREPROCESS_SET_ECHO_STATE,
                        a->echo_st);
            a->pre_echo_bound = 1;
        }
        speex_echo_cancellation(a->echo_st, mic_s16, ref_s16, out_s16);
        a->aec_blocks++;

        /* Dynamically compute residual echo suppression from measured
         * pure linear AEC ERLE (mic_s16 vs out_s16 before preprocess).
         * Asymmetric EMA (fast rise on convergence, slow decay) keeps
         * user double-talk from slamming suppression back down right
         * when the user tries to barge in. */
        double mic_ss = 0, out_ss = 0;
        for (int i = 0; i < AEC_FRAME * AEC_MICS; i++) {
            double m = (double)mic_s16[i];
            double o = (double)out_s16[i];
            mic_ss += m * m;
            out_ss += o * o;
        }
        if (mic_ss > 1e6 && out_ss > 1.0) {
            double blk_erle = 10.0 * log10(mic_ss / out_ss);
            if (blk_erle < 0.0) blk_erle = 0.0;
            if (blk_erle > 35.0) blk_erle = 35.0;
            double alpha = (blk_erle > a->lin_erle_ema) ? 0.08 : 0.008;
            a->lin_erle_ema += alpha * (blk_erle - a->lin_erle_ema);

            /* Target 34 dB total echo suppression: only apply the
             * residual deficit in preprocess so converged linear AEC
             * leaves double-talk barge-in voice transparent. */
            int want_es = -(int)lrint(34.0 - a->lin_erle_ema);
            if (want_es < -35) want_es = -35;
            if (want_es > -8)  want_es = -8;
            int want_es_act = want_es / 3;
            if (want_es_act < -12) want_es_act = -12;
            if (want_es_act > -2)  want_es_act = -2;
            if (a->cfg.use_preprocess &&
                (abs(want_es - a->dyn_es) >= 2 ||
                 abs(want_es_act - a->dyn_es_active) >= 2)) {
                for (int c = 0; c < AEC_MICS; c++) {
                    if (!a->pre_st[c]) continue;
                    speex_preprocess_ctl(a->pre_st[c],
                        SPEEX_PREPROCESS_SET_ECHO_SUPPRESS, &want_es);
                    speex_preprocess_ctl(a->pre_st[c],
                        SPEEX_PREPROCESS_SET_ECHO_SUPPRESS_ACTIVE, &want_es_act);
                }
                a->dyn_es = want_es;
                a->dyn_es_active = want_es_act;
                if (abs(want_es - a->dyn_es_logged) >= 4) {
                    a->dyn_es_logged = want_es;
                    fe_log("AEC_DYN_ES lin_erle=%.1fdB es=%ddB es_active=%ddB",
                           a->lin_erle_ema, want_es, want_es_act);
                }
            }
        }
    } else {
        if (a->pre_echo_bound) {
            for (int c = 0; c < AEC_MICS; c++)
                if (a->pre_st[c])
                    speex_preprocess_ctl(
                        a->pre_st[c],
                        SPEEX_PREPROCESS_SET_ECHO_STATE, NULL);
            a->pre_echo_bound = 0;
        }
        memcpy(out_s16, mic_s16, sizeof out_s16);
    }
    for (int c = 0; c < AEC_MICS; c++) {
        if (!a->pre_st[c]) continue;
        static int16_t buf[AEC_FRAME];
        for (int i = 0; i < AEC_FRAME; i++)
            buf[i] = out_s16[i * AEC_MICS + c];
        speex_preprocess_run(a->pre_st[c], buf);
        for (int i = 0; i < AEC_FRAME; i++)
            out_s16[i * AEC_MICS + c] = buf[i];
    }
    double inv = 1.0 / (32768.0 * aec_gain * scale);
    float *dst = a->out_ch + a->out_len * AEC_MICS;
    for (int i = 0; i < AEC_FRAME * AEC_MICS; i++)
        dst[i] = (float)(out_s16[i] * inv);
    a->out_len += AEC_FRAME;
}

void aec_mc_process(aec_mc_t *a, const float *ch_frame,
                    const float *ref_interleaved, double aec_gain,
                    double ref_gain, double ref_rms_db,
                    double raw_rms_db, float *clean_ch,
                    float *raw_ch_out, float *ref_dly_out,
                    int *aec_ran, int *ns_ran)
{
    *aec_ran = (a->active && a->echo_st) ? 1 : 0;
    *ns_ran = a->pre_st[0] ? 1 : 0;

    /* engagement transitions are status/gain-freeze only;
     * the AEC path itself runs every block either way */
    int engaged = a->active && a->ref_hold > 0;
    if (engaged && !a->engaged)
        fe_log("AEC_ENGAGED ref_rms=%.1fdBFS raw_rms=%.1fdBFS",
               ref_rms_db, raw_rms_db);
    if (!engaged && a->engaged) {
        if (a->cum_frames > 0 && a->cum_clean_ss > 0)
            fe_log("AEC_BYPASS ref silent erle_cum=%.1fdB over %.1fs ref-active",
                   10.0 * log10(a->cum_raw_ss / a->cum_clean_ss),
                   a->cum_frames * FRAME / (double)RATE);
        else
            fe_log("AEC_BYPASS ref silent");
    }
    a->engaged = engaged;
    if (*aec_ran) a->frames++;
    else if (a->active) a->bypass_frames++;

    /* push frontend frame into the re-blocking queue */
    memcpy(a->in_ch + a->in_len * AEC_MICS, ch_frame,
           FRAME * AEC_MICS * sizeof(float));
    memcpy(a->in_ref + a->in_len * AEC_REFS, ref_interleaved,
           FRAME * AEC_REFS * sizeof(float));
    a->in_len += FRAME;
    while (a->in_len >= AEC_FRAME) {
        aec_block(a, aec_gain, ref_gain);
        a->in_len -= AEC_FRAME;
        memmove(a->in_ch, a->in_ch + AEC_FRAME * AEC_MICS,
                a->in_len * AEC_MICS * sizeof(float));
        memmove(a->in_ref, a->in_ref + AEC_FRAME * AEC_REFS,
                a->in_len * AEC_REFS * sizeof(float));
    }
    /* pop one frontend frame of cleaned mics; the 192-sample
     * prime guarantees out_len >= FRAME here (320/256 cycle) */
    if (a->out_len < FRAME) {
        a->queue_underruns++;
        memset(a->out_ch + a->out_len * AEC_MICS, 0,
               (FRAME - a->out_len) * AEC_MICS * sizeof(float));
        a->out_len = FRAME;
    }
    memcpy(clean_ch, a->out_ch, FRAME * AEC_MICS * sizeof(float));
    a->out_len -= FRAME;
    memmove(a->out_ch, a->out_ch + FRAME * AEC_MICS,
            a->out_len * AEC_MICS * sizeof(float));

    /* delayed raw/ref, aligned to clean_ch */
    memcpy(a->raw_ch + a->raw_len * AEC_MICS, ch_frame,
           FRAME * AEC_MICS * sizeof(float));
    memcpy(a->ref_dly + a->raw_len * AEC_REFS, ref_interleaved,
           FRAME * AEC_REFS * sizeof(float));
    a->raw_len += FRAME;
    memcpy(raw_ch_out, a->raw_ch, FRAME * AEC_MICS * sizeof(float));
    memcpy(ref_dly_out, a->ref_dly,
           FRAME * AEC_REFS * sizeof(float));
    a->raw_len -= FRAME;
    memmove(a->raw_ch, a->raw_ch + FRAME * AEC_MICS,
            a->raw_len * AEC_MICS * sizeof(float));
    memmove(a->ref_dly, a->ref_dly + FRAME * AEC_REFS,
            a->raw_len * AEC_REFS * sizeof(float));
}

void aec_mc_account(aec_mc_t *a, int aec_ran, int ref_energy,
                    double raw_sumsq, double clean_sumsq)
{
    if (aec_ran && ref_energy) {
        a->cum_raw_ss += raw_sumsq;
        a->cum_clean_ss += clean_sumsq;
        a->cum_frames++;
    }
}

double aec_mc_erle_cum_db(const aec_mc_t *a)
{
    return (a->cum_frames > 0 && a->cum_clean_ss > 0)
        ? 10.0 * log10(a->cum_raw_ss / a->cum_clean_ss) : 0.0;
}
