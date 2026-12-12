/* mww_model implementation. See mww_model.h for the model
 * contract, streaming-state semantics, and detection rule. */
#include "mww_model.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- TensorFlow Lite C API (subset) ----------
 * Minimal declarations copied from the tflite buildkit headers
 * (tensorflow/lite/core/c/c_api.h + c_api_types.h, the kit in
 * /tmp/wake-eval/tflite-kit) so xiaoya-frontend builds without an
 * include path into an eval artifact that may be wiped. The C
 * API is ABI-stable; these declarations must match
 * libtensorflowlite_c.so in the wake bundle. */
typedef struct TfLiteModel TfLiteModel;
typedef struct TfLiteInterpreter TfLiteInterpreter;
typedef struct TfLiteInterpreterOptions TfLiteInterpreterOptions;
typedef struct TfLiteTensor TfLiteTensor;
typedef struct TfLiteDelegate TfLiteDelegate;
typedef struct {
    int32_t num_threads;
    uint32_t flags;
    void *weights_cache;
    _Bool handle_variable_ops;
    const char *experimental_weight_cache_file_path;
} TfLiteXNNPackDelegateOptions;

typedef enum {
    kTfLiteOk = 0,
    kTfLiteError = 1,
} TfLiteStatus;

typedef enum {
    kTfLiteFloat32 = 1,
    kTfLiteUInt8 = 3,
    kTfLiteInt8 = 9,
} TfLiteType;

typedef struct {
    float scale;
    int32_t zero_point;
} TfLiteQuantizationParams;

const char *TfLiteVersion(void);
TfLiteModel *TfLiteModelCreateFromFile(const char *model_path);
void TfLiteModelDelete(TfLiteModel *model);
TfLiteInterpreterOptions *TfLiteInterpreterOptionsCreate(void);
void TfLiteInterpreterOptionsDelete(TfLiteInterpreterOptions *options);
void TfLiteInterpreterOptionsSetNumThreads(
    TfLiteInterpreterOptions *options, int32_t num_threads);
void TfLiteInterpreterOptionsAddDelegate(
    TfLiteInterpreterOptions *options, TfLiteDelegate *delegate);
TfLiteXNNPackDelegateOptions TfLiteXNNPackDelegateOptionsDefault(void);
TfLiteDelegate *TfLiteXNNPackDelegateCreate(
    const TfLiteXNNPackDelegateOptions *options);
void TfLiteXNNPackDelegateDelete(TfLiteDelegate *delegate);
TfLiteInterpreter *TfLiteInterpreterCreate(
    const TfLiteModel *model,
    const TfLiteInterpreterOptions *optional_options);
void TfLiteInterpreterDelete(TfLiteInterpreter *interpreter);
TfLiteStatus TfLiteInterpreterAllocateTensors(
    TfLiteInterpreter *interpreter);
TfLiteStatus TfLiteInterpreterInvoke(TfLiteInterpreter *interpreter);
int32_t TfLiteInterpreterGetInputTensorCount(
    const TfLiteInterpreter *interpreter);
int32_t TfLiteInterpreterGetOutputTensorCount(
    const TfLiteInterpreter *interpreter);
TfLiteTensor *TfLiteInterpreterGetInputTensor(
    const TfLiteInterpreter *interpreter, int32_t input_index);
const TfLiteTensor *TfLiteInterpreterGetOutputTensor(
    const TfLiteInterpreter *interpreter, int32_t output_index);
TfLiteType TfLiteTensorType(const TfLiteTensor *tensor);
int32_t TfLiteTensorNumDims(const TfLiteTensor *tensor);
int32_t TfLiteTensorDim(const TfLiteTensor *tensor, int32_t dim_index);
size_t TfLiteTensorByteSize(const TfLiteTensor *tensor);
void *TfLiteTensorData(const TfLiteTensor *tensor);
const char *TfLiteTensorName(const TfLiteTensor *tensor);
TfLiteQuantizationParams TfLiteTensorQuantizationParams(
    const TfLiteTensor *tensor);

/* ---------- model ---------- */

struct MwwModel {
    TfLiteModel *model;
    TfLiteInterpreterOptions *options;
    TfLiteDelegate *delegate;
    TfLiteInterpreter *interp;
    TfLiteTensor *input;
    const TfLiteTensor *output;
    int frames;
    int bins;
    TfLiteType in_type;
    TfLiteType out_type;
    float in_scale;
    int32_t in_zero_point;
    float out_scale;
    int32_t out_zero_point;
};

static const char *type_name(TfLiteType t)
{
    switch (t) {
    case kTfLiteFloat32: return "float32";
    case kTfLiteUInt8:   return "uint8";
    case kTfLiteInt8:    return "int8";
    default:             return "other";
    }
}

static int type_supported(TfLiteType t)
{
    return t == kTfLiteFloat32 || t == kTfLiteUInt8 || t == kTfLiteInt8;
}

/* Create + allocate a fresh interpreter and (re)bind the tensor
 * pointers and quantization parameters. This is also the reset
 * path: a fresh interpreter carries the model's initial
 * streaming state. Returns 0 on success. */
static int bind_interpreter(MwwModel *m)
{
    m->interp = TfLiteInterpreterCreate(m->model, m->options);
    if (!m->interp) {
        fprintf(stderr, "mww: TfLiteInterpreterCreate failed\n");
        return -1;
    }
    if (TfLiteInterpreterAllocateTensors(m->interp) != kTfLiteOk) {
        fprintf(stderr, "mww: AllocateTensors failed\n");
        goto fail;
    }
    if (TfLiteInterpreterGetInputTensorCount(m->interp) != 1 ||
        TfLiteInterpreterGetOutputTensorCount(m->interp) != 1) {
        fprintf(stderr, "mww: expected 1 input / 1 output tensor, got %d/%d\n",
                TfLiteInterpreterGetInputTensorCount(m->interp),
                TfLiteInterpreterGetOutputTensorCount(m->interp));
        goto fail;
    }
    m->input = TfLiteInterpreterGetInputTensor(m->interp, 0);
    m->output = TfLiteInterpreterGetOutputTensor(m->interp, 0);
    /* Delegate (XNNPACK) tensors may not expose data pointers
     * until first invoke; mww_feed re-fetches and checks. */
    if (!m->input || !m->output) {
        fprintf(stderr, "mww: tensor data unavailable after allocate\n");
        goto fail;
    }

    /* Input: [1, frames, bins] (a bare [frames, bins] is also
     * accepted). Anything else is not a streaming mww model. */
    int nd = TfLiteTensorNumDims(m->input);
    int frames, bins;
    if (nd == 3 && TfLiteTensorDim(m->input, 0) == 1) {
        frames = TfLiteTensorDim(m->input, 1);
        bins = TfLiteTensorDim(m->input, 2);
    } else if (nd == 2) {
        frames = TfLiteTensorDim(m->input, 0);
        bins = TfLiteTensorDim(m->input, 1);
    } else {
        fprintf(stderr, "mww: unsupported input rank %d\n", nd);
        goto fail;
    }
    if (frames <= 0 || bins <= 0) {
        fprintf(stderr, "mww: bad input shape %dx%d\n", frames, bins);
        goto fail;
    }
    /* Output must be a single probability value. */
    long out_elems = 1;
    for (int i = 0; i < TfLiteTensorNumDims(m->output); i++)
        out_elems *= TfLiteTensorDim(m->output, i);
    if (out_elems != 1) {
        fprintf(stderr, "mww: output is not scalar (%ld elems)\n",
                out_elems);
        goto fail;
    }

    m->in_type = TfLiteTensorType(m->input);
    m->out_type = TfLiteTensorType(m->output);
    if (!type_supported(m->in_type) || !type_supported(m->out_type)) {
        fprintf(stderr, "mww: unsupported tensor types in=%d out=%d\n",
                (int)m->in_type, (int)m->out_type);
        goto fail;
    }
    TfLiteQuantizationParams iq =
        TfLiteTensorQuantizationParams(m->input);
    TfLiteQuantizationParams oq =
        TfLiteTensorQuantizationParams(m->output);
    if ((m->in_type != kTfLiteFloat32 && iq.scale <= 0.0f) ||
        (m->out_type != kTfLiteFloat32 && oq.scale <= 0.0f)) {
        fprintf(stderr, "mww: quantized tensor without scale\n");
        goto fail;
    }
    /* On reset the contract must not silently change. */
    if (m->frames && (frames != m->frames || bins != m->bins)) {
        fprintf(stderr, "mww: input shape changed across reset\n");
        goto fail;
    }
    m->frames = frames;
    m->bins = bins;
    m->in_scale = iq.scale;
    m->in_zero_point = iq.zero_point;
    m->out_scale = oq.scale;
    m->out_zero_point = oq.zero_point;
    return 0;

fail:
    TfLiteInterpreterDelete(m->interp);
    m->interp = NULL;
    m->input = NULL;
    m->output = NULL;
    return -1;
}

static int create_options(MwwModel *m)
{
    m->options = TfLiteInterpreterOptionsCreate();
    if (!m->options) {
        fprintf(stderr, "mww: cannot create interpreter options\n");
        return -1;
    }
    /* One thread: inference is ~26k params every 30 ms; extra
     * threads only add wakeups on the single-core budget. */
    TfLiteInterpreterOptionsSetNumThreads(m->options, 1);
    /* XNNPACK: the reference int8 kernels cost ~1.5 ms/invoke on
     * Cortex-A53 (~5% of a core at 33 invokes/s); XNNPACK's NEON
     * QS8 kernels are the intended path for this model class.
     * Variable operators flag is required for the streaming
     * state (VAR_HANDLE/READ/ASSIGN_VARIABLE). WAKE_MWW_XNNPACK=0
     * disables for A/B; creation failure falls back silently to
     * reference kernels. */
    {
        const char *env = getenv("WAKE_MWW_XNNPACK");
        if (!env || strcmp(env, "0") != 0) {
            TfLiteXNNPackDelegateOptions xo =
                TfLiteXNNPackDelegateOptionsDefault();
            xo.num_threads = 1;
            xo.flags |= 0x00000001u /* QS8 */ | 0x00000010u /* VARIABLE_OPERATORS */;
            m->delegate = TfLiteXNNPackDelegateCreate(&xo);
            if (m->delegate)
                TfLiteInterpreterOptionsAddDelegate(m->options, m->delegate);
            else
                fprintf(stderr, "mww: XNNPACK delegate create failed, reference kernels\n");
        }
    }
    return 0;
}

static void destroy_options(MwwModel *m)
{
    if (m->delegate)
        TfLiteXNNPackDelegateDelete(m->delegate);
    m->delegate = NULL;
    if (m->options)
        TfLiteInterpreterOptionsDelete(m->options);
    m->options = NULL;
}

MwwModel *mww_create(const char *model_path)
{
    if (!model_path)
        return NULL;
    MwwModel *m = calloc(1, sizeof(*m));
    if (!m)
        return NULL;
    m->model = TfLiteModelCreateFromFile(model_path);
    if (!m->model) {
        fprintf(stderr, "mww: cannot load model %s\n", model_path);
        free(m);
        return NULL;
    }
    if (create_options(m) != 0) {
        TfLiteModelDelete(m->model);
        free(m);
        return NULL;
    }
    if (bind_interpreter(m) != 0) {
        mww_destroy(m);
        return NULL;
    }
    fprintf(stderr,
            "mww: %s (tflite %s) input %s [%d,%d] %s scale=%g zp=%d, "
            "output %s %s scale=%g zp=%d\n",
            model_path, TfLiteVersion(),
            TfLiteTensorName(m->input), m->frames, m->bins,
            type_name(m->in_type), (double)m->in_scale,
            (int)m->in_zero_point,
            TfLiteTensorName(m->output), type_name(m->out_type),
            (double)m->out_scale, (int)m->out_zero_point);
    return m;
}

void mww_destroy(MwwModel *m)
{
    if (!m)
        return;
    if (m->interp)
        TfLiteInterpreterDelete(m->interp);
    destroy_options(m);
    if (m->model)
        TfLiteModelDelete(m->model);
    free(m);
}

int mww_input_frames(const MwwModel *m)
{
    return m ? m->frames : 0;
}

int mww_input_bins(const MwwModel *m)
{
    return m ? m->bins : 0;
}

int mww_reset(MwwModel *m)
{
    if (!m || !m->model)
        return -1;
    /* Recreate rather than ResetVariableTensors: raw-zeroing
     * the state storage is not float-zero for this model
     * (zero_point -128). See mww_model.h. */
    if (m->interp)
        TfLiteInterpreterDelete(m->interp);
    m->interp = NULL;
    m->input = NULL;
    m->output = NULL;
    destroy_options(m);
    if (create_options(m) != 0)
        return -1;
    return bind_interpreter(m);
}

int mww_feed(MwwModel *m, const float *features, float *prob_out)
{
    if (!m || !m->interp || !features || !prob_out)
        return -1;
    const int n = m->frames * m->bins;
    void *in_data = TfLiteTensorData(m->input);
    if (!in_data)
        return -1;

    if (m->in_type == kTfLiteFloat32) {
        memcpy(in_data, features, (size_t)n * sizeof(float));
    } else {
        const float inv_scale = 1.0f / m->in_scale;
        const int qmin = (m->in_type == kTfLiteInt8) ? -128 : 0;
        const int qmax = (m->in_type == kTfLiteInt8) ? 127 : 255;
        int8_t *dst8 = in_data;
        uint8_t *dstu = in_data;
        for (int i = 0; i < n; i++) {
            long q = lrintf(features[i] * inv_scale) + m->in_zero_point;
            if (q < qmin)
                q = qmin;
            else if (q > qmax)
                q = qmax;
            if (m->in_type == kTfLiteInt8)
                dst8[i] = (int8_t)q;
            else
                dstu[i] = (uint8_t)q;
        }
    }

    if (TfLiteInterpreterInvoke(m->interp) != kTfLiteOk) {
        fprintf(stderr, "mww: Invoke failed\n");
        return -1;
    }

    const void *out_data = TfLiteTensorData(m->output);
    if (!out_data)
        return -1;
    float p;
    if (m->out_type == kTfLiteFloat32) {
        p = *(const float *)out_data;
    } else if (m->out_type == kTfLiteUInt8) {
        p = ((float)*(const uint8_t *)out_data -
             (float)m->out_zero_point) * m->out_scale;
    } else {
        p = ((float)*(const int8_t *)out_data -
             (float)m->out_zero_point) * m->out_scale;
    }
    if (p < 0.0f)
        p = 0.0f;
    else if (p > 1.0f)
        p = 1.0f;
    *prob_out = p;
    return 0;
}

/* ---------- sliding-window detector ---------- */

void mww_detector_init(MwwDetector *d, int window, float cutoff)
{
    if (!d)
        return;
    memset(d, 0, sizeof(*d));
    if (window < 1)
        window = 1;
    if (window > MWW_DETECTOR_MAX_WINDOW)
        window = MWW_DETECTOR_MAX_WINDOW;
    d->window = window;
    d->cutoff = cutoff;
}

void mww_detector_reset(MwwDetector *d)
{
    if (!d)
        return;
    d->sum = 0.0;
    d->count = 0;
    d->head = 0;
}

int mww_detector_push(MwwDetector *d, float prob, float *avg_out)
{
    if (!d || d->window < 1)
        return 0;
    if (d->count == d->window)
        d->sum -= d->ring[d->head];
    else
        d->count++;
    d->ring[d->head] = prob;
    d->sum += prob;
    d->head = (d->head + 1) % d->window;
    float avg = (float)(d->sum / d->count);
    if (avg_out)
        *avg_out = avg;
    return d->count == d->window && avg >= d->cutoff;
}

int mww_feed_detect(MwwModel *m, MwwDetector *d,
                    const float *features,
                    float *prob_out, float *avg_out)
{
    float prob;
    if (mww_feed(m, features, &prob) != 0)
        return -1;
    if (prob_out)
        *prob_out = prob;
    return mww_detector_push(d, prob, avg_out);
}
