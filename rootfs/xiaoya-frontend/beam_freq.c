/* beam_freq.c - see beam_freq.h. Frequency-domain
 * superdirective beamformer + post-filter mask (8.2/8.7
 * step 4), replacing delay-and-sum.
 *
 * Implementation notes:
 * - Weights are never materialised per direction: per bin we
 *   compute Z = R^-1 X once (R^-1 is a real 4x4), then the
 *   distortionless output for direction d is
 *   Y_d = (a_d^H Z) / (a_d^H R^-1 a_d), with the denominator
 *   precomputed. Same for scorePow = |a_d^H X|^2 / sden_d.
 * - a_d^H V for the cross array collapses to
 *     (V0+V2)cos(ps) + j(V0-V2)sin(ps)
 *   + (V1+V3)cos(pc) + j(V1-V3)sin(pc),
 *   ps = k*dphi*cos(th), pc = k*dphi*sin(th),
 *   dphi = 2*pi*62.5*r/c per bin. Phasors advance by a fixed
 *   complex step per bin (recurrence, renormalised every
 *   32 bins), so the hop loop has no trig calls.
 * - Tables are built once in double precision at first
 *   beam_init (read-only afterwards, shared by instances). */
#include "beam_freq.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SCORE_BIN_LO 8            /* 500 Hz */
#define SCORE_BIN_HI 96           /* 6 kHz */
#define SCORE_BIN_STEP 2
#define SCORE_EMA 0.2f
#define STEER_HYST 1.005f
#define STEER_HOLD_HOPS 13        /* 104 ms */
#define STEER_PEAK_MIN 1.12f      /* peak/mean score gate:
                                   * diffuse ~1.02, speech at
                                   * -5 dB diffuse SNR ~1.16 */
#define MASK_FLOOR 0.01f

/* Phasor state for one direction sweeping bins (precomputed per dir
 * in build_tables so beam_hop performs zero trig calls). */
typedef struct {
    float cs, sn, cc, sc;         /* current cos/sin ps, pc */
    float ds_re, ds_im;           /* step phasor, ps */
    float dc_re, dc_im;           /* step phasor, pc */
    int n;
} phasor_t;

static float win[BEAM_FFT], win2[BEAM_FFT];
static double win2_sum;
static float rinv[BEAM_BINS][BEAM_CH][BEAM_CH];
static float denom_recip[BEAM_DIRS][BEAM_BINS];
static float sden_recip[BEAM_DIRS][BEAM_BINS];
static float templ[BEAM_DIRS][BEAM_BINS];
static float norm_templ[BEAM_DIRS][BEAM_BINS];
static float gj_mat[BEAM_BINS][BEAM_CH][BEAM_CH];
static float fft_tw_re[BEAM_FFT / 2], fft_tw_im[BEAM_FFT / 2];
static int fft_rev[BEAM_FFT];
static phasor_t phasor_score_tbl[BEAM_DIRS];
static phasor_t phasor_out_tbl[BEAM_DIRS];
static int tables_ready;

static void phasor_init_tbl(phasor_t *p, int dir, int bin0,
                            int bin_step)
{
    double th = dir * (2.0 * M_PI / BEAM_DIRS);
    double dphi = 2.0 * M_PI * (BEAM_RATE / BEAM_FFT)
                  * BEAM_RADIUS_M / BEAM_SOUND_MPS;
    double ps = bin0 * dphi * cos(th);
    double pc = bin0 * dphi * sin(th);
    p->cs = (float)cos(ps); p->sn = (float)sin(ps);
    p->cc = (float)cos(pc); p->sc = (float)sin(pc);
    double ss = bin_step * dphi * cos(th);
    double sc2 = bin_step * dphi * sin(th);
    p->ds_re = (float)cos(ss); p->ds_im = (float)sin(ss);
    p->dc_re = (float)cos(sc2); p->dc_im = (float)sin(sc2);
    p->n = 0;
}

/* Bessel I0 / J0 by series (arguments here are <= ~6). */
static double bessel_i0(double x)
{
    double y = 1.0, term = 1.0;
    for (int m = 1; m < 40; m++) {
        term *= (x * x / 4.0) / ((double)m * m);
        y += term;
        if (term < 1e-18 * y) break;
    }
    return y;
}
static double bessel_j0(double x)
{
    double y = 1.0, term = 1.0;
    for (int m = 1; m < 40; m++) {
        term *= -(x * x / 4.0) / ((double)m * m);
        y += term;
        if (fabs(term) < 1e-18) break;
    }
    return y;
}
static double sinc_d(double x)
{
    return fabs(x) < 1e-12 ? 1.0 : sin(x) / x;
}

/* Invert a real 4x4 (Gauss-Jordan, partial pivot). */
static void invert4(const double a[4][4], double inv[4][4])
{
    double m[4][8];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            m[i][j] = a[i][j];
            m[i][j + 4] = (i == j) ? 1.0 : 0.0;
        }
    for (int col = 0; col < 4; col++) {
        int piv = col;
        for (int r = col + 1; r < 4; r++)
            if (fabs(m[r][col]) > fabs(m[piv][col])) piv = r;
        if (piv != col)
            for (int j = 0; j < 8; j++) {
                double t = m[col][j]; m[col][j] = m[piv][j];
                m[piv][j] = t;
            }
        double d = m[col][col];
        for (int j = 0; j < 8; j++) m[col][j] /= d;
        for (int r = 0; r < 4; r++) {
            if (r == col) continue;
            double f = m[r][col];
            for (int j = 0; j < 8; j++) m[r][j] -= f * m[col][j];
        }
    }
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) inv[i][j] = m[i][j + 4];
}

static void build_tables(void)
{
    static const double px[BEAM_CH] = { -0.03, 0, 0.03, 0 };
    static const double py[BEAM_CH] = { 0, -0.03, 0, 0.03 };
    /* sqrt-Kaiser window, beta = 1.5*pi */
    double beta = 1.5 * M_PI, i0b = bessel_i0(beta);
    for (int n = 0; n < BEAM_FFT; n++) {
        double t = 2.0 * n / (BEAM_FFT - 1) - 1.0;
        double arg = beta * sqrt(fmax(0.0, 1.0 - t * t));
        win[n] = (float)sqrt(bessel_i0(arg) / i0b);
        win2[n] = win[n] * win[n];
        win2_sum += win2[n];
    }
    for (int i = 0; i < BEAM_FFT / 2; i++) {
        double ph = -2.0 * M_PI * i / BEAM_FFT;
        fft_tw_re[i] = (float)cos(ph);
        fft_tw_im[i] = (float)sin(ph);
    }
    for (int i = 0; i < BEAM_FFT; i++) {
        int r = 0;
        for (int b = 0; b < 8; b++)
            if (i & (1 << b)) r |= 1 << (7 - b);
        fft_rev[i] = r;
    }
    for (int k = 0; k < BEAM_BINS; k++) {
        double kap = 2.0 * M_PI * (k * BEAM_RATE / BEAM_FFT)
                     / BEAM_SOUND_MPS;
        double gs[4][4], gj[4][4], rmat[4][4], rinvd[4][4];
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++) {
                double dx = px[i] - px[j], dy = py[i] - py[j];
                double dij = sqrt(dx * dx + dy * dy);
                gs[i][j] = sinc_d(kap * dij);
                gj[i][j] = bessel_j0(kap * dij);
                rmat[i][j] = (gs[i][j] + (i == j ? 0.01 : 0.0))
                             / 1.01;
            }
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                gj_mat[k][i][j] = (float)gj[i][j];
        invert4(rmat, rinvd);
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                rinv[k][i][j] = (float)rinvd[i][j];
        /* steering vectors and per-direction normalisations */
        double are[BEAM_DIRS][4], aim[BEAM_DIRS][4];
        double sden[BEAM_DIRS];
        for (int d = 0; d < BEAM_DIRS; d++) {
            double th = d * (2.0 * M_PI / BEAM_DIRS);
            double ux = cos(th), uy = sin(th); /* stock: az from +x CCW
             * (libr2bbf InitDrPos/GetDis_MD: u=(cos,sin);
             * the earlier +y reading was a sincosf arg-order
             * misread, mirrored every direction label) */
            for (int i = 0; i < 4; i++) {
                double ph = kap * (px[i] * ux + py[i] * uy);
                are[d][i] = cos(ph);
                aim[d][i] = sin(ph);
            }
            double den = 0, sd = 0;
            for (int i = 0; i < 4; i++)
                for (int j = 0; j < 4; j++) {
                    /* a^H M a for real symmetric M:
                     * sum_ij M_ij (re_i re_j + im_i im_j) */
                    double dot = are[d][i] * are[d][j]
                               + aim[d][i] * aim[d][j];
                    den += rinvd[i][j] * dot;
                    sd += gj[i][j] * dot;
                }
            denom_recip[d][k] = (float)(1.0 / den);
            sden_recip[d][k] = (float)(1.0 / sd);
            sden[d] = sd;
        }
        for (int d = 0; d < BEAM_DIRS; d++) {
            int dn = (d + 9) % BEAM_DIRS;
            double re = 0, im = 0;
            for (int i = 0; i < 4; i++) {
                re += are[dn][i] * are[d][i]
                    + aim[dn][i] * aim[d][i];
                im += are[dn][i] * aim[d][i]
                    - aim[dn][i] * are[d][i];
            }
            /* Stock template (CalcDrScore_Conj/ZDr::InitScore):
             * Traw=|sum conj(d_d)d_i|^2 with d=j*exp(-jphi)/2,
             * T_i=0.9*Traw+0.1*norm_template_d, and
             * norm_template_d=d^H(Gamma_J0/M)d=sden/16. */
            double traw = (re * re + im * im) / 16.0;
            norm_templ[d][k] = (float)(sden[d] / 16.0);
            templ[d][k] = (float)(0.9 * traw
                                  + 0.1 * norm_templ[d][k]);
        }
    }
    for (int d = 0; d < BEAM_DIRS; d++) {
        phasor_init_tbl(&phasor_score_tbl[d], d, SCORE_BIN_LO, SCORE_BIN_STEP);
        phasor_init_tbl(&phasor_out_tbl[d], d, 0, 1);
    }
    tables_ready = 1;
}

float beam_mask_formula(float p0, float p_plus, float p_minus,
                        float t, float norm_t, float norm_meas)
{
    /* Stock Calc_Intf: per +-45deg interferer, on per-bin
     * normalised scores P (on-axis ~1):
     *   Pi = 0.9*Pi + 0.1*norm_meas, r = T_i/Pi,
     *   A = P0-r, B = 1/P0-r,
     *   factor = max(0.01, (A/B)*(1/P0)^2) if B>norm_t else 1
     * factors multiply. */
    if (p0 <= 1e-12f) return 1.0f;
    float inv = 1.0f / p0;
    float mask = 1.0f;
    float pi[2] = { p_plus, p_minus };
    for (int i = 0; i < 2; i++) {
        float pp = 0.9f * pi[i] + 0.1f * norm_meas;
        if (pp <= 1e-12f) continue;
        float r = t / pp;
        float a = p0 - r, b = inv - r;
        if (b <= norm_t) continue;
        float f = (a / b) * inv * inv;
        mask *= f < MASK_FLOOR ? MASK_FLOOR : f;
    }
    return mask;
}

double beam_template_ratio(int dir, int bin)
{
    if (!tables_ready) build_tables();
    if (dir < 0 || dir >= BEAM_DIRS || bin < 0 ||
        bin >= BEAM_BINS)
        return 1.0;
    return templ[dir][bin];
}

void beam_init(beam_t *b, int mode)
{
    if (!tables_ready) build_tables();
    memset(b, 0, sizeof *b);
    b->mode = mode;
    b->locked_beam = -1;
    b->out_len = BEAM_LATENCY;    /* primed zeros */
    for (int o = 0; o < BEAM_NUM; o++)
        for (int k = 0; k < BEAM_BINS; k++)
            b->mask[o][k] = 1.0f;
    b->steer_dir = 0;
    b->best_dir = 0;
    b->steer_hold = STEER_HOLD_HOPS;
}

const char *beam_mode_name(int mode)
{
    return mode == BEAM_EIGHT ? "eight" :
           mode == BEAM_SINGLE ? "single" : "mean";
}

/* Iterative radix-2 FFT, 256 points, in place. */
static void fft256(float *re, float *im, int inverse)
{
    for (int i = 0; i < BEAM_FFT; i++) {
        int r = fft_rev[i];
        if (r > i) {
            float t;
            t = re[i]; re[i] = re[r]; re[r] = t;
            t = im[i]; im[i] = im[r]; im[r] = t;
        }
    }
    for (int len = 2; len <= BEAM_FFT; len <<= 1) {
        int half = len >> 1, step = BEAM_FFT / len;
        for (int base = 0; base < BEAM_FFT; base += len) {
            for (int j = 0; j < half; j++) {
                float wr = fft_tw_re[j * step];
                float wi = fft_tw_im[j * step];
                if (inverse) wi = -wi;
                int u = base + j, v = u + half;
                float vr = re[v] * wr - im[v] * wi;
                float vi = re[v] * wi + im[v] * wr;
                re[v] = re[u] - vr;
                im[v] = im[u] - vi;
                re[u] += vr;
                im[u] += vi;
            }
        }
    }
    if (inverse) {
        float s = 1.0f / BEAM_FFT;
        for (int i = 0; i < BEAM_FFT; i++) {
            re[i] *= s;
            im[i] *= s;
        }
    }
}

/* a_d^H V at bin k via the cross-array collapse; cs/sn are
 * cos/sin(ps), cc/sc cos/sin(pc). V given as per-bin channel
 * re/im rows. */
static inline void steer_dot(const float *vre, const float *vim,
                             float cs, float sn,
                             float cc, float sc,
                             float *ore, float *oim)
{
    float are = vre[0] + vre[2], aim = vim[0] + vim[2];
    float bre = vre[0] - vre[2], bim = vim[0] - vim[2];
    float cre = vre[1] + vre[3], cim = vim[1] + vim[3];
    float dre = vre[1] - vre[3], dim = vim[1] - vim[3];
    *ore = are * cs - bim * sn + cre * cc - dim * sc;
    *oim = aim * cs + bre * sn + cim * cc + dre * sc;
}

static inline void phasor_step(phasor_t *p)
{
    float cs = p->cs * p->ds_re - p->sn * p->ds_im;
    float sn = p->cs * p->ds_im + p->sn * p->ds_re;
    float cc = p->cc * p->dc_re - p->sc * p->dc_im;
    float sc = p->cc * p->dc_im + p->sc * p->dc_re;
    p->cs = cs; p->sn = sn; p->cc = cc; p->sc = sc;
    if (++p->n >= 32) {           /* renormalise drift */
        p->n = 0;
        float ns = 1.0f / sqrtf(cs * cs + sn * sn);
        float nc = 1.0f / sqrtf(cc * cc + sc * sc);
        p->cs *= ns; p->sn *= ns; p->cc *= nc; p->sc *= nc;
    }
}

/* One 128-sample hop: inq holds >= BEAM_FFT samples/channel. */
static void beam_hop(beam_t *b)
{
    /* analysis: demean, window, FFT per mic */
    float re[BEAM_FFT], im[BEAM_FFT];
    for (int c = 0; c < BEAM_CH; c++) {
        double mean = 0;
        for (int n = 0; n < BEAM_FFT; n++) mean += b->inq[c][n];
        mean /= BEAM_FFT;
        for (int n = 0; n < BEAM_FFT; n++) {
            re[n] = (float)(b->inq[c][n] - mean) * win[n];
            im[n] = 0.0f;
        }
        fft256(re, im, 0);
        for (int k = 0; k < BEAM_BINS; k++) {
            b->xre[k][c] = re[k];
            b->xim[k][c] = im[k];
        }
    }
    /* Z = R^-1 X per bin */
    for (int k = 0; k < BEAM_BINS; k++) {
        for (int i = 0; i < BEAM_CH; i++) {
            float zr = 0, zi = 0;
            for (int j = 0; j < BEAM_CH; j++) {
                float wgt = rinv[k][i][j];
                zr += wgt * b->xre[k][j];
                zi += wgt * b->xim[k][j];
            }
            b->zre[k][i] = zr;
            b->zim[k][i] = zi;
        }
    }
    /* 72-direction scoring is only used for BEAM_SINGLE steering;
     * BEAM_EIGHT uses 8 fixed beams + selector energy. */
    if (b->mode == BEAM_SINGLE) {
        for (int d = 0; d < BEAM_DIRS; d++) {
            phasor_t p = phasor_score_tbl[d];
            float agg = 0;
            for (int k = SCORE_BIN_LO; k <= SCORE_BIN_HI;
                 k += SCORE_BIN_STEP) {
                float ore, oim;
                steer_dot(b->xre[k], b->xim[k], p.cs, p.sn,
                          p.cc, p.sc, &ore, &oim);
                float sp = (ore * ore + oim * oim)
                           * sden_recip[d][k];
                agg += sqrtf(sp);
                phasor_step(&p);
            }
            if (!b->score_primed)
                b->score72[d] = agg;
            else
                b->score72[d] += SCORE_EMA * (agg - b->score72[d]);
        }
        b->score_primed = 1;
        int best = 0;
        for (int d = 1; d < BEAM_DIRS; d++)
            if (b->score72[d] > b->score72[best]) best = d;
        b->best_dir = best;
        float mean_score = 0;
        for (int d = 0; d < BEAM_DIRS; d++) mean_score += b->score72[d];
        mean_score /= BEAM_DIRS;
        b->peak_ratio = mean_score > 0 ?
            b->score72[best] / mean_score : 1.0f;
        b->steer_hold++;
        if (best != b->steer_dir &&
            b->steer_hold >= STEER_HOLD_HOPS &&
            b->peak_ratio > STEER_PEAK_MIN &&
            b->score72[best] > b->score72[b->steer_dir] * STEER_HYST) {
            b->steer_dir = best;
            b->steer_hold = 0;
            b->switches++;
            for (int k = 0; k < BEAM_BINS; k++)
                b->mask[0][k] = 1.0f;
        }
    } else {
        b->peak_ratio = 1.0f;
    }
    float ptot[BEAM_BINS], norm_meas[BEAM_BINS];
    for (int k = 0; k < BEAM_BINS; k++) {
        double pt = 0, nm = 0;
        for (int i = 0; i < BEAM_CH; i++)
            pt += (double)b->xre[k][i] * b->xre[k][i]
                + (double)b->xim[k][i] * b->xim[k][i];
        ptot[k] = (float)pt;
        if (pt > 0) {
            for (int i = 0; i < BEAM_CH; i++)
                for (int j = 0; j < BEAM_CH; j++)
                    nm += gj_mat[k][i][j]
                        * ((double)b->xre[k][i] * b->xre[k][j]
                         + (double)b->xim[k][i] * b->xim[k][j]);
            nm /= (BEAM_CH * pt);
        }
        norm_meas[k] = (float)nm;
    }
    /* output direction set */
    int nout = (b->mode == BEAM_EIGHT) ? BEAM_NUM : 1;
    int out_dir[BEAM_NUM];
    for (int o = 0; o < nout; o++)
        out_dir[o] = (b->mode == BEAM_EIGHT) ? o * 9
                                             : b->steer_dir;
    /* scorePow + raw beam spectrum per output direction.
     * single also needs the +-45 degree neighbours' scorePow:
     * computed into sp slots 1/2 (not outputs).
     * eight mode fast path: when locked_beam in [0, BEAM_NUM),
     * only compute sp for locked_beam +- 1 and yre/yim + IFFT
     * for locked_beam, skipping 7/8 of synthesis work with
     * bit-identical output on the locked beam. */
    int lb = (b->mode == BEAM_EIGHT && b->locked_beam >= 0 &&
              b->locked_beam < BEAM_NUM) ? b->locked_beam : -1;
    int lb_plus  = lb >= 0 ? (lb + 1) % BEAM_NUM : -1;
    int lb_minus = lb >= 0 ? (lb + BEAM_NUM - 1) % BEAM_NUM : -1;
    int nsp = (b->mode == BEAM_EIGHT) ? BEAM_NUM : 3;
    for (int o = 0; o < nsp; o++) {
        if (lb >= 0 && o != lb && o != lb_plus && o != lb_minus)
            continue;
        int d = (b->mode == BEAM_EIGHT) ? o * 9 :
                (o == 0) ? b->steer_dir :
                (o == 1) ? (b->steer_dir + 9) % BEAM_DIRS :
                           (b->steer_dir + BEAM_DIRS - 9)
                           % BEAM_DIRS;
        phasor_t p = phasor_out_tbl[d];
        int need_y = (o < nout) && (lb < 0 || o == lb);
        for (int k = 0; k < BEAM_BINS; k++) {
            float ore, oim;
            steer_dot(b->xre[k], b->xim[k], p.cs, p.sn,
                      p.cc, p.sc, &ore, &oim);
            /* stock normalised score P_d=|a^H X|^2/Ptot (on-axis 4,
             * matching T_d=1 template scale) */
            b->sp[o][k] = ptot[k] > 0
                ? (ore * ore + oim * oim) / ptot[k]
                : 0.0f;
            if (need_y) {
                float zre, zim;
                steer_dot(b->zre[k], b->zim[k], p.cs, p.sn,
                          p.cc, p.sc, &zre, &zim);
                float dr = denom_recip[d][k];
                b->yre[o][k] = zre * dr;
                b->yim[o][k] = zim * dr;
            }
            phasor_step(&p);
        }
    }
    /* post-filter mask + synthesis per output */
    for (int o = 0; o < nout; o++) {
        if (lb >= 0 && o != lb) {
            b->band_energy[o] = 0.0f;
            memset(b->ola[o], 0, sizeof b->ola[o]);
            continue;
        }
        int d = out_dir[o];
        /* Stock band: InitDrScore (libr2bbf 0x10d48) creates
         * one ZDr per direction 0..71; for mic=4 the dirs in
         * the rodata set {5-13,23-31,41-49,59-67} (the four
         * diagonals) get the narrow band fields mutated in
         * place (and never restored), all other dirs keep
         * the wide band. So among the 8 outputs the diagonal
         * beams 1/3/5/7 are narrow (bins1..48) and the
         * cardinal beams 0/2/4/6 wide (bins1..96) -- not
         * "dir<=4 wide" as previously implemented, which
         * left 7 of 8 beams narrow. Above the band the mask
         * is the band-top average extended, never per-bin
         * computed, so HF cannot collapse. */
        int diag = (d >= 5 && d <= 13) || (d >= 23 && d <= 31) ||
                   (d >= 41 && d <= 49) || (d >= 59 && d <= 67);
        int hi = diag ? 49 : 97;
        float full[BEAM_BINS];
        for (int k = 1; k < hi; k++) {
            float pp, pm;
            if (b->mode == BEAM_EIGHT) {
                pp = b->sp[(o + 1) % BEAM_NUM][k];
                pm = b->sp[(o + BEAM_NUM - 1) % BEAM_NUM][k];
            } else {
                pp = b->sp[1][k];
                pm = b->sp[2][k];
            }
            float raw = beam_mask_formula(b->sp[o][k], pp, pm,
                                          templ[d][k],
                                          norm_templ[d][k],
                                          norm_meas[k]);
            float m = 0.8f * b->mask[o][k] + 0.2f * raw;
            b->mask[o][k] = m;
            full[k] = m;
        }
        full[0] = 0.25f * (full[1] + full[2] + full[3] + full[4]);
        int navg = (hi == 97) ? 32 : 16;
        double top = 0;
        for (int k = hi - navg; k < hi; k++) top += full[k];
        top /= navg;
        for (int k = hi; k < BEAM_BINS; k++) full[k] = (float)top;
        /* stock frequency smoothing: forward then backward
         * recursive IIR 0.4/0.6 (backward inside band only) */
        for (int k = 1; k < BEAM_BINS; k++)
            full[k] = 0.4f * full[k - 1] + 0.6f * full[k];
        for (int k = hi - 1; k >= 1; k--)
            full[k] = 0.4f * full[k + 1] + 0.6f * full[k];
        for (int k = 0; k < BEAM_BINS; k++) {
            /* mask (ratio) x stock output gain (beam_freq.h) */
            b->yre[o][k] *= full[k] * BEAM_OUT_GAIN;
            b->yim[o][k] *= full[k] * BEAM_OUT_GAIN;
        }
        /* selector energy (stock CalcFrameEnergy): bins
         * 3..48 (187.5Hz-3kHz), post-mask spectrum,
         * E_raw = sqrt(sum|Y[k]|^2 / 128) in stock internal
         * units (our yre is FS scale incl. BEAM_OUT_GAIN,
         * stock float = FS x 2,097,152). No Parseval/window
         * normalisation: stock constants 300/1000 apply to
         * this literal quantity. */
        {
            double ss = 0;
            for (int k = 3; k <= 48; k++)
                ss += (double)b->yre[o][k] * b->yre[o][k]
                    + (double)b->yim[o][k] * b->yim[o][k];
            b->band_energy[o] =
                (float)(sqrt(ss / 128.0) * 2097152.0);
        }
        /* Hermitian spectrum -> IFFT -> window -> OLA */
        re[0] = b->yre[o][0]; im[0] = 0.0f;
        for (int k = 1; k < BEAM_BINS - 1; k++) {
            re[k] = b->yre[o][k];
            im[k] = b->yim[o][k];
            re[BEAM_FFT - k] = b->yre[o][k];
            im[BEAM_FFT - k] = -b->yim[o][k];
        }
        re[BEAM_BINS - 1] = b->yre[o][BEAM_BINS - 1];
        im[BEAM_BINS - 1] = 0.0f;
        fft256(re, im, 1);
        for (int n = 0; n < BEAM_FFT; n++)
            b->ola[o][n] += re[n] * win[n];
    }
    for (int n = 0; n < BEAM_FFT; n++) b->env[n] += win2[n];
    /* emit one hop, shift OLA */
    for (int o = 0; o < nout; o++) {
        for (int n = 0; n < BEAM_HOP; n++) {
            float e = b->env[n] < 0.2f ? 0.2f : b->env[n];
            b->outq[o][b->out_len + n] = b->ola[o][n] / e;
        }
        memmove(b->ola[o], b->ola[o] + BEAM_HOP,
                (BEAM_FFT - BEAM_HOP) * sizeof(float));
        memset(b->ola[o] + BEAM_FFT - BEAM_HOP, 0,
               BEAM_HOP * sizeof(float));
    }
    memmove(b->env, b->env + BEAM_HOP,
            (BEAM_FFT - BEAM_HOP) * sizeof(float));
    memset(b->env + BEAM_FFT - BEAM_HOP, 0,
           BEAM_HOP * sizeof(float));
    b->out_len += BEAM_HOP;
    b->hops++;
    if (b->mode == BEAM_EIGHT && b->hop_count < 4) {
        for (int o = 0; o < BEAM_NUM; o++)
            b->hop_energy[b->hop_count][o] = b->band_energy[o];
        b->hop_count++;
    }
}

int beam_frame(beam_t *b, const float *ch, int frame,
               float *mono)
{
    if (frame > BEAM_MAX_FRAME) frame = BEAM_MAX_FRAME;
    if (frame <= 0) return 0;
    if (b->mode == BEAM_MEAN) {
        for (int i = 0; i < frame; i++) {
            double mix = 0;
            for (int c = 0; c < BEAM_CH; c++)
                mix += ch[i * BEAM_CH + c];
            /* same stock output scale as single/eight */
            mono[i] = (float)(mix / BEAM_CH * BEAM_OUT_GAIN);
        }
        return 0;
    }
    b->hop_count = 0;
    /* feed input in hop-sized chunks, process as available */
    int done = 0;
    while (done < frame) {
        int chunk = frame - done;
        if (chunk > BEAM_HOP) chunk = BEAM_HOP;
        for (int i = 0; i < chunk; i++)
            for (int c = 0; c < BEAM_CH; c++)
                b->inq[c][b->in_len + i] =
                    ch[(done + i) * BEAM_CH + c];
        b->in_len += chunk;
        done += chunk;
        if (b->in_len >= BEAM_FFT) {
            beam_hop(b);
            for (int c = 0; c < BEAM_CH; c++)
                memmove(b->inq[c], b->inq[c] + BEAM_HOP,
                        (b->in_len - BEAM_HOP) * sizeof(float));
            b->in_len -= BEAM_HOP;
        }
    }
    /* pop one frame from the output queue(s) */
    int nout = (b->mode == BEAM_EIGHT) ? BEAM_NUM : 1;
    int avail = b->out_len < frame ? b->out_len : frame;
    for (int o = 0; o < nout; o++) {
        float *dst = (b->mode == BEAM_EIGHT) ? b->out8[o] : mono;
        memcpy(dst, b->outq[o], avail * sizeof(float));
        if (avail < frame)
            memset(dst + avail, 0,
                   (frame - avail) * sizeof(float));
        memmove(b->outq[o], b->outq[o] + avail,
                (b->out_len - avail) * sizeof(float));
    }
    b->out_len -= avail;
    return b->mode == BEAM_EIGHT ? 1 : 0;
}
