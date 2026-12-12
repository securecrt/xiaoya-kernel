/* vad.c - see vad.h. Phase/floor/segment logic verbatim
 * from the old main loop. */
#include "vad.h"

#include <string.h>
#include "fe_common.h"

void vad_init(vad_t *v, double margin_db, double hyst_db,
              int hangover_frames)
{
    memset(v, 0, sizeof *v);
    v->margin_db = margin_db;
    v->hyst_db = hyst_db;
    v->hangover_frames = hangover_frames;
    v->phase = VAD_SETTLE;
    v->floor_db = -60.0;
    v->floor_led_db = -60.0;
}

void vad_reset(vad_t *v)
{
    v->phase = VAD_SETTLE;
    v->phase_frames = 0;
    v->in_speech = 0;
}

double vad_threshold(const vad_t *v)
{
    /* Clamp on the normalised BfOut scale: far-wake gain
     * (~+31 dB) puts the quiet-room floor near -37 dBFS and
     * speech RMS near -20 dBFS, so the old -26 dBFS cap sat
     * below floor+margin and glued segments together
     * (offline far3m: 15.0 s of speech time vs 9.5 s with
     * the cap at -14). The -72 floor cap still bounds the
     * near-wake (gain ~0 dB) case as before. */
    return clampd(v->floor_db + v->margin_db, -72.0, -14.0);
}

void vad_shift_floor(vad_t *v, double delta_db)
{
    v->floor_db += delta_db;
    v->floor_led_db += delta_db;
}

void vad_frame(vad_t *v, double rms_db, double now,
               const vad_ctx_t *ctx)
{
    if (v->phase == VAD_SETTLE) {
        if (++v->phase_frames >= SETTLE_FRAMES) {
            v->phase = VAD_CAL; v->phase_frames = 0;
            fe_log("SETTLED discarding done, calibrating floor 1.0s");
        }
        return;
    }
    if (v->phase == VAD_CAL) {
        if (v->phase_frames == 0) v->floor_db = rms_db;
        else v->floor_db += (rms_db < v->floor_db ? 0.2 : 0.01) *
                            (rms_db - v->floor_db);
        if (++v->phase_frames >= CAL_FRAMES) {
            if (ctx->use_led) {
                v->phase = VAD_CAL_LED; v->phase_frames = 0;
                if (ctx->led_set) ctx->led_set(ctx->led_ctx, ctx->led_bright);
                fe_log("CAL_LED measuring LED-on floor 0.5s at brightness %d",
                       ctx->led_bright);
            } else {
                v->phase = VAD_RUN;
                fe_log("CALIBRATED floor=%.1fdBFS thr=%.1fdBFS led_offset=0.0dB",
                       v->floor_db, vad_threshold(v));
            }
        }
        return;
    }
    if (v->phase == VAD_CAL_LED) {
        if (v->phase_frames >= 5) {
            if (v->phase_frames == 5) v->floor_led_db = rms_db;
            else v->floor_led_db +=
                     (rms_db < v->floor_led_db ? 0.25 : 0.02) *
                     (rms_db - v->floor_led_db);
        }
        if (++v->phase_frames >= 25) {
            if (ctx->led_set) ctx->led_set(ctx->led_ctx, ctx->idle_bright);
            v->led_offset_db =
                clampd(v->floor_led_db - v->floor_db, 0.0, 16.0);
            v->phase = VAD_RUN;
            double thr = vad_threshold(v);
            fe_log("CALIBRATED floor=%.1fdBFS floor_led=%.1fdBFS led_offset=%.1fdB thr=%.1fdBFS end_thr=%.1fdBFS",
                   v->floor_db, v->floor_led_db, v->led_offset_db, thr,
                   thr - v->hyst_db + v->led_offset_db);
        }
        return;
    }

    double thr = vad_threshold(v);
    if (!v->in_speech) {
        if (rms_db > thr) {
            if (++v->onset >= ONSET_FRAMES) {
                v->in_speech = 1; v->below = 0;
                v->events++; v->segments++;
                v->speech_start_t = now;
                fe_log("SPEECH_START #%ld rms=%.1f peak=%.1f floor=%.1f thr=%.1f dBFS raw=%.1f ref=%.1f aec=%d",
                       v->events, rms_db, ctx->peak_db, v->floor_db, thr,
                       ctx->raw_rms_db, ctx->ref_rms_db, ctx->aec_ran);
            }
        } else {
            v->onset = 0;
            double alpha = rms_db < v->floor_db ? 0.05 : 0.005;
            v->floor_db += alpha * (rms_db - v->floor_db);
        }
    } else {
        if (rms_db < thr - v->hyst_db + v->led_offset_db) {
            if (++v->below >= v->hangover_frames) {
                v->in_speech = 0; v->onset = 0;
                fe_log("SPEECH_END #%ld dur=%.2fs rms=%.1f floor=%.1f thr=%.1f dBFS",
                       v->events, now - v->speech_start_t, rms_db,
                       v->floor_db, thr);
            }
        } else v->below = 0;
        if (v->in_speech && now - v->speech_start_t > 20.0)
            v->floor_db += 0.001 * ((rms_db - v->margin_db) - v->floor_db);
    }
}
