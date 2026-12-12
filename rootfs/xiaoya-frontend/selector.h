/* selector.h - eight-beam pickup selection: stock
 * MultiBfSelector replicated (libr2sbbf, AUDIO-FRONTEND.md
 * 13.3; reverse-engineered 2026-12-11 late).
 *
 * Stock is NOT a single-selection state machine: it is a
 * per-channel voice-segment detector plus a channel ranking
 * recomputed every block of 10 hops (80 ms). There is no
 * dwell, no switch margin and no HOLD freeze; anti-ping-pong
 * comes from the per-channel dual-gate hysteresis, adjacent
 * suppression in the ranking, previous-rank preservation and
 * the score EMA whose memory across segments is what
 * weight.keep=1250 actually means.
 *
 * Frame clock is the stock 8 ms hop (256/128). All frame
 * counts below are stock literals in hop units; the caller
 * feeds one selector_hop() per beam hop (beam hop_energy).
 *
 * Energy: E_raw = sqrt(sum_{k=3..48} |Y[k]|^2 / 128) on the
 * post-mask beam spectrum in stock internal units
 * (FS x 2,097,152; beam_freq.c computes it), smoothed
 * E = 0.5*E_raw + 0.5*E_prev, E_prev initial 0. No priming,
 * no silence gate.
 *
 * Per channel k:
 *  - baseline ring (cap 375): E enters only while the
 *    channel is NOT in a voice segment; base =
 *    clamp(ring mean, 300, 99,999,999) (the upper clamp is
 *    0x5f5e0ff; an earlier 57599 reading missed the movk).
 *    Segment start truncates the newest 38 ring entries
 *    (the onset frames); segment end backfills the newest
 *    63 energy-history frames (375 on a max-length cut).
 *  - mean375 = mean of the last <=375 E (in/out of segment);
 *    thr = max(clamp(mean375, 4.5*base, 7.2*base),
 *              2.25*base + 1000);
 *    weight = clamp((E - 2.25*base)/(thr - 2.25*base),
 *                   0.01, 0.99), saturating outside.
 *  - segment start: >=19 of the last 38 weights >= 0.5.
 *    Segment end: length >= 113 hops and (>=56.7 of the
 *    last 63 weights < 0.5, or length >= 1250).
 * Global segment: any channel in segment. Inside it, every
 * 10 hops the ranking recomputes: sumE over the last 64 E
 * (stock loop counts 64, off-by-one kept), local-peak flag
 * (strict, cyclic), vad_cnt over the last <=10 hops;
 * score0 = 0 / 0.5 / 1.0 / 1.5 for (no vad, no peak) /
 * (vad, no peak) / (peak, no vad) / (peak, vad);
 * score = 0.5*prev_score + 0.5*score0 (prev 0.01 with new
 * 0 stays 0); greedy pick by score with adjacent
 * suppression (picked score overwritten 0.01 inside the
greedy iteration only; prev_score stores the EMA).
 * prev_score survives the segment end; it is cleared only
 * after 1250 hops (10 s) with no global segment -- that is
 * weight.keep, a direction-preference memory, not a freeze.
 * frame_counter advances only inside a global segment or
 * the keep window.
 *
 * Mono mapping (our engineering choice, not stock-proven:
 * stock bf.num == asr.line.num == 8, so its process never
 * consumes the ranking; wake runs 8 parallel lanes and the
 * selector only supplies BfOut/ASR/VAD): selected = the
 * rank-1 channel (target_num=1), held between block
 * boundaries and across segments until a new ranking picks
 * another; initial 0. Switches crossfade over the frame. */
#ifndef SELECTOR_H
#define SELECTOR_H

#include "beam_freq.h"

/* Stock literals (libr2sbbf ctor/readSbbfConfig defaults;
 * no sbbf config file exists in the stock rootfs). */
#define SEL_CTX_FRAMES    375   /* ctx.frame.num: base ring
                                   and mean375 window (3 s) */
#define SEL_MIN_ENERGY    300.0
#define SEL_MAX_ENERGY    99999999.0
#define SEL_BASE_RANGE    2.25
#define SEL_DYN_MIN       4.5   /* min.dyna.range */
#define SEL_DYN_MAX       7.2   /* max.dyna.range */
#define SEL_MIN_DYNA      1000.0 /* min.dyna.energy */
#define SEL_WEIGHT_MIN    0.01
#define SEL_WEIGHT_MAX    0.99
#define SEL_E_SMOOTH      0.5
#define SEL_VOC_WIN       38    /* min.voc.frame.num */
#define SEL_VOC_RATIO     0.5   /* min.voice.ratio */
#define SEL_SIL_WIN       63    /* min.sil.frame.num */
#define SEL_SIL_RATIO     0.9   /* min.sil.ratio */
#define SEL_SEG_MIN       113   /* min.speech.frame.num */
#define SEL_SEG_MAX       1250  /* max.speech.frame.num */
#define SEL_GLOBAL_MAX    1250  /* global.max.speech */
#define SEL_BLOCK_FRAMES  10    /* block.frame.num */
#define SEL_KEEP_FRAMES   1250  /* weight.keep.frame.num */
#define SEL_SUM_FRAMES    64    /* ranking sumE window
                                   (stock counts 64) */

typedef struct {
    double energy_smooth[BEAM_NUM];
    double weight[BEAM_NUM];
    double base[BEAM_NUM];
    double thr[BEAM_NUM];
    /* baseline ring per channel (chronological circular) */
    double base_ring[BEAM_NUM][SEL_CTX_FRAMES];
    double base_sum[BEAM_NUM];
    int base_head[BEAM_NUM];    /* next write slot */
    int base_len[BEAM_NUM];
    /* energy history per channel (mean375 + backfill) */
    double energy_hist[BEAM_NUM][SEL_CTX_FRAMES];
    double energy_sum[BEAM_NUM];
    int energy_head[BEAM_NUM];
    int energy_len[BEAM_NUM];
    /* weight history per channel */
    double weight_hist[BEAM_NUM][SEL_SIL_WIN];
    int weight_head[BEAM_NUM];
    int weight_len[BEAM_NUM];
    /* segments */
    long vad_start[BEAM_NUM];   /* -1: not in segment */
    int vad_flag[BEAM_NUM];
    long global_start;          /* -1: no global segment */
    long global_end;            /* -1: none / keep expired */
    long frame_counter;
    /* ranking */
    unsigned char block_flags[SEL_BLOCK_FRAMES][BEAM_NUM];
    int block_head, block_len;
    double prev_score[BEAM_NUM];
    int rank[BEAM_NUM];         /* 0 unselected, 1 = rank-1 */
    /* mono mapping + logging fields */
    int selected;
    int prev_selected;
    double last_score[BEAM_NUM];  /* = weight */
    double last_energy[BEAM_NUM]; /* = smoothed E, stock units */
    long switches;
    long hops;
} selector_t;

void selector_init(selector_t *s);
/* One 8 ms hop: band_energy[k] is beam k's stock-unit
 * post-mask band energy E_raw (beam hop_energy). NULL is
 * digital silence. Advances segments/ranking; selection
 * only changes on block boundaries. */
void selector_hop(selector_t *s,
                  const float band_energy[BEAM_NUM]);
/* Write the selected (crossfaded on switch) mono frame. */
void selector_mono(selector_t *s,
                   const float out8[BEAM_NUM][BEAM_MAX_FRAME],
                   int frame, float *mono);
/* Convenience: one hop + mono (tests / single-hop callers). */
void selector_frame(selector_t *s,
                    const float out8[BEAM_NUM][BEAM_MAX_FRAME],
                    int frame, float *mono,
                    const float band_energy[BEAM_NUM]);

/* Pure helpers, exposed for the offline golden tests. */
double selector_weight(double energy, double base, double thr);
/* thr from base + mean375 (stock formula above). */
double selector_threshold(double base, double mean375);

#endif
