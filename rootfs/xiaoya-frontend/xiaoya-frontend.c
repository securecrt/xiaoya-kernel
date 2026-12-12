/* xiaoya-frontend: microWakeWord wake daemon (the slim design goal
 * from the start: one wake word, "小雅小雅", judged solely by
 * the resident microWakeWord model; no secondary confirmation).
 *
 * Resident PDM capture (hw:0,3, 4ch S32_LE 16k, direct ALSA PCM
 * ioctl, no libasound) + SpeexDSP AEC + energy VAD (LED/debug)
 * + microWakeWord (mel frontend + TFLite streaming model every
 * 30 ms, sliding-window cutoff 0.85). On trigger: WAKE log line,
 * LED flash, short low beep via aplay fork (standalone only),
 * 2.5 s cooldown so the beep / LED noise cannot retrigger.
 *
 * Module split (AUDIO-FRONTEND.md 8.7 step 1, behaviour
 * unchanged): capture / aec_mc / beam_freq / selector / vad /
 * gain / wake / ipc own their state; frontend.c only
 * orchestrates the current stage order; configuration is one
 * table in frontend_config.c. Offline regression:
 * ./run-golden.sh. Steps 1-5 done: split, per-mic AEC,
 * one-shot wake gain, frequency superdirective beam +
 * post-filter mask, MultiBfSelector state machine.
 *
 * Runtime bundle: /usr/local/lib/wake/ (toolchain glibc +
 * libstdc++, libtensorflowlite_c, xiaoya_xiaoya.tflite). The
 * binary's PT_INTERP and rpath point there, so the vendor
 * glibc-2.23 userland is untouched.
 */
#include "frontend.h"

int main(int argc, char **argv)
{
    frontend_config_t cfg;
    frontend_config_defaults(&cfg);
    frontend_config_from_env(&cfg);
    frontend_apply_nice(&cfg);
    int rc = frontend_config_parse(&cfg, argc, argv);
    if (rc != 0) return rc;
    return frontend_run(&cfg);
}
