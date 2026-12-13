/* gain.h - one-shot wake normalisation for the BfOut mono
 * feed (AUDIO-FRONTEND.md 8.3/8.7 step 3, stock-shaped).
 *
 * There is no continuous AGC anywhere in the chain. Two
 * separate, explicitly defined level scales replace it:
 *
 * 1. Wake-engine feed (pre-wake): the cleaned mono (stock
 *    beam scale, BEAM_OUT_GAIN x2) is fed to microWakeWord
 *    at a FIXED gain (config mww_gain_db, default 0 dB --
 *    stock has no feed gain; 11.6) through a soft-knee
 *    limiter (wake.c). The mel frontend's PCAN normalisation
 *    makes detection nearly level-invariant; offline stage
 *    replay (far3m + near plane wave) detect counts are best
 *    at 0-6 dB on the pre-x2 mono (i.e. -6..0 dB now) and
 *    worst at 24 dB, and 0 dB keeps near speech below the
 *    soft knee longest. A sliding
 *    trailing-peak normalisation was evaluated and rejected:
 *    gain pumping between phrases dropped it to 5/9 episodes.
 *    The wake decision therefore never depends on the
 *    BfOut gain below, so far-field wake cannot be starved
 *    by a stale normalisation from a previous near wake.
 *
 * 2. BfOut / IPC / VAD (post-wake): at the wake-success
 *    instant the peak of the wake segment sets
 *        gain = clamp(13107.2 / peak_s16, 1/300, 300)
 *    i.e. the wake phrase peak lands at 0.4 FS (-7.96 dBFS),
 *    exactly the stock formula (8.3). The gain is then
 *    FROZEN until the next wake: BfOut audio to xiaoya-ai,
 *    the VAD input and every downstream threshold live on
 *    this fixed scale for the whole session, whatever the
 *    talker distance was. Playback does not move it either
 *    (8.5: nothing in the frontend freezes or adapts on
 *    playback; this gain only ever changes at a wake).
 *
 * Before the first wake the frozen gain is 1.0 (0 dB):
 * stock bf.out.scale=1.0 with no initial amplification
 * (11.2/11.6); the old fixed +24 dB clipped near speech
 * into the IPC s16 (near mono peak -5.5 dBFS + 24 dB).
 * A manual (non-wake) session start before the first wake
 * may apply the same one-shot normalisation from the
 * history peak, but only when that peak is speech-like
 * (above the VAD floor + margin): normalising from an
 * ambient peak would pump the gain and clip the speech
 * that follows. See gain_manual_update.
 *
 * far3m reference numbers (offline, current chain): wake
 * history peak -42..-39 dBFS -> gain 36..51x (31..34 dB);
 * normalised speech frame RMS median ~3000-3800 (s16),
 * quiet-room ambient RMS median ~700-1200. That fixed
 * scale is what the ai-side idle activity threshold is
 * calibrated against (activity.go). */
#ifndef GAIN_H
#define GAIN_H

#define GAIN_TARGET_FS      0.4        /* 13107.2 / 32768 (legacy peak) */
#define GAIN_TARGET_RMS_FS  0.22387211 /* -13.0 dBFS active speech RMS */
#define GAIN_MAX_FLOOR_FS   0.01258925 /* -38.0 dBFS max amplified ambient floor */
#define GAIN_MIN_LIN        (1.0/300.0)
#define GAIN_MAX_LIN        300.0
#define GAIN_INIT_DB     0.0        /* pre-first-wake frozen
                                     * gain = 1.0 (stock
                                     * bf.out.scale, 11.6) */
/* Wake-segment length measured for the peak, ending at the
 * mww trigger instant. Stock measures [first-word anchor
 * - <=500 ms, last-word anchor] (CTC anchors, model delay
 * 0 on this unit). mww gives no anchors; measured on the
 * owner's voice the phrase is ~0.70 s and the trigger
 * lands ~240 ms after the phrase end (trigger - phrase
 * start median 940 ms), so the trailing 1.2 s at trigger
 * is [start -260 ms, end +240 ms]: the same segment
 * shape as stock, with a shorter pre-phrase exposure
 * than the old 2 s ring peak (~1.04 s of pre-phrase
 * history, where a door slam or TV peak stole the peak
 * and dropped the session gain by that margin). The
 * snapshot is taken at trigger, so post-phrase sound
 * (and sherpa-confirm decode latency) cannot enter. */
#define GAIN_SEGMENT_MS  1200

typedef struct {
    double gain_lin;    /* frozen BfOut gain (linear) */
    double gain_db;     /* same, dB, for logs/IPC */
    double wake_peak;   /* history peak (FS=1) at last update */
    long   updates;     /* wake updates applied */
} gain_t;

/* Init at the pre-first-wake frozen gain (dB). */
void gain_init(gain_t *g, double init_db);
/* Wake-success update from the wake-history peak (FS=1,
 * cleaned mono). Returns the dB delta applied (caller shifts
 * level estimates living on the BfOut scale, e.g. the VAD
 * floor, by the same delta). A non-positive peak keeps the
 * old gain and returns 0. */
double gain_wake_update(gain_t *g, double peak_fs);
/* Active-speech RMS wake normalisation: targets
 * GAIN_TARGET_RMS_FS (-15 dBFS) while capping the amplified
 * ambient noise floor at GAIN_MAX_FLOOR_FS (-38 dBFS).
 * Relies on ipc.c soft_knee(24000, 32767) for peak headroom.
 * Returns the dB delta applied. */
double gain_wake_update_rms(gain_t *g, double active_rms_fs,
                            double floor_fs);
double gain_would_rms_db(double active_rms_fs, double floor_fs);
/* The gain (dB) gain_wake_update would set from this
 * peak, without applying it: dual-computation logging
 * compares segment vs ring peaks at every wake. Returns
 * NAN for a non-positive peak. */
double gain_would_db(double peak_fs);
/* Manual-session one-shot normalisation: same formula as
 * gain_wake_update, applied only before the first wake
 * (updates==0) and only when the history peak (FS) sits
 * above floor_db+margin_db on the current BfOut scale
 * (peak_db + gain_db > floor_db + margin_db), i.e. the
 * history actually contains speech. Returns the dB delta
 * applied, 0 when skipped (gain untouched). */
double gain_manual_update(gain_t *g, double peak_fs,
                          double floor_db, double margin_db);

#endif
