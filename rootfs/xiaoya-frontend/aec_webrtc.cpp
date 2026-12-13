/* aec_webrtc.cpp - 1-channel 16 kHz WebRTC AEC3 wrapper (webrtc-audio-processing 2.1). */
#include "aec_webrtc.h"

#include <cmath>
#include <cstdint>
#include "api/scoped_refptr.h"
#include <webrtc/modules/audio_processing/include/audio_processing.h>

static constexpr int kRate = 16000;
static constexpr int kSubFrame = 160; /* 10 ms APM frame */
static constexpr int kFrame = 320;    /* 20 ms frontend frame = 2 x 10 ms */

struct aec_webrtc {
    rtc::scoped_refptr<webrtc::AudioProcessing> apm;
};

static inline int16_t clamp_s16(double v) {
    if (v > 32767.0) return 32767;
    if (v < -32768.0) return -32768;
    return static_cast<int16_t>(lrint(v));
}

static rtc::scoped_refptr<webrtc::AudioProcessing> make_apm() {
    rtc::scoped_refptr<webrtc::AudioProcessing> apm =
        webrtc::AudioProcessingBuilder().Create();
    if (!apm) return nullptr;
    webrtc::AudioProcessing::Config cfg;
    cfg.echo_canceller.enabled = true;
    cfg.echo_canceller.mobile_mode = false; /* full AEC3 */
    cfg.noise_suppression.enabled = false;  /* AEC3 has built-in residual echo suppressor; extra NS crushed nearend barge-in voice */
    cfg.high_pass_filter.enabled = false;   /* capture.c already high-passes */
    cfg.gain_controller1.enabled = false;
    cfg.gain_controller2.enabled = false;
    apm->ApplyConfig(cfg);
    return apm;
}

extern "C" {

aec_webrtc_t *aec_webrtc_create(void) {
    auto *w = new (std::nothrow) aec_webrtc();
    if (!w) return nullptr;
    w->apm = make_apm();
    if (!w->apm) {
        delete w;
        return nullptr;
    }
    return w;
}

void aec_webrtc_destroy(aec_webrtc_t *w) {
    delete w;
}

void aec_webrtc_reset(aec_webrtc_t *w) {
    if (!w) return;
    w->apm = make_apm();
}

void aec_webrtc_process(aec_webrtc_t *w, float *mic_io,
                        const float *ref_in, double ref_gain,
                        double scale) {
    if (!w || !w->apm) return;
    webrtc::StreamConfig sc(kRate, 1);
    /* Use 0.125 headroom scale (8.0 FS headroom) so max-volume echo
     * (raw ~ -0.7 dBFS * BEAM_OUT_GAIN 2.0 -> peak ~5 FS) + loud
     * user barge-in voice never hard-clips int16_t; quantization
     * floor is ~-78 dBFS (20 dB below room mic floor), and inv
     * restores the exact original float amplitude. */
    (void)scale;
    const double eff_scale = 0.125;
    const double fwd = 32768.0 * eff_scale;
    const double inv = 1.0 / fwd;
    const double ref_mul = 32768.0 * ref_gain * eff_scale;

    int16_t play[kSubFrame];
    int16_t rec[kSubFrame];

    for (int sub = 0; sub < kFrame; sub += kSubFrame) {
        for (int i = 0; i < kSubFrame; i++) {
            int idx = sub + i;
            double r = 0.5 * (static_cast<double>(ref_in[idx * 2]) +
                              static_cast<double>(ref_in[idx * 2 + 1]));
            play[i] = clamp_s16(r * ref_mul);
            rec[i] = clamp_s16(static_cast<double>(mic_io[idx]) * fwd);
        }
        w->apm->ProcessReverseStream(play, sc, sc, play);
        w->apm->ProcessStream(rec, sc, sc, rec);
        for (int i = 0; i < kSubFrame; i++) {
            mic_io[sub + i] = static_cast<float>(rec[i] * inv);
        }
    }
}

} /* extern "C" */
