/* frontend.h - wake audio frontend configuration + run loop.
 *
 * Configuration is converged into one struct with a defaults
 * table (frontend_config.c): env vars are read once as a
 * whole-table override entry, argv wins over env, and no
 * module reads getenv on its own. frontend_run() is the
 * orchestration loop only - capture -> aec_mc (per-mic)
 * -> beam_freq/selector -> gain -> vad/wake/ipc
 * (8.7 steps 1-5: split, per-mic AEC, one-shot wake gain,
 * frequency superdirective beam + post-filter mask,
 * MultiBfSelector-equivalent state machine). */
#ifndef FRONTEND_H
#define FRONTEND_H

typedef struct {
    const char *dev;
    const char *ref_dev;
    const char *aec_dump_path;
    const char *mic_dump_path;
    const char *mww_model_path;
    double mww_cutoff;
    int mww_window;
    double mww_gain_db;      /* fixed mww feed gain (gain.h) */
    const char *ipc_path;
    int use_stdin, use_led, use_beep;
    int led_bright, idle_bright, restore_bright;
    double margin_db, hyst_db;
    int hangover_frames;
    double stats_sec, duration;
    int use_aec;
    int ref_delay_ms;
    double ref_gain_db;
    double aec_gain_db;
    int aec_tail_ms;
    int aec_use_preprocess, aec_denoise;
    int aec_echo_suppress, aec_echo_suppress_active;
    int aec_noise_suppress;
    int beam_mode;
    int use_ns, use_notch;
    int nice;
    int sherpa_confirm_preset;
    int gain_segment_peak;   /* 1: wake gain from trigger
                              * segment snapshot (gain.h);
                              * 0: legacy 2 s ring peak at
                              * fire time (dual-run compare,
                              * WAKE_GAIN_SEGMENT=0) */
    int wake_record;         /* auto-record wake clips (web switch, default on) */
    const char *wake_record_dir;
} frontend_config_t;

void frontend_config_defaults(frontend_config_t *cfg);
/* Whole-table env override entry (WAKE_*), before argv. */
void frontend_config_from_env(frontend_config_t *cfg);
/* Apply WAKE_NICE result; called before argv parsing, as
 * before. */
void frontend_apply_nice(const frontend_config_t *cfg);
/* Parse argv over the current table. 0 ok, 2 usage error. */
int frontend_config_parse(frontend_config_t *cfg, int argc, char **argv);
int frontend_run(const frontend_config_t *cfg);

#endif
