/* mic-vad: resident PDM capture + energy VAD + LED ring demo.
 *
 * Capture: ALSA PCM kernel ioctl directly on /dev/snd/pcmC0D3c
 * (hw:0,3, TODDR_A <- PDM, 4ch S32_LE 16kHz). No libasound, so the
 * binary is fully static and does not depend on the vendor glibc
 * 2.23 userland. --stdin reads raw S32_LE 4ch 16k from stdin
 * instead (e.g. arecord -t raw pipe, or offline tests).
 *
 * VAD: 20 ms frames, per-channel DC-blocking high-pass (~50 Hz),
 * RMS in dBFS averaged over the 4 mics. First 0.5 s discarded
 * (PDM filter settling), next 1.0 s calibrates the noise floor.
 * The LED ring couples into the PDM mics (measured +11.5 dB floor
 * rise at brightness 160, 36ch), so calibration then lights the
 * ring at speech brightness for 0.5 s and measures that offset;
 * the speech-end threshold is raised by it, otherwise the LED
 * would keep its own VAD triggered forever.
 * Afterwards the floor adapts slowly while idle; threshold =
 * clamp(floor + margin, -64, -26) dBFS. Onset needs 3 consecutive
 * frames above threshold, offset needs hangover below
 * threshold-hysteresis. LED ring (36 mono channels) is written
 * only on state changes: speech -> --led-bright, idle ->
 * --idle-bright, exit -> --restore-bright.
 *
 * Logs (stdout, line buffered): START/CALIBRATED/SPEECH_START/
 * SPEECH_END/STATS/XRUN/STOP with monotonic t= seconds.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <dirent.h>
#include <limits.h>
#include <sys/ioctl.h>
#include <sound/asound.h>

#define RATE        16000
#define CHANNELS    4
#define FRAME       320              /* 20 ms */
#define SETTLE_FRAMES 25             /* 0.5 s */
#define CAL_FRAMES    50             /* 1.0 s */
#define ONSET_FRAMES  3              /* 60 ms */

static volatile sig_atomic_t stop_flag;
static void on_sig(int s) { (void)s; stop_flag = 1; }

static double t0_mono;
static double now_mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}
static void logf_(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    printf("t=%.2f ", now_mono() - t0_mono);
    vprintf(fmt, ap);
    putchar('\n');
    fflush(stdout);
    va_end(ap);
}

/* ---------- LED ring ---------- */
#define MAX_LEDS 40
static int led_fds[MAX_LEDS];
static int led_count;
static int led_open_all(void)
{
    DIR *d = opendir("/sys/class/leds");
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && led_count < MAX_LEDS) {
        if (strncmp(e->d_name, "ring:pos", 8) != 0) continue;
        char path[PATH_MAX];
        snprintf(path, sizeof path, "/sys/class/leds/%s/brightness", e->d_name);
        int fd = open(path, O_WRONLY);
        if (fd >= 0) led_fds[led_count++] = fd;
    }
    closedir(d);
    return led_count;
}
static void led_set_all(int v)
{
    char buf[8];
    int n = snprintf(buf, sizeof buf, "%d\n", v);
    for (int i = 0; i < led_count; i++) {
        if (lseek(led_fds[i], 0, SEEK_SET) < 0) continue;
        ssize_t w = write(led_fds[i], buf, n);
        (void)w;
    }
}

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

static int pcm_open(const char *dev, unsigned *period_out, unsigned *buffer_out)
{
    int fd = open(dev, O_RDONLY);
    if (fd < 0) { perror("open pcm"); return -1; }

    struct snd_pcm_hw_params p;
    memset(&p, 0, sizeof p);
    /* snd_pcm_hw_params_any equivalent: all masks/interval ranges */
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
    interval_set(&p, SNDRV_PCM_HW_PARAM_FRAME_BITS, 32 * CHANNELS, 32 * CHANNELS);
    interval_set(&p, SNDRV_PCM_HW_PARAM_CHANNELS, CHANNELS, CHANNELS);
    interval_set(&p, SNDRV_PCM_HW_PARAM_RATE, RATE, RATE);
    interval_set(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 256, 4096);
    interval_set(&p, SNDRV_PCM_HW_PARAM_PERIODS, 4, 16);
    interval_set(&p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, 4096, 65536);

    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &p) < 0) {
        perror("SNDRV_PCM_IOCTL_HW_PARAMS");
        close(fd); return -1;
    }
    unsigned period = p.intervals[SNDRV_PCM_HW_PARAM_PERIOD_SIZE -
                                  SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
    unsigned buffer = p.intervals[SNDRV_PCM_HW_PARAM_BUFFER_SIZE -
                                  SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
    unsigned rate   = p.intervals[SNDRV_PCM_HW_PARAM_RATE -
                                  SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
    logf_("PCM hw_params ok rate=%u period=%u buffer=%u msbits=%u",
          rate, period, buffer, p.msbits);
    if (period_out) *period_out = period;
    if (buffer_out) *buffer_out = buffer;

    struct snd_pcm_sw_params sw;
    memset(&sw, 0, sizeof sw);
    sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sw.period_step = 1;
    sw.avail_min = FRAME;
    sw.xfer_align = 1;
    sw.start_threshold = 1;
    sw.boundary = (snd_pcm_uframes_t)buffer * 65536;
    sw.stop_threshold = sw.boundary;
    sw.proto = SNDRV_PCM_VERSION;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) < 0) {
        perror("SNDRV_PCM_IOCTL_SW_PARAMS");
        close(fd); return -1;
    }
    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
        perror("SNDRV_PCM_IOCTL_PREPARE");
        close(fd); return -1;
    }
    if (ioctl(fd, SNDRV_PCM_IOCTL_START) < 0) {
        perror("SNDRV_PCM_IOCTL_START");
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

/* Read exactly one frame (FRAME*CHANNELS int32). Returns 0 ok,
 * 1 = xrun (caller recovers), -1 = fatal/EOF. */
static int read_frame(int fd, int32_t *buf)
{
    size_t want = FRAME * CHANNELS * sizeof(int32_t);
    size_t got = 0;
    while (got < want) {
        ssize_t r = read(fd, (char *)buf + got, want - got);
        if (r < 0) {
            if (errno == EINTR) { if (stop_flag) return -1; continue; }
            if (errno == EPIPE) return 1;
            perror("read pcm");
            return -1;
        }
        if (r == 0) return -1;       /* EOF (stdin mode) */
        got += (size_t)r;
    }
    return 0;
}

static double clampd(double v, double lo, double hi)
{ return v < lo ? lo : (v > hi ? hi : v); }

int main(int argc, char **argv)
{
    const char *dev = "/dev/snd/pcmC0D3c";
    int use_stdin = 0, use_led = 1;
    int led_bright = 160, idle_bright = 0, restore_bright = 12;
    double margin_db = 12.0, hyst_db = 4.0;
    int hangover_frames = 25;        /* 500 ms */
    double stats_sec = 10.0, duration = 0;   /* 0 = forever */

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--stdin")) use_stdin = 1;
        else if (!strcmp(argv[i], "--no-led")) use_led = 0;
        else if (!strcmp(argv[i], "--device") && i + 1 < argc) dev = argv[++i];
        else if (!strcmp(argv[i], "--led-bright") && i + 1 < argc) led_bright = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--idle-bright") && i + 1 < argc) idle_bright = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--restore-bright") && i + 1 < argc) restore_bright = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--margin-db") && i + 1 < argc) margin_db = atof(argv[++i]);
        else if (!strcmp(argv[i], "--hangover-ms") && i + 1 < argc) hangover_frames = atoi(argv[++i]) / 20;
        else if (!strcmp(argv[i], "--stats-sec") && i + 1 < argc) stats_sec = atof(argv[++i]);
        else if (!strcmp(argv[i], "--duration") && i + 1 < argc) duration = atof(argv[++i]);
        else {
            fprintf(stderr,
              "usage: mic-vad [--device /dev/snd/pcmC0D3c] [--stdin] [--no-led]\n"
              "  [--led-bright N] [--idle-bright N] [--restore-bright N]\n"
              "  [--margin-db F] [--hangover-ms N] [--stats-sec F] [--duration SEC]\n");
            return 2;
        }
    }
    if (hangover_frames < 1) hangover_frames = 1;

    setvbuf(stdout, NULL, _IOLBF, 0);
    t0_mono = now_mono();
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    if (use_led) {
        int n = led_open_all();
        logf_("LED channels opened=%d speech=%d idle=%d restore=%d",
              n, led_bright, idle_bright, restore_bright);
        if (n <= 0) use_led = 0;
    }

    int fd = use_stdin ? STDIN_FILENO : pcm_open(dev, NULL, NULL);
    if (fd < 0) return 1;
    logf_("START source=%s rate=%d ch=%d frame=20ms margin=%.1fdB hangover=%dms",
          use_stdin ? "stdin" : dev, RATE, CHANNELS, margin_db,
          hangover_frames * 20);
    if (use_led) led_set_all(idle_bright);

    static int32_t buf[FRAME * CHANNELS];
    float hp_x[CHANNELS] = {0}, hp_y[CHANNELS] = {0};
    const float hp_a = 0.98f;        /* ~50 Hz DC block at 16 kHz */

    enum { SETTLE, CAL, CAL_LED, RUN } phase = SETTLE;
    int phase_frames = 0;
    double floor_db = -60.0, floor_led_db = -60.0, led_offset_db = 0.0;
    int in_speech = 0, onset = 0, below = 0;
    double speech_start_t = 0;
    long frames = 0, events = 0, xruns = 0;
    double win_max_db = -120, last_db = -120, last_peak_db = -120;
    double next_stats = now_mono() + stats_sec;

    while (!stop_flag) {
        if (duration > 0 && now_mono() - t0_mono >= duration) break;
        int r = read_frame(fd, buf);
        if (r == 1) {                /* xrun */
            xruns++;
            logf_("XRUN count=%ld recovering", xruns);
            if (use_stdin || pcm_recover(fd) < 0) break;
            phase = SETTLE; phase_frames = 0;
            if (in_speech) { in_speech = 0; if (use_led) led_set_all(idle_bright); }
            memset(hp_x, 0, sizeof hp_x); memset(hp_y, 0, sizeof hp_y);
            continue;
        }
        if (r < 0) break;
        frames++;

        double sumsq = 0, peak = 0;
        for (int i = 0; i < FRAME; i++) {
            for (int c = 0; c < CHANNELS; c++) {
                float x = buf[i * CHANNELS + c] / 2147483648.0f;
                float y = x - hp_x[c] + hp_a * hp_y[c];
                hp_x[c] = x; hp_y[c] = y;
                sumsq += (double)y * y;
                double a = fabs((double)y);
                if (a > peak) peak = a;
            }
        }
        double mean_sq = sumsq / (FRAME * CHANNELS);
        double rms_db = mean_sq > 0 ? 10.0 * log10(mean_sq) : -120.0;
        double peak_db = peak > 0 ? 20.0 * log10(peak) : -120.0;
        last_db = rms_db; last_peak_db = peak_db;
        if (rms_db > win_max_db) win_max_db = rms_db;

        if (phase == SETTLE) {
            if (++phase_frames >= SETTLE_FRAMES) {
                phase = CAL; phase_frames = 0;
                logf_("SETTLED discarding done, calibrating floor 1.0s");
            }
            continue;
        }
        if (phase == CAL) {
            if (phase_frames == 0) floor_db = rms_db;
            else floor_db += (rms_db < floor_db ? 0.2 : 0.01) * (rms_db - floor_db);
            if (++phase_frames >= CAL_FRAMES) {
                if (use_led) {
                    phase = CAL_LED; phase_frames = 0;
                    led_set_all(led_bright);
                    logf_("CAL_LED measuring LED-on floor 0.5s at brightness %d",
                          led_bright);
                } else {
                    phase = RUN; win_max_db = -120;
                    double thr = clampd(floor_db + margin_db, -64.0, -26.0);
                    logf_("CALIBRATED floor=%.1fdBFS thr=%.1fdBFS led_offset=0.0dB",
                          floor_db, thr);
                }
            }
            continue;
        }
        if (phase == CAL_LED) {
            /* skip first 5 frames (100 ms) of LED turn-on transient */
            if (phase_frames >= 5) {
                if (phase_frames == 5) floor_led_db = rms_db;
                else floor_led_db += (rms_db < floor_led_db ? 0.25 : 0.02) *
                                     (rms_db - floor_led_db);
            }
            if (++phase_frames >= 25) {
                led_set_all(idle_bright);
                led_offset_db = clampd(floor_led_db - floor_db, 0.0, 16.0);
                phase = RUN; win_max_db = -120;
                double thr = clampd(floor_db + margin_db, -64.0, -26.0);
                logf_("CALIBRATED floor=%.1fdBFS floor_led=%.1fdBFS led_offset=%.1fdB thr=%.1fdBFS end_thr=%.1fdBFS",
                      floor_db, floor_led_db, led_offset_db, thr,
                      thr - hyst_db + led_offset_db);
            }
            continue;
        }

        double thr = clampd(floor_db + margin_db, -64.0, -26.0);
        if (!in_speech) {
            if (rms_db > thr) {
                if (++onset >= ONSET_FRAMES) {
                    in_speech = 1; below = 0; events++;
                    speech_start_t = now_mono() - t0_mono;
                    if (use_led) led_set_all(led_bright);
                    logf_("SPEECH_START #%ld rms=%.1f peak=%.1f floor=%.1f thr=%.1f dBFS",
                          events, rms_db, peak_db, floor_db, thr);
                }
            } else {
                onset = 0;
                /* adapt floor only while idle and below threshold:
                 * fast down, slow up so speech tails do not lift it */
                double alpha = rms_db < floor_db ? 0.05 : 0.005;
                floor_db += alpha * (rms_db - floor_db);
            }
        } else {
            if (rms_db < thr - hyst_db + led_offset_db) {
                if (++below >= hangover_frames) {
                    in_speech = 0; onset = 0;
                    if (use_led) led_set_all(idle_bright);
                    logf_("SPEECH_END #%ld dur=%.2fs rms=%.1f floor=%.1f thr=%.1f dBFS",
                          events, (now_mono() - t0_mono) - speech_start_t,
                          rms_db, floor_db, thr);
                }
            } else below = 0;
            /* Very long continuous "speech" is probably a raised
             * noise floor (TV/fan): creep floor up so it can end. */
            if (in_speech && (now_mono() - t0_mono) - speech_start_t > 20.0)
                floor_db += 0.001 * ((rms_db - margin_db) - floor_db);
        }

        if (stats_sec > 0 && now_mono() >= next_stats) {
            next_stats = now_mono() + stats_sec;
            logf_("STATS state=%s rms=%.1f win_max=%.1f peak=%.1f floor=%.1f thr=%.1f events=%ld xruns=%ld frames=%ld",
                  in_speech ? "speech" : "idle", last_db, win_max_db,
                  last_peak_db, floor_db,
                  clampd(floor_db + margin_db, -64.0, -26.0),
                  events, xruns, frames);
            win_max_db = -120;
        }
    }

    if (use_led) led_set_all(restore_bright);
    logf_("STOP frames=%ld events=%ld xruns=%ld floor=%.1fdBFS led_restored=%d",
          frames, events, xruns, floor_db, restore_bright);
    if (!use_stdin && fd >= 0) close(fd);
    return 0;
}
