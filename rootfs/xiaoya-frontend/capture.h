/* capture.h - PDM 4-mic + loopback reference capture.
 *
 * Owns both ALSA PCMs (direct kernel ioctl, no libasound),
 * the mic byte accumulator, the 48k->16k reference decimation
 * and reference ring, sample-count pairing of reference to
 * mic frames, clock-drift detection, and the per-channel
 * front-end conditioning that has always run at capture time
 * (4.5x stock mic.big pre-gain, high-pass, per-mic tone
 * notches). 8.7 step 1: moved verbatim from xiaoya-frontend.c;
 * the unified 10 ms frame clock is a later step, frames are
 * still 20 ms here. */
#ifndef CAPTURE_H
#define CAPTURE_H

#include <stddef.h>
#include <stdint.h>
#include "fe_common.h"

#define REF_RING_SAMPLES 32768       /* ~2.05 s reference ring;
                                        MUST be a power of two:
                                        indexing masks with
                                        REF_RING_SAMPLES-1, and
                                        32000 (RATE*2) silently
                                        dropped index bits 8-9,
                                        aliasing the reference
                                        every 256 samples and
                                        destroying AEC coherence
                                        (ERLE ~0.8 dB, 2026-12-11) */
_Static_assert((REF_RING_SAMPLES & (REF_RING_SAMPLES - 1)) == 0,
               "REF_RING_SAMPLES must be a power of two");
#define MIC_FRAME_BYTES (FRAME * CHANNELS * 4)
#define MIC_ACCUM_BYTES (MIC_FRAME_BYTES * 100) /* 2 s capture
                                        accumulator (drift
                                        accounting) */
#define AEC_RESYNC_SAMPLES 4800      /* 300 ms clock drift */

#define NOTCH_N 2
#define NOTCH_Q 30.0
typedef struct { double b0, b1, b2, a1, a2, x1, x2, y1, y2; } notch_t;

typedef struct {
    int mic_fd, ref_fd;
    int use_stdin, stdin_eof;
    int mic_xrun, ref_xrun;
    /* mic assembly: ring-by-offset accumulator. Frames are
     * popped by advancing mic_off, NOT by memmoving the whole
     * backlog every 20 ms frame - at the 31680-sample pinned
     * backlog that memmove was ~512 KB/frame and fed the
     * saturation that created the backlog. Compaction runs
     * only when the tail space runs low (amortised O(1)). */
    uint8_t mic_accum[MIC_ACCUM_BYTES];
    size_t mic_off;        /* start of buffered bytes */
    size_t mic_len;        /* buffered bytes from mic_off */
    long mic_total;        /* samples processed */
    long mic_recv_total;   /* samples received (incl. buffered) */
    /* reference ring + decimation: two independent reference
     * channels (stock ref.mics=6,7 feed init_mc 4x2; the L/R
     * loopback pair is NOT mixed to mono -- mixing was a
     * self-invented deviation, reversed 2026-12-11 late) */
    float ref_ring[REF_RING_SAMPLES * REF_CHANNELS];
    long ref_total;        /* decimated 16k ref frames */
    float ref_hist[REF_CHANNELS][63];
    int ref_hist_pos, ref_decim_phase;
    float ref_hp_x[REF_CHANNELS], ref_hp_y[REF_CHANNELS];
    uint8_t ref_accum[65536];
    size_t ref_len;
    long ref_zero_fill, ref_wait_timeouts;
    double frame_wait_start;
    /* clock-drift / alignment accounting */
    long ref_shift;        /* drift resync adjustment */
    long drift_candidate;  /* sustained-drift resync guard */
    int drift_frames;
    long align_offset;     /* ref_recv - mic_recv at sync point */
    int align_set;
    /* per-channel conditioning */
    float hp_x[CHANNELS], hp_y[CHANNELS];
    notch_t notch_st[CHANNELS][NOTCH_N];
    int use_notch;
} capture_t;

void capture_init(capture_t *cap, int use_notch);
/* Open mic (and reference when use_aec and not stdin).
 * Returns 0 on success; -1 only when the mic cannot open.
 * A reference failure degrades to ref_fd=-1 (no-AEC). */
int capture_open(capture_t *cap, const char *dev, const char *ref_dev,
                 int use_stdin, int use_aec);
void capture_close(capture_t *cap);
/* Recover both PCMs after an xrun and reset capture state
 * (accumulators, totals, HP/notch/decimation state).
 * Returns 0 ok, -1 mic recover failed (fatal), 1 reference
 * recover failed (ref closed, caller degrades to no-AEC). */
int capture_recover(capture_t *cap);
/* Drain reference samples into the ring. Returns 1 on xrun. */
int capture_ref_drain(capture_t *cap);
/* Convert interleaved 48k stereo reference frames into the
 * 16k ring (per-channel high-pass + FIR decimate 3:1, both
 * channels kept independent). */
void capture_ref_feed(capture_t *cap, const void *interleaved,
                      int frames);
/* One non-blocking mic read into the accumulator (the
 * every-iteration drain). Sets mic_xrun on EPIPE. */
void capture_mic_drain(capture_t *cap);
/* Pop one full mic frame; caller checked mic_len first. */
void capture_next_frame(capture_t *cap, int32_t *buf);
/* Writable tail of the mic accumulator (compacts first if the
 * tail is nearly full). Returns the byte count available at
 * *ptr; pair with capture_mic_commit after a read. */
size_t capture_mic_space(capture_t *cap, uint8_t **ptr);
void capture_mic_commit(capture_t *cap, size_t n);
/* Clock-drift guard, called once per processed frame when
 * the AEC is active. Returns 1 when a sustained drift resync
 * was applied (caller resets the AEC filter + hold). */
int capture_drift_check(capture_t *cap, int ref_delay_ms);
/* Per-channel 4.5x + high-pass + notch into ch_frame;
 * returns per-channel RMS dBFS. */
double capture_condition(capture_t *cap, const int32_t *buf,
                         float *ch_frame);
/* Reference frame (interleaved REF_CHANNELS) paired by
 * sample count to the mic frame starting at mic_total;
 * returns reference RMS dBFS over both channels. */
double capture_ref_frame(capture_t *cap, long ref_delay_samples,
                         float *ref_interleaved, double *ref_sumsq_out);
void capture_notch_init(capture_t *cap);
float capture_notch_frame(capture_t *cap, int c, float x);

#endif
