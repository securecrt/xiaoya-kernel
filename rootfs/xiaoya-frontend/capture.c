/* capture.c - see capture.h. PCM setup, notch and reference
 * decimation verbatim from xiaoya-frontend.c. */
#define _GNU_SOURCE
#include "capture.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sound/asound.h>

/* ---------- ALSA PCM (kernel ioctl, no libasound) ---------- */
static void mask_set(struct snd_pcm_hw_params *p, int param, unsigned bit)
{
    struct snd_mask *m = &p->masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m, 0, sizeof *m);
    m->bits[bit >> 5] = 1u << (bit & 31);
    p->rmask |= 1u << param;
}
static void interval_set(struct snd_pcm_hw_params *p, int param,
                         unsigned min, unsigned max)
{
    struct snd_interval *iv =
        &p->intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
    iv->min = min; iv->max = max;
    iv->openmin = iv->openmax = iv->empty = 0;
    iv->integer = 1;
    p->rmask |= 1u << param;
}
static int pcm_open(const char *dev, int channels, int rate,
                    unsigned buf_min, unsigned period_min,
                    const char *label)
{
    int fd = open(dev, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { perror("open pcm"); return -1; }
    struct snd_pcm_hw_params p;
    memset(&p, 0, sizeof p);
    for (int i = 0; i <= SNDRV_PCM_HW_PARAM_LAST_MASK - SNDRV_PCM_HW_PARAM_FIRST_MASK; i++)
        memset(&p.masks[i], 0xff, sizeof p.masks[i]);
    for (int i = 0; i <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; i++) {
        p.intervals[i].min = 0;
        p.intervals[i].max = UINT_MAX;
    }
    mask_set(&p, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    mask_set(&p, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S32_LE);
    mask_set(&p, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    interval_set(&p, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 32, 32);
    interval_set(&p, SNDRV_PCM_HW_PARAM_FRAME_BITS, 32 * channels, 32 * channels);
    interval_set(&p, SNDRV_PCM_HW_PARAM_CHANNELS, channels, channels);
    interval_set(&p, SNDRV_PCM_HW_PARAM_RATE, rate, rate);
    /* exact period: on this TODDR/PDM hardware the period sizes
     * are load-bearing for sample coherence when mic+loopback
     * run together (measured 2026-12-11, refcap A-I): mic
     * period 2000 + loopback period 6000 (arecord defaults)
     * gives ref-vs-source correlation 1.0; loopback period
     * 4096 or 768 drops it to 0.86 / 0.36 and AEC ERLE to
     * ~1 dB, with no xrun reported. */
    interval_set(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, period_min, period_min);
    interval_set(&p, SNDRV_PCM_HW_PARAM_PERIODS, 4, 16);
    /* generous buffer: processing bursts must not xrun */
    interval_set(&p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, buf_min, 65536);
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &p) < 0) {
        perror("SNDRV_PCM_IOCTL_HW_PARAMS");
        close(fd); return -1;
    }
    unsigned period = p.intervals[SNDRV_PCM_HW_PARAM_PERIOD_SIZE -
                                  SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
    unsigned buffer = p.intervals[SNDRV_PCM_HW_PARAM_BUFFER_SIZE -
                                  SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
    fe_log("PCM %s %s hw_params ok rate=%d ch=%d period=%u buffer=%u",
          label, dev, rate, channels, period, buffer);
    struct snd_pcm_sw_params sw;
    memset(&sw, 0, sizeof sw);
    sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sw.period_step = 1;
    sw.avail_min = FRAME * rate / RATE;
    sw.xfer_align = 1;
    sw.start_threshold = 1;
    sw.boundary = (snd_pcm_uframes_t)buffer * 65536;
    sw.stop_threshold = sw.boundary;
    sw.proto = SNDRV_PCM_VERSION;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) < 0) {
        perror("SNDRV_PCM_IOCTL_SW_PARAMS");
        close(fd); return -1;
    }
    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0 ||
        ioctl(fd, SNDRV_PCM_IOCTL_START) < 0) {
        perror("PCM prepare/start");
        close(fd); return -1;
    }
    return fd;
}
static int pcm_recover(int fd)
{
    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) return -1;
    if (ioctl(fd, SNDRV_PCM_IOCTL_START) < 0) return -1;
    return 0;
}

void capture_init(capture_t *cap, int use_notch)
{
    memset(cap, 0, sizeof *cap);
    cap->mic_fd = -1;
    cap->ref_fd = -1;
    cap->use_notch = use_notch;
}

int capture_open(capture_t *cap, const char *dev, const char *ref_dev,
                 int use_stdin, int use_aec)
{
    cap->use_stdin = use_stdin;
    if (use_stdin) {
        cap->mic_fd = STDIN_FILENO;
        int fl = fcntl(cap->mic_fd, F_GETFL, 0);
        if (fl >= 0) fcntl(cap->mic_fd, F_SETFL, fl | O_NONBLOCK);
    } else {
        cap->mic_fd = pcm_open(dev, CHANNELS, RATE, 32000, 2000, "mic");
        if (cap->mic_fd < 0) return -1;
        if (use_aec) {
            cap->ref_fd = pcm_open(ref_dev, REF_CHANNELS, REF_RATE,
                                   60000, 6000, "ref");
            if (cap->ref_fd < 0)
                fe_log("AEC_REF_OPEN_FAILED %s - degrading to no-AEC",
                       ref_dev);
        }
    }
    return 0;
}

void capture_close(capture_t *cap)
{
    if (!cap->use_stdin && cap->mic_fd >= 0) close(cap->mic_fd);
    if (cap->ref_fd >= 0) close(cap->ref_fd);
    cap->mic_fd = cap->ref_fd = -1;
}

int capture_recover(capture_t *cap)
{
    int rc = 0;
    if (pcm_recover(cap->mic_fd) < 0) return -1;
    if (cap->ref_fd >= 0 && pcm_recover(cap->ref_fd) < 0) {
        fe_log("REF_RECOVER_FAILED - degrading to no-AEC");
        close(cap->ref_fd); cap->ref_fd = -1; rc = 1;
    }
    capture_notch_init(cap);
    cap->mic_len = 0; cap->mic_off = 0; cap->ref_len = 0;
    cap->mic_total = cap->mic_recv_total = cap->ref_total = 0;
    cap->ref_shift = 0; cap->align_set = 0;
    cap->frame_wait_start = 0;
    memset(cap->hp_x, 0, sizeof cap->hp_x);
    memset(cap->hp_y, 0, sizeof cap->hp_y);
    memset(cap->ref_hp_x, 0, sizeof cap->ref_hp_x);
    memset(cap->ref_hp_y, 0, sizeof cap->ref_hp_y);
    memset(cap->ref_hist, 0, sizeof cap->ref_hist);
    cap->ref_hist_pos = 0; cap->ref_decim_phase = 0;
    return rc;
}

size_t capture_mic_space(capture_t *cap, uint8_t **ptr)
{
    if (cap->mic_len == 0) cap->mic_off = 0;
    if (MIC_ACCUM_BYTES - (cap->mic_off + cap->mic_len) <
            MIC_FRAME_BYTES && cap->mic_off > 0) {
        memmove(cap->mic_accum, cap->mic_accum + cap->mic_off,
                cap->mic_len);
        cap->mic_off = 0;
    }
    *ptr = cap->mic_accum + cap->mic_off + cap->mic_len;
    return MIC_ACCUM_BYTES - (cap->mic_off + cap->mic_len);
}

void capture_mic_commit(capture_t *cap, size_t n)
{
    cap->mic_len += n;
    cap->mic_recv_total = cap->mic_total +
        (long)(cap->mic_len / (CHANNELS * sizeof(int32_t)));
}

void capture_mic_drain(capture_t *cap)
{
    if (cap->use_stdin) return;
    uint8_t *ptr;
    size_t space = capture_mic_space(cap, &ptr);
    if (space == 0) return;
    ssize_t r = read(cap->mic_fd, ptr, space);
    if (r > 0) capture_mic_commit(cap, (size_t)r);
    else if (r < 0 && errno == EPIPE) cap->mic_xrun = 1;
}

void capture_next_frame(capture_t *cap, int32_t *buf)
{
    memcpy(buf, cap->mic_accum + cap->mic_off, MIC_FRAME_BYTES);
    cap->mic_off += MIC_FRAME_BYTES;
    cap->mic_len -= MIC_FRAME_BYTES;
    if (cap->mic_len == 0) cap->mic_off = 0;
}

/* Clock-drift guard: reference/mic sample-count offset
 * (received totals, so processing backlog cannot fake
 * drift) wandering >300 ms means the clocks differ;
 * re-align the pairing and reset the filter. */
int capture_drift_check(capture_t *cap, int ref_delay_ms)
{
    if (cap->mic_len >= MIC_ACCUM_BYTES) return 0;
    long off = cap->ref_total - cap->mic_recv_total;
    if (!cap->align_set && cap->mic_recv_total >= FRAME * 5 &&
        cap->ref_total >= FRAME * 5) {
        cap->align_offset = off; cap->align_set = 1;
        fe_log("AEC_ALIGN ref_minus_mic=%ld samples (%.1fms) ref_delay=%dms",
               off, off * 1000.0 / RATE, ref_delay_ms);
        return 1;
    } else if (cap->align_set &&
               labs(off - cap->align_offset - cap->ref_shift) >
                   AEC_RESYNC_SAMPLES) {
        /* Received-total offset jumps in bursts when a
         * processing backlog (sherpa decode) drains: mic/ref
         * reads catch up at different rates and the offset
         * swings by thousands of samples for a few frames,
         * then returns. Resetting the AEC filter on those
         * transients destroys convergence and ERLE collapses
         * to ~1 dB -> self-interruption. Only resync on drift
         * that is stable for 500 ms with a small backlog:
         * real clock drift looks like that, backlog
         * transients do not. */
        long cand = off - cap->align_offset;
        long backlog = cap->mic_recv_total - cap->mic_total;
        if (backlog < FRAME * 5 &&
            labs(cand - cap->drift_candidate) <= FRAME) {
            if (++cap->drift_frames >= 25) {
                cap->ref_shift = cand;
                fe_log("AEC_RESYNC drift offset=%ld shift=%ld samples, filter reset",
                       off, cap->ref_shift);
                cap->drift_frames = 0;
                return 1;
            }
        } else {
            cap->drift_candidate = cand;
            cap->drift_frames = 0;
        }
    } else {
        cap->drift_frames = 0;
    }
    return 0;
}

/* Per-mic tone notches: the PDM capture carries two exact
 * electrical tones at 2833.33 and 5666.67 Hz (17/96 and
 * 34/96 of the 16 kHz rate, measured phase-stable to
 * <0.01 Hz on the 3 m far capture). They dominate the
 * 2.5-3k and 5.5-6k noise bands (15-25 dB above neighbouring
 * bands), pollute the mel frontend and the gain/VAD level,
 * and alias the beam delay estimator. Q=30 biquads per
 * channel before beamforming remove them at the source;
 * offline speech-band SNR +6.8 dB, synthetic 5 m wake
 * 8/9 -> 9/9. WAKE_NOTCH=0 / --no-notch disables. */
static const double notch_freq[NOTCH_N] = { 2833.33, 5666.67 };
void capture_notch_init(capture_t *cap)
{
    for (int c = 0; c < CHANNELS; c++)
        for (int k = 0; k < NOTCH_N; k++) {
            double w = 2 * M_PI * notch_freq[k] / RATE;
            double alpha = sin(w) / (2 * NOTCH_Q), cw = cos(w);
            double a0 = 1 + alpha;
            notch_t *n = &cap->notch_st[c][k];
            memset(n, 0, sizeof *n);
            n->b0 = 1 / a0; n->b1 = -2 * cw / a0; n->b2 = 1 / a0;
            n->a1 = -2 * cw / a0; n->a2 = (1 - alpha) / a0;
        }
}
float capture_notch_frame(capture_t *cap, int c, float x)
{
    double v = x;
    for (int k = 0; k < NOTCH_N; k++) {
        notch_t *n = &cap->notch_st[c][k];
        double y = n->b0 * v + n->b1 * n->x1 + n->b2 * n->x2
                 - n->a1 * n->y1 - n->a2 * n->y2;
        n->x2 = n->x1; n->x1 = v; n->y2 = n->y1; n->y1 = y;
        v = y;
    }
    return (float)v;
}

double capture_condition(capture_t *cap, const int32_t *buf,
                         float *ch_frame)
{
    const float hp_a = 0.98f;
    double chan_sumsq = 0;
    for (int i = 0; i < FRAME; i++) {
        for (int c = 0; c < CHANNELS; c++) {
            float x = buf[i * CHANNELS + c] / 2147483648.0f * 4.5f; /* stock mic.big 4.5x pre-gain */
            float y = x - cap->hp_x[c] + hp_a * cap->hp_y[c];
            cap->hp_x[c] = x; cap->hp_y[c] = y;
            if (cap->use_notch) y = capture_notch_frame(cap, c, y);
            chan_sumsq += (double)y * y;
            ch_frame[i * CHANNELS + c] = y;
        }
    }
    return rms_db_of(chan_sumsq, FRAME * CHANNELS);
}

/* ---------- reference capture assembly ---------- */
/* 63-tap Hamming windowed-sinc lowpass, fc 6.8 kHz at 48 kHz
 * (-43 dB at 8 kHz), for 3:1 reference decimation. Group delay
 * 31 samples at 48 kHz (~0.65 ms), absorbed by ref_delay. */
static const float ref_fir[63] = {
    0.00051607f, 0.00087238f, 0.00061659f, -0.00023854f, -0.00122984f,
    -0.00153857f, -0.00053442f, 0.00148622f, 0.00307777f, 0.00249771f,
    -0.00070227f, -0.00464278f, -0.00593695f, -0.00231686f, 0.00478832f,
    0.01020568f, 0.00843802f, -0.00144644f, -0.01343372f, -0.01762311f,
    -0.00768756f, 0.01244570f, 0.02865032f, 0.02529498f, -0.00211216f,
    -0.03931378f, -0.05783953f, -0.03110725f, 0.04707320f, 0.15394788f,
    0.24636812f, 0.28284965f, 0.24636812f, 0.15394788f, 0.04707320f,
    -0.03110725f, -0.05783953f, -0.03931378f, -0.00211216f, 0.02529498f,
    0.02865032f, 0.01244570f, -0.00768756f, -0.01762311f, -0.01343372f,
    -0.00144644f, 0.00843802f, 0.01020568f, 0.00478832f, -0.00231686f,
    -0.00593695f, -0.00464278f, -0.00070227f, 0.00249771f, 0.00307777f,
    0.00148622f, -0.00053442f, -0.00153857f, -0.00122984f, -0.00023854f,
    0.00061659f, 0.00087238f, 0.00051607f
};

void capture_ref_feed(capture_t *cap, const void *interleaved,
                      int frames)
{
    const uint8_t *bytes = interleaved;
    for (int s = 0; s < frames; s++) {
        int32_t v[REF_CHANNELS];
        memcpy(v, bytes + s * REF_CHANNELS * sizeof(int32_t), sizeof v);
        for (int c = 0; c < REF_CHANNELS; c++) {
            float x = v[c] / 2147483648.0f;
            float y = x - cap->ref_hp_x[c] + 0.98f * cap->ref_hp_y[c];
            cap->ref_hp_x[c] = x; cap->ref_hp_y[c] = y;
            cap->ref_hist[c][cap->ref_hist_pos] = y;
        }
        cap->ref_hist_pos = (cap->ref_hist_pos + 1) % 63;
        if (++cap->ref_decim_phase >= REF_RATE / RATE) {
            cap->ref_decim_phase = 0;
            float *dst = &cap->ref_ring[
                (cap->ref_total & (REF_RING_SAMPLES - 1)) *
                REF_CHANNELS];
            for (int c = 0; c < REF_CHANNELS; c++) {
                double acc = 0;
                for (int k = 0; k < 63; k++)
                    acc += ref_fir[k] *
                           cap->ref_hist[c][(cap->ref_hist_pos + k) % 63];
                dst[c] = (float)acc;
            }
            cap->ref_total++;
        }
    }
}

/* Drain whatever reference samples the kernel has into the ring
 * (non-blocking). Returns 1 on xrun. Called before processing
 * each mic frame so pairing never zero-fills data that was
 * merely sitting in the kernel buffer during a burst. */
int capture_ref_drain(capture_t *cap)
{
    for (int iter = 0; iter < 8; iter++) {
        if (cap->ref_len >= sizeof cap->ref_accum) break;
        ssize_t r = read(cap->ref_fd, cap->ref_accum + cap->ref_len,
                         sizeof cap->ref_accum - cap->ref_len);
        if (r > 0) {
            cap->ref_len += (size_t)r;
            size_t sf = REF_CHANNELS * sizeof(int32_t);
            size_t whole = cap->ref_len / sf;
            capture_ref_feed(cap, cap->ref_accum,
                             (int)whole);
            size_t used = whole * sf;
            memmove(cap->ref_accum, cap->ref_accum + used, cap->ref_len - used);
            cap->ref_len -= used;
            if (r < 4096) break;
        } else if (r < 0 && errno == EPIPE) return 1;
        else break;  /* EAGAIN / EOF / other: retry next poll */
    }
    return 0;
}


double capture_ref_frame(capture_t *cap, long ref_delay_samples,
                         float *ref_interleaved,
                         double *ref_sumsq_out)
{
    double ref_sumsq = 0;
    long base_off = cap->align_set ? cap->align_offset : 0;
    long ref_start = cap->mic_total + base_off - ref_delay_samples + cap->ref_shift;
    long ref_oldest = cap->ref_total - REF_RING_SAMPLES;
    for (int i = 0; i < FRAME; i++) {
        long idx = ref_start + i;
        const float *src = NULL;
        if (cap->ref_fd >= 0 && idx >= 0 && idx >= ref_oldest &&
            idx < cap->ref_total)
            src = &cap->ref_ring[(idx & (REF_RING_SAMPLES - 1)) *
                                 REF_CHANNELS];
        else if (cap->ref_fd >= 0) cap->ref_zero_fill++;
        for (int c = 0; c < REF_CHANNELS; c++) {
            float v = src ? src[c] : 0.0f;
            ref_interleaved[i * REF_CHANNELS + c] = v;
            ref_sumsq += (double)v * v;
        }
    }
    if (ref_sumsq_out) *ref_sumsq_out = ref_sumsq;
    return rms_db_of(ref_sumsq, FRAME * REF_CHANNELS);
}
