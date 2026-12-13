/* beam_freq.h - frequency-domain superdirective beamforming
 * for the 4-mic PDM array (AUDIO-FRONTEND.md 8.2/8.7 step 4,
 * replacing the delay-and-sum core).
 *
 * Stock parameters replicated (8.2): 256-point frame / 128 hop
 * at 16 kHz, sqrt-Kaiser window beta=1.5*pi, fixed diffuse-
 * noise covariance superdirective weights
 *   R = (Gamma_sinc + 0.01 I) / 1.01,  Gamma_ij = sinc(k d_ij)
 *   w_d = R^-1 a_d / (a_d^H R^-1 a_d)   (distortionless)
 * 72 steering directions every 5 degrees, direction angle
 * measured from the +x axis CCW (unit vector (cos th, sin th),
 * libr2bbf InitDrPos/GetDis_MD): dir 0 -> +x (mic2),
 * 18 -> +y (mic3), 36 -> -x, 54 -> -y. 8 output beams are dirs
 * {0,9,18,27,36,45,54,63}. Mic positions are the stock
 * 3 cm cross: ch0 (-0.03,0), ch1 (0,-0.03), ch2 (0.03,0),
 * ch3 (0,0.03) metres.
 *
 * Direction scoring: scorePow[d,k] = |a_d^H X_k|^2 /
 * (a_d^H Gamma_J0 a_d) (J0 diffuse coherence normalisation,
 * kept distinct from the sinc covariance used for the
 * weights, as in stock). The per-direction score aggregates
 * sqrt(scorePow) over bins 8..96 step 2 (500 Hz-6 kHz, where
 * the 3 cm array has directivity) with a 0.2/hop EMA.
 *
 * Post-filter mask: stock Calc_Intf on per-bin normalised
 * scores P_d=|a^H X|^2/Ptot (on-axis 4, T_d=1 template
 * scale), template T_i=0.9*Traw_i+0.1*norm_template,
 * per-interferer factor with B>norm_template gate, factors
 * multiply, floor 0.01 each. Band is the stock ZDr literal
 * behaviour: diagonal dirs {5-13,23-31,41-49,59-67} (mic=4
 * rodata set in InitDrScore) bins1..48, other dirs bins1..96,
 * above-band mask = band-top average extended (never
 * per-bin, so HF cannot collapse to the floor). Time
 * smoothing 0.8 old/0.2 raw; frequency smoothing forward+
 * backward recursive IIR 0.4/0.6. Reversed 2026-12-11
 * late (libr2bbf CalcPostFilterMask/Calc_Intf); the prior
 * self-invented 0-8kHz mask was the HF-loss root cause.
 * Output gain: BEAM_OUT_GAIN=2 (+6.02 dB). Stock steering
 * vectors have norm 1/sqrt(M)=0.5, so its MVDR output for an
 * on-axis plane wave is 2x a single mic (AUDIO-FRONTEND.md
 * 11.2); ours use unit-norm steering (on-axis 1x), so the
 * synthesised output (and band_energy, and the mean-mode
 * mono, for a mode-independent mono scale) is scaled x2 to
 * sit on the stock scale. Scores/mask are ratios and are
 * computed pre-gain, unchanged. Internal levels are FS
 * float; stock internal float = FS x 2,097,152 (11.1) --
 * convert before comparing any absolute stock constant.
 * Modes (WAKE_BEAM_MODE / --beam-mode, default eight):
 *  - mean:   plain 4-mic average, zero latency (legacy
 *            fallback, WAKE_BEAM=0).
 *  - single: one superdirective beam steered to the best
 *            scored of the 72 directions (3% score hysteresis
 *            + 200 ms minimum hold, mask resets on switch).
 *  - eight:  the 8 stock output beams + masks; the caller
 *            runs selector_frame() to pick one (step 5 will
 *            replace that selector with the MultiBfSelector
 *            state machine).
 * single/eight add a fixed 192-sample (12 ms) latency
 * (128 OLA + 64 hop quantisation at the 320-sample frame).
 * No playback freeze (8.5): per-mic AEC precedes the beam,
 * so steering/selection cannot change the AEC input.
 * Input is the per-mic AEC-cleaned interleaved frame. */
#ifndef BEAM_FREQ_H
#define BEAM_FREQ_H

#define BEAM_CH 4
#define BEAM_NUM 8                /* output beams */
#define BEAM_DIRS 72              /* scoring directions */
#define BEAM_FFT 256
#define BEAM_HOP 128
#define BEAM_BINS 129
#define BEAM_RADIUS_M 0.03        /* stock cross radius */
#define BEAM_SOUND_MPS 343.3
#define BEAM_RATE 16000.0
#define BEAM_MAX_FRAME 1024
#define BEAM_LATENCY 192          /* single/eight, samples */
#define BEAM_OUT_GAIN 2.0f        /* +6.02 dB, stock scale
                                     * (see header comment) */

enum beam_mode { BEAM_MEAN = 0, BEAM_SINGLE = 1, BEAM_EIGHT = 2 };

typedef struct {
    int mode;
    int locked_beam;  /* eight mode fast path: >=0 computes only this beam + +-45deg sp; -1 = all 8 */
    /* input queue (per channel, linear, < BEAM_FFT+HOP) */
    float inq[BEAM_CH][BEAM_FFT + BEAM_HOP];
    int in_len;
    /* output queues; eight uses all, single uses [0].
     * Primed with BEAM_LATENCY zeros at init. */
    float outq[BEAM_NUM][BEAM_MAX_FRAME + BEAM_LATENCY + BEAM_HOP];
    int out_len;
    float out8[BEAM_NUM][BEAM_MAX_FRAME]; /* eight: frame out */
    /* overlap-add state (env shared by all outputs) */
    float ola[BEAM_NUM][BEAM_FFT];
    float env[BEAM_FFT];
    float mask[BEAM_NUM][BEAM_BINS];      /* smoothed, init 1 */
    /* direction scoring / steering */
    float score72[BEAM_DIRS];             /* EMA aggregate */
    int score_primed;
    int best_dir;                         /* argmax score72 */
    float peak_ratio;                     /* score peak/mean */
    int steer_dir;                        /* single: current */
    int steer_hold;                       /* hops since switch */
    long hops;
    long switches;
    /* per-hop scratch */
    float xre[BEAM_BINS][BEAM_CH], xim[BEAM_BINS][BEAM_CH];
    float zre[BEAM_BINS][BEAM_CH], zim[BEAM_BINS][BEAM_CH];
    float yre[BEAM_NUM][BEAM_BINS], yim[BEAM_NUM][BEAM_BINS];
    float sp[BEAM_NUM][BEAM_BINS];        /* scorePow, outputs */
    float band_energy[BEAM_NUM]; /* eight: per-output stock
                                  * selector energy E_raw =
                                  * sqrt(sum_{k=3..48}|Y[k]|^2/128)
                                  * post-mask, stock internal units
                                  * (FS x 2,097,152), latest hop */
    /* per-hop energies from the last beam_frame() call, in
     * hop order (stock selector runs at the 8 ms hop) */
    float hop_energy[4][BEAM_NUM];
    int hop_count;
} beam_t;

void beam_init(beam_t *b, int mode);
const char *beam_mode_name(int mode);
/* Push one interleaved frame of per-channel samples (AEC
 * cleaned). mean/single write mono directly and return 0;
 * eight fills b->out8 and returns 1, and the caller runs
 * selector_frame() to produce mono. Bounded work per frame,
 * no allocation. */
int beam_frame(beam_t *b, const float *ch, int frame,
               float *mono);

/* Pure helpers, exposed for the offline golden tests. */
/* Post-filter mask formula (see header comment). */
float beam_mask_formula(float p0, float p_plus, float p_minus,
                        float templ, float norm_templ,
                        float norm_meas);
/* Template ratio T_dir[bin]: neighbour/own scorePow for a
 * plane wave from dir (0..71), bin 0..128. */
double beam_template_ratio(int dir, int bin);

#endif
