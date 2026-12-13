/* aec_webrtc.h - C-callable 1-channel WebRTC AEC3 wrapper for
 * post-beamforming session audio (16 kHz, 20 ms = 2 x 10 ms APM frames).
 *
 * Used when aec_engine == "webrtc" during IPC_MODE_SESSION:
 *   conditioned 4-ch -> locked linear beam -> mono -> WebRTC AEC3.
 * Keeps idle 8-beam microWakeWord on SpeexDSP untouched and allows
 * live switching between "speex" and "webrtc" over IPC.
 */
#ifndef AEC_WEBRTC_H
#define AEC_WEBRTC_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct aec_webrtc aec_webrtc_t;

/* Create a 1-channel 16 kHz WebRTC AEC3 (+ NS, HPF off since capture.c
 * already high-passes) instance. Returns NULL on failure. */
aec_webrtc_t *aec_webrtc_create(void);

/* Destroy an instance (NULL-safe). */
void aec_webrtc_destroy(aec_webrtc_t *w);

/* Reinitialize filter state (call when locked beam direction changes). */
void aec_webrtc_reset(aec_webrtc_t *w);

/* Process one 20 ms (320-sample) mono frame in-place.
 *   mic_io:  320 float samples (conditioned beam output, ~[-2, 2])
 *   ref_in:  320 interleaved stereo float samples (ref_frame, L/R averaged)
 *   ref_gain: linear gain (includes AD82584F volume compensation)
 *   scale:   staging scale (e.g. 0.25 during session so peaks never clip s16)
 * Output is written back to mic_io on the original float scale. */
void aec_webrtc_process(aec_webrtc_t *w, float *mic_io,
                        const float *ref_in, double ref_gain,
                        double scale);

#ifdef __cplusplus
}
#endif

#endif
