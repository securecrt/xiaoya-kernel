/* wake.h - wake decision layer: resident microWakeWord plus
 * the optional sherpa-onnx confirmation/fallback, and the 2 s
 * rings the sherpa checks run over.
 *
 * microWakeWord topology (stock-shaped, AUDIO-FRONTEND.md
 * 8.1/12.3): in eight-beam mode each of the 8 beam outputs
 * feeds its OWN mel frontend + streaming model state (8
 * parallel CTC-line equivalents) and any lane crossing the
 * sliding-window cutoff triggers; the selector mono only
 * supplies BfOut/ASR/VAD/gain history, so selector ping-pong
 * in noise can no longer cut the wake word. In single/mean
 * mode one lane eats the mono, exactly as before. Per lane:
 * FIXED feed gain -> soft-knee limiter -> mel frontend
 * (10 ms frames) -> TFLite streaming model every 3 frames
 * (30 ms) -> sliding-window cutoff. A trigger IS the wake
 * decision (single wake word, direct) unless the sherpa
 * confirm switch is on. Load failure degrades to
 * capture/VAD/IPC only, never blocks capture.
 *
 * Sherpa confirm is switchable (IPC set_sherpa_confirm, ai
 * config default ON). When ON, an mww trigger must be
 * confirmed by sherpa-onnx KWS before WAKE fires, AND
 * sherpa independently checks VAD speech segments (mww
 * far-field recall is unproven). The confirm audio is the
 * TRIGGERING lane's 2 s ring, not the selector mono: the
 * selector output is precisely the stream that noise-driven
 * selection switches cut up (12.1), so confirming on it
 * would reintroduce the failure the 8 lanes remove. The
 * segment fallback keeps judging the selector mono (it has
 * no triggering lane; BfOut is its input by design). When
 * OFF: pure microWakeWord direct wake. The sherpa library is
 * dlopen'ed lazily on first enable and dlclose'd on disable,
 * so in the default mode it is neither linked nor loaded
 * nor decoded. Libs/model stay in the bundle for this and
 * the future offline-command ASR.
 *
 * Performance contract (2026-12-11 backlog governance): ALL
 * sherpa work - load, decode, unload - runs on one dedicated
 * worker thread that owns the library. The capture main loop
 * only snapshots the 2 s ring into a single pending-job slot
 * and polls for the result; it never decodes. One decode of
 * the 2 s ring takes ~0.6 s on this SoC, so decoding inline
 * every 1 s during a long ambient segment saturated the main
 * loop and pinned the capture backlog at the accumulator cap
 * (31680 samples). Queue policy: at most one pending job;
 * during-speech segment checks are dropped (counted) while
 * the worker is busy instead of queueing stale audio, while
 * an mww-confirm job (rare, latency-sensitive) replaces a
 * pending segment job. Results older than 2.5 s are expired
 * by the caller and never fire a wake. Segment-check cadence
 * is duty-limited to <=50% of one core (see
 * wake_sherpa_segment_interval); confirm jobs are exempt. */
#ifndef WAKE_H
#define WAKE_H

#include <pthread.h>
#include "beam_freq.h"
#include "fe_common.h"
#include "mww_frontend.h"
#include "mww_model.h"

#define RING_SAMPLES  (RATE * 2)     /* 2 s ring (sherpa checks) */
#define WAKE_MAX_LANES BEAM_NUM      /* 8 parallel mww lanes */

/* Lanes for a beam mode: eight -> one lane per beam output;
 * single/mean -> the historical single mono lane. Pure
 * policy, golden-tested. */
static inline int wake_lanes_for_beam_mode(int beam_mode)
{
    return beam_mode == BEAM_EIGHT ? BEAM_NUM : 1;
}

/* Trigger arbitration across lanes: the first lane over
 * cutoff wins while no trigger is pending and the shared
 * ignore window has expired; later lanes in the same round
 * (or during the window) never overwrite the winner. Pure
 * policy, golden-tested. */
static inline int wake_trigger_accept(int pending,
                                      double ignore_until,
                                      double now)
{
    return !pending && now >= ignore_until;
}

/* Cross-beam arbiter (eight mode): a real speaker lights
 * the facing beam strongly AND its +-45 deg neighbours
 * moderately (same voice, adjacent fixed beams overlap);
 * a noise/TV spike usually hits one direction alone.
 * Trigger when the best lane's sliding-window average is
 * strong on its own, or joint-main with a cyclic neighbour
 * at joint-adj. Thresholds derive from the configured
 * cutoff by fixed offsets (strong=cutoff-0.05,
 * joint-main=cutoff-0.20, joint-adj=cutoff-0.50) so raising
 * the cutoff tightens eight mode too; at the historical
 * 0.85 they are 0.80/0.65/0.35. This replaces the per-lane
 * cutoff in eight mode only; single mode keeps the
 * configured detector cutoff. avgs are the
 * per-lane window averages, ready[k] marks a full window
 * (partial means right after reset must not arbitrate).
 * Returns 1 and sets *lane_out / *joint_out on trigger.
 * Pure policy, golden-tested. */
static inline int wake_arbiter(const float *avgs, const int *ready,
                               int nlanes, float cutoff,
                               int *lane_out, int *joint_out)
{
    float strong = cutoff - 0.05f;
    float joint_main = cutoff - 0.20f;
    float joint_adj = cutoff - 0.50f;
    int best = -1;
    for (int k = 0; k < nlanes; k++)
        if (ready[k] && (best < 0 || avgs[k] > avgs[best]))
            best = k;
    if (best < 0) return 0;
    if (avgs[best] >= strong) {
        *lane_out = best; *joint_out = 0; return 1;
    }
    if (nlanes > 1 && avgs[best] >= joint_main) {
        int l = (best + nlanes - 1) % nlanes;
        int r = (best + 1) % nlanes;
        if ((ready[l] && avgs[l] >= joint_adj) ||
            (ready[r] && avgs[r] >= joint_adj)) {
            *lane_out = best; *joint_out = 1; return 1;
        }
    }
    return 0;
}

/* Sherpa job kinds submitted to the worker thread. */
enum wake_sherpa_kind {
    WAKE_SHERPA_CONFIRM = 1,  /* confirm an mww trigger */
    WAKE_SHERPA_SEGMENT = 2,  /* fallback check of a VAD segment */
};

typedef struct {
    int kind;          /* enum wake_sherpa_kind */
    int fired;         /* sherpa spotted the wake word */
    int seg_end;       /* segment job was the segment-end check */
    int lane;          /* confirm: triggering lane; segment: -1 */
    long epoch;        /* submission epoch, matches submit return */
    double submit_t;   /* fe_elapsed() at submission */
    double queue_ms;   /* submit -> decode start */
    double decode_ms;  /* decode wall time on the worker */
    char keyword[64];  /* matched keyword (e.g. "小雅小雅" or music command) */
} wake_sherpa_result_t;

/* Segment-check cadence: at least 1 s between submissions
 * (the historical rate, 50% window overlap) and at least
 * twice the last decode time, so segment fallback never
 * exceeds ~50% duty of one core no matter how slow a decode
 * gets. Pure policy, golden-tested. */
static inline double wake_sherpa_segment_interval(double decode_ms)
{
    double iv = 2.0 * decode_ms / 1000.0;
    return iv < 1.0 ? 1.0 : iv;
}

/* A sherpa result may only fire a wake while fresh: the ring
 * it judged is at most 2.5 s old (same horizon as the mww
 * trigger ignore window). Pure policy, golden-tested. */
static inline int wake_sherpa_fresh(double age_sec)
{
    return age_sec >= 0.0 && age_sec <= 2.5;
}

/* One parallel wake lane: own mel frontend (noise estimate),
 * own streaming model state, own sliding-window detector.
 * Lanes share nothing but the trigger arbitration in wake_t,
 * so a lane locked onto an interferer cannot poison the
 * lane facing the speaker. */
typedef struct {
    MwwModel *mww;
    MwwDetector det;
    mww_frontend_t fe;
    float feat[3 * MWW_FE_CHANNELS];
    int feat_n;
    long triggers, infers;
    float last_prob, last_avg, win_max_prob;
} wake_lane_t;

typedef struct {
    /* microWakeWord resident layer: nlanes active lanes
     * (1 = single/mean mono, BEAM_NUM = eight parallel).
     * Aggregate last_prob/last_avg/win_max_prob are the max
     * over lanes; triggers/infers are lane sums. */
    wake_lane_t lanes[WAKE_MAX_LANES];
    int nlanes;        /* lanes requested at init */
    int lanes_ready;   /* lanes whose model loaded */
    float cutoff;      /* detector + arbiter base cutoff */
    int pending;
    int pending_lane;  /* lane that raised pending (-1 none) */
    int trigger_lane;  /* most recent triggering lane (-1) */
    int trigger_joint; /* last trigger via adjacent-beam joint rule */
    double ignore_until;
    long triggers, infers;
    float last_prob, last_avg, win_max_prob;
    /* sherpa confirmation / fallback. sh_* library state is
     * owned by the worker thread; the main loop only reads
     * sherpa_confirm / sh_spotter as volatile flags. */
    void *sh_lib;
    const void *volatile sh_spotter;
    volatile int sherpa_confirm;   /* switch; ai sets via IPC */
    volatile int sherpa_loading;
    pthread_mutex_t sherpa_mu;
    pthread_cond_t sherpa_cond;
    pthread_t sherpa_thread;
    int sherpa_thread_started;
    int sherpa_stop;
    long rejects;
    const void *(*sh_create_spotter)(const void *);
    void (*sh_destroy_spotter)(const void *);
    const void *(*sh_create_stream)(const void *);
    void (*sh_destroy_stream)(const void *);
    void (*sh_accept)(const void *, int32_t, const float *, int32_t);
    int32_t (*sh_ready)(const void *, const void *);
    void (*sh_decode)(const void *, const void *);
    const void *(*sh_result)(const void *, const void *);
    void (*sh_destroy_result)(const void *);
    const char *(*sh_version)(void);
    /* single pending job slot + single result slot (mu-guarded) */
    int job_pending, job_running, job_kind, job_seg_end, job_len;
    int job_lane;
    long job_epoch, epoch_counter;
    double job_submit_t;
    float job_buf[RING_SAMPLES];
    int result_ready;
    wake_sherpa_result_t result;
    /* performance accounting (mu-guarded writes, main reads) */
    long sherpa_submitted, sherpa_decodes;
    long sherpa_skipped_busy, sherpa_skipped_notready;
    long sherpa_expired;
    double sherpa_decode_ms_last, sherpa_decode_ms_max;
    double sherpa_decode_ms_total;
    /* wake decision state shared by both paths */
    long wakes;
    double cooldown_until;
    /* 2 s selector-mono ring: wake-gain history peak +
     * sherpa segment fallback input. */
    float ring[RING_SAMPLES];
    long ring_pos, ring_filled;
    /* 2 s per-lane beam rings (eight mode only): sherpa
     * confirm judges the triggering lane's ring. */
    float lane_ring[WAKE_MAX_LANES][RING_SAMPLES];
    long lane_ring_pos, lane_ring_filled;
} wake_t;

/* Load mww lanes (failure = wake disabled, capture
 * continues) and start the sherpa worker thread. nlanes is
 * wake_lanes_for_beam_mode(); a lane that fails to load is
 * skipped (lanes_ready reports how many run). Returns 1
 * when at least one lane is ready. */
int wake_init(wake_t *w, const char *model_path, double cutoff,
              int window, double gain_db, int sherpa_preset,
              int nlanes);
void wake_destroy(wake_t *w);
/* Preset sherpa confirm on at startup (WAKE_SHERPA_CONFIRM=1,
 * stdin tests): the worker loads the library asynchronously. */
void wake_sherpa_preset(wake_t *w);
/* IPC set_sherpa_confirm handler. Returns the resulting
 * enabled state; *ok is 0 when the worker thread is missing.
 * Load/unload happen on the worker, never in the caller. */
int wake_set_sherpa_confirm(wake_t *w, int want, int *ok);
/* Locked snapshot of sherpa worker state/stats for the main loop
 * (avoids unlocked cross-thread reads on ARM64). */
typedef struct {
    int confirm;
    int ready;
    long decodes;
    long skipped_busy;
    double decode_ms_last;
    double decode_ms_max;
} wake_sherpa_stats_t;

int wake_sherpa_ready(const wake_t *w);
void wake_sherpa_stats(const wake_t *w, wake_sherpa_stats_t *out);
/* Feed one cleaned mono frame to lane 0 at the fixed feed
 * gain (gain.h scale 1: never the frozen BfOut gain).
 * Single/mean mode path. */
void wake_feed_mono(wake_t *w, const float *mono, double gain_lin);
/* Feed one frame of all 8 beam outputs, lane k eating
 * out8[k] (FRAME samples, row stride BEAM_MAX_FRAME), at
 * the same fixed feed gain. Eight mode path; the selector
 * mono is NOT fed to any lane. */
void wake_feed_beams(wake_t *w,
                     const float out8[BEAM_NUM][BEAM_MAX_FRAME],
                     double gain_lin);
/* Clear aggregate + per-lane window-max probabilities
 * (STATS window boundary). */
void wake_win_max_reset(wake_t *w);
/* Peak (FS=1) of the wake-history ring. */
double wake_ring_peak(const wake_t *w);
/* Peak (FS=1) of the most recent `samples` of the ring
 * (clamped to what is filled): the wake segment ending
 * at the trigger instant (gain.h GAIN_SEGMENT_MS). */
double wake_ring_peak_window(const wake_t *w, long samples);
/* Active-speech RMS (FS=1) of the most recent `samples` of
 * the ring, measured over 20 ms subframes whose RMS exceeds
 * floor_lin * 4 (+12 dB above unscaled ambient floor), with
 * fallback to the top quartile of subframes when floor_lin
 * is unavailable or fewer than 4 frames exceed threshold. */
double wake_ring_active_rms_window(const wake_t *w, long samples,
                                   double floor_lin);
void wake_ring_push(wake_t *w, const float *mono);
/* Push one frame of all 8 beam outputs into the per-lane
 * confirm rings (eight mode; no-op in single-lane mode,
 * where the mono ring is the confirm audio). */
void wake_ring_push_beams(wake_t *w,
                          const float out8[BEAM_NUM][BEAM_MAX_FRAME]);
/* Submit a sherpa check to the worker. lane >= 0 snapshots
 * that lane's beam ring (mww confirm: the triggering lane);
 * lane < 0 snapshots the selector-mono ring (segment
 * fallback, and single-lane confirm). Main-loop only, never
 * blocks on decode (ring snapshot only). Returns the job
 * epoch (>0) when accepted, 0 when dropped: switch off /
 * library not loaded yet, or a during-speech segment check
 * while the worker is busy (dropped, never queued stale).
 * A confirm job or a segment-end job replaces a pending
 * segment job. */
long wake_sherpa_submit(wake_t *w, int kind, int seg_end,
                        int lane, double now_elapsed);
/* Poll for a finished sherpa job. Main-loop only. Returns 1
 * and fills *out when a result was waiting. */
int wake_sherpa_poll(wake_t *w, wake_sherpa_result_t *out);
/* Reset every lane's model+frontend after a wake fires
 * (no lane may re-trigger on the same phrase). */
void wake_reset_after_wake(wake_t *w);

#endif
