/* frontend_config.c - the one configuration table.
 * Defaults + WAKE_* env override + argv, in that order,
 * exactly as the old main() read them. No other module
 * reads getenv. */
#define _GNU_SOURCE
#include "frontend.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include "beam_freq.h"
#include "mww_model.h"

void frontend_config_defaults(frontend_config_t *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->dev = "/dev/snd/pcmC0D3c";
    cfg->ref_dev = "/dev/snd/pcmC0D4c";
    cfg->mww_model_path = "/usr/local/lib/wake/model/xiaoya_xiaoya.tflite";
    cfg->mww_cutoff = MWW_DEFAULT_CUTOFF;
    cfg->mww_window = MWW_DEFAULT_WINDOW;
    cfg->mww_gain_db = 0.0;   /* fixed mww feed gain. Stock
                               * has no feed gain (11.6); with
                               * the beam on the stock x2 scale
                               * (BEAM_OUT_GAIN) 0 dB here equals
                               * the previous +6 dB feed on the
                               * 1x mono, inside the offline-best
                               * 0-6 dB (pre-x2) band and furthest
                               * from the soft knee for near
                               * speech. 24 dB (old mono scale)
                               * was worst offline and clipped. */
    cfg->ipc_path = "/run/xiaoya-audio.sock";
    cfg->use_led = 1;
    cfg->use_beep = 1;
    cfg->led_bright = 48;
    cfg->idle_bright = 0;
    cfg->restore_bright = 12;
    cfg->margin_db = 12.0;
    cfg->hyst_db = 4.0;
    cfg->hangover_frames = 25;        /* 500 ms */
    cfg->stats_sec = 10.0;
    cfg->duration = 0;
    cfg->use_aec = 1;
    cfg->ref_delay_ms = 0;    /* ref is now paired via cap->align_offset
                                 (measured ref_total - mic_recv_total at
                                 startup), which cancels the variable
                                 35-68ms mic/ref open gap automatically;
                                 true DAC+acoustic delay (~3ms, +47 samples)
                                 lands directly at the head of the 96ms
                                 Speex AEC tail (causal, ~17+ dB ERLE). */
    cfg->ref_gain_db = 0.0;
    cfg->aec_gain_db = 0.0;    /* mic+ref common staging gain;
                                  gain ranging (aec_mc.h, 11.6)
                                  steps the scale down before
                                  any block clips, mic/ref
                                  relative +13.06 dB preserved. */
    cfg->aec_tail_ms = 96;    /* 1536 = 6x256. Stock tail is
                                 1024/64ms with reference in the
                                 same stream as the mics; our
                                 measured bulk delay is 49ms and
                                 ref_delay shifts the reference
                                 40ms early, so the tail window
                                 is ref+40..136ms, keeping the
                                 measured ~100ms coverage from
                                 echo onset (+9ms). See aec_mc.h */
    cfg->aec_use_preprocess = 1;
    cfg->aec_denoise = 1;
    cfg->aec_echo_suppress = -40;        /* single-talk residual suppress */
    cfg->aec_echo_suppress_active = -6;  /* double-talk (user barge-in): keep
                                            user voice +9 dB louder than -15 dB
                                            stock now that causal linear AEC
                                            cancels 25-34 dB before preprocess */
    cfg->aec_noise_suppress = -5;        /* stock NS floor */
    cfg->beam_mode = BEAM_EIGHT;  /* stock 8 output beams */
    cfg->use_ns = 1;
    cfg->use_notch = 1;
    cfg->nice = -5;
    cfg->gain_segment_peak = 1;
    cfg->wake_record = 1;
    cfg->wake_record_dir = "/usr/local/share/wake-data";
}

void frontend_config_from_env(frontend_config_t *cfg)
{
    const char *env;
    if ((env = getenv("WAKE_NICE")) != NULL) cfg->nice = atoi(env);
    if ((env = getenv("WAKE_REF_DELAY_MS")) != NULL)
        cfg->ref_delay_ms = atoi(env);
    if ((env = getenv("WAKE_REF_GAIN_DB")) != NULL)
        cfg->ref_gain_db = atof(env);
    if ((env = getenv("WAKE_AEC")) != NULL && !strcmp(env, "0"))
        cfg->use_aec = 0;
    if ((env = getenv("WAKE_BEAM_MODE")) != NULL) {
        if (!strcmp(env, "eight")) cfg->beam_mode = BEAM_EIGHT;
        else if (!strcmp(env, "mean")) cfg->beam_mode = BEAM_MEAN;
        else if (!strcmp(env, "single")) cfg->beam_mode = BEAM_SINGLE;
    } else if ((env = getenv("WAKE_BEAM")) != NULL && env[0] == '0')
        cfg->beam_mode = BEAM_MEAN;   /* legacy switch */
    if ((env = getenv("WAKE_NS")) != NULL && !strcmp(env, "0"))
        cfg->use_ns = 0;
    if ((env = getenv("WAKE_NOTCH")) != NULL && !strcmp(env, "0"))
        cfg->use_notch = 0;
    if ((env = getenv("WAKE_SHERPA_CONFIRM")) != NULL &&
        !strcmp(env, "1"))
        cfg->sherpa_confirm_preset = 1;
    if ((env = getenv("WAKE_GAIN_SEGMENT")) != NULL &&
        !strcmp(env, "0"))
        cfg->gain_segment_peak = 0;
    if ((env = getenv("WAKE_RECORD")) != NULL && !strcmp(env, "0"))
        cfg->wake_record = 0;
    if ((env = getenv("WAKE_RECORD_DIR")) != NULL && env[0])
        cfg->wake_record_dir = env;
}

void frontend_apply_nice(const frontend_config_t *cfg)
{
    /* Capture loop priority: modest nice boost so AEC/mww frame
     * deadlines win against background work (music decode, web,
     * sherpa lazy-load). Deliberately not SCHED_FIFO: the loop
     * does blocking ALSA/socket IO and a FIFO bug could starve
     * the whole box; nice -5 on 4 cores is enough headroom
     * (idle load ~5.6% of one core, xruns=0). No CPU pinning:
     * migration is harmless and pinning would fight the sherpa
     * load thread. WAKE_NICE overrides (0 disables). */
    int want_nice = cfg->nice;
    if (want_nice < -20) want_nice = -20;
    if (want_nice > 19) want_nice = 19;
    errno = 0;
    if (setpriority(PRIO_PROCESS, 0, want_nice) == 0)
        fprintf(stderr, "[xiaoya-frontend] nice=%d\n", want_nice);
    else
        fprintf(stderr, "[xiaoya-frontend] setpriority(%d) failed: %s\n",
                want_nice, strerror(errno));
}

int frontend_config_parse(frontend_config_t *cfg, int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--stdin")) cfg->use_stdin = 1;
        else if (!strcmp(argv[i], "--no-led")) cfg->use_led = 0;
        else if (!strcmp(argv[i], "--no-beep")) cfg->use_beep = 0;
        else if (!strcmp(argv[i], "--no-aec")) cfg->use_aec = 0;
        else if (!strcmp(argv[i], "--beam-mode") && i + 1 < argc) {
            const char *m = argv[++i];
            cfg->beam_mode = !strcmp(m, "eight") ? BEAM_EIGHT :
                             !strcmp(m, "mean") ? BEAM_MEAN : BEAM_SINGLE;
        }
        else if (!strcmp(argv[i], "--ns")) cfg->use_ns = 1;
        else if (!strcmp(argv[i], "--no-ns")) cfg->use_ns = 0;
        else if (!strcmp(argv[i], "--notch")) cfg->use_notch = 1;
        else if (!strcmp(argv[i], "--no-notch")) cfg->use_notch = 0;
        else if (!strcmp(argv[i], "--mww-model") && i + 1 < argc) cfg->mww_model_path = argv[++i];
        else if (!strcmp(argv[i], "--mww-cutoff") && i + 1 < argc) cfg->mww_cutoff = atof(argv[++i]);
        else if (!strcmp(argv[i], "--mww-window") && i + 1 < argc) cfg->mww_window = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--mww-gain-db") && i + 1 < argc) cfg->mww_gain_db = atof(argv[++i]);
        else if (!strcmp(argv[i], "--socket") && i + 1 < argc) cfg->ipc_path = argv[++i];
        else if (!strcmp(argv[i], "--aec")) cfg->use_aec = 1;
        else if (!strcmp(argv[i], "--no-aec-preprocess")) cfg->aec_use_preprocess = 0;
        else if (!strcmp(argv[i], "--aec-denoise")) cfg->aec_denoise = 1;
        else if (!strcmp(argv[i], "--no-aec-denoise")) cfg->aec_denoise = 0;
        else if (!strcmp(argv[i], "--device") && i + 1 < argc) cfg->dev = argv[++i];
        else if (!strcmp(argv[i], "--ref-device") && i + 1 < argc) cfg->ref_dev = argv[++i];
        else if (!strcmp(argv[i], "--ref-delay-ms") && i + 1 < argc) cfg->ref_delay_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ref-gain-db") && i + 1 < argc) cfg->ref_gain_db = atof(argv[++i]);
        else if (!strcmp(argv[i], "--aec-gain-db") && i + 1 < argc) cfg->aec_gain_db = atof(argv[++i]);
        else if (!strcmp(argv[i], "--aec-tail-ms") && i + 1 < argc) cfg->aec_tail_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--aec-echo-suppress") && i + 1 < argc) cfg->aec_echo_suppress = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--aec-echo-suppress-active") && i + 1 < argc) cfg->aec_echo_suppress_active = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--aec-noise-suppress") && i + 1 < argc) cfg->aec_noise_suppress = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--aec-dump") && i + 1 < argc) cfg->aec_dump_path = argv[++i];
        else if (!strcmp(argv[i], "--mic-dump") && i + 1 < argc) cfg->mic_dump_path = argv[++i];
        else if (!strcmp(argv[i], "--led-bright") && i + 1 < argc) cfg->led_bright = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--idle-bright") && i + 1 < argc) cfg->idle_bright = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--restore-bright") && i + 1 < argc) cfg->restore_bright = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--margin-db") && i + 1 < argc) cfg->margin_db = atof(argv[++i]);
        else if (!strcmp(argv[i], "--hangover-ms") && i + 1 < argc) cfg->hangover_frames = atoi(argv[++i]) / 20;
        else if (!strcmp(argv[i], "--stats-sec") && i + 1 < argc) cfg->stats_sec = atof(argv[++i]);
        else if (!strcmp(argv[i], "--duration") && i + 1 < argc) cfg->duration = atof(argv[++i]);
        else {
            fprintf(stderr,
              "usage: xiaoya-frontend [--device /dev/snd/pcmC0D3c] [--stdin] [--no-led] [--no-beep]\n"
              "  [--mww-model FILE] [--mww-cutoff F] [--mww-window N] [--mww-gain-db F]\n"
              "  [--led-bright N] [--idle-bright N] [--restore-bright N]\n"
              "  [--margin-db F] [--hangover-ms N] [--stats-sec F] [--duration SEC]\n"
              "  [--no-aec] [--ref-device /dev/snd/pcmC0D4c] [--ref-delay-ms N]\n"
              "  [--ref-gain-db F] [--aec-gain-db F] [--aec-tail-ms N]\n"
              "  [--no-aec-preprocess] [--aec-denoise] [--aec-dump FILE]\n"
              "  [--aec-echo-suppress N] [--aec-echo-suppress-active N] [--aec-noise-suppress N]\n"
              "  [--beam-mode mean|single|eight] [--ns|--no-ns] [--notch|--no-notch]\n");
            return 2;
        }
    }
    if (cfg->hangover_frames < 1) cfg->hangover_frames = 1;
    if (cfg->aec_tail_ms < 20) cfg->aec_tail_ms = 20;
    if (cfg->aec_tail_ms > 500) cfg->aec_tail_ms = 500;
    return 0;
}
