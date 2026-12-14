/* wake.c - see wake.h. Sherpa runs entirely on a dedicated
 * worker thread (load/decode/unload single-owner); the
 * capture main loop submits ring snapshots and polls results
 * so a ~0.6 s segment decode can never stall capture. */
#define _GNU_SOURCE
#include "wake.h"

#include <dlfcn.h>
#include <malloc.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

typedef struct { const char *encoder, *decoder, *joiner; } ShTransducer;
typedef struct { const char *encoder, *decoder; } ShParaformer;
typedef struct { const char *model; } ShCtc;
typedef struct { const char *model_dir; } ShKaldi;
typedef struct {
    ShTransducer transducer; ShParaformer paraformer;
    ShCtc zipformer2_ctc; const char *tokens;
    int32_t num_threads; const char *provider; int32_t debug;
    const char *model_type; const char *modeling_unit;
    const char *bpe_vocab; const char *tokens_buf;
    int32_t tokens_buf_size; ShCtc nemo_ctc; ShCtc t_one_ctc;
    ShKaldi kaldi;
} ShModelConfig;
typedef struct {
    struct { int32_t sample_rate, feature_dim; } feat_config;
    ShModelConfig model_config;
    int32_t max_active_paths; int32_t num_trailing_blanks;
    float keywords_score; float keywords_threshold;
    const char *keywords_file; const char *keywords_buf;
    int32_t keywords_buf_size;
} ShSpotterConfig;
typedef struct {
    const char *keyword; const char *tokens;
    const char *const *tokens_arr; int32_t count;
    float *timestamps; float start_time; const char *json;
} ShResult;

/* Worker-thread only: dlopen + create the keyword spotter.
 * Returns the new spotter pointer (caller publishes w->sh_spotter
 * under w->sherpa_mu), or NULL on failure. */
static const void *sherpa_load(wake_t *w)
{
    if (w->sh_spotter) return w->sh_spotter;
    w->sh_lib = dlopen("/usr/local/lib/wake/libsherpa-onnx-c-api.so",
                    RTLD_NOW | RTLD_LOCAL);
    if (!w->sh_lib) {
        fe_log("SHERPA_LOAD_FAILED dlopen: %s", dlerror());
        return NULL;
    }
#define SH_SYM(name, sym) do { \
        *(void **)(&name) = dlsym(w->sh_lib, sym); \
        if (!name) { fe_log("SHERPA_LOAD_FAILED dlsym %s", sym); \
                     dlclose(w->sh_lib); w->sh_lib = NULL; return NULL; } \
    } while (0)
    SH_SYM(w->sh_create_spotter, "SherpaOnnxCreateKeywordSpotter");
    SH_SYM(w->sh_destroy_spotter, "SherpaOnnxDestroyKeywordSpotter");
    SH_SYM(w->sh_create_stream, "SherpaOnnxCreateKeywordStream");
    SH_SYM(w->sh_destroy_stream, "SherpaOnnxDestroyOnlineStream");
    SH_SYM(w->sh_accept, "SherpaOnnxOnlineStreamAcceptWaveform");
    SH_SYM(w->sh_ready, "SherpaOnnxIsKeywordStreamReady");
    SH_SYM(w->sh_decode, "SherpaOnnxDecodeKeywordStream");
    SH_SYM(w->sh_result, "SherpaOnnxGetKeywordResult");
    SH_SYM(w->sh_destroy_result, "SherpaOnnxDestroyKeywordResult");
    SH_SYM(w->sh_version, "SherpaOnnxGetVersionStr");
#undef SH_SYM
    static const char keywords[] =
        "x iǎo y ǎ x iǎo y ǎ @小雅小雅\n"
        "x iǎo y ǎ b ō f àng y īn y uè :2.0 #0.15 @小雅播放音乐\n"
        "x iǎo y ǎ j īn t iān t iān q ì :2.0 #0.15 @小雅今天天气\n"
        "x iǎo y ǎ m íng t iān t iān q ì :2.0 #0.15 @小雅明天天气\n"
        "x ià y ī sh ǒu :1.8 #0.22 @下一首\n"
        "sh àng y ī sh ǒu :1.8 #0.22 @上一首\n"
        "z àn t íng b ō f àng :1.8 #0.22 @暂停播放\n"
        "sh ēng y īn d à y ī d iǎn :1.8 #0.22 @声音大一点\n"
        "sh ēng y īn x iǎo y ī d iǎn :1.8 #0.22 @声音小一点\n";
    ShSpotterConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.feat_config.sample_rate = RATE;
    cfg.feat_config.feature_dim = 80;
    cfg.model_config.transducer.encoder =
        "/usr/local/lib/wake/model/encoder.int8.onnx";
    cfg.model_config.transducer.decoder =
        "/usr/local/lib/wake/model/decoder.onnx";
    cfg.model_config.transducer.joiner =
        "/usr/local/lib/wake/model/joiner.int8.onnx";
    cfg.model_config.tokens = "/usr/local/lib/wake/model/tokens.txt";
    cfg.model_config.num_threads = 1;
    cfg.model_config.provider = "cpu";
    cfg.max_active_paths = 4;
    cfg.num_trailing_blanks = 1;
    cfg.keywords_score = 2.0f;
    cfg.keywords_threshold = 0.15f;
    cfg.keywords_buf = keywords;
    cfg.keywords_buf_size = (int32_t)(sizeof keywords - 1);
    double t0 = fe_now_mono();
    const void *spotter = w->sh_create_spotter(&cfg);
    if (!spotter) {
        fe_log("SHERPA_LOAD_FAILED spotter create");
        dlclose(w->sh_lib); w->sh_lib = NULL;
        return NULL;
    }
    fe_log("SHERPA_LOADED version=%s load_ms=%.0f (confirm switch on)",
          w->sh_version(), (fe_now_mono() - t0) * 1000.0);
    return spotter;
}

/* Worker-thread only: destroy spotter and dlclose (caller clears
 * w->sh_spotter under w->sherpa_mu first). */
static void sherpa_unload(wake_t *w, const void *spotter)
{
    if (spotter) w->sh_destroy_spotter(spotter);
    if (w->sh_lib) dlclose(w->sh_lib);
    w->sh_lib = NULL;
    malloc_trim(0);
    fe_log("SHERPA_UNLOADED (confirm switch off)");
}

/* Worker-thread only: decode one ring snapshot. The audio
 * fed to sherpa is byte-identical to the historical inline
 * check (same 2 s ring, same RMS normalisation to -22 dBFS,
 * same trailing-silence second pass) - only the executing
 * thread changed, so detection behaviour does not. */
static int sherpa_decode_snapshot(wake_t *w, float *buf, int len,
                                  int allow_commands, char *kw_out, size_t kw_cap)
{
    if (kw_out && kw_cap > 0) kw_out[0] = 0;
    const void *stream = w->sh_create_stream(w->sh_spotter);
    if (!stream) return 0;
    double ss = 0;
    for (int i = 0; i < len; i++)
        ss += (double)buf[i] * buf[i];
    double rms_db = rms_db_of(ss, len > 0 ? len : 1);
    double gain = pow(10.0, clampd(-22.0 - rms_db, 0.0, 42.0) / 20.0);
    for (int i = 0; i < len; i++)
        buf[i] = (float)clampd(buf[i] * gain, -1.0, 1.0);
    int fired = 0;
    for (int pass = 0; pass < 2 && !fired; pass++) {
        if (pass == 0) w->sh_accept(stream, RATE, buf, len);
        else {
            static float zeros[RATE / 2];
            w->sh_accept(stream, RATE, zeros, RATE * 3 / 10);
        }
        while (w->sh_ready(w->sh_spotter, stream)) {
            w->sh_decode(w->sh_spotter, stream);
            const ShResult *r = w->sh_result(w->sh_spotter, stream);
            if (r && r->keyword && r->keyword[0]) {
                int is_wake = !strcmp(r->keyword, "小雅小雅");
                if (is_wake || allow_commands) {
                    fired = 1;
                    if (kw_out && kw_cap > 0) {
                        snprintf(kw_out, kw_cap, "%s", r->keyword);
                    }
                }
            }
            if (r) w->sh_destroy_result(r);
            if (fired) break;
        }
    }
    w->sh_destroy_stream(stream);
    return fired;
}

/* The sherpa worker: sole owner of the library lifecycle and
 * of every decode. State transitions are driven by the
 * sherpa_confirm switch flag; jobs come from the single
 * pending slot. A decode already running when the switch
 * turns off finishes, its result is discarded, and only then
 * does the library unload - no use-after-free, and the main
 * loop never waits for any of it. */
static void *sherpa_worker(void *arg)
{
    wake_t *w = arg;
    static float run_buf[RING_SAMPLES];
    /* Background priority: segment fallback decode is
     * expendable work and must yield to capture (nice -5),
     * ai and Wi-Fi/NFS kernel work. Confirm decodes still
     * get a core immediately on this 4-core SoC. */
    setpriority(PRIO_PROCESS, 0, 5);
    pthread_mutex_lock(&w->sherpa_mu);
    for (;;) {
        if (w->sherpa_stop) {
            const void *old = w->sh_spotter;
            w->sh_spotter = NULL;
            pthread_mutex_unlock(&w->sherpa_mu);
            if (old) sherpa_unload(w, old);
            return NULL;
        }
        if (w->sherpa_confirm && !w->sh_spotter) {
            w->sherpa_loading = 1;
            pthread_mutex_unlock(&w->sherpa_mu);
            const void *spotter = sherpa_load(w);
            pthread_mutex_lock(&w->sherpa_mu);
            w->sherpa_loading = 0;
            if (spotter) {
                w->sh_spotter = spotter;
            } else {
                /* Do not retry-loop a broken load; the switch
                 * reports off until the user toggles it. */
                w->sherpa_confirm = 0;
                w->job_pending = 0;
            }
            continue;
        }
        if (!w->sherpa_confirm && w->sh_spotter) {
            const void *old = w->sh_spotter;
            w->sh_spotter = NULL;
            w->job_pending = 0;
            w->result_ready = 0;
            pthread_mutex_unlock(&w->sherpa_mu);
            sherpa_unload(w, old);
            pthread_mutex_lock(&w->sherpa_mu);
            continue;
        }
        if (w->sherpa_confirm && w->sh_spotter && w->job_pending) {
            wake_sherpa_result_t res;
            memset(&res, 0, sizeof res);
            res.kind = w->job_kind;
            res.seg_end = w->job_seg_end;
            res.lane = w->job_lane;
            res.epoch = w->job_epoch;
            res.submit_t = w->job_submit_t;
            int len = w->job_len;
            memcpy(run_buf, w->job_buf, sizeof(float) * (size_t)len);
            w->job_pending = 0;
            w->job_running = 1;
            double t0 = fe_now_mono();
            res.queue_ms = (fe_elapsed() - res.submit_t) * 1000.0;
            if (res.queue_ms < 0) res.queue_ms = 0;
            pthread_mutex_unlock(&w->sherpa_mu);
            int allow_cmd = (res.kind == WAKE_SHERPA_SEGMENT);
            res.fired = sherpa_decode_snapshot(w, run_buf, len, allow_cmd,
                                               res.keyword, sizeof res.keyword);
            res.decode_ms = (fe_now_mono() - t0) * 1000.0;
            pthread_mutex_lock(&w->sherpa_mu);
            w->job_running = 0;
            w->sherpa_decodes++;
            w->sherpa_decode_ms_last = res.decode_ms;
            if (res.decode_ms > w->sherpa_decode_ms_max)
                w->sherpa_decode_ms_max = res.decode_ms;
            w->sherpa_decode_ms_total += res.decode_ms;
            if (w->sherpa_confirm && !w->sherpa_stop) {
                w->result = res;
                w->result_ready = 1;
            }
            continue;
        }
        pthread_cond_wait(&w->sherpa_cond, &w->sherpa_mu);
    }
}

long wake_sherpa_submit(wake_t *w, int kind, int seg_end,
                        int lane, double now_elapsed)
{
    pthread_mutex_lock(&w->sherpa_mu);
    if (!w->sherpa_confirm || !w->sh_spotter) {
        w->sherpa_skipped_notready++;
        pthread_mutex_unlock(&w->sherpa_mu);
        return 0;
    }
    if (kind == WAKE_SHERPA_SEGMENT && !seg_end &&
        (w->job_running || w->job_pending)) {
        /* During-speech fallback checks are expendable: the
         * next cadence tick snapshots a fresher ring. Queueing
         * this one would only decode stale ambient audio. */
        w->sherpa_skipped_busy++;
        pthread_mutex_unlock(&w->sherpa_mu);
        return 0;
    }
    if (w->job_pending) {
        /* Never let a segment-end fallback overwrite a pending
         * latency-sensitive MWW confirm job. */
        if (w->job_kind == WAKE_SHERPA_CONFIRM &&
            kind == WAKE_SHERPA_SEGMENT) {
            w->sherpa_skipped_busy++;
            pthread_mutex_unlock(&w->sherpa_mu);
            return 0;
        }
        /* Confirm / segment-end replaces a pending segment job. */
        w->sherpa_skipped_busy++;
    }
    /* Confirm audio source: the triggering lane's beam ring
     * in eight mode (selector mono is the stream selection
     * switches cut up, AUDIO-FRONTEND.md 12.1); the mono
     * ring for segment fallback and single-lane mode. */
    const float *src = w->ring;
    long src_pos = w->ring_pos, src_filled = w->ring_filled;
    if (lane >= 0 && lane < w->nlanes && w->nlanes > 1 &&
        w->lane_ring_filled > 0) {
        src = w->lane_ring[lane];
        src_pos = w->lane_ring_pos;
        src_filled = w->lane_ring_filled;
    } else {
        lane = -1;
    }
    int len = (int)src_filled;
    long start = (src_pos - len + RING_SAMPLES) % RING_SAMPLES;
    for (int i = 0; i < len; i++)
        w->job_buf[i] = src[(start + i) % RING_SAMPLES];
    w->job_len = len;
    w->job_kind = kind;
    w->job_seg_end = seg_end;
    w->job_lane = lane;
    w->job_submit_t = now_elapsed;
    w->job_epoch = ++w->epoch_counter;
    w->job_pending = 1;
    w->sherpa_submitted++;
    long epoch = w->job_epoch;
    pthread_cond_signal(&w->sherpa_cond);
    pthread_mutex_unlock(&w->sherpa_mu);
    return epoch;
}

int wake_sherpa_poll(wake_t *w, wake_sherpa_result_t *out)
{
    pthread_mutex_lock(&w->sherpa_mu);
    int ready = w->result_ready;
    if (ready) {
        *out = w->result;
        w->result_ready = 0;
    }
    pthread_mutex_unlock(&w->sherpa_mu);
    return ready;
}

/* ---------- microWakeWord resident layer ----------
 * Per lane: beam output (eight mode) or mono (single/mean)
 * -> fixed feed gain + soft-knee limiter -> own mel
 * frontend (10 ms frames) -> own TFLite streaming model
 * every 3 frames (30 ms) -> sliding window cutoff. Any
 * lane over cutoff triggers (stock 8-CTC-line topology,
 * AUDIO-FRONTEND.md 12.3); the selector mono never feeds a
 * lane in eight mode. A trigger IS the wake decision
 * (single wake word, direct). Load failure degrades to
 * capture/VAD/IPC only, never blocks capture. */
int wake_set_sherpa_confirm(wake_t *w, int want, int *ok)
{
    *ok = w->sherpa_thread_started ? 1 : 0;
    pthread_mutex_lock(&w->sherpa_mu);
    w->sherpa_confirm = want ? 1 : 0;
    if (!want) {
        w->job_pending = 0;
        w->result_ready = 0;
    }
    pthread_cond_signal(&w->sherpa_cond);
    pthread_mutex_unlock(&w->sherpa_mu);
    fe_log("SHERPA_CONFIRM %s ok=%d", want ? "on" : "off", *ok);
    return want ? 1 : 0;
}

void wake_sherpa_preset(wake_t *w)
{
    pthread_mutex_lock(&w->sherpa_mu);
    w->sherpa_confirm = 1;
    pthread_cond_signal(&w->sherpa_cond);
    pthread_mutex_unlock(&w->sherpa_mu);
}

int wake_sherpa_ready(const wake_t *w)
{
    pthread_mutex_t *mu = (pthread_mutex_t *)&w->sherpa_mu;
    pthread_mutex_lock(mu);
    int ready = w->sh_spotter != NULL;
    pthread_mutex_unlock(mu);
    return ready;
}

void wake_sherpa_stats(const wake_t *w, wake_sherpa_stats_t *out)
{
    pthread_mutex_t *mu = (pthread_mutex_t *)&w->sherpa_mu;
    pthread_mutex_lock(mu);
    out->confirm = w->sherpa_confirm;
    out->ready = w->sh_spotter != NULL;
    out->decodes = w->sherpa_decodes;
    out->skipped_busy = w->sherpa_skipped_busy;
    out->decode_ms_last = w->sherpa_decode_ms_last;
    out->decode_ms_max = w->sherpa_decode_ms_max;
    pthread_mutex_unlock(mu);
}

int wake_init(wake_t *w, const char *model_path, double cutoff,
              int window, double gain_db, int sherpa_preset,
              int nlanes)
{
    memset(w, 0, sizeof *w);
    if (nlanes < 1) nlanes = 1;
    if (nlanes > WAKE_MAX_LANES) nlanes = WAKE_MAX_LANES;
    w->nlanes = nlanes;
    w->cutoff = (float)cutoff;
    w->pending_lane = -1;
    w->trigger_lane = -1;
    pthread_mutex_init(&w->sherpa_mu, NULL);
    pthread_cond_init(&w->sherpa_cond, NULL);
    if (pthread_create(&w->sherpa_thread, NULL, sherpa_worker, w) == 0)
        w->sherpa_thread_started = 1;
    else
        fe_log("SHERPA_WORKER_FAILED pthread_create - confirm unavailable");
    if (sherpa_preset && w->sherpa_thread_started)
        wake_sherpa_preset(w);
    for (int k = 0; k < nlanes; k++) {
        wake_lane_t *ln = &w->lanes[k];
        ln->mww = mww_create(model_path);
        if (!ln->mww) {
            fe_log("MWW_LANE_LOAD_FAILED lane=%d/%d model=%s",
                   k, nlanes, model_path);
            continue;
        }
        mww_detector_init(&ln->det, window, (float)cutoff);
        mww_fe_init(&ln->fe);
        w->lanes_ready++;
    }
    if (w->lanes_ready > 0) {
        fe_log("MWW_READY model=%s cutoff=%.2f window=%d feed_gain=%.1fdB fixed lanes=%d/%d keyword=小雅小雅",
               model_path, cutoff, window, gain_db,
               w->lanes_ready, nlanes);
        return 1;
    }
    fe_log("MWW_LOAD_FAILED model=%s - wake disabled, capture continues",
           model_path);
    return 0;
}

void wake_destroy(wake_t *w)
{
    if (w->sherpa_thread_started) {
        pthread_mutex_lock(&w->sherpa_mu);
        w->sherpa_stop = 1;
        w->job_pending = 0;
        pthread_cond_signal(&w->sherpa_cond);
        pthread_mutex_unlock(&w->sherpa_mu);
        pthread_join(w->sherpa_thread, NULL);
        w->sherpa_thread_started = 0;
    } else if (w->sh_spotter) {
        const void *old = w->sh_spotter;
        w->sh_spotter = NULL;
        sherpa_unload(w, old);
    }
    for (int k = 0; k < WAKE_MAX_LANES; k++)
        if (w->lanes[k].mww) mww_destroy(w->lanes[k].mww);
}

void wake_ring_push(wake_t *w, const float *mono)
{
    for (int i = 0; i < FRAME; i++) {
        w->ring[w->ring_pos] = mono[i];
        w->ring_pos = (w->ring_pos + 1) % RING_SAMPLES;
        if (w->ring_filled < RING_SAMPLES) w->ring_filled++;
    }
}

void wake_reset_after_wake(wake_t *w)
{
    for (int k = 0; k < w->nlanes; k++) {
        wake_lane_t *ln = &w->lanes[k];
        if (!ln->mww) continue;
        mww_reset(ln->mww);
        mww_detector_reset(&ln->det);
        mww_fe_reset(&ln->fe);
        ln->feat_n = 0;
    }
}

void wake_win_max_reset(wake_t *w)
{
    w->win_max_prob = 0;
    for (int k = 0; k < WAKE_MAX_LANES; k++)
        w->lanes[k].win_max_prob = 0;
}

void wake_ring_push_beams(wake_t *w,
                          const float out8[BEAM_NUM][BEAM_MAX_FRAME])
{
    if (w->nlanes <= 1) return;
    for (int k = 0; k < w->nlanes && k < BEAM_NUM; k++)
        for (int i = 0; i < FRAME; i++)
            w->lane_ring[k][(w->lane_ring_pos + i) % RING_SAMPLES] =
                out8[k][i];
    w->lane_ring_pos = (w->lane_ring_pos + FRAME) % RING_SAMPLES;
    w->lane_ring_filled += FRAME;
    if (w->lane_ring_filled > RING_SAMPLES)
        w->lane_ring_filled = RING_SAMPLES;
}

typedef struct { wake_t *w; int lane; } lane_ctx_t;

static void mww_frame_cb(void *ctx, const float feat[MWW_FE_CHANNELS])
{
    lane_ctx_t *lc = ctx;
    wake_t *w = lc->w;
    wake_lane_t *ln = &w->lanes[lc->lane];
    memcpy(ln->feat + ln->feat_n * MWW_FE_CHANNELS, feat,
           sizeof(float) * MWW_FE_CHANNELS);
    if (++ln->feat_n < 3) return;
    ln->feat_n = 0;
    float prob = 0, avg = 0;
    int det = mww_feed_detect(ln->mww, &ln->det, ln->feat,
                              &prob, &avg);
    ln->infers++;
    w->infers++;
    ln->last_prob = prob; ln->last_avg = avg;
    if (prob > ln->win_max_prob) ln->win_max_prob = prob;
    /* Aggregate = max over lanes (all lanes infer in the
     * same cadence, so this is the current round's max). */
    w->last_prob = 0; w->last_avg = 0;
    for (int k = 0; k < w->nlanes; k++) {
        if (w->lanes[k].last_prob > w->last_prob)
            w->last_prob = w->lanes[k].last_prob;
        if (w->lanes[k].last_avg > w->last_avg)
            w->last_avg = w->lanes[k].last_avg;
    }
    if (prob > w->win_max_prob) w->win_max_prob = prob;
    /* Eight mode: cross-beam arbiter over every lane's
     * window average (neighbours may be one 30 ms round
     * stale; lanes infer in the same cadence). Single mode:
     * the configured per-lane detector cutoff. */
    int trig_lane = -1, trig_joint = 0;
    if (w->nlanes > 1) {
        float avgs[WAKE_MAX_LANES];
        int ready[WAKE_MAX_LANES];
        for (int k = 0; k < w->nlanes; k++) {
            avgs[k] = w->lanes[k].last_avg;
            ready[k] = w->lanes[k].mww &&
                       w->lanes[k].det.count >= w->lanes[k].det.window;
        }
        if (!wake_arbiter(avgs, ready, w->nlanes, w->cutoff,
                          &trig_lane, &trig_joint))
            trig_lane = -1;
    } else if (det == 1) {
        trig_lane = lc->lane;
    }
    if (trig_lane >= 0 &&
        wake_trigger_accept(w->pending, w->ignore_until,
                            fe_now_mono())) {
        w->pending = 1;
        w->pending_lane = trig_lane;
        w->trigger_lane = trig_lane;
        w->trigger_joint = trig_joint;
        w->ignore_until = fe_now_mono() + 2.5;
        w->lanes[trig_lane].triggers++;
        w->triggers++;
        fe_log("MWW_TRIGGER lane=%d joint=%d prob=%.3f avg=%.3f",
               trig_lane, trig_joint,
               w->lanes[trig_lane].last_prob,
               w->lanes[trig_lane].last_avg);
        mww_detector_reset(&w->lanes[trig_lane].det);
    }
}

static void wake_feed_lane(wake_t *w, int lane, const float *samples,
                           double gain_lin)
{
    wake_lane_t *ln = &w->lanes[lane];
    if (!ln->mww) return;
    static int16_t s16[FRAME];
    float gain_cache = (float)gain_lin;
    for (int i = 0; i < FRAME; i++) {
        /* Fixed feed gain + soft-knee limiter (knee 0.732 FS,
         * tanh asymptote 1.0, fe_common): far speech passes
         * untouched, near speech compresses instead of
         * hard-clipping into the mel frontend. Offline:
         * far3m/near detect counts unchanged vs the old
         * linear knee, extreme near (x8) 143 -> 161 frames. */
        float v = (float)soft_knee(samples[i] * gain_cache,
                                   0.732, 1.0);
        v *= 32767.0f;
        if (v > 32767.0f) v = 32767.0f;
        else if (v < -32768.0f) v = -32768.0f;
        s16[i] = (int16_t)v;
    }
    lane_ctx_t lc = { w, lane };
    mww_fe_push(&ln->fe, s16, FRAME, mww_frame_cb, &lc);
}

void wake_feed_mono(wake_t *w, const float *mono, double gain_lin)
{
    wake_feed_lane(w, 0, mono, gain_lin);
}

void wake_feed_beams(wake_t *w,
                     const float out8[BEAM_NUM][BEAM_MAX_FRAME],
                     double gain_lin)
{
    for (int k = 0; k < w->nlanes && k < BEAM_NUM; k++)
        wake_feed_lane(w, k, out8[k], gain_lin);
}

double wake_ring_peak_window(const wake_t *w, long samples)
{
    long n = samples < w->ring_filled ? samples
                                      : w->ring_filled;
    double peak = 0;
    for (long i = 0; i < n; i++) {
        long idx = (w->ring_pos - n + i) % RING_SAMPLES;
        if (idx < 0) idx += RING_SAMPLES;
        double a = fabs((double)w->ring[idx]);
        if (a > peak) peak = a;
    }
    return peak;
}

double wake_ring_peak(const wake_t *w)
{
    return wake_ring_peak_window(w, RING_SAMPLES);
}

double wake_ring_active_rms_window(const wake_t *w, long samples,
                                   double floor_lin)
{
    long n = samples < w->ring_filled ? samples
                                      : w->ring_filled;
    long nframes = n / FRAME;
    if (nframes <= 0) return 0.0;
    if (nframes > RING_SAMPLES / FRAME)
        nframes = RING_SAMPLES / FRAME;

    double frms[RING_SAMPLES / FRAME];
    double thresh = floor_lin > 0.0 ? floor_lin * 4.0 : 0.0;
    double active_sum_sq = 0.0;
    long active_cnt = 0;

    for (long f = 0; f < nframes; f++) {
        double sum_sq = 0.0;
        long base = w->ring_pos - n + f * FRAME;
        for (long i = 0; i < FRAME; i++) {
            long idx = (base + i) % RING_SAMPLES;
            if (idx < 0) idx += RING_SAMPLES;
            double v = (double)w->ring[idx];
            sum_sq += v * v;
        }
        double r = sqrt(sum_sq / (double)FRAME);
        frms[f] = r;
        if (thresh > 0.0 && r > thresh) {
            active_sum_sq += r * r;
            active_cnt++;
        }
    }

    if (active_cnt >= 4)
        return sqrt(active_sum_sq / (double)active_cnt);

    /* Fallback: top-quartile subframes (at least 4, or all if <4). */
    for (long i = 1; i < nframes; i++) {
        double key = frms[i];
        long j = i - 1;
        while (j >= 0 && frms[j] < key) {
            frms[j + 1] = frms[j];
            j--;
        }
        frms[j + 1] = key;
    }
    long k = nframes / 4;
    if (k < 4) k = nframes < 4 ? nframes : 4;
    double top_sum_sq = 0.0;
    for (long i = 0; i < k; i++)
        top_sum_sq += frms[i] * frms[i];
    return sqrt(top_sum_sq / (double)k);
}
