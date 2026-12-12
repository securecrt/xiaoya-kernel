/* selector.c - see selector.h (stock MultiBfSelector,
 * libr2sbbf ProcessFrameEnergy/GetVoiceChannels). */
#include "selector.h"
#include <math.h>
#include <string.h>

static double clampd(double v, double lo, double hi)
{
    if (!(v >= lo)) return lo; /* also catches NaN */
    if (v > hi) return hi;
    return v;
}

double selector_weight(double energy, double base, double thr)
{
    double lo = SEL_BASE_RANGE * base;
    if (energy >= thr) return SEL_WEIGHT_MAX;
    if (energy <= lo) return SEL_WEIGHT_MIN;
    return clampd((energy - lo) / (thr - lo),
                  SEL_WEIGHT_MIN, SEL_WEIGHT_MAX);
}

double selector_threshold(double base, double mean375)
{
    double thr = clampd(mean375, SEL_DYN_MIN * base,
                        SEL_DYN_MAX * base);
    double floor_thr = SEL_BASE_RANGE * base + SEL_MIN_DYNA;
    return thr > floor_thr ? thr : floor_thr;
}

void selector_init(selector_t *s)
{
    memset(s, 0, sizeof *s);
    for (int k = 0; k < BEAM_NUM; k++) s->vad_start[k] = -1;
    s->global_start = -1;
    s->global_end = -1;
    s->selected = 0;
    s->prev_selected = 0;
}

/* --- chronological circular buffers (cap = array size) --- */
static void ring_push(double *ring, int cap, int *head, int *len,
                      double *sum, double v)
{
    if (*len == cap && sum) *sum -= ring[*head];
    ring[*head] = v;
    *head = (*head + 1) % cap;
    if (*len < cap) (*len)++;
    if (sum) *sum += v;
}
/* i-th newest entry, i=0 is the latest; caller bounds i<len */
static double ring_newest(const double *ring, int cap, int head,
                          int i)
{
    int idx = (head - 1 - i) % cap;
    if (idx < 0) idx += cap;
    return ring[idx];
}
/* Drop the newest n entries (segment-start truncation). */
static void ring_drop_newest(double *ring, int cap, int *head,
                             int *len, double *sum, int n)
{
    if (n > *len) n = *len;
    for (int i = 0; i < n; i++)
        if (sum) *sum -= ring_newest(ring, cap, *head, i);
    *head = (*head - n) % cap;
    if (*head < 0) *head += cap;
    *len -= n;
}

static int weight_count(const selector_t *s, int k, int win,
                        int voice)
{
    int n = s->weight_len[k] < win ? s->weight_len[k] : win;
    int count = 0;
    for (int i = 0; i < n; i++) {
        double w = ring_newest(s->weight_hist[k], SEL_SIL_WIN,
                               s->weight_head[k], i);
        if (voice ? (w >= 0.5) : (w < 0.5)) count++;
    }
    return count;
}

/* Ranking at a block boundary (stock GetVoiceChannels
 * preparation in ProcessFrameEnergy). target_num=1: the
 * greedy adjacent-suppressed pick is the highest score>0;
 * previous-rank preservation across multiple ranks does not
 * arise, stickiness is the score EMA. */
static void selector_rank(selector_t *s, int any_vad)
{
    double sum_e[BEAM_NUM], score[BEAM_NUM];
    for (int k = 0; k < BEAM_NUM; k++) {
        int n = s->energy_len[k] < SEL_SUM_FRAMES
                    ? s->energy_len[k] : SEL_SUM_FRAMES;
        double sum = 0;
        for (int i = 0; i < n; i++)
            sum += ring_newest(s->energy_hist[k], SEL_CTX_FRAMES,
                               s->energy_head[k], i);
        sum_e[k] = sum;
    }
    for (int k = 0; k < BEAM_NUM; k++) {
        int vad_cnt = 0;
        for (int i = 0; i < s->block_len; i++) {
            int idx = (s->block_head - 1 - i) % SEL_BLOCK_FRAMES;
            if (idx < 0) idx += SEL_BLOCK_FRAMES;
            vad_cnt += s->block_flags[idx][k] ? 1 : 0;
        }
        double left = sum_e[(k + BEAM_NUM - 1) % BEAM_NUM];
        double right = sum_e[(k + 1) % BEAM_NUM];
        int peak = sum_e[k] > left && sum_e[k] > right;
        double s0 = peak ? (vad_cnt > 0 ? 1.5 : 1.0)
                         : (vad_cnt > 0 ? 0.5 : 0.0);
        if (s->prev_score[k] == 0.01 && s0 == 0.0)
            score[k] = 0.0;
        else
            score[k] = 0.5 * s->prev_score[k] + 0.5 * s0;
    }
    /* Mono rank-1 pick: highest score, ties broken by sumE.
     * Ties are the common case, not an edge case: the
     * opposite beam is also a sumE local peak with vad, so
     * on-axis and opposite both score 1.5 and a channel-
     * order tie-break selects the opposite beam half the
     * time (golden beam_eight k=4..7). Stock ranks multiple
     * channels and preserves ranks among them; with one
     * mono line the sumE tie-break is the equivalent
     * disambiguation. The stock first-block channel-order
     * path is therefore not used for the mono pick either:
     * it would hand rank-1 to the lowest vad channel for
     * the first 80 ms of every segment. */
    /* Epsilon tie: EMA scores approach their asymptote
     * without reaching it, so an incumbent saturated at
     * 1.5 from a previous segment would otherwise beat a
     * challenger at 1.4999 forever (dump replay: segment-
     * end silence ranking locked beam7, later shouts on
     * beam4 never took the mono). Scores within 0.02 are
     * the same stock score class; sumE decides. */
    int pick = -1;
    for (int k = 0; k < BEAM_NUM; k++)
        if (score[k] > 0 &&
            (pick < 0 || score[k] > score[pick] + 0.02 ||
             (score[k] > score[pick] - 0.02 &&
              sum_e[k] > sum_e[pick])))
            pick = k;
    for (int k = 0; k < BEAM_NUM; k++) {
        s->rank[k] = (k == pick) ? 1 : 0;
        /* prev_score stores the EMA score; the stock 0.01
         * overwrite is inside the greedy iteration (a picked
         * channel is not re-picked for the next rank), not
         * the stored memory -- storing 0.01 makes the
         * incumbent lose the very next block to any
         * challenger and the ranking ping-pongs (measured
         * in golden beam_eight). The prev==0.01 exception
         * above still applies when an EMA decays to it. */
        s->prev_score[k] = score[k];
    }
    /* Mono pick only moves while some channel is in a
     * voice segment: the block ranking on the silence tail
     * (global-segment end frame) ranks noise peaks and
     * would park the mono on a noise direction between
     * segments (dump replay). Stock score/prev_score
     * updates above still run; only our mono mapping
     * holds. */
    if (any_vad && pick >= 0 && pick != s->selected) {
        s->selected = pick;
        s->switches++;
    }
}

void selector_hop(selector_t *s, const float band_energy[BEAM_NUM])
{
    if (!s) return;
    s->hops++;
    /* 1. smooth + energy history (mean375) */
    for (int k = 0; k < BEAM_NUM; k++) {
        double e = band_energy ? (double)band_energy[k] : 0;
        if (!(e > 0)) e = 0;
        s->energy_smooth[k] = (1.0 - SEL_E_SMOOTH) *
                                  s->energy_smooth[k] +
                              SEL_E_SMOOTH * e;
        ring_push(s->energy_hist[k], SEL_CTX_FRAMES,
                  &s->energy_head[k], &s->energy_len[k],
                  &s->energy_sum[k], s->energy_smooth[k]);
    }
    /* 2. baseline (non-segment frames only) + weight */
    for (int k = 0; k < BEAM_NUM; k++) {
        if (s->vad_start[k] < 0)
            ring_push(s->base_ring[k], SEL_CTX_FRAMES,
                      &s->base_head[k], &s->base_len[k],
                      &s->base_sum[k], s->energy_smooth[k]);
        double mean = s->base_len[k] > 0
                          ? s->base_sum[k] / s->base_len[k] : 0;
        s->base[k] = clampd(mean, SEL_MIN_ENERGY, SEL_MAX_ENERGY);
        double mean375 = s->energy_len[k] > 0
                             ? s->energy_sum[k] / s->energy_len[k]
                             : 0;
        s->thr[k] = selector_threshold(s->base[k], mean375);
        s->weight[k] = selector_weight(s->energy_smooth[k],
                                       s->base[k], s->thr[k]);
        ring_push(s->weight_hist[k], SEL_SIL_WIN,
                  &s->weight_head[k], &s->weight_len[k], NULL,
                  s->weight[k]);
        s->last_score[k] = s->weight[k];
        s->last_energy[k] = s->energy_smooth[k];
    }
    /* 3. per-channel segment transitions */
    for (int k = 0; k < BEAM_NUM; k++) {
        s->vad_flag[k] = 0;
        if (s->vad_start[k] < 0) {
            if (s->weight_len[k] >= SEL_VOC_WIN &&
                weight_count(s, k, SEL_VOC_WIN, 1) >=
                    SEL_VOC_WIN * SEL_VOC_RATIO) {
                s->vad_start[k] = s->frame_counter;
                ring_drop_newest(s->base_ring[k], SEL_CTX_FRAMES,
                                 &s->base_head[k], &s->base_len[k],
                                 &s->base_sum[k], SEL_VOC_WIN);
                s->vad_flag[k] = 1;
            }
        } else {
            long seg_len = s->frame_counter - s->vad_start[k];
            int end = 0, forced = 0;
            if (seg_len >= SEL_SEG_MAX) { end = 1; forced = 1; }
            else if (seg_len >= SEL_SEG_MIN &&
                     s->weight_len[k] >= SEL_SIL_WIN &&
                     weight_count(s, k, SEL_SIL_WIN, 0) >=
                         SEL_SIL_WIN * SEL_SIL_RATIO)
                end = 1;
            if (end) {
                /* backfill newest energy frames into the
                 * baseline ring (silence tail, or the whole
                 * window on a max-length cut) */
                int n = forced ? SEL_CTX_FRAMES : SEL_SIL_WIN;
                if (n > s->energy_len[k]) n = s->energy_len[k];
                for (int i = n - 1; i >= 0; i--)
                    ring_push(s->base_ring[k], SEL_CTX_FRAMES,
                              &s->base_head[k], &s->base_len[k],
                              &s->base_sum[k],
                              ring_newest(s->energy_hist[k],
                                          SEL_CTX_FRAMES,
                                          s->energy_head[k], i));
                s->vad_start[k] = -1;
            } else {
                s->vad_flag[k] = 1;
            }
        }
    }
    /* 4. global segment + block ranking */
    int any_vad = 0;
    for (int k = 0; k < BEAM_NUM; k++) any_vad |= s->vad_flag[k];
    if (any_vad && s->global_start < 0) {
        s->global_start = s->frame_counter;
        s->global_end = -1;
        s->block_head = 0;
        s->block_len = 0;
    }
    if (s->global_start >= 0) {
        for (int k = 0; k < BEAM_NUM; k++)
            s->block_flags[s->block_head][k] =
                (unsigned char)s->vad_flag[k];
        s->block_head = (s->block_head + 1) % SEL_BLOCK_FRAMES;
        if (s->block_len < SEL_BLOCK_FRAMES) s->block_len++;
        long rel = s->frame_counter - s->global_start;
        if (rel % SEL_BLOCK_FRAMES == 0)
            selector_rank(s, any_vad);
        if (!any_vad || rel >= SEL_GLOBAL_MAX) {
            s->global_start = -1;
            s->global_end = s->frame_counter;
            s->block_head = 0;
            s->block_len = 0;
            for (int k = 0; k < BEAM_NUM; k++) s->rank[k] = 0;
        }
    } else if (s->global_end >= 0 &&
               s->frame_counter - s->global_end >=
                   SEL_KEEP_FRAMES) {
        /* weight.keep expired: forget direction preference */
        for (int k = 0; k < BEAM_NUM; k++) s->prev_score[k] = 0;
        s->frame_counter = 0;
        s->global_end = -1;
    }
    /* 5. frame counter advances only in global / keep */
    if (s->global_start >= 0 || s->global_end >= 0)
        s->frame_counter++;
}

void selector_mono(selector_t *s,
                   const float out8[BEAM_NUM][BEAM_MAX_FRAME],
                   int frame, float *mono)
{
    if (!s || !out8 || !mono || frame <= 0) return;
    if (frame > BEAM_MAX_FRAME) frame = BEAM_MAX_FRAME;
    if (s->selected != s->prev_selected) {
        for (int i = 0; i < frame; i++) {
            double a = (double)(i + 1) / frame;
            mono[i] = (float)(out8[s->prev_selected][i] * (1 - a) +
                              out8[s->selected][i] * a);
        }
        s->prev_selected = s->selected;
    } else {
        memcpy(mono, out8[s->selected], frame * sizeof(float));
    }
}

void selector_frame(selector_t *s,
                    const float out8[BEAM_NUM][BEAM_MAX_FRAME],
                    int frame, float *mono,
                    const float band_energy[BEAM_NUM])
{
    selector_hop(s, band_energy);
    selector_mono(s, out8, frame, mono);
}
