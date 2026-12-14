/* frontend.c - orchestration loop only.
 *
 * Stage order (stock-shaped): capture (4.5x + HP + notch)
 * -> reference pairing -> aec_mc (per-mic multi-channel
 * AEC + per-mic preprocess) -> beam_freq 8 outputs ->
 * selector mono (BfOut/ASR/VAD/gain history only) + wake
 * (eight mode: 8 parallel mww lanes on the beam outputs,
 * stock CTC-line topology; single/mean: one lane on the
 * mono) -> gain (one-shot wake normalisation, frozen
 * between wakes; gain.h) -> ipc audio -> vad -> LED/stats.
 * Playback freezes and adapts nothing in the DSP chain:
 * steering/selection may move while playing because AEC
 * input is per-mic (8.5), and the BfOut gain only ever
 * changes at a wake-success instant. */
#define _GNU_SOURCE
#include "frontend.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#include "aec_mc.h"
#include "aec_webrtc.h"
#include "beam_freq.h"
#include "capture.h"
#include "fe_common.h"
#include "gain.h"
#include "ipc.h"
#include "selector.h"
#include "vad.h"
#include "wake.h"

static volatile sig_atomic_t stop_flag;
static void on_sig(int s) { (void)s; stop_flag = 1; }

/* ---------- LED ring ---------- */
#define MAX_LEDS 40
typedef struct {
    int fds[MAX_LEDS];
    int count, cur;
} led_t;

static int led_open_all(led_t *led)
{
    DIR *d = opendir("/sys/class/leds");
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && led->count < MAX_LEDS) {
        if (strncmp(e->d_name, "ring:pos", 8) != 0) continue;
        char path[PATH_MAX];
        snprintf(path, sizeof path, "/sys/class/leds/%s/brightness", e->d_name);
        int fd = open(path, O_WRONLY | O_CLOEXEC);
        if (fd >= 0) led->fds[led->count++] = fd;
    }
    closedir(d);
    return led->count;
}
static void led_set_all(led_t *led, int v)
{
    if (v == led->cur) return;
    led->cur = v;
    char buf[8];
    int n = snprintf(buf, sizeof buf, "%d\n", v);
    for (int i = 0; i < led->count; i++) {
        if (lseek(led->fds[i], 0, SEEK_SET) < 0) continue;
        ssize_t w = write(led->fds[i], buf, n);
        (void)w;
    }
}
static void led_set_cb(void *ctx, int v) { led_set_all(ctx, v); }

static void beep_async(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, 1);
            dup2(devnull, 2);
            if (devnull > 2) close(devnull);
        }
        execl("/usr/bin/aplay", "aplay", "-q", "-D", "hw:0,2",
              "/usr/local/share/wake-beep.wav", (char *)NULL);
        _exit(127);
    }
}

/* far-field sample capture: presence of /run/xiaoya-capture.label
 * (content = label, [A-Za-z0-9_-]) records raw 4ch + cleaned
 * mono (pre-gain) s16le to /tmp/capture-<label>.{4ch,mono}.s16
 * until the flag file is removed. Local only, never uploaded. */
typedef struct {
    FILE *cap4_fp, *capm_fp;
    char label[64];
    long frames;
    double gain_start;
} sample_capture_t;

static void sample_capture_poll(sample_capture_t *sc, double gain_db)
{
    FILE *f = fopen("/run/xiaoya-capture.label", "r");
    if (f && !sc->cap4_fp) {
        char buf[64] = {0};
        if (fgets(buf, sizeof buf, f)) {
            int j = 0;
            for (int i = 0; buf[i] && j < 63; i++)
                if ((buf[i]>='a'&&buf[i]<='z')||(buf[i]>='A'&&buf[i]<='Z')||
                    (buf[i]>='0'&&buf[i]<='9')||buf[i]==95||buf[i]==45)
                    sc->label[j++] = buf[i];
            sc->label[j] = 0;
        }
        if (sc->label[0]) {
            char p[128];
            snprintf(p, sizeof p, "/tmp/capture-%s.4ch.s16", sc->label);
            sc->cap4_fp = fopen(p, "wb");
            snprintf(p, sizeof p, "/tmp/capture-%s.mono.s16", sc->label);
            sc->capm_fp = fopen(p, "wb");
            sc->frames = 0; sc->gain_start = gain_db;
            fe_log("CAPTURE_START label=%s", sc->label);
        }
    }
    if (f) fclose(f);
    if (!f && sc->cap4_fp) {
        fclose(sc->cap4_fp); sc->cap4_fp = NULL;
        if (sc->capm_fp) { fclose(sc->capm_fp); sc->capm_fp = NULL; }
        char p[128];
        snprintf(p, sizeof p, "/tmp/capture-%s.meta", sc->label);
        FILE *m = fopen(p, "w");
        if (m) { fprintf(m, "label=%s frames=%ld rate=%d ch=4 mono=beam+notch+ns/aec-clean pre-gain gain_start=%.1f gain_end=%.1f\n",
                         sc->label, sc->frames, RATE, sc->gain_start, gain_db); fclose(m); }
        fe_log("CAPTURE_STOP label=%s frames=%ld", sc->label, sc->frames);
        sc->label[0] = 0;
    }
}


/* ---- stage debug dump: /run/xiaoya-debug.label (content=label)
 * records every stage while flag exists, local only:
 * /tmp/debug-<label>.{raw4,cond4,aec4,beam8,mono}.s16 (16k s16le
 * interleaved) + .csv per 20ms frame: stage rms/peak dBFS,
 * HF proxy (diff-rms/rms), sel/dir/weights, lane probs.
 * Purpose: user shouts wake word, find which stage kills it. */
typedef struct { FILE *raw,*cond,*aec,*beam,*mono,*csv; char label[64]; long frames; } debug_dump_t;
static void dbg_write(FILE*f,const float*x,int n,int ch,int stride){
 if(!f)return; static int16_t b[FRAME*8];
 for(int i=0;i<n;i++)for(int c=0;c<ch;c++){double v=x[i*stride+c]*32767.0;b[i*ch+c]=(int16_t)(v>32767?32767:v<-32768?-32768:v);}
 fwrite(b,2,n*ch,f);}
static void dbg_stats(const float*x,int n,int stride,double*rms,double*peak,double*hf){
 double ss=0,ds=0,pk=0,prev=0;for(int i=0;i<n;i++){double v=x[i*stride];ss+=v*v;if(i)ds+=(v-prev)*(v-prev);prev=v;double a=fabs(v);if(a>pk)pk=a;}
 double r=sqrt(ss/n);*rms=r>0?20*log10(r):-120;*peak=pk>0?20*log10(pk):-120;*hf=r>0?sqrt(ds/n)/r:0;}
static void debug_poll(debug_dump_t*d){
 FILE*f=fopen("/run/xiaoya-debug.label","r");
 if(f&&!d->csv){char buf[64]={0};int j=0;
  if(fgets(buf,sizeof buf,f))for(int i=0;buf[i]&&j<63;i++){char c=buf[i];if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c==95||c==45)d->label[j++]=c;}
  d->label[j]=0;
  if(d->label[0]){char path[160];const char*names[6]={"raw4","cond4","aec4","beam8","mono","csv"};FILE**fps[6]={&d->raw,&d->cond,&d->aec,&d->beam,&d->mono,&d->csv};
   for(int k=0;k<6;k++){snprintf(path,sizeof path,"/tmp/debug-%s.%s%s",d->label,names[k],k==5?"":".s16");*fps[k]=fopen(path,"wb");}
   if(d->csv)fprintf(d->csv,"t,raw_rms,raw_pk,raw_hf,cond_rms,cond_hf,aec_rms,aec_hf,beam_rms_max,beam_hf_sel,mono_rms,mono_pk,mono_hf,sel,dir,steer,w0,w1,w2,w3,w4,w5,w6,w7,p0,p1,p2,p3,p4,p5,p6,p7,ref_rms,gain_db\n");
   d->frames=0;fe_log("DEBUG_START label=%s",d->label);}}
 if(f)fclose(f);
 if(!f&&d->csv){FILE**fps[6]={&d->raw,&d->cond,&d->aec,&d->beam,&d->mono,&d->csv};
  for(int k=0;k<6;k++){if(*fps[k])fclose(*fps[k]);*fps[k]=NULL;}
  fe_log("DEBUG_STOP label=%s frames=%ld",d->label,d->frames);d->label[0]=0;}}

static int sherpa_ipc_cb(void *ctx, int want, int *ok)
{
    return wake_set_sherpa_confirm(ctx, want, ok);
}

/* Module state: static, as the old globals were. */
static capture_t cap;
static aec_mc_t aec;
static beam_t beam;
static selector_t selector;
/* Beam lock: lane that triggered the wake; while a Gemini
 * session runs, IPC audio is that beam directly (not the
 * selector mono, which may rank a TV/interferer direction
 * higher mid-session). -1 = no lock (selector mono). Set
 * in fire_wake / manual session entry, cleared when the
 * session ends. */
static int active_beam = -1;
static vad_t vad;
static gain_t gain;
static wake_t wake;
static ipc_t ipc;

/* Gain measurement snapshot, taken at the decision
 * instant that owns the wake phrase: the mww trigger for
 * direct/confirm wakes, the submit instant for sherpa
 * segment wakes (the ring that job judges). seg_peak is
 * the trailing GAIN_SEGMENT_MS segment peak (gain.h,
 * stock-shaped); ring_peak is the full 2 s ring peak at
 * the same instant, kept for dual-computation logging.
 * Measuring at trigger/submit, not at fire, keeps
 * post-phrase sound and confirm decode latency out. */
typedef struct {
    int valid;
    double seg_peak, ring_peak;
    double seg_active_rms, ring_active_rms;
    double floor_fs;
} gain_snap_t;

static gain_snap_t gain_snapshot(void)
{
    gain_snap_t s;
    s.valid = 1;
    double floor_fs = (vad.phase == VAD_RUN)
        ? pow(10.0, (vad.floor_db - gain.gain_db) / 20.0)
        : 0.0;
    s.floor_fs = floor_fs;
    s.seg_peak = wake_ring_peak_window(
        &wake, (long)GAIN_SEGMENT_MS * RATE / 1000);
    s.ring_peak = wake_ring_peak(&wake);
    s.seg_active_rms = wake_ring_active_rms_window(
        &wake, (long)GAIN_SEGMENT_MS * RATE / 1000, floor_fs);
    s.ring_active_rms = wake_ring_active_rms_window(
        &wake, RING_SAMPLES, floor_fs);
    return s;
}

/* Snapshot belonging to the sherpa job in flight (single
 * job slot; epoch ties result to its snapshot). */
static gain_snap_t sherpa_snap;
static long sherpa_snap_epoch;

static double peak_db_of(double peak)
{
    return peak > 0 ? 20.0 * log10(peak) : -120.0;
}

/* Wake-success instant: one-shot 0.4 FS normalisation
 * (gain.h), frozen until the next wake. The VAD floor
 * lives on the BfOut scale, so it shifts by the same
 * delta; the new gain applies to IPC audio from the next
 * frame (this frame already went out at the old gain,
 * and wake preroll is discarded ai-side).
 *
 * Applied peak: the trigger segment snapshot for mww
 * wakes; for sherpa segment wakes the submit-time ring
 * peak (no trigger anchors the phrase inside the judged
 * ring, but the measurement still freezes at submit).
 * WAKE_GAIN_SEGMENT=0 restores the legacy fire-time 2 s
 * ring peak for dual-run comparison / rollback; both
 * peaks and both would-be gains are always logged. */
static void apply_wake_gain(const frontend_config_t *cfg,
                            const char *source,
                            const gain_snap_t *snap,
                            int use_segment)
{
    double ring_now = wake_ring_peak(&wake);
    double floor_now = (vad.phase == VAD_RUN)
        ? pow(10.0, (vad.floor_db - gain.gain_db) / 20.0)
        : 0.0;
    double peak, active_rms, floor_fs;
    const char *peak_src;
    if (!cfg->gain_segment_peak) {
        peak = ring_now;
        floor_fs = floor_now;
        active_rms = wake_ring_active_rms_window(
            &wake, RING_SAMPLES, floor_fs);
        peak_src = "ring-fire";
    } else if (use_segment && snap && snap->valid) {
        peak = snap->seg_peak;
        active_rms = snap->seg_active_rms;
        floor_fs = snap->floor_fs;
        peak_src = "segment";
    } else if (snap && snap->valid) {
        peak = snap->ring_peak;
        active_rms = snap->ring_active_rms;
        floor_fs = snap->floor_fs;
        peak_src = "ring-snapshot";
    } else {
        peak = ring_now;
        floor_fs = floor_now;
        active_rms = wake_ring_active_rms_window(
            &wake, RING_SAMPLES, floor_fs);
        peak_src = "ring-fire";
    }
    double delta;
    const char *mode;
    if (active_rms > 0.0) {
        delta = gain_wake_update_rms(&gain, active_rms, floor_fs);
        mode = "rms";
    } else {
        delta = gain_wake_update(&gain, peak);
        mode = "peak-fallback";
    }
    vad_shift_floor(&vad, delta);
    fe_log("GAIN_WAKE source=%s mode=%s src=%s active_rms=%.1fdBFS floor=%.1fdBFS hist_peak=%.1fdBFS peak_gain=%.1fdB gain=%.1fdB delta=%+.1fdB updates=%ld",
           source, mode, peak_src,
           peak_db_of(active_rms), peak_db_of(floor_fs),
           peak_db_of(peak), gain_would_db(peak),
           gain.gain_db, delta, gain.updates);
}

/* Manual (non-wake) session entry before the first wake:
 * one-shot normalisation from the history peak, gated on
 * that peak being speech-like (gain.h). After any wake the
 * frozen wake gain stands; a skipped manual entry leaves
 * the 1.0 initial gain and the next entry may retry. */
static void apply_manual_gain(void)
{
    if (gain.updates > 0 || vad.phase != VAD_RUN) return;
    double peak = wake_ring_peak(&wake);
    double delta = gain_manual_update(&gain, peak, vad.floor_db,
                                      vad.margin_db);
    if (delta == 0.0) {
        fe_log("GAIN_MANUAL_SKIP hist_peak=%.1fdBFS floor=%.1f margin=%.1f gain=%.1fdB (no speech peak in history)",
               peak > 0 ? 20.0 * log10(peak) : -120.0,
               vad.floor_db, vad.margin_db, gain.gain_db);
        return;
    }
    vad_shift_floor(&vad, delta);
    fe_log("GAIN_WAKE source=manual-session hist_peak=%.1fdBFS gain=%.1fdB delta=%+.1fdB updates=%ld",
           peak > 0 ? 20.0 * log10(peak) : -120.0,
           gain.gain_db, delta, gain.updates);
}


/* ---- wake auto-record: training-data collection ----
 * Every fired wake snapshots the 2 s rings (all 8 beams +
 * selector mono) 0.5 s after the wake instant (tail included)
 * into <dir>/wake-<ts>-lane<N>.wav (9ch s16le 16k:
 * ch0-7=beams, ch8=mono) + .json metadata. Write runs
 * in a forked child so NFS latency never stalls capture.
 * Rotation keeps the newest WAKE_RECORD_KEEP clips.
 * Web switch (set_wake_record IPC, config wake_record,
 * default ON); WAKE_RECORD=0 / WAKE_RECORD_DIR override. */
#include <sys/stat.h>
#include <sys/statfs.h>
#include <time.h>
#define WAKE_RECORD_KEEP 500
#define WAKE_RECORD_DELAY_FRAMES 25   /* 0.5 s post-wake tail */
#define NFS_SUPER_MAGIC_VAL 0x6969L
static volatile int wake_record_enabled = 1;
static const char *wake_record_dir = "/usr/local/share/wake-data";

/* Only allow wake-clip recording when running on an NFS-mounted rootfs:
 * local ubi0:rootfs has ~6.5 MB free and 9ch clips (~576 KB each) would
 * fill NAND in ~11 wakes and cause flash wear. */
static int is_nfs_root(void)
{
    struct statfs st;
    return statfs("/", &st) == 0 && (long)st.f_type == NFS_SUPER_MAGIC_VAL;
}
static struct {
    int countdown;              /* frames left, 0 = idle */
    int lane, joint, sel;
    float prob, avg;
    float lane_prob[BEAM_NUM], lane_avg[BEAM_NUM];
    char source[32];
    char ts[32];                /* wake instant, local time */
} wake_rec_pending;
static int wake_record_ipc_cb(void *ctx, int want, int *ok)
{
    (void)ctx;
    if (want && !is_nfs_root()) {
        *ok = 0;
        wake_record_enabled = 0;
        fe_log("WAKE_RECORD_REFUSED non-NFS rootfs dir=%s", wake_record_dir);
        return 0;
    }
    *ok = 1;
    wake_record_enabled = want ? 1 : 0;
    fe_log("WAKE_RECORD %s dir=%s", want ? "on" : "off",
           wake_record_dir);
    return wake_record_enabled;
}
static void wake_record_schedule(const char *source)
{
    if (!wake_record_enabled || !is_nfs_root()) return;
    wake_rec_pending.countdown = WAKE_RECORD_DELAY_FRAMES;
    wake_rec_pending.lane = wake.trigger_lane;
    wake_rec_pending.joint = wake.trigger_joint;
    wake_rec_pending.sel = selector.selected;
    wake_rec_pending.prob = wake.last_prob;
    wake_rec_pending.avg = wake.last_avg;
    for (int i = 0; i < BEAM_NUM; i++) {
        wake_rec_pending.lane_prob[i] = i < wake.nlanes ? wake.lanes[i].last_prob : 0;
        wake_rec_pending.lane_avg[i] = i < wake.nlanes ? wake.lanes[i].last_avg : 0;
    }
    snprintf(wake_rec_pending.source,
             sizeof wake_rec_pending.source, "%s", source);
    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(wake_rec_pending.ts, sizeof wake_rec_pending.ts,
             "%Y%m%d-%H%M%S", &tmv);
}
/* background pthread: write wav+json, rotate oldest beyond KEEP.
 * Serialised by wake_rec_write_mu so rotation and the static name
 * buffer never race across back-to-back wakes, and without fork()
 * in a multithreaded daemon (sherpa_worker holds malloc/stdio locks). */
static pthread_mutex_t wake_rec_write_mu = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    int16_t *pcm9;
    int n;
    char ts[32];
    int lane, joint, sel;
    float prob, avg;
    float lane_prob[BEAM_NUM], lane_avg[BEAM_NUM];
    char source[32];
} wake_rec_job_t;

static void wake_record_write(const wake_rec_job_t *j)
{
    pthread_mutex_lock(&wake_rec_write_mu);
    mkdir(wake_record_dir, 0755);
    char base[256], path[320];
    snprintf(base, sizeof base, "wake-%s-lane%d", j->ts, j->lane);
    int nw = snprintf(path, sizeof path, "%s/%s.wav", wake_record_dir, base);
    if (nw <= 0 || (size_t)nw >= sizeof path) {
        pthread_mutex_unlock(&wake_rec_write_mu);
        return;
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        pthread_mutex_unlock(&wake_rec_write_mu);
        return;
    }
    uint32_t data = (uint32_t)j->n * 9 * 2;
    uint8_t h[44] = {0};
    memcpy(h, "RIFF", 4); memcpy(h + 8, "WAVEfmt ", 8);
    memcpy(h + 36, "data", 4);
    uint32_t v32; uint16_t v16;
    v32 = 36 + data; memcpy(h + 4, &v32, 4);
    v32 = 16; memcpy(h + 16, &v32, 4);
    v16 = 1; memcpy(h + 20, &v16, 2);          /* PCM */
    v16 = 9; memcpy(h + 22, &v16, 2);          /* 8 beams+mono */
    v32 = RATE; memcpy(h + 24, &v32, 4);
    v32 = RATE * 18; memcpy(h + 28, &v32, 4);
    v16 = 18; memcpy(h + 32, &v16, 2);
    v16 = 16; memcpy(h + 34, &v16, 2);
    memcpy(h + 40, &data, 4);
    fwrite(h, 1, 44, f);
    fwrite(j->pcm9, 2, (size_t)j->n * 9, f);
    fclose(f);
    int nj = snprintf(path, sizeof path, "%s/%s.json", wake_record_dir, base);
    if (nj > 0 && (size_t)nj < sizeof path) {
        f = fopen(path, "w");
        if (f) {
            fprintf(f, "{\"ts\":\"%s\",\"lane\":%d,\"trigger_lane\":%d,\"joint\":%d,\"sel\":%d,"
                       "\"prob\":%.3f,\"avg\":%.3f,\"source\":\"%s\","
                       "\"rate\":%d,\"samples\":%d,\"channels\":9,"
                       "\"layout\":\"ch0-7=beam0-7,ch8=selector_mono\","
                       "\"lane_prob\":[%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f],"
                       "\"lane_avg\":[%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f]}\n",
                    j->ts, j->lane, j->lane, j->joint, j->sel, j->prob, j->avg, j->source, RATE, j->n,
                    j->lane_prob[0], j->lane_prob[1], j->lane_prob[2], j->lane_prob[3],
                    j->lane_prob[4], j->lane_prob[5], j->lane_prob[6], j->lane_prob[7],
                    j->lane_avg[0], j->lane_avg[1], j->lane_avg[2], j->lane_avg[3],
                    j->lane_avg[4], j->lane_avg[5], j->lane_avg[6], j->lane_avg[7]);
            fclose(f);
        }
    }
    /* rotation: names sort by timestamp; drop oldest pairs */
    DIR *d = opendir(wake_record_dir);
    if (!d) {
        pthread_mutex_unlock(&wake_rec_write_mu);
        return;
    }
    static char names[4096][64];
    int cnt = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && cnt < 4096) {
        size_t L = strlen(e->d_name);
        if (L > 4 && L < 64 && strncmp(e->d_name, "wake-", 5) == 0 &&
            strcmp(e->d_name + L - 4, ".wav") == 0)
            snprintf(names[cnt++], 64, "%s", e->d_name);
    }
    closedir(d);
    for (int i = 0; i < cnt; i++)
        for (int j2 = i + 1; j2 < cnt; j2++)
            if (strcmp(names[i], names[j2]) > 0) {
                char tmp[64];
                memcpy(tmp, names[i], 64);
                memcpy(names[i], names[j2], 64);
                memcpy(names[j2], tmp, 64);
            }
    for (int i = 0; i + WAKE_RECORD_KEEP < cnt; i++) {
        size_t nl = strlen(names[i]);
        int rw = snprintf(path, sizeof path, "%s/%s", wake_record_dir, names[i]);
        if (rw > 0 && (size_t)rw < sizeof path) unlink(path);
        if (nl > 4) {
            int rj = snprintf(path, sizeof path, "%s/%.*s.json",
                              wake_record_dir, (int)(nl - 4), names[i]);
            if (rj > 0 && (size_t)rj < sizeof path) unlink(path);
        }
    }
    pthread_mutex_unlock(&wake_rec_write_mu);
}

static void *wake_record_thread(void *arg)
{
    wake_rec_job_t *j = arg;
    wake_record_write(j);
    free(j->pcm9);
    free(j);
    return NULL;
}

static void wake_record_tick(void)
{
    if (!wake_rec_pending.countdown) return;
    if (--wake_rec_pending.countdown > 0) return;
    int lane = wake_rec_pending.lane;
    int n = (int)(wake.ring_filled < RING_SAMPLES
                      ? wake.ring_filled : RING_SAMPLES);
    if (n <= 0) return;
    wake_rec_job_t *job = calloc(1, sizeof *job);
    if (!job) return;
    job->pcm9 = malloc((size_t)n * 9 * sizeof(int16_t));
    if (!job->pcm9) { free(job); return; }
    job->n = n;
    long mpos = wake.ring_pos, lpos = wake.lane_ring_pos;
    for (int i = 0; i < n; i++) {
        long mi = (mpos - n + i) % RING_SAMPLES;
        if (mi < 0) mi += RING_SAMPLES;
        float mv = wake.ring[mi];
        long li = (lpos - n + i) % RING_SAMPLES;
        if (li < 0) li += RING_SAMPLES;
        for (int c = 0; c < BEAM_NUM; c++) {
            float lv = wake.lane_ring_filled > 0
                           ? wake.lane_ring[c][li] : mv;
            double a = lv * 32767.0;
            job->pcm9[i * 9 + c] = (int16_t)(a > 32767 ? 32767
                                             : a < -32768 ? -32768 : a);
        }
        double b = mv * 32767.0;
        job->pcm9[i * 9 + 8] = (int16_t)(b > 32767 ? 32767
                                         : b < -32768 ? -32768 : b);
    }
    snprintf(job->ts, sizeof job->ts, "%s", wake_rec_pending.ts);
    snprintf(job->source, sizeof job->source, "%s", wake_rec_pending.source);
    job->lane = lane;
    job->joint = wake_rec_pending.joint;
    job->sel = wake_rec_pending.sel;
    job->prob = wake_rec_pending.prob;
    job->avg = wake_rec_pending.avg;
    memcpy(job->lane_prob, wake_rec_pending.lane_prob, sizeof job->lane_prob);
    memcpy(job->lane_avg, wake_rec_pending.lane_avg, sizeof job->lane_avg);
    char log_ts[32];
    snprintf(log_ts, sizeof log_ts, "%s", job->ts);
    float log_prob = job->prob;
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&th, &attr, wake_record_thread, job);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        fe_log("WAKE_RECORD_SAVE_FAILED pthread_create=%d", rc);
        free(job->pcm9);
        free(job);
        return;
    }
    fe_log("WAKE_RECORD_SAVE ts=%s lane=%d prob=%.3f dir=%s",
           log_ts, lane, log_prob, wake_record_dir);
}

/* One wake action, whichever path decided it (mww direct,
 * mww+sherpa-confirm result, sherpa segment result): gain
 * normalisation, IPC WAKE, LED flash, cooldown, model reset. */
static void fire_wake(const frontend_config_t *cfg, double now,
                      const char *keyword, const char *source,
                      const gain_snap_t *snap, int use_segment,
                      double *flash_start, double *flash_until)
{
    if (!keyword || !keyword[0]) keyword = "小雅小雅";
    wake.wakes++;
    if (beam.mode == BEAM_EIGHT) {
        if (selector.selected >= 0 && selector.selected < BEAM_NUM)
            active_beam = selector.selected;
        else if (wake.trigger_lane >= 0 && wake.trigger_lane < BEAM_NUM)
            active_beam = wake.trigger_lane;
    }
    *flash_start = now; *flash_until = now + 0.9;
    wake.cooldown_until = now + 2.5;
    apply_wake_gain(cfg, source, snap, use_segment);
    ipc_send_wake(&ipc, keyword, gain.gain_db);
    if (cfg->use_beep && !cfg->use_stdin && !ipc_connected(&ipc))
        beep_async();
    fe_log("WAKE_ACTION #%ld keyword=%s source=%s lane=%d joint=%d lock=%d sel=%d prob=%.3f avg=%.3f",
           wake.wakes, keyword, source, wake.trigger_lane, wake.trigger_joint,
           active_beam, selector.selected,
           wake.last_prob, wake.last_avg);
    wake_record_schedule(source);
    wake_reset_after_wake(&wake);
}

int frontend_run(const frontend_config_t *cfg)
{
    long ref_delay_samples = (long)cfg->ref_delay_ms * RATE / 1000;
    double aec_gain = pow(10.0, cfg->aec_gain_db / 20.0);
    double ref_gain = aec_gain * pow(10.0, cfg->ref_gain_db / 20.0);
    int use_led = cfg->use_led;

    setvbuf(stdout, NULL, _IOLBF, 0);
    fe_time_init();
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);

    /* --- load microWakeWord (failure = capture/VAD/IPC only) --- */
    wake_init(&wake, cfg->mww_model_path, cfg->mww_cutoff,
              cfg->mww_window, cfg->mww_gain_db,
              cfg->sherpa_confirm_preset,
              wake_lanes_for_beam_mode(cfg->beam_mode));

    led_t led = { .cur = -1 };
    if (use_led) {
        int n = led_open_all(&led);
        fe_log("LED channels opened=%d speech=%d idle=%d restore=%d",
               n, cfg->led_bright, cfg->idle_bright, cfg->restore_bright);
        if (n <= 0) use_led = 0;
    }
    capture_init(&cap, cfg->use_notch);
    if (capture_open(&cap, cfg->dev, cfg->ref_dev, cfg->use_stdin,
                     cfg->use_aec) < 0)
        return 1;
    aec_mc_config_t aec_cfg = {
        .use_ns = cfg->use_ns,
        .use_preprocess = cfg->aec_use_preprocess,
        .denoise = cfg->aec_denoise,
        .echo_suppress = cfg->aec_echo_suppress,
        .echo_suppress_active = cfg->aec_echo_suppress_active,
        .noise_suppress = cfg->aec_noise_suppress,
        .tail_samples = cfg->aec_tail_ms * RATE / 1000,
    };
    aec_mc_init(&aec, &aec_cfg);
    if (cfg->use_aec && !cfg->use_stdin && cap.ref_fd >= 0) {
        if (aec_mc_start(&aec) == 0) aec.active = 1;
        else fe_log("AEC_INIT_FAILED - degrading to no-AEC");
    } else {
        aec_mc_pre_init(&aec);
    }
    {
        fe_log("NS %s per-mic speex-preprocess denoise always-on floor=%ddB (WAKE_NS=0 disables)%s",
               aec.pre_st[0] ? "on" : "off", cfg->aec_noise_suppress,
               aec.pre_enabled && !aec.pre_st[0] ? " INIT_FAILED" : "");
        capture_notch_init(&cap);
        fe_log("NOTCH %s 2833.33+5666.67Hz Q=%.0f per-mic (WAKE_NOTCH=0 disables)",
               cfg->use_notch ? "on" : "off", NOTCH_Q);
    }
    FILE *dump_fp = NULL;
    FILE *mic_dump_fp = NULL;
    if (cfg->mic_dump_path) {
        mic_dump_fp = fopen(cfg->mic_dump_path, "wb");
        if (mic_dump_fp)
            fe_log("MIC_DUMP %s interleaved s16le %dch raw rate=%d",
                   cfg->mic_dump_path, CHANNELS, RATE);
    }
    if (cfg->aec_dump_path) {
        dump_fp = fopen(cfg->aec_dump_path, "wb");
        if (dump_fp)
            fe_log("AEC_DUMP %s interleaved s16le 3ch rawmean/ref/cleanmono time-aligned staged gain=%.1fdB rate=%d (staging scale ranges, AEC_STAGE logs)",
                   cfg->aec_dump_path, cfg->aec_gain_db, RATE);
        else
            fe_log("AEC_DUMP_OPEN_FAILED %s errno=%d", cfg->aec_dump_path, errno);
    }
    fe_log("START source=%s rate=%d ch=%d frame=20ms margin=%.1fdB hangover=%dms aec=%s ref=%s ref_delay=%dms ref_gain=%.1fdB aec_gain=%.1fdB tail=%dms preprocess=%d denoise=%d",
           cfg->use_stdin ? "stdin" : cfg->dev, RATE, CHANNELS,
           cfg->margin_db, cfg->hangover_frames * 20,
           aec.active ? "speex-mc4x1" : (cfg->use_aec ? "unavailable" : "off"),
           (cfg->use_aec && !cfg->use_stdin) ? cfg->ref_dev : "-",
           cfg->ref_delay_ms, cfg->ref_gain_db, cfg->aec_gain_db,
           cfg->aec_tail_ms, cfg->aec_use_preprocess, cfg->aec_denoise);
    if (use_led) led_set_all(&led, cfg->idle_bright);
    if (cfg->wake_record_dir) wake_record_dir = cfg->wake_record_dir;
    if (cfg->wake_record && !is_nfs_root()) {
        wake_record_enabled = 0;
        fe_log("WAKE_RECORD off (non-NFS rootfs, disabled to protect NAND) dir=%s",
               wake_record_dir);
    } else {
        wake_record_enabled = cfg->wake_record;
        fe_log("WAKE_RECORD %s dir=%s keep=%d",
               wake_record_enabled ? "on" : "off", wake_record_dir,
               WAKE_RECORD_KEEP);
    }
    ipc_init(&ipc, sherpa_ipc_cb, &wake);
    ipc_set_record_cb(&ipc, wake_record_ipc_cb, NULL);
    if (!cfg->use_stdin) ipc_listen(&ipc, cfg->ipc_path);
    const char *aec_state_str = aec.active ? "speex" : "off";
    double next_ipc_status = fe_now_mono() + 1.0;

    static int32_t buf[FRAME * CHANNELS];
    static float mono[FRAME];        /* cleaned mono (downstream) */
    static float clean_ch[FRAME * CHANNELS];
    static float raw_ch[FRAME * CHANNELS]; /* delayed, aligned */
    static float ref_dly[FRAME * AEC_REFS]; /* delayed, aligned */
    static float ref_frame[FRAME * AEC_REFS];
    beam_init(&beam, cfg->beam_mode);
    selector_init(&selector);
    fe_log("BEAM mode=%s mww_lanes=%d (WAKE_BEAM_MODE=mean|single|eight; eight=8 parallel mww lanes, selector mono=BfOut only)",
           beam_mode_name(cfg->beam_mode), wake.nlanes);
    /* Two level scales (gain.h): mww eats the mono at the
     * fixed feed gain; BfOut/IPC/VAD eat it at the frozen
     * wake-normalisation gain, initialised to 1.0 (stock
     * bf.out.scale) until the first wake (or a gated manual
     * session entry) replaces it. No continuous AGC. */
    double feed_gain_lin = pow(10.0, cfg->mww_gain_db / 20.0);
    gain_init(&gain, GAIN_INIT_DB);
    fe_log("GAIN one-shot wake norm 0.4FS clamp[1/300,300] frozen-between-wakes init=%.1fdB mww_feed=%.1fdB fixed",
           gain.gain_db, cfg->mww_gain_db);
    vad_init(&vad, cfg->margin_db, cfg->hyst_db, cfg->hangover_frames);
    sample_capture_t sample_cap = { 0 };
    debug_dump_t dbg = { 0 };

    double flash_start = -10, flash_until = 0;
    long frames = 0, xruns = 0;
    /* sherpa async state: epoch of the mww-confirm job in
     * flight (0 = none), segment-check cadence, and the
     * backlog high-water mark for the stats window. */
    long confirm_epoch = 0;
    double sherpa_seg_next_check = 0;
    long backlog_max = 0, sherpa_skip_backlog = 0;
    double win_max_db = -120, last_db = -120, last_peak_db = -120;
    double last_raw_db = -120, last_ref_db = -120;
    double win_raw_ss = 0, win_clean_ss = 0, win_ref_ss = 0;
    long win_aec_frames = 0;
    double next_stats = fe_now_mono() + cfg->stats_sec;

    int prev_ipc_mode = ipc.mode;
    int sleeping = 0;
    aec_webrtc_t *webrtc_aec[BEAM_NUM];
    int webrtc_ready = 0;
    for (int k = 0; k < BEAM_NUM; k++) {
        webrtc_aec[k] = aec_webrtc_create();
        if (webrtc_aec[k]) webrtc_ready++;
    }
    static beam_t webrtc_warm_beam;
    beam_init(&webrtc_warm_beam, cfg->beam_mode);
    int webrtc_beam = -1;
    if (webrtc_ready == BEAM_NUM)
        fe_log("WEBRTC_AEC3 ready (%d per-beam instances, switchable via set_aec_engine IPC)",
               webrtc_ready);
    else
        fe_log("WEBRTC_AEC3 init partial/failed (%d/%d)", webrtc_ready, BEAM_NUM);
    while (!stop_flag) {
        ipc_service(&ipc, aec_state_str);
        if (ipc.mode == IPC_MODE_SESSION &&
            prev_ipc_mode != IPC_MODE_SESSION) {
            apply_manual_gain();
            aec_mc_set_session(&aec, 1);
            if (active_beam < 0 && beam.mode == BEAM_EIGHT) {
                active_beam = selector.selected;
                fe_log("BEAM_LOCK lane=%d source=manual-session sel=%d",
                       active_beam, selector.selected);
            }
            beam.locked_beam = (active_beam >= 0 && active_beam < BEAM_NUM)
                ? active_beam : -1;
        }
        if (ipc.mode != IPC_MODE_SESSION &&
            prev_ipc_mode == IPC_MODE_SESSION) {
            aec_mc_set_session(&aec, 0);
            if (active_beam >= 0) {
                fe_log("BEAM_UNLOCK lane=%d session ended", active_beam);
                active_beam = -1;
            }
            beam.locked_beam = -1;
            wake_reset_after_wake(&wake);
        }
        prev_ipc_mode = ipc.mode;
        ipc.kill_segment = 0; /* mode change: mww suppression is modal */
        double now = fe_elapsed();
        if (cfg->duration > 0 && now >= cfg->duration) break;

        /* Low-power night sleep: close ALSA capture completely so there are
         * zero DMA interrupts, zero AEC/beam/MWW inference (~0% CPU), and
         * wait purely on IPC commands to wake up in <50ms. */
        if (ipc.mode == IPC_MODE_SLEEP && !cfg->use_stdin) {
            if (!sleeping) {
                capture_close(&cap);
                sleeping = 1;
                fe_log("ENTER_SLEEP capture closed (low-power idle)");
            }
            struct pollfd spfds[2];
            int snp = 0;
            if (ipc.listen_fd >= 0) {
                spfds[snp].fd = ipc.listen_fd; spfds[snp].events = POLLIN; spfds[snp].revents = 0; snp++;
            }
            if (ipc.client_fd >= 0) {
                spfds[snp].fd = ipc.client_fd;
                spfds[snp].events = POLLIN | (ipc.out_len > 0 ? POLLOUT : 0);
                spfds[snp].revents = 0;
                snp++;
            }
            int pr = poll(spfds, snp, 250);
            if (pr < 0 && errno != EINTR) {
                perror("poll sleep");
                break;
            }
            continue;
        }
        if (sleeping) {
            capture_init(&cap, cfg->use_notch);
            capture_notch_init(&cap);
            if (capture_open(&cap, cfg->dev, cfg->ref_dev,
                             cfg->use_stdin, cfg->use_aec) < 0) {
                fe_log("EXIT_SLEEP capture_open failed, retrying in 500ms");
                struct pollfd rpfds[2];
                int rnp = 0;
                if (ipc.listen_fd >= 0) {
                    rpfds[rnp].fd = ipc.listen_fd; rpfds[rnp].events = POLLIN; rpfds[rnp].revents = 0; rnp++;
                }
                if (ipc.client_fd >= 0) {
                    rpfds[rnp].fd = ipc.client_fd;
                    rpfds[rnp].events = POLLIN | (ipc.out_len > 0 ? POLLOUT : 0);
                    rpfds[rnp].revents = 0;
                    rnp++;
                }
                poll(rpfds, rnp, 500);
                continue;
            }
            sleeping = 0;
            aec.active = (cfg->use_aec && cap.ref_fd >= 0);
            if (aec.active && aec_mc_start(&aec) < 0) {
                fe_log("EXIT_SLEEP AEC_REINIT_FAILED - degrading to no-AEC");
                aec.active = 0;
            } else if (!aec.active) {
                aec_mc_pre_init(&aec);
            }
            vad_reset(&vad);
            wake.ring_filled = 0;
            wake.lane_ring_filled = 0;
            aec.ref_hold = 0; aec.engaged = 0;
            win_raw_ss = win_clean_ss = win_ref_ss = 0; win_aec_frames = 0;
            aec.cum_raw_ss = aec.cum_clean_ss = 0; aec.cum_frames = 0;
            fe_log("EXIT_SLEEP capture reopened aec=%d", aec.active);
            continue;
        }

        if (cap.ref_fd >= 0 && capture_ref_drain(&cap)) cap.ref_xrun = 1;
        /* drain mic into the accumulator every iteration too, so
         * mic_recv_total tracks capture time even while a
         * processing backlog is being worked off frame by frame */
        capture_mic_drain(&cap);
        {
            long backlog = cap.mic_recv_total - cap.mic_total;
            if (backlog > backlog_max) backlog_max = backlog;
        }
        int have_frame = cap.mic_len >= MIC_FRAME_BYTES;
        if (!have_frame && cap.stdin_eof) break;

        /* Wait for the reference samples this mic frame pairs
         * with, but never stall capture on a stalled reference:
         * small lag -> poll briefly; large lag/timeout -> the
         * missing reference is zero-filled below. */
        int wait_ref = 0;
        if (have_frame && aec.active) {
            long base_off = cap.align_set ? cap.align_offset : 0;
            long need_end = cap.mic_total + FRAME + base_off - ref_delay_samples + cap.ref_shift;
            long lag = need_end - cap.ref_total;
            if (lag > 0 && lag <= RATE / 5) {
                if (cap.frame_wait_start == 0) cap.frame_wait_start = fe_now_mono();
                if (fe_now_mono() - cap.frame_wait_start < 0.15) wait_ref = 1;
                else cap.ref_wait_timeouts++;
            }
        }
        if (!have_frame || wait_ref) {
            struct pollfd pfds[4];
            int np = 0, mic_pi = -1, ref_pi = -1;
            if (ipc.listen_fd >= 0) {
                pfds[np].fd = ipc.listen_fd; pfds[np].events = POLLIN; pfds[np].revents = 0; np++;
            }
            if (ipc.client_fd >= 0) {
                pfds[np].fd = ipc.client_fd;
                pfds[np].events = POLLIN | (ipc.out_len > 0 ? POLLOUT : 0);
                pfds[np].revents = 0;
                np++;
            }
            uint8_t *mic_ptr = NULL;
            size_t mic_space = capture_mic_space(&cap, &mic_ptr);
            if (!wait_ref && mic_space > 0) {
                mic_pi = np;
                pfds[np].fd = cap.mic_fd; pfds[np].events = POLLIN; pfds[np].revents = 0;
                np++;
            }
            if (cap.ref_fd >= 0) {
                ref_pi = np;
                pfds[np].fd = cap.ref_fd; pfds[np].events = POLLIN; pfds[np].revents = 0;
                np++;
            }
            int pr = poll(pfds, np, wait_ref ? 20 : 100);
            if (pr < 0) {
                if (errno == EINTR) continue;
                perror("poll");
                break;
            }
            if (mic_pi >= 0 && (pfds[mic_pi].revents & (POLLIN | POLLERR | POLLHUP))) {
                ssize_t r = read(cap.mic_fd, mic_ptr, mic_space);
                if (r > 0) {
                    capture_mic_commit(&cap, (size_t)r);
                } else if (r == 0) {
                    if (cfg->use_stdin) cap.stdin_eof = 1;
                } else if (errno == EPIPE) cap.mic_xrun = 1;
                else if (errno != EAGAIN && errno != EINTR) {
                    perror("read mic");
                    break;
                }
            }
            if (ref_pi >= 0 && (pfds[ref_pi].revents & (POLLIN | POLLERR | POLLHUP))) {
                if (capture_ref_drain(&cap)) cap.ref_xrun = 1;
            }
            if (!cap.mic_xrun && !cap.ref_xrun) continue;
        }

        if (cap.mic_xrun || cap.ref_xrun) {
            xruns++;
            fe_log("XRUN count=%ld mic=%d ref=%d recovering both, AEC reset",
                   xruns, cap.mic_xrun, cap.ref_xrun);
            cap.mic_xrun = cap.ref_xrun = 0;
            if (cfg->use_stdin) break;
            int rc = capture_recover(&cap);
            if (rc < 0) { fe_log("MIC_RECOVER_FAILED"); break; }
            if (rc > 0) aec.active = 0;
            if (aec.active && aec_mc_start(&aec) < 0) {
                fe_log("AEC_REINIT_FAILED - degrading to no-AEC");
                aec.active = 0;
            } else if (!aec.active) {
                aec_mc_pre_init(&aec);
            }
            vad_reset(&vad);
            wake.ring_filled = 0;
            wake.lane_ring_filled = 0;
            aec.ref_hold = 0; aec.engaged = 0;
            win_raw_ss = win_clean_ss = win_ref_ss = 0; win_aec_frames = 0;
            aec.cum_raw_ss = aec.cum_clean_ss = 0; aec.cum_frames = 0;
            continue;
        }
        if (cap.mic_len < MIC_FRAME_BYTES) continue;
        cap.frame_wait_start = 0;
        capture_next_frame(&cap, buf);
        now = fe_elapsed();
        frames++;

        if (aec.active && capture_drift_check(&cap, cfg->ref_delay_ms)) {
            if (aec_mc_start(&aec) < 0) aec.active = 0;
            aec.ref_hold = 0; aec.engaged = 0;
        }

        /* per-channel 4.5x + high-pass + notch, then per-mic
         * AEC, then beamforming. Steering/selection do NOT
         * freeze during playback (8.5): AEC input is the
         * per-mic signal, independent of beam state. */
        static float ch_frame[FRAME * CHANNELS];
        double raw_rms_db = capture_condition(&cap, buf, ch_frame);

        if (mic_dump_fp) {
            static int16_t mic_dump_buf[FRAME * CHANNELS];
            for (int i = 0; i < FRAME * CHANNELS; i++) {
                double v = buf[i] / 2147483648.0 * 32767.0;
                if (v > 32767.0) v = 32767.0;
                else if (v < -32768.0) v = -32768.0;
                mic_dump_buf[i] = (int16_t)v;
            }
            fwrite(mic_dump_buf, sizeof(int16_t), FRAME * CHANNELS, mic_dump_fp);
        }
        /* reference frame paired by sample count */
        double ref_rms_db = capture_ref_frame(&cap, ref_delay_samples,
                                              ref_frame, NULL);
        aec_mc_ref_update(&aec, ref_rms_db);
        int aec_ran = 0, ns_ran = 0;
        /* Scale AEC reference by AD82584F hardware volume (0.5 dB/step,
         * 220 = 0 dB baseline) since pcmC0D4c loopback is pre-amp:
         * keeps the effective echo path invariant across mid-session
         * volume changes so Speex AEC never emits anti-echo. */
        double eff_ref_gain = ref_gain *
            pow(10.0, (ipc.volume_raw - 220) * 0.5 / 20.0);
        int cur_wbeam = (active_beam >= 0 && active_beam < BEAM_NUM)
            ? active_beam : 0;
        int use_webrtc = (ipc.mode == IPC_MODE_SESSION &&
                          ipc.aec_engine == 1 &&
                          webrtc_aec[cur_wbeam] != NULL && aec.active);
        double webrtc_raw_ss = 0, webrtc_clean_ss = 0;
        if (use_webrtc) {
            /* WebRTC AEC3 session path: conditioned 4-ch -> locked linear
             * beam -> per-beam 1-ch AEC3 (~29% of 1 core, zero cross-beam
             * anti-echo). */
            int engaged = aec.active && aec.ref_hold > 0;
            if (engaged && !aec.engaged)
                fe_log("AEC_ENGAGED ref_rms=%.1fdBFS raw_rms=%.1fdBFS (webrtc)",
                       ref_rms_db, raw_rms_db);
            if (!engaged && aec.engaged)
                fe_log("AEC_BYPASS ref silent (webrtc) erle_cum=%.1fdB",
                       aec_mc_erle_cum_db(&aec));
            aec.engaged = engaged;
            aec.frames++;
            aec_ran = 1;
            ns_ran = 1;
            memcpy(raw_ch, ch_frame, sizeof ch_frame);
            memcpy(clean_ch, ch_frame, sizeof ch_frame);
            memcpy(ref_dly, ref_frame, sizeof ref_frame);
            if (beam_frame(&beam, ch_frame, FRAME, mono)) {
                for (int h = 0; h < beam.hop_count; h++)
                    selector_hop(&selector, beam.hop_energy[h]);
                if (active_beam >= 0 && active_beam < BEAM_NUM)
                    memcpy(mono, beam.out8[active_beam], sizeof(float) * FRAME);
                else
                    selector_mono(&selector, beam.out8, FRAME, mono);
            }
            if (cur_wbeam != webrtc_beam) {
                webrtc_beam = cur_wbeam;
                fe_log("WEBRTC_AEC3 active beam=%d (per-beam state)", webrtc_beam);
            }
            for (int i = 0; i < FRAME; i++)
                webrtc_raw_ss += (double)mono[i] * mono[i];
            aec_webrtc_process(webrtc_aec[cur_wbeam], mono, ref_frame,
                               eff_ref_gain, AEC_STAGE_SESSION);
            for (int i = 0; i < FRAME; i++)
                webrtc_clean_ss += (double)mono[i] * mono[i];
        } else {
            /* Keep the last active beam's WebRTC AEC3 warm during idle
             * playback without polluting any other beam's state. */
            int wb = (webrtc_beam >= 0 && webrtc_beam < BEAM_NUM)
                ? webrtc_beam : 0;
            if (ipc.aec_engine == 1 && webrtc_aec[wb] != NULL &&
                aec.active && aec.ref_hold > 0) {
                float warm_mono[FRAME];
                webrtc_warm_beam.locked_beam = wb;
                if (beam_frame(&webrtc_warm_beam, ch_frame, FRAME, warm_mono)) {
                    if (webrtc_warm_beam.mode == BEAM_EIGHT)
                        memcpy(warm_mono, webrtc_warm_beam.out8[wb],
                               sizeof(float) * FRAME);
                }
                aec_webrtc_process(webrtc_aec[wb], warm_mono, ref_frame,
                                   eff_ref_gain, AEC_STAGE_SESSION);
            }
            aec_mc_process(&aec, ch_frame, ref_frame, aec_gain, eff_ref_gain,
                           ref_rms_db, raw_rms_db, clean_ch, raw_ch,
                           ref_dly, &aec_ran, &ns_ran);
            if (beam_frame(&beam, clean_ch, FRAME, mono)) {
                /* stock selector runs at the 8 ms beam hop */
                for (int h = 0; h < beam.hop_count; h++)
                    selector_hop(&selector, beam.hop_energy[h]);
                if (ipc.mode == IPC_MODE_SESSION && active_beam >= 0 &&
                    active_beam < BEAM_NUM)
                    memcpy(mono, beam.out8[active_beam],
                           sizeof(float) * FRAME);
                else
                    selector_mono(&selector, beam.out8, FRAME, mono);
            }
        }
        if (dump_fp) {
            static int16_t dump_buf[FRAME * 3];
            for (int i = 0; i < FRAME; i++) {
                double raw_mean = 0;
                for (int c = 0; c < CHANNELS; c++)
                    raw_mean += raw_ch[i * CHANNELS + c];
                dump_buf[i * 3] = aec_mc_stage_s16(
                    raw_mean / CHANNELS, aec_gain, aec.stage_scale);
                dump_buf[i * 3 + 1] = aec_mc_stage_s16(
                    (ref_dly[i * AEC_REFS] +
                     ref_dly[i * AEC_REFS + 1]) * 0.5,
                    ref_gain, aec.stage_scale);
                dump_buf[i * 3 + 2] =
                    aec_mc_stage_s16(mono[i], aec_gain,
                                     aec.stage_scale);
            }
            fwrite(dump_buf, sizeof(int16_t), FRAME * 3, dump_fp);
        }
        if (sample_cap.cap4_fp) {
            static int16_t cap_buf[FRAME * CHANNELS];
            for (int i = 0; i < FRAME * CHANNELS; i++) {
                double v = buf[i] / 2147483648.0 * 32767.0;
                cap_buf[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            }
            fwrite(cap_buf, sizeof(int16_t), FRAME * CHANNELS, sample_cap.cap4_fp);
            if (sample_cap.capm_fp) {
                static int16_t cap_mono[FRAME];
                for (int i = 0; i < FRAME; i++) {
                    double v = mono[i] * 32767.0;
                    cap_mono[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
                }
                fwrite(cap_mono, sizeof(int16_t), FRAME, sample_cap.capm_fp);
            }
            sample_cap.frames++;
        }
        if ((frames & 31) == 0) sample_capture_poll(&sample_cap, gain.gain_db);
        cap.mic_total += FRAME;

        /* downstream levels are on the cleaned mono. Note the
         * basis change vs pre-AEC: per-channel RMS -> mono-mix
         * RMS. Coherent speech keeps its level, uncorrelated
         * mic noise drops ~6 dB, so the calibrated floor drops
         * with it; the threshold clamp is what bounds the
         * trigger level in a quiet room, same as before. */
        double clean_sumsq = 0, peak = 0;
        for (int i = 0; i < FRAME; i++) {
            clean_sumsq += (double)mono[i] * mono[i];
            double a = fabs((double)mono[i]);
            if (a > peak) peak = a;
        }
        /* ERLE is per-mic (pre-beam): delayed raw vs clean
         * channels, gated on the delayed reference so the
         * window lines up with the clean output latency. */
        double raw_ch_ss = 0, clean_ch_ss = 0, ref_dly_ss = 0;
        if (use_webrtc) {
            raw_ch_ss = webrtc_raw_ss;
            clean_ch_ss = webrtc_clean_ss;
        } else {
            for (int i = 0; i < FRAME * CHANNELS; i++) {
                raw_ch_ss += (double)raw_ch[i] * raw_ch[i];
                clean_ch_ss += (double)clean_ch[i] * clean_ch[i];
            }
        }
        for (int i = 0; i < FRAME * AEC_REFS; i++)
            ref_dly_ss += (double)ref_dly[i] * ref_dly[i];
        int ref_dly_energy = aec.active &&
            rms_db_of(ref_dly_ss, FRAME * AEC_REFS) > REF_ACTIVE_DB;
        wake_ring_push(&wake, mono);
        if (beam.mode == BEAM_EIGHT)
            wake_ring_push_beams(&wake, beam.out8);
        wake_record_tick();
        if (aec_ran && ref_dly_energy) {
            win_raw_ss += raw_ch_ss; win_clean_ss += clean_ch_ss;
            win_ref_ss += ref_dly_ss;
            win_aec_frames++;
        }
        aec_mc_account(&aec, aec_ran, ref_dly_energy,
                       raw_ch_ss, clean_ch_ss);
        double rms_db = rms_db_of(clean_sumsq, FRAME);
        double peak_db = peak > 0 ? 20.0 * log10(peak) : -120.0;
        /* BfOut scale: mono x frozen wake gain. IPC audio,
         * VAD and the reported rms/floor/thr all live here;
         * raw/ref stay pre-gain diagnostics. */
        double bf_rms_db = rms_db + gain.gain_db;
        double bf_peak_db = peak > 0 ? peak_db + gain.gain_db
                                     : -120.0;
        last_db = bf_rms_db; last_peak_db = bf_peak_db;
        last_raw_db = raw_rms_db; last_ref_db = ref_rms_db;
        if (bf_rms_db > win_max_db) win_max_db = bf_rms_db;

        ipc_audio_frame(&ipc, mono, gain.gain_lin);
        if (ipc_connected(&ipc) && fe_now_mono() >= next_ipc_status) {
            next_ipc_status = fe_now_mono() + 1.0;
            wake_sherpa_stats_t sh_st;
            wake_sherpa_stats(&wake, &sh_st);
            struct ipc_status st = {
                .in_speech = vad.in_speech,
                .floor_db = vad.floor_db,
                .thr_db = vad_threshold(&vad),
                .rms_db = bf_rms_db, .raw_db = last_raw_db,
                .ref_db = last_ref_db, .gain_db = gain.gain_db,
                .aec = aec.active ? (aec.engaged ? "engaged" : "bypass")
                                  : "off",
                .erle_win_db = (win_aec_frames > 0 && win_clean_ss > 0)
                    ? 10.0 * log10(win_raw_ss / win_clean_ss) : 0.0,
                .erle_cum_db = aec_mc_erle_cum_db(&aec),
                .mww_prob = wake.last_prob, .mww_avg = wake.last_avg,
                .mww_lanes = wake.lanes_ready,
                .mww_trigger_lane = wake.trigger_lane,
                .mww_triggers = wake.triggers,
                .mww_rejects = wake.rejects,
                .sherpa_confirm = sh_st.confirm,
                .frames = frames, .wakes = wake.wakes,
                .segments = vad.segments, .xruns = xruns,
            };
            for (int k = 0; k < BEAM_NUM; k++)
                st.mww_probs[k] = wake.lanes[k].last_prob;
            ipc_send_status(&ipc, &st);
            ipc_flush(&ipc);
        }

        /* microWakeWord resident layer: feed every cleaned
         * frame (frontend noise estimates adapt during
         * settle/cal too), act on triggers only in RUN and
         * when not suppressed. Eight mode feeds the 8 beam
         * outputs to 8 parallel lanes - never the selector
         * mono, whose selection switches cut the wake word
         * in noise (AUDIO-FRONTEND.md 12.1). Single/mean
         * keeps the historical single mono lane. */
        /* Pause 8-lane microWakeWord during active session/mute
         * (triggers are ignored there anyway), cutting session CPU
         * from ~76% to ~24% of 1 core without touching audio. */
        if (ipc.mode != IPC_MODE_SESSION && ipc.mode != IPC_MODE_MUTED) {
            if (beam.mode == BEAM_EIGHT)
                wake_feed_beams(&wake, beam.out8, feed_gain_lin);
            else
                wake_feed_mono(&wake, mono, feed_gain_lin);
        }
        if ((frames & 15) == 0) debug_poll(&dbg);
        if (dbg.csv) {
            static float rawf[FRAME*CHANNELS];
            for (int i=0;i<FRAME*CHANNELS;i++) rawf[i]=(float)(buf[i]/2147483648.0);
            dbg_write(dbg.raw,rawf,FRAME,CHANNELS,CHANNELS);
            dbg_write(dbg.cond,ch_frame,FRAME,CHANNELS,CHANNELS);
            dbg_write(dbg.aec,clean_ch,FRAME,CHANNELS,CHANNELS);
            if (dbg.beam) { static int16_t bb[FRAME*8];
                for(int i=0;i<FRAME;i++)for(int k=0;k<8;k++){double v=beam.out8[k][i]*32767.0;bb[i*8+k]=(int16_t)(v>32767?32767:v<-32768?-32768:v);}
                fwrite(bb,2,FRAME*8,dbg.beam); }
            dbg_write(dbg.mono,mono,FRAME,1,1);
            double rr,rp,rh,cr,cp,ch_,ar,ap,ah,mr,mp,mh,br,bp,bh,bs_r=-120,bs_h=0;
            dbg_stats(rawf,FRAME,CHANNELS,&rr,&rp,&rh);
            dbg_stats(ch_frame,FRAME,CHANNELS,&cr,&cp,&ch_);
            dbg_stats(clean_ch,FRAME,CHANNELS,&ar,&ap,&ah);
            dbg_stats(mono,FRAME,1,&mr,&mp,&mh);
            for(int k=0;k<8;k++){dbg_stats(beam.out8[k],FRAME,1,&br,&bp,&bh);if(br>bs_r)bs_r=br;if(k==selector.selected)bs_h=bh;}
            fprintf(dbg.csv,"%.2f,%.1f,%.1f,%.2f,%.1f,%.2f,%.1f,%.2f,%.1f,%.2f,%.1f,%.1f,%.2f,%d,%d,%d",
                now,rr,rp,rh,cr,ch_,ar,ah,bs_r,bs_h,mr,mp,mh,selector.selected,beam.best_dir,beam.steer_dir);
            for(int k=0;k<8;k++)fprintf(dbg.csv,",%.3f",selector.weight[k]);
            for(int k=0;k<8;k++)fprintf(dbg.csv,",%.3f",wake.lanes[k].last_prob);
            fprintf(dbg.csv,",%.1f,%.1f\n",ref_rms_db,gain.gain_db);
            dbg.frames++;
        }
        if (wake.pending) {
            int trig_lane = wake.pending_lane;
            wake.pending = 0;
            wake.pending_lane = -1;
            wake_sherpa_stats_t sh_st;
            wake_sherpa_stats(&wake, &sh_st);
            int suppressed = vad.phase != VAD_RUN || now < wake.cooldown_until ||
                ipc.mode == IPC_MODE_SESSION || ipc.mode == IPC_MODE_MUTED ||
                fe_now_mono() < ipc.suppress_until;
            if (suppressed) {
                fe_log("MWW_SUPPRESSED lane=%d sel=%d phase=%d cooldown=%.1fs mode=%s",
                       trig_lane, selector.selected,
                       vad.phase, wake.cooldown_until - now,
                       ipc_mode_name(ipc.mode));
            } else if (sh_st.confirm && !sh_st.ready) {
                /* Confirm switch ON but sherpa still loading
                 * (10.7 s observed after a frontend restart):
                 * degrade to mww-direct instead of discarding
                 * the trigger. Queueing would fire the wake
                 * ~10 s late; rejecting loses the shout
                 * entirely (2026-12-12 16:42, prob 0.996
                 * rejected). The window is bounded by load
                 * completion and logged truthfully. */
                gain_snap_t snap = gain_snapshot();
                fe_log("MWW_DIRECT lane=%d sherpa loading, "
                       "confirm unavailable prob=%.3f avg=%.3f",
                       trig_lane, wake.last_prob, wake.last_avg);
                fire_wake(cfg, now, "小雅小雅", "mww-direct", &snap, 1,
                          &flash_start, &flash_until);
            } else if (sh_st.confirm) {
                gain_snap_t snap = gain_snapshot();
                /* Confirm switch ON: no wake until sherpa
                 * confirms - but the decode runs on the worker
                 * thread; capture keeps flowing and the result
                 * is applied when it lands (below). */
                /* Confirm audio = triggering lane's ring
                 * (wake.h): selector mono is the cut-up
                 * stream this topology exists to bypass. */
                confirm_epoch = wake_sherpa_submit(
                    &wake, WAKE_SHERPA_CONFIRM, 0, trig_lane, now);
                if (confirm_epoch > 0) {
                    sherpa_snap = snap;
                    sherpa_snap_epoch = confirm_epoch;
                }
                if (confirm_epoch == 0) {
                    /* Raced the load/unload: same degrade as
                     * the not-ready branch above, never drop. */
                    fe_log("MWW_DIRECT lane=%d sherpa submit "
                           "unavailable prob=%.3f avg=%.3f",
                           trig_lane, wake.last_prob, wake.last_avg);
                    fire_wake(cfg, now, "小雅小雅", "mww-direct", &snap, 1,
                              &flash_start, &flash_until);
                } else {
                    fe_log("MWW_CONFIRM_PENDING epoch=%ld lane=%d sel=%d prob=%.3f avg=%.3f",
                           confirm_epoch, trig_lane, selector.selected,
                           wake.last_prob, wake.last_avg);
                }
            } else {
                gain_snap_t snap = gain_snapshot();
                fire_wake(cfg, now, "小雅小雅", "mww-direct", &snap, 1,
                          &flash_start, &flash_until);
            }
        }

        enum vad_phase phase_before = vad.phase;
        vad_ctx_t vctx = {
            .peak_db = bf_peak_db, .raw_rms_db = raw_rms_db,
            .ref_rms_db = ref_rms_db, .aec_ran = aec_ran,
            .use_led = use_led, .led_bright = cfg->led_bright,
            .idle_bright = cfg->idle_bright,
            .led_set = led_set_cb, .led_ctx = &led,
        };
        vad_frame(&vad, bf_rms_db, now, &vctx);
        if (phase_before != VAD_RUN && vad.phase == VAD_RUN)
            win_max_db = -120;
        if (vad.phase != VAD_RUN) continue;

        /* Apply a finished sherpa job (worker thread decoded
         * it; this loop never blocks on sherpa). A result only
         * fires while fresh and still eligible - a wake, a
         * session or a mute in the meantime wins. */
        {
            wake_sherpa_result_t res;
            if (wake_sherpa_poll(&wake, &res)) {
                double age = now - res.submit_t;
                int suppressed = now < wake.cooldown_until ||
                    ipc.mode == IPC_MODE_SESSION ||
                    ipc.mode == IPC_MODE_MUTED ||
                    fe_now_mono() < ipc.suppress_until;
                if (res.kind == WAKE_SHERPA_CONFIRM &&
                    res.epoch != confirm_epoch) {
                    fe_log("SHERPA_STALE confirm epoch=%ld want=%ld discarded",
                           res.epoch, confirm_epoch);
                } else if (!wake_sherpa_fresh(age)) {
                    wake.sherpa_expired++;
                    if (res.kind == WAKE_SHERPA_CONFIRM) {
                        confirm_epoch = 0;
                        wake.rejects++;
                    }
                    fe_log("SHERPA_EXPIRED kind=%d epoch=%ld age=%.2fs decode_ms=%.0f discarded",
                           res.kind, res.epoch, age, res.decode_ms);
                } else if (res.fired && !suppressed) {
                    const char *kw = res.keyword[0] ? res.keyword : "小雅小雅";
                    int is_wake = strcmp(kw, "小雅小雅") == 0;
                    int is_global_cmd = strcmp(kw, "小雅播放音乐") == 0 ||
                                        strcmp(kw, "小雅今天天气") == 0 ||
                                        strcmp(kw, "小雅明天天气") == 0;
                    int is_music_only = !is_wake && !is_global_cmd;
                    if (is_music_only && ipc.mode != IPC_MODE_MUSIC) {
                        fe_log("SHERPA_CMD_IGNORED keyword=%s mode=%s",
                               kw, ipc_mode_name(ipc.mode));
                    } else {
                        if (res.kind == WAKE_SHERPA_CONFIRM)
                            confirm_epoch = 0;
                        sherpa_seg_next_check = 0;
                        fe_log("SHERPA_FIRED kind=%d keyword=%s epoch=%ld lane=%d queue_ms=%.0f decode_ms=%.0f",
                               res.kind, kw, res.epoch, res.lane, res.queue_ms,
                               res.decode_ms);
                        gain_snap_t snap = sherpa_snap;
                        if (res.epoch != sherpa_snap_epoch)
                            snap.valid = 0;
                        fire_wake(cfg, now, kw,
                                  !is_wake
                                      ? (is_global_cmd ? "sherpa-global-cmd" : "sherpa-music-cmd")
                                      : (res.kind == WAKE_SHERPA_CONFIRM
                                             ? "mww+sherpa-confirm"
                                             : (res.seg_end ? "sherpa-segment-end"
                                                            : "sherpa-segment")),
                                  &snap,
                                  res.kind == WAKE_SHERPA_CONFIRM,
                                  &flash_start, &flash_until);
                    }
                } else if (res.kind == WAKE_SHERPA_CONFIRM) {
                    confirm_epoch = 0;
                    if (res.fired) {
                        fe_log("MWW_SUPPRESSED sherpa confirmed but mode=%s cooldown=%.1fs",
                               ipc_mode_name(ipc.mode),
                               wake.cooldown_until - now);
                    } else {
                        wake.rejects++;
                        fe_log("MWW_REJECT lane=%d sherpa did not confirm (rejects=%ld decode_ms=%.0f)",
                               res.lane, wake.rejects, res.decode_ms);
                    }
                } else if (res.fired) {
                    fe_log("SHERPA_SUPPRESSED segment fired but mode=%s cooldown=%.1fs",
                           ipc_mode_name(ipc.mode),
                           wake.cooldown_until - now);
                }
            }
        }

        /* Sherpa fallback (switch ON): independently spot the
         * wake word in VAD speech segments, checked during
         * speech and once at segment end (hangover included in
         * the 2 s ring). Cadence is duty-limited (<=50% of one
         * core, wake_sherpa_segment_interval) and submissions
         * are dropped while the worker is busy or the capture
         * backlog is deep - stale ambient audio is never
         * queued. Suppressed in session/muted and during
         * cooldown, same as mww; a segment that runs into a
         * session/mute is not checked afterwards. */
        if (ipc.mode == IPC_MODE_SESSION || ipc.mode == IPC_MODE_MUTED)
            sherpa_seg_next_check = 0;
        {
            wake_sherpa_stats_t sh_st;
            wake_sherpa_stats(&wake, &sh_st);
            double min_speech_dur = (ipc.mode == IPC_MODE_MUSIC) ? 0.35 : 0.8;
            if (sh_st.confirm && sh_st.ready &&
                now >= wake.cooldown_until &&
                ipc.mode != IPC_MODE_SESSION && ipc.mode != IPC_MODE_MUTED &&
                fe_now_mono() >= ipc.suppress_until &&
                ((vad.in_speech && now - vad.speech_start_t >= min_speech_dur &&
                  now >= sherpa_seg_next_check) ||
                 (!vad.in_speech && sherpa_seg_next_check > 0))) {
                int seg_end_check = !vad.in_speech;
                long backlog = cap.mic_recv_total - cap.mic_total;
                if (!seg_end_check && backlog > RATE / 10) {
                    /* Capture is behind: shed the expendable
                     * fallback check first, retry shortly. */
                    sherpa_skip_backlog++;
                    sherpa_seg_next_check =
                        now + 0.5;
                } else {
                    gain_snap_t snap = gain_snapshot();
                    long epoch = wake_sherpa_submit(
                        &wake, WAKE_SHERPA_SEGMENT,
                        seg_end_check, -1, now);
                    if (epoch > 0) {
                        sherpa_snap = snap;
                        sherpa_snap_epoch = epoch;
                    }
                    sherpa_seg_next_check = seg_end_check ? 0 :
                        now + wake_sherpa_segment_interval(
                                  sh_st.decode_ms_last);
                }
            }
        }

        /* LED: wake flash overrides speech/idle indication.
         * With an ai client connected the ring belongs to ai. */
        if (use_led && !ipc_connected(&ipc)) {
            if (now < flash_until) {
                int phase_i = (int)((now - flash_start) / 0.15);
                led_set_all(&led, phase_i % 2 == 0 ? 220 : 0);
            } else {
                led_set_all(&led, vad.in_speech ? cfg->led_bright
                                                : cfg->idle_bright);
            }
        }

        if (cfg->stats_sec > 0 && fe_now_mono() >= next_stats) {
            next_stats = fe_now_mono() + cfg->stats_sec;
            wake_sherpa_stats_t sh_st;
            wake_sherpa_stats(&wake, &sh_st);
            double erle_win = (win_aec_frames > 0 && win_clean_ss > 0) ?
                10.0 * log10(win_raw_ss / win_clean_ss) : 0.0;
            double erle_cum = aec_mc_erle_cum_db(&aec);
            fe_log("STATS state=%s rms=%.1f win_max=%.1f peak=%.1f floor=%.1f thr=%.1f raw=%.1f ref=%.1f aec=%s ref_win=%.1fdB erle_win=%.1fdB/%.1fs erle_cum=%.1fdB/%.1fs ref_lag=%ld backlog=%ld backlog_max=%ld sherpa_dec=%ld sherpa_skip=%ld/%ld sherpa_ms=%.0f/%.0f zfill=%ld wtimeout=%ld events=%ld segments=%ld wakes=%ld xruns=%ld frames=%ld mww=%s mww_prob=%.3f mww_avg=%.3f mww_max=%.3f mww_trig=%ld mww_infers=%ld mww_lanes=%d mww_trig_lane=%d mww_probs=%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f mww_lane_max=%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f mww_lane_trig=%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld gain=%.1fdB feed=%.1fdB beam=%s sel=%d lock=%d ns=%d notch=%d bscore=%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f benergy=%.3g,%.3g,%.3g,%.3g,%.3g,%.3g,%.3g,%.3g dir=%d steer=%d peak=%.2f",
                   vad.in_speech ? "speech" : "idle", last_db, win_max_db,
                   last_peak_db, vad.floor_db, vad_threshold(&vad),
                   last_raw_db, last_ref_db,
                   aec.active ? (aec.engaged ? "engaged" : "bypass") : "off",
                   win_aec_frames > 0 ?
                       rms_db_of(win_ref_ss, win_aec_frames * FRAME) : -120.0,
                   erle_win, win_aec_frames * FRAME / (double)RATE,
                   erle_cum, aec.cum_frames * FRAME / (double)RATE,
                   cap.ref_total - cap.mic_recv_total,
                   cap.mic_recv_total - cap.mic_total, backlog_max,
                   sh_st.decodes, sh_st.skipped_busy,
                   sherpa_skip_backlog, sh_st.decode_ms_last,
                   sh_st.decode_ms_max, cap.ref_zero_fill,
                   cap.ref_wait_timeouts,
                   vad.events, vad.segments, wake.wakes,
                   xruns, frames, wake.lanes_ready ? "on" : "off", wake.last_prob,
                   wake.last_avg, wake.win_max_prob, wake.triggers,
                   wake.infers, wake.lanes_ready, wake.trigger_lane,
                   wake.lanes[0].last_prob, wake.lanes[1].last_prob,
                   wake.lanes[2].last_prob, wake.lanes[3].last_prob,
                   wake.lanes[4].last_prob, wake.lanes[5].last_prob,
                   wake.lanes[6].last_prob, wake.lanes[7].last_prob,
                   wake.lanes[0].win_max_prob,
                   wake.lanes[1].win_max_prob,
                   wake.lanes[2].win_max_prob,
                   wake.lanes[3].win_max_prob,
                   wake.lanes[4].win_max_prob,
                   wake.lanes[5].win_max_prob,
                   wake.lanes[6].win_max_prob,
                   wake.lanes[7].win_max_prob,
                   wake.lanes[0].triggers, wake.lanes[1].triggers,
                   wake.lanes[2].triggers, wake.lanes[3].triggers,
                   wake.lanes[4].triggers, wake.lanes[5].triggers,
                   wake.lanes[6].triggers, wake.lanes[7].triggers,
                   gain.gain_db, cfg->mww_gain_db,
                   beam_mode_name(beam.mode),
                   selector.selected, active_beam, ns_ran,
                   cfg->use_notch,
                   selector.last_score[0], selector.last_score[1],
                   selector.last_score[2], selector.last_score[3],
                   selector.last_score[4], selector.last_score[5],
                   selector.last_score[6], selector.last_score[7],
                   selector.last_energy[0], selector.last_energy[1],
                   selector.last_energy[2], selector.last_energy[3],
                   selector.last_energy[4], selector.last_energy[5],
                   selector.last_energy[6], selector.last_energy[7],
                   beam.best_dir, beam.steer_dir, beam.peak_ratio);
            wake_win_max_reset(&wake);
            backlog_max = 0;
            win_max_db = -120;
            win_raw_ss = win_clean_ss = win_ref_ss = 0; win_aec_frames = 0;
            if (dump_fp) fflush(dump_fp);
            if (mic_dump_fp) fflush(mic_dump_fp);
        }
    }

    wake_destroy(&wake);
    aec_mc_destroy(&aec);
    for (int k = 0; k < BEAM_NUM; k++)
        aec_webrtc_destroy(webrtc_aec[k]);
    if (dump_fp) fclose(dump_fp);
    if (mic_dump_fp) fclose(mic_dump_fp);
    if (use_led) led_set_all(&led, cfg->restore_bright);
    fe_log("STOP frames=%ld events=%ld segments=%ld wakes=%ld xruns=%ld floor=%.1fdBFS led_restored=%d aec_frames=%ld aec_bypass=%ld ref_active=%ld erle_cum=%.1fdB/%.1fs",
           frames, vad.events, vad.segments, wake.wakes,
           xruns, vad.floor_db, cfg->restore_bright,
           aec.frames, aec.bypass_frames, aec.ref_active_frames,
           aec_mc_erle_cum_db(&aec),
           aec.cum_frames * FRAME / (double)RATE);
    ipc_shutdown(&ipc, cfg->ipc_path);
    capture_close(&cap);
    return 0;
}
