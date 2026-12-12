/* libandroid_hardware.so replacement for turen backport.
 *
 * turenproc imports exactly one HAL symbol: hw_get_module.
 * We return our own mic_array module whose device merges the
 * mainline capture PCMs into the stock 8-channel layout:
 *   ch0-3 PDM mics (/dev/snd/pcmC0D3c, 4ch S32 48k)
 *   ch4-5 zero
 *   ch6-7 loopback reference (/dev/snd/pcmC0D4c, 2ch S32 48k)
 * int32 zero-scaling passthrough; gain is stock R2In's job
 * (mic.big), never pre-amplify here.
 *
 * Env overrides (prototype/testing):
 *   XIAOYA_MIC_DEV, XIAOYA_REF_DEV  device paths
 *   XIAOYA_REF_DELAY_SAMPLES  ref delay vs mic pairing, 48k
 *     samples; positive = use older ref sample (delay ref),
 *     negative = use newer ref sample. Stock HAL delivers
 *     mic+ref in one synchronous frame (mic.delay=0) and
 *     the AEC tail is only 64 ms, so this compensates the
 *     two-PCM start/period phase offset on mainline.
 *   XIAOYA_MIC_PERIOD, XIAOYA_REF_PERIOD  period frames
 *   XIAOYA_HAL_SYNTH=1              synthetic frames, no ALSA
 *                                   (offline ABI test only)
 * Reference pairing is by sample count against the mic clock;
 * a missing/late reference degrades to zeros (AEC sees no
 * echo reference) instead of blocking the mic path.
 */
#define _GNU_SOURCE
#include "mic_array_hal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <sys/ioctl.h>
#ifndef XIAOYA_HAL_NO_ALSA
#include <sound/asound.h>
#endif

#define MIC_CH 4
#define REF_CH 2

/* Own integer parser: toolchain headers redirect
 * strtol/atol to __isoc23_strtol (GLIBC_2.38), which the
 * speaker's older glibc does not provide. */
static long parse_long(const char *v)
{
    long sign = 1, n = 0;
    while (*v == ' ' || *v == '\t') v++;
    if (*v == '-') { sign = -1; v++; }
    else if (*v == '+') v++;
    while (*v >= '0' && *v <= '9') n = n * 10 + (*v++ - '0');
    return sign * n;
}

typedef struct {
    int mic_fd, ref_fd;
    int synth;
    long synth_pos;
    /* reference ring, interleaved stereo int32 */
    int32_t ref_ring[2 * MIC_ARRAY_RATE * REF_CH]; /* 2 s */
    long ref_head;      /* samples written (per channel) */
    long mic_pos;       /* samples delivered (per channel) */
    long ref_delay;     /* samples, see env doc above */
    long ref_zero;      /* zero-filled ref samples */
    long stat_next;     /* next mic_pos for stats log */
    double mic_sumsq, ref_sumsq; /* since last stats log */
    FILE *dump;         /* XIAOYA_HAL_DUMP: raw 8ch frames */
    long dump_left;     /* frames left to dump */
    long lvl_n;
    int ref_started;
    /* leftover of the last generated 8ch frame, for read_frame
     * requests that are not a whole number of frames */
    int32_t frame_buf[MIC_ARRAY_FRAME_SAMPLES * MIC_ARRAY_CHANNELS];
    int frame_off;      /* bytes already served from frame_buf */
    int frame_avail;    /* bytes valid in frame_buf */
} shim_state_t;

/* ---------- ALSA PCM via kernel ioctl (no libasound) ------- */
#ifndef XIAOYA_HAL_NO_ALSA
/* hw_params setup mirrors xiaoya-frontend capture.c (proven on
 * this hardware): all masks/intervals start unconstrained,
 * rmask marks the constrained params, integer intervals.
 * Zeroed masks for unconstrained params make the kernel
 * reject HW_PARAMS with EINVAL (seen live 2026-12-11). */
static void mask_set(struct snd_pcm_hw_params *p, int param, unsigned bit)
{
    struct snd_mask *m = &p->masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m, 0, sizeof(*m));
    m->bits[bit >> 5] = 1u << (bit & 31);
    p->rmask |= 1u << param;
}
static void interval_set(struct snd_pcm_hw_params *p, int param,
                         unsigned lo, unsigned hi)
{
    struct snd_interval *iv =
        &p->intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
    iv->min = lo; iv->max = hi;
    iv->openmin = iv->openmax = iv->empty = 0;
    iv->integer = 1;
    p->rmask |= 1u << param;
}
static int pcm_open_raw(const char *path, int channels, unsigned period)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) { perror(path); return -1; }
    struct snd_pcm_hw_params p;
    memset(&p, 0, sizeof(p));
    for (int i = 0; i <= SNDRV_PCM_HW_PARAM_LAST_MASK -
             SNDRV_PCM_HW_PARAM_FIRST_MASK; i++)
        memset(&p.masks[i], 0xff, sizeof(p.masks[i]));
    for (int i = 0; i <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL -
             SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; i++) {
        p.intervals[i].min = 0;
        p.intervals[i].max = 0xffffffffu;
    }
    p.flags = SNDRV_PCM_HW_PARAMS_NORESAMPLE;
    mask_set(&p, SNDRV_PCM_HW_PARAM_ACCESS,
             SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    mask_set(&p, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S32_LE);
    mask_set(&p, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    interval_set(&p, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 32, 32);
    interval_set(&p, SNDRV_PCM_HW_PARAM_FRAME_BITS,
                 32 * channels, 32 * channels);
    interval_set(&p, SNDRV_PCM_HW_PARAM_CHANNELS, channels, channels);
    interval_set(&p, SNDRV_PCM_HW_PARAM_RATE,
                 MIC_ARRAY_RATE, MIC_ARRAY_RATE);
    /* Exact 6000-frame period on both PCMs (125 ms at 48k):
     * capture.c measured mic/ref period sizes as load-bearing
     * for sample coherence on this TODDR/PDM hardware
     * (mic 2000@16k + ref 6000@48k; here both run 48k). */
    interval_set(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, period, period);
    interval_set(&p, SNDRV_PCM_HW_PARAM_PERIODS, 4, 16);
    interval_set(&p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, 60000, 65536);
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &p) < 0) {
        perror("SNDRV_PCM_IOCTL_HW_PARAMS"); close(fd); return -1;
    }
    struct snd_pcm_sw_params sw;
    memset(&sw, 0, sizeof(sw));
    unsigned buffer = p.intervals[SNDRV_PCM_HW_PARAM_BUFFER_SIZE -
        SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
    sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sw.period_step = 1;
    sw.avail_min = 480;
    sw.xfer_align = 1;
    sw.start_threshold = 1;
    sw.boundary = (snd_pcm_uframes_t)buffer * 65536;
    sw.stop_threshold = sw.boundary;
    sw.proto = SNDRV_PCM_VERSION;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) < 0 ||
        ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
        perror("PCM sw_params/prepare"); close(fd); return -1;
    }
    return fd;
}
static int pcm_start(int fd)
{
    return ioctl(fd, SNDRV_PCM_IOCTL_START);
}
static unsigned env_period(const char *name, unsigned dflt)
{
    const char *v = getenv(name);
    if (!v || !*v) return dflt;
    long n = parse_long(v);
    return n >= 480 && n <= 24000 ? (unsigned)n : dflt;
}
static int pcm_recover(int fd)
{
    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) return -1;
    return ioctl(fd, SNDRV_PCM_IOCTL_START);
}
#endif /* !XIAOYA_HAL_NO_ALSA */

/* Read exactly nbytes from mic fd (blocking via poll). */
static int read_exact(shim_state_t *st, int fd, void *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (char *)buf + got, n - got);
        if (r > 0) { got += (size_t)r; continue; }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd = { .fd = fd, .events = POLLIN };
            if (poll(&pfd, 1, 1000) <= 0) return -1;
            continue;
        }
#ifndef XIAOYA_HAL_NO_ALSA
        if (r < 0 && errno == EPIPE && pcm_recover(fd) == 0) continue;
#endif
        (void)st;
        return -1;
    }
    return 0;
}

/* Drain whatever reference is available into the ring. */
static void ref_drain(shim_state_t *st)
{
    if (st->ref_fd < 0) return;
    int32_t tmp[480 * REF_CH];
    for (;;) {
        ssize_t r = read(st->ref_fd, tmp, sizeof(tmp));
        if (r <= 0) {
#ifndef XIAOYA_HAL_NO_ALSA
            if (r < 0 && errno == EPIPE) pcm_recover(st->ref_fd);
#endif
            return;
        }
        long frames = r / (REF_CH * 4);
        for (long i = 0; i < frames; i++) {
            long slot = (st->ref_head + i) % (2 * MIC_ARRAY_RATE);
            st->ref_ring[slot * REF_CH] = tmp[i * REF_CH];
            st->ref_ring[slot * REF_CH + 1] = tmp[i * REF_CH + 1];
        }
        st->ref_head += frames;
        if (!st->ref_started) {
            /* Pair reference start to current mic position;
             * fixed offset tuning is a deployment parameter. */
            st->ref_started = 1;
        }
        if (r < (ssize_t)sizeof(tmp)) return;
    }
}

static int dev_get_frame_size(void *dev)
{
    return *(int *)((char *)dev + 132);
}
static int dev_stub_fail(void *dev) { (void)dev; return -1; }
static int dev_is_null(void *dev) { return dev == NULL ? -1 : 0; }

static int dev_start(void *dev)
{
    shim_state_t *st = DEV_SLOT(dev, 136);
    if (st->synth) return 0;
#ifdef XIAOYA_HAL_NO_ALSA
    return -1;
#else
    const char *mic = getenv("XIAOYA_MIC_DEV");
    const char *ref = getenv("XIAOYA_REF_DEV");
    const char *dl = getenv("XIAOYA_REF_DELAY_SAMPLES");
    st->ref_delay = dl ? parse_long(dl) : 0;
    if (st->ref_delay > MIC_ARRAY_RATE)
        st->ref_delay = MIC_ARRAY_RATE;
    if (st->ref_delay < -MIC_ARRAY_RATE)
        st->ref_delay = -MIC_ARRAY_RATE;
    st->mic_fd = pcm_open_raw(mic ? mic : "/dev/snd/pcmC0D3c",
                              MIC_CH,
                              env_period("XIAOYA_MIC_PERIOD", 6000));
    if (st->mic_fd < 0) return -1;
    st->ref_fd = pcm_open_raw(ref ? ref : "/dev/snd/pcmC0D4c",
                              REF_CH,
                              env_period("XIAOYA_REF_PERIOD", 6000));
    if (st->ref_fd < 0)
        fprintf(stderr, "mic_array shim: no reference PCM, "
                        "ch6-7 will be zero\n");
    /* Stock HAL is one synchronous 8ch stream; mainline has
     * two PCMs. PREPARE both first (pcm_open_raw), then START
     * back-to-back so sample 0 of each stream is as close in
     * time as the hardware allows; residual fixed offset is
     * trimmed with XIAOYA_REF_DELAY_SAMPLES. */
    if (pcm_start(st->mic_fd) < 0) { perror("mic START"); return -1; }
    if (st->ref_fd >= 0 && pcm_start(st->ref_fd) < 0) {
        perror("ref START");
        close(st->ref_fd); st->ref_fd = -1;
    }
    const char *dp = getenv("XIAOYA_HAL_DUMP");
    if (dp && *dp && !st->dump) {
        st->dump = fopen(dp, "wb");
        st->dump_left = 30 * MIC_ARRAY_RATE;
    }
    fprintf(stderr, "mic_array shim: started ref_delay=%ld "
                    "samples (%.1f ms)\n", st->ref_delay,
            st->ref_delay * 1000.0 / MIC_ARRAY_RATE);
    return 0;
#endif
}

static int dev_stop(void *dev)
{
    shim_state_t *st = DEV_SLOT(dev, 136);
    if (st->mic_fd >= 0) close(st->mic_fd);
    if (st->ref_fd >= 0) close(st->ref_fd);
    st->mic_fd = st->ref_fd = -1;
    return 0;
}

static int dev_close(void *dev)
{
    dev_stop(dev);
    free(DEV_SLOT(dev, 136));
    free(DEV_SLOT(dev, DEV_BUFFER_OFF));
    free(dev);
    return 0;
}

/* Stock semantics (HAL 0x12bc, TUREN-BACKPORT-SHIM.md 2.3):
 * block until buf holds exactly `bytes` bytes, return 0 on
 * success, -1 on error. Any len is served by splicing whole
 * 15360-byte frames through a leftover buffer. Returning a
 * frame count instead of 0 makes DataProviderMic abort with
 * "Read stream failed: <count>" (seen live 2026-12-11). */
static int gen_frame(shim_state_t *st, void *dev)
{
    int32_t mic[MIC_ARRAY_FRAME_SAMPLES * MIC_CH];
    if (st->synth) {
        for (int i = 0; i < MIC_ARRAY_FRAME_SAMPLES; i++)
            for (int c = 0; c < MIC_CH; c++)
                mic[i * MIC_CH + c] =
                    (int32_t)(st->synth_pos + i) * 1000 + c;
        st->synth_pos += MIC_ARRAY_FRAME_SAMPLES;
    } else {
        if (st->mic_fd < 0 && dev_start(dev) < 0) return -1;
        ref_drain(st);
        if (read_exact(st, st->mic_fd, mic, sizeof(mic)) < 0)
            return -1;
        ref_drain(st);
    }
    for (int i = 0; i < MIC_ARRAY_FRAME_SAMPLES; i++) {
        int32_t *o = st->frame_buf + i * MIC_ARRAY_CHANNELS;
        if (!st->synth) {
            double m = mic[i * MIC_CH] / 2147483648.0;
            st->mic_sumsq += m * m;
            st->lvl_n++;
        }
        o[0] = mic[i * MIC_CH + 0];
        o[1] = mic[i * MIC_CH + 1];
        o[2] = mic[i * MIC_CH + 2];
        o[3] = mic[i * MIC_CH + 3];
        o[4] = 0;
        o[5] = 0;
        if (st->synth) {
            o[6] = 600000 + i;
            o[7] = 700000 + i;
        } else if (st->ref_started &&
                   st->mic_pos + i - st->ref_delay >= 0 &&
                   st->mic_pos + i - st->ref_delay < st->ref_head &&
                   st->ref_head -
                       (st->mic_pos + i - st->ref_delay) <
                       2 * MIC_ARRAY_RATE) {
            long slot = (st->mic_pos + i - st->ref_delay) %
                        (2 * MIC_ARRAY_RATE);
            o[6] = st->ref_ring[slot * REF_CH];
            o[7] = st->ref_ring[slot * REF_CH + 1];
            double r = o[6] / 2147483648.0;
            st->ref_sumsq += r * r;
        } else {
            o[6] = o[7] = 0;
            st->ref_zero++;
        }
    }
    if (st->dump && st->dump_left > 0) {
        fwrite(st->frame_buf, 4,
               MIC_ARRAY_FRAME_SAMPLES * MIC_ARRAY_CHANNELS,
               st->dump);
        st->dump_left -= MIC_ARRAY_FRAME_SAMPLES;
        if (st->dump_left <= 0) { fclose(st->dump); st->dump = NULL; }
    }
    st->mic_pos += MIC_ARRAY_FRAME_SAMPLES;
    if (!st->synth && st->mic_pos >= st->stat_next) {
        st->stat_next = st->mic_pos + 5 * MIC_ARRAY_RATE;
        double mr = st->lvl_n ? sqrt(st->mic_sumsq / st->lvl_n) : 0;
        double rr = st->lvl_n ? sqrt(st->ref_sumsq / st->lvl_n) : 0;
        fprintf(stderr, "mic_array shim: mic=%ld ref=%ld "
                        "ref-mic=%ld zero=%ld delay=%ld "
                        "mic_rms=%.2fdBFS ref_rms=%.2fdBFS\n",
                st->mic_pos, st->ref_head,
                st->ref_head - st->mic_pos, st->ref_zero,
                st->ref_delay,
                mr > 0 ? 20 * log10(mr) : -99.0,
                rr > 0 ? 20 * log10(rr) : -99.0);
        st->mic_sumsq = st->ref_sumsq = 0;
        st->lvl_n = 0;
    }
    st->frame_off = 0;
    st->frame_avail = MIC_ARRAY_FRAME_BYTES;
    return 0;
}

static int dev_read_frame(void *dev, void *buf, int bytes)
{
    shim_state_t *st = DEV_SLOT(dev, 136);
    if (!buf || bytes <= 0) return -1;
    char *out = buf;
    int done = 0;
    while (done < bytes) {
        if (st->frame_off >= st->frame_avail) {
            if (gen_frame(st, dev) < 0) return -1;
        }
        int chunk = st->frame_avail - st->frame_off;
        if (chunk > bytes - done) chunk = bytes - done;
        memcpy(out + done, (char *)st->frame_buf + st->frame_off,
               chunk);
        st->frame_off += chunk;
        done += chunk;
    }
    return 0;
}

static int mic_array_open(const hw_module_t *module, const char *id,
                          hw_device_t **device)
{
    (void)id;
    char *dev = calloc(1, DEV_SIZE);
    shim_state_t *st = calloc(1, sizeof(*st));
    if (!dev || !st) { free(dev); free(st); return -1; }
    st->mic_fd = st->ref_fd = -1;
    const char *synth = getenv("XIAOYA_HAL_SYNTH");
    st->synth = synth && synth[0] == '1';
    *(uint32_t *)(dev + 0) = HW_MODULE_TAG;
    *(uint32_t *)(dev + 4) = 0;                 /* version */
    *(const hw_module_t **)(dev + 8) = module;
    DEV_SLOT(dev, DEV_CLOSE_OFF) = (void *)dev_close;
    *(int *)(dev + 120) = MIC_ARRAY_CHANNELS;
    *(int *)(dev + 124) = MIC_ARRAY_RATE;
    *(int *)(dev + 128) = 32;                   /* bits */
    *(int *)(dev + 132) = MIC_ARRAY_FRAME_BYTES;
    DEV_SLOT(dev, 136) = st;
    DEV_SLOT(dev, DEV_FRAME_SIZE_OFF) = (void *)dev_get_frame_size;
    DEV_SLOT(dev, DEV_START_OFF) = (void *)dev_start;
    DEV_SLOT(dev, DEV_STOP_OFF) = (void *)dev_stop;
    DEV_SLOT(dev, DEV_STUB1_OFF) = (void *)dev_stub_fail;
    DEV_SLOT(dev, DEV_STUB2_OFF) = (void *)dev_stub_fail;
    DEV_SLOT(dev, DEV_READ_FRAME_OFF) = (void *)dev_read_frame;
    DEV_SLOT(dev, DEV_RET_NEG1_OFF) = (void *)dev_stub_fail;
    DEV_SLOT(dev, DEV_IS_NULL_OFF) = (void *)dev_is_null;
    *(int *)(dev + DEV_LEFTOVER_OFF) = 0;
    DEV_SLOT(dev, DEV_BUFFER_OFF) = malloc(MIC_ARRAY_FRAME_BYTES);
    *device = (hw_device_t *)dev;
    return 0;
}

static const hw_module_methods_t mic_array_methods = {
    .open = mic_array_open,
};
static const hw_module_t mic_array_module = {
    .tag = HW_MODULE_TAG,
    .module_api_version = 1,
    .hal_api_version = 0,
    .id = "mic_array",
    .name = "mic_array",
    .author = "xiaoya backport shim",
    .methods = &mic_array_methods,
};

int hw_get_module(const char *id, const hw_module_t **module)
{
    if (!id || !module) return -1;
    if (strcmp(id, "mic_array") != 0) return -1;
    *module = &mic_array_module;
    return 0;
}
int hw_get_module_by_class(const char *class_id, const char *inst,
                           const hw_module_t **module)
{
    (void)inst;
    return hw_get_module(class_id, module);
}
