/* mww_model: microWakeWord TFLite streaming inference for xiaoya-frontend.
 *
 * Wraps one quantized streaming microWakeWord model (e.g.
 * xiaoya_xiaoya.tflite, "小雅小雅") behind a small C interface:
 * create from a .tflite path, feed consecutive feature chunks,
 * get a wake probability per chunk, and run the manifest's
 * sliding-window-average + cutoff detection on top.
 *
 * Model contract (verified 2026-12-11 against
 * mww-train/models/xiaoya_xiaoya.tflite, 62400 bytes,
 * sha256 5204d696b863a0c24f06f25ae48ef6e39cc4d5c61df09bb11b8b0d6cdc963507,
 * identical to the training artifact
 * trained_models/xiaoya_xiaoya/tflite_stream_state_internal_quant/
 * stream_state_internal_quant.tflite):
 *
 *   inputs:  exactly 1 tensor, "serving_default_inputs:0",
 *            shape [1, 3, 40], int8,
 *            scale 0.10196079, zero_point -128
 *            => float feature range 0.0 .. 26.0
 *   outputs: exactly 1 tensor, "StatefulPartitionedCall_1:0",
 *            shape [1, 1], uint8,
 *            scale 0.00390625 (1/256), zero_point 0
 *            => probability = q / 256, max 255/256 = 0.996
 *
 * Streaming state -- the important part:
 *   This is a "stream_state_internal" model. The temporal state
 *   (6 variable/resource tensors, streaming/stream_{6..11}/states,
 *   holding per-layer history ring buffers of shapes
 *   [1,2,1,40], [1,4,1,32], [1,10,1,64], [1,14,1,64],
 *   [1,16,1,64], [1,22,1,64]) lives INSIDE the interpreter.
 *   It is NOT exposed as input/output tensors: there is nothing
 *   for the caller to save, feed back, or zero between calls.
 *   State advances automatically on every Invoke, so the caller
 *   must feed consecutive, non-overlapping chunks in stream
 *   order (3 feature frames per call; at the manifest's 10 ms
 *   feature step that is one call every 30 ms) and must call
 *   mww_reset() whenever the stream is discontinuous (capture
 *   restart, long mute/gap, after a detection + cooldown) so
 *   stale history cannot leak into the next utterance.
 *
 *   mww_reset() deletes and recreates the interpreter, which
 *   restores the variable tensors to the model's initial values
 *   exactly as a fresh process would see them (the state the
 *   offline evaluation measured). It deliberately does NOT use
 *   TfLiteInterpreterResetVariableTensors(): that API raw-zeroes
 *   the variable storage, but every state tensor here has
 *   zero_point -128, i.e. float 0.0 is encoded as raw -128, so
 *   raw-zeroing injects a large fake history (float 128*scale)
 *   instead of silence. Measured on desktop (ai_edge_litert and
 *   TF 2.22, same result): first Invoke on all-zero features
 *   gives output q=3 from a fresh interpreter but q=0 after
 *   reset_all_variables(). Interpreter recreation measured
 *   ~0.5 ms on the desktop; reset is a per-utterance event, not
 *   per-frame, so the cost is irrelevant next to correctness.
 *
 * Features:
 *   mww_feed() takes float features in the training scale:
 *   40-bin microfrontend output as produced by pymicro-features
 *   (float), equivalently uint16 frontend output * 0.0390625
 *   (microwakeword/inference.py). Nominal range 0..26, matching
 *   the input tensor's quantization range. Values outside the
 *   representable range are clamped during quantization.
 *   Quantization uses the tensor's own scale/zero_point with
 *   round-to-nearest: q = clamp(round(f / scale) + zero_point).
 *   (inference.py truncates instead of rounding; the difference
 *   is at most 1 LSB = 0.102 feature units, and rounding is the
 *   quantization the converter calibrated for.)
 *   The output probability is dequantized with the output
 *   tensor's scale/zero_point: p = (q - zero_point) * scale.
 *   (inference.py hardcodes 1/255; the tensor says 1/256, and
 *   the tensor wins. Difference is 0.4% relative.)
 *
 * Detection (manifest xiaoya_xiaoya.json: probability_cutoff
 * 0.85, sliding_window_size 5, feature_step_size 10 ms):
 *   MwwDetector keeps the last `window` probabilities and
 *   reports a detection when the window is full and its mean
 *   is >= cutoff. It is level-triggered: it keeps reporting 1
 *   on every push while the mean stays above cutoff, so after
 *   acting on a detection the caller should reset the detector
 *   (and normally the model too, after its cooldown) instead of
 *   relying on the detector to edge-trigger.
 *
 * Threading: one MwwModel is single-threaded state (the
 * interpreter plus its streaming history). Use it from one
 * thread only; the interpreter is created with 1 thread.
 *
 * Runtime: links against libtensorflowlite_c.so, expected in
 * the wake bundle (/usr/local/lib/wake/, on the binary's
 * rpath). No TFLite headers are needed to build: mww_model.c
 * carries the minimal C API subset.
 */
#ifndef MWW_MODEL_H
#define MWW_MODEL_H

#ifdef __cplusplus
extern "C" {
#endif

/* Manifest defaults for xiaoya_xiaoya (starting values; final
 * cutoff is set by on-device calibration, see
 * MWW-INTEGRATION.md). */
#define MWW_DEFAULT_CUTOFF 0.85f
#define MWW_DEFAULT_WINDOW 5

typedef struct MwwModel MwwModel;

/* Load a streaming microWakeWord .tflite model and allocate its
 * interpreter. Validates the contract above (single input
 * [1, frames, bins], single scalar output; int8/uint8/float32
 * tensors) but reads frames/bins and quantization parameters
 * from the model, so a future model with a different chunk size
 * works unchanged. Logs the tensor contract to stderr.
 * Returns NULL on any failure (caller should degrade, not die:
 * wake failure must never take down capture). */
MwwModel *mww_create(const char *model_path);

void mww_destroy(MwwModel *m);

/* Feature frames per feed call (3 for xiaoya_xiaoya) and bins
 * per frame (40). mww_feed() expects frames*bins floats,
 * row-major [frame][bin], oldest frame first. */
int mww_input_frames(const MwwModel *m);
int mww_input_bins(const MwwModel *m);

/* Feed one chunk of consecutive features and run inference.
 * On success returns 0 and stores the wake probability
 * (0..1) in *prob_out. On failure returns -1 and leaves
 * *prob_out untouched; repeated failures mean the interpreter
 * is broken and the caller should destroy/recreate the model. */
int mww_feed(MwwModel *m, const float *features, float *prob_out);

/* Reset streaming state to the model's initial state (see the
 * header comment for why this recreates the interpreter) so the
 * next chunk starts a fresh stream. Returns 0 on success, -1
 * if recreation failed (model is then unusable; destroy it). */
int mww_reset(MwwModel *m);

/* --- sliding-window detector (manifest cutoff rule) --- */

#define MWW_DETECTOR_MAX_WINDOW 32

typedef struct {
    float ring[MWW_DETECTOR_MAX_WINDOW];
    double sum;
    int window; /* probabilities averaged (1..MAX) */
    int count;  /* probabilities currently in the ring */
    int head;   /* next ring slot to overwrite */
    float cutoff;
} MwwDetector;

/* window is clamped to [1, MWW_DETECTOR_MAX_WINDOW]. */
void mww_detector_init(MwwDetector *d, int window, float cutoff);
void mww_detector_reset(MwwDetector *d);

/* Push one probability. Stores the current window mean in
 * *avg_out when avg_out is non-NULL (mean over the entries
 * present; before the window fills that is a partial mean,
 * useful for logging). Returns 1 when the window is full and
 * mean >= cutoff, else 0. Level-triggered, see header. */
int mww_detector_push(MwwDetector *d, float prob, float *avg_out);

/* Convenience: mww_feed() + mww_detector_push() in one call.
 * prob_out / avg_out may be NULL. Returns 1 on detection,
 * 0 on no detection, -1 on inference failure. */
int mww_feed_detect(MwwModel *m, MwwDetector *d,
                    const float *features,
                    float *prob_out, float *avg_out);

#ifdef __cplusplus
}
#endif

#endif /* MWW_MODEL_H */
