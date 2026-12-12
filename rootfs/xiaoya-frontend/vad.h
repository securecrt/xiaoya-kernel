/* vad.h - energy VAD + floor calibration phases.
 *
 * Owns the SETTLE -> CAL -> CAL_LED -> RUN phase machine and
 * the speech segment state that used to live in main-loop
 * locals. It only ever segments for LED/debug/sherpa-fallback
 * and never gates the wake decision.
 *
 * Input level scale (8.7 step 3): the VAD eats the BfOut
 * mono AFTER the frozen wake-normalisation gain (gain.h),
 * like stock (8.3: VAD input is BfOut already multiplied by
 * the wake gain). The floor estimate therefore lives on the
 * normalised scale; when a wake updates the gain, the caller
 * shifts the floor by the same dB delta (vad_shift_floor) so
 * segmentation is invariant to the gain jump itself. */
#ifndef VAD_H
#define VAD_H

#define SETTLE_FRAMES 25             /* 0.5 s */
#define CAL_FRAMES    50             /* 1.0 s */
#define ONSET_FRAMES  3              /* 60 ms */

enum vad_phase { VAD_SETTLE, VAD_CAL, VAD_CAL_LED, VAD_RUN };

typedef struct {
    double margin_db, hyst_db;
    int hangover_frames;
    enum vad_phase phase;
    int phase_frames;
    double floor_db, floor_led_db, led_offset_db;
    int in_speech, onset, below;
    double speech_start_t;
    long events, segments;
} vad_t;

/* Per-frame context the VAD log lines need. */
typedef struct {
    double peak_db, raw_rms_db, ref_rms_db;
    int aec_ran;
    int use_led, led_bright, idle_bright;
    void (*led_set)(void *ctx, int v);
    void *led_ctx;
} vad_ctx_t;

void vad_init(vad_t *v, double margin_db, double hyst_db,
              int hangover_frames);
/* Xrun reset: back to SETTLE, speech dropped. Floor and
 * counters deliberately survive, as before. */
void vad_reset(vad_t *v);
double vad_threshold(const vad_t *v);
/* Shift floor estimates by a BfOut gain change (dB) so they
 * stay on the normalised scale across a wake update. */
void vad_shift_floor(vad_t *v, double delta_db);
/* Advance one frame at cleaned-mono RMS rms_db, time now
 * (elapsed seconds). Caller skips segment/LED/stats work
 * while phase != VAD_RUN, exactly as the old continue did. */
void vad_frame(vad_t *v, double rms_db, double now,
               const vad_ctx_t *ctx);

#endif
