/* beam_replay.c - offline full-chain replay for mww beam-domain
 * training-data generation. Host tool, not shipped in rootfs.
 *
 * Protocol (stdin/stdout, binary, little-endian):
 *   in : uint32 n_samples, then n_samples*4 float32 interleaved
 *        raw mic FS samples (before 4.5x conditioning), 16 kHz.
 *        n_samples must be a multiple of FRAME (320). Repeat
 *        until EOF; chain state resets per clip.
 *   out: n_samples*9 float32 interleaved: beam lanes 0..7 then
 *        selector mono, after the exact product feed scaling
 *        (feed gain 0 dB + soft-knee 0.732/1.0, wake.c).
 *
 * Chain = product chain with silent reference:
 *   capture_condition (4.5x + HP + notch)
 *   -> aec_mc_process (per-mic AEC/NS, ref=0 stock shortcut)
 *   -> beam_frame eight -> selector mono.
 * Config = frontend_config_defaults (stock-copied params).
 *
 * Build (desktop):
 *   gcc -O2 -Wall -Wextra -I../aec/include -o beam_replay \
 *     beam_replay.c fe_common.c capture.c aec_mc.c beam_freq.c \
 *     selector.c vad.c gain.c ipc.c frontend_config.c \
 *     mww_frontend.c ../aec/build-host/libspeexdsp.a -lm -lpthread
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include "frontend.h"
#include "capture.h"
#include "aec_mc.h"
#include "beam_freq.h"
#include "selector.h"
#include "fe_common.h"

int main(void)
{
    /* fe_log writes to stdout; binary protocol needs it clean.
     * Save real stdout for data, send logs to stderr. */
    int data_fd = dup(STDOUT_FILENO);
    dup2(STDERR_FILENO, STDOUT_FILENO);
    FILE *data_out = fdopen(data_fd, "wb");
    frontend_config_t cfg;
    frontend_config_defaults(&cfg);

    /* large stdio buffers: clips are ~0.5 MB in, ~1.1 MB out */
    static char inbuf[1 << 20], outbuf[1 << 20];
    setvbuf(stdin, inbuf, _IOFBF, sizeof inbuf);
    setvbuf(data_out, outbuf, _IOFBF, sizeof outbuf);

    uint32_t n;
    while (fread(&n, sizeof n, 1, stdin) == 1) {
        if (n == 0 || n % FRAME != 0 || n > RATE * 300) {
            fprintf(stderr, "beam_replay: bad n=%u\n", n);
            return 1;
        }
        float *raw = malloc((size_t)n * CHANNELS * sizeof(float));
        float *out = malloc((size_t)n * 9 * sizeof(float));
        if (!raw || !out) return 1;
        if (fread(raw, sizeof(float), (size_t)n * CHANNELS, stdin)
                != (size_t)n * CHANNELS) {
            fprintf(stderr, "beam_replay: short read\n");
            return 1;
        }

        capture_t cap; memset(&cap, 0, sizeof cap);
        capture_init(&cap, cfg.use_notch);
        capture_notch_init(&cap); /* only capture_open does this in product */
        aec_mc_config_t acfg = {
            .use_ns = cfg.use_ns,
            .use_preprocess = cfg.aec_use_preprocess,
            .denoise = cfg.aec_denoise,
            .echo_suppress = cfg.aec_echo_suppress,
            .echo_suppress_active = cfg.aec_echo_suppress_active,
            .noise_suppress = cfg.aec_noise_suppress,
            .tail_samples = cfg.aec_tail_ms * RATE / 1000,
        };
        aec_mc_t aec; memset(&aec, 0, sizeof aec);
        aec_mc_init(&aec, &acfg);
        if (aec_mc_start(&aec) != 0) {
            fprintf(stderr, "beam_replay: aec start failed\n");
            return 1;
        }
        aec.active = 1; /* frontend.c sets this after start */
        beam_t beam; memset(&beam, 0, sizeof beam);
        beam_init(&beam, BEAM_EIGHT);
        selector_t selector; memset(&selector, 0, sizeof selector);
        selector_init(&selector);

        double feed_gain = pow(10.0, cfg.mww_gain_db / 20.0);
        for (uint32_t base = 0; base < n; base += FRAME) {
            int32_t buf[FRAME * CHANNELS];
            for (int i = 0; i < FRAME * CHANNELS; i++) {
                double v = raw[base * CHANNELS + i] * 2147483648.0;
                if (v > 2147483647.0) v = 2147483647.0;
                else if (v < -2147483648.0) v = -2147483648.0;
                buf[i] = (int32_t)v;
            }
            float ch_frame[FRAME * CHANNELS];
            double raw_rms_db = capture_condition(&cap, buf, ch_frame);
            float ref_frame[FRAME * REF_CHANNELS] = {0};
            double ref_rms_db = -120.0;
            aec_mc_ref_update(&aec, ref_rms_db);
            float clean_ch[FRAME * CHANNELS], raw_ch[FRAME * CHANNELS];
            float ref_dly[FRAME * REF_CHANNELS], mono[FRAME];
            int aec_ran = 0, ns_ran = 0;
            aec_mc_process(&aec, ch_frame, ref_frame, 1.0, 1.0,
                           ref_rms_db, raw_rms_db, clean_ch, raw_ch,
                           ref_dly, &aec_ran, &ns_ran);
            if (beam_frame(&beam, clean_ch, FRAME, mono)) {
                for (int h = 0; h < beam.hop_count; h++)
                    selector_hop(&selector, beam.hop_energy[h]);
                selector_mono(&selector, beam.out8, FRAME, mono);
            }
            for (int i = 0; i < FRAME; i++) {
                for (int k = 0; k < BEAM_NUM; k++)
                    out[(base + i) * 9 + k] = (float)soft_knee(
                        beam.out8[k][i] * feed_gain, 0.732, 1.0);
                out[(base + i) * 9 + 8] = (float)soft_knee(
                    mono[i] * feed_gain, 0.732, 1.0);
            }
        }
        aec_mc_destroy(&aec);
        if (fwrite(out, sizeof(float), (size_t)n * 9, data_out) != (size_t)n * 9) { fprintf(stderr, "beam_replay: short write\n"); return 1; }
        fflush(data_out);
        free(raw);
        free(out);
    }
    return 0;
}
