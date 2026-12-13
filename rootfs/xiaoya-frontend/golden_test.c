/* golden_test.c - offline golden tests locking the current
 * frontend baseline (AUDIO-FRONTEND.md 8.7).
 *
 * Step 1 values were measured 2026-12-11 from the pre-split
 * code. Step 2 (per-mic multi-channel AEC before the beam,
 * no playback freeze) updated in the same change: AEC test
 * is now 4-mic echo_state_init_mc ERLE + frame-order/latency
 * tests, beam freeze test became a selection-switch test,
 * config defaults tail96/active-15/noise-5. Step 3
 * 8-lane parallel mww (stock CTC-line topology, 12.3):
 * lane-count/arbitration policy + IPC per-lane probs locked
 * here; lane probability itself stays on-device/offline
 * replay (TFLite lib is aarch64-only in the bundle).
 * (continuous AGC -> one-shot wake normalisation) updated
 * in the same change: gain test is now the 0.4 FS formula /
 * clamp / freeze, VAD gained floor-shift + threshold-cap
 * checks, IPC status carries gain_db. Beam/notch/AEC/mww
 * hashes unchanged (arithmetic untouched). Step 4
 * (frequency superdirective beam + post-filter mask) and
 * step 5 (MultiBfSelector state machine) updated in the
 * same change: beam hashes re-measured. Direction/mask-band
 * correction 2026-12-11 late: azimuth is from +x CCW
 * (u=(cos,sin), InitDrPos/GetDis_MD; the +y reading was a
 * sincosf arg-order misread) and the narrow mask band is
 * the diagonal dir set {5-13,23-31,41-49,59-67}, not
 * dir<=4-wide; beam hashes re-measured again,
 * mask formula/template and selector weight/hold checks
 * added. Gain-scale alignment (11.6) updated in the same
 * change: beam output x2 to the stock scale (beam hashes,
 * selector absolute thresholds x2), AEC s16 staging gain
 * ranging (loud-signal ERLE + scale steps; normal-level
 * AEC hash/ERLE unchanged), BfOut initial gain 1.0 + gated manual
 * one-shot normalisation, mww feed default 0 dB.
 * Run via ./run-golden.sh (host gcc, host libspeexdsp).
 * Any intentional behaviour change in steps 3-5 updates the
 * affected golden here in the same change, with the reason.
 *
 * Covered: eight-beam selection 8/8 + mono hashes + switch,
 * mean/single beam hashes + steering delays, wake gain,
 * notch hash, AEC multi-channel ERLE + output hash + frame
 * order, reference decimation, VAD phase/segment sequence,
 * IPC framing, mww mel frontend feature hash, config.
 * Not covered offline: mww probability (TFLite lib is
 * aarch64-only in the bundle) - that baseline is the
 * on-device 3 m wake check. */
#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

#include "aec_mc.h"
#include "beam_freq.h"
#include "capture.h"
#include "fe_common.h"
#include "frontend.h"
#include "gain.h"
#include "ipc.h"
#include "mww_frontend.h"
#include "selector.h"
#include "vad.h"
#include "wake.h"

static int failures;
#define CHECK(cond, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d: ", __func__, __LINE__); \
                   printf(__VA_ARGS__); putchar('\n'); failures++; } \
} while (0)

static uint64_t fnv(const void *p, size_t n, uint64_t h)
{
    const unsigned char *b = p;
    if (!h) h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
    return h;
}
static uint32_t lcg = 123456789u;
static float frand(void)
{
    lcg = lcg * 1664525u + 1013904223u;
    return (float)((lcg >> 9) & 0x7fffffu) / 4194304.0f - 1.0f;
}
static const double px[4] = {-0.03, 0, 0.03, 0}, py[4] = {0, -0.03, 0, 0.03};
static float plane(int c, long t, double th, double amp)
{
    /* th = azimuth from +x CCW (stock InitDrPos): u=(cos,sin) */
    double tau = (px[c] * cos(th) + py[c] * sin(th)) / 343.3;
    double tt = t / 16000.0 + tau, v = 0;
    static const double f[5] = {300, 700, 1200, 2100, 3400};
    static const double a[5] = {1.0, 0.7, 0.5, 0.35, 0.25};
    for (int j = 0; j < 5; j++) v += a[j] * sin(2 * M_PI * f[j] * tt + j * 1.7);
    return (float)(amp * v / 2.8);
}

static void test_beam_eight(void)
{
    static const uint64_t want_hash[8] = {
        0xbe5e8878cf686988ULL, 0xf55abf9eac4c1602ULL,
        0x57ec238980db7f28ULL, 0x38d5e02735f7d348ULL,
        0x505190cc80e19b24ULL, 0x9f4d02e7422248a8ULL,
        0x1c1abb16d90ad31cULL, 0x1399825da46727cfULL,
    };
    for (int k = 0; k < 8; k++) {
        static beam_t b; static selector_t s;
        beam_init(&b, BEAM_EIGHT); selector_init(&s);
        float ch[320 * 4], mono[320]; uint64_t h = 0; long t = 0;
        /* AEC queue prime: silent frames must not prime the
         * selector floors (step 2 regression) */
        memset(ch, 0, sizeof ch);
        for (int fr = 0; fr < 2; fr++)
            if (beam_frame(&b, ch, 320, mono)) {
                for (int h = 0; h < b.hop_count; h++)
                    selector_hop(&s, b.hop_energy[h]);
                selector_mono(&s, b.out8, 320, mono);
            }
        /* stock: no prime; silence = no global segment and
         * frame_counter frozen */
        CHECK(s.global_start < 0 && s.frame_counter == 0,
              "beam8 k=%d silence global=%ld fc=%ld", k,
              s.global_start, s.frame_counter);
        lcg = 999 + k;
        for (int fr = 0; fr < 20; fr++) {
            for (int i = 0; i < 320; i++)
                for (int c = 0; c < 4; c++) ch[i * 4 + c] = 0.001f * frand();
            if (beam_frame(&b, ch, 320, mono)) {
                for (int h = 0; h < b.hop_count; h++)
                    selector_hop(&s, b.hop_energy[h]);
                selector_mono(&s, b.out8, 320, mono);
            }
            t += 320;
        }
        for (int fr = 0; fr < 40; fr++) {
            for (int i = 0; i < 320; i++)
                for (int c = 0; c < 4; c++)
                    ch[i * 4 + c] = plane(c, t + i, k * M_PI / 4, 0.2);
            if (beam_frame(&b, ch, 320, mono)) {
                for (int h = 0; h < b.hop_count; h++)
                    selector_hop(&s, b.hop_energy[h]);
                selector_mono(&s, b.out8, 320, mono);
            }
            t += 320;
            h = fnv(mono, sizeof mono, h);
        }
        CHECK(s.selected == k, "beam8 k=%d sel=%d", k, s.selected);
        CHECK(h == want_hash[k], "beam8 k=%d hash=%016llx want %016llx",
              k, (unsigned long long)h, (unsigned long long)want_hash[k]);
        /* no playback freeze (step 2): selection must be
         * able to move to another azimuth */
        for (int fr = 0; fr < 40; fr++) {
            for (int i = 0; i < 320; i++)
                for (int c = 0; c < 4; c++)
                    ch[i * 4 + c] = plane(c, t + i,
                                          ((k + 4) % 8) * M_PI / 4, 0.2);
            if (beam_frame(&b, ch, 320, mono)) {
                for (int h = 0; h < b.hop_count; h++)
                    selector_hop(&s, b.hop_energy[h]);
                selector_mono(&s, b.out8, 320, mono);
            }
            t += 320;
        }
        CHECK(s.selected == (k + 4) % 8,
              "beam8 k=%d switch sel=%d want %d",
              k, s.selected, (k + 4) % 8);
    }
    printf("beam_eight done\n");
}

static void test_beam_mean_single(void)
{
    static const uint64_t want[2] = {0xbaadccd1a269b443ULL,
                                     0xfd08725a387bd7f2ULL};
    for (int mode = 0; mode <= 1; mode++) {
        static beam_t b; beam_init(&b, mode);
        float ch[320 * 4], mono[320]; uint64_t h = 0; long t = 0;
        for (int fr = 0; fr < 60; fr++) {
            for (int i = 0; i < 320; i++)
                for (int c = 0; c < 4; c++)
                    ch[i * 4 + c] = plane(c, t + i, M_PI / 4, 0.2);
            beam_frame(&b, ch, 320, mono); t += 320;
            h = fnv(mono, sizeof mono, h);
        }
        CHECK(h == want[mode], "beam mode=%d hash=%016llx", mode,
              (unsigned long long)h);
        if (mode == 1) {
            /* plane wave at azimuth 45 deg = dir 9 */
            CHECK(b.steer_dir >= 7 && b.steer_dir <= 11,
                  "single steer_dir=%d", b.steer_dir);
            CHECK(b.peak_ratio > 1.12f,
                  "single peak_ratio=%.4f", b.peak_ratio);
        }
    }
    /* mean mode sits on the same stock x2 output scale:
     * identical channels pass at exactly BEAM_OUT_GAIN */
    {
        static beam_t b; beam_init(&b, BEAM_MEAN);
        float ch[320 * 4], mono[320];
        for (int i = 0; i < 320 * 4; i++) ch[i] = 0.25f;
        beam_frame(&b, ch, 320, mono);
        CHECK(mono[0] == 0.5f && mono[319] == 0.5f,
              "mean out gain mono=%.4f", mono[0]);
    }
    printf("beam_mean_single done\n");
}

static void test_beam_mask(void)
{
    /* stock Calc_Intf on normalised scores: on-axis source,
     * neighbours at template level -> mask ~1 */
    float m1 = beam_mask_formula(4.0f, 0.1f, 0.1f, 0.1f, 0.05f, 0.25f);
    CHECK(m1 > 0.8f && m1 < 1.3f, "mask own=%.3f", m1);
    /* neighbour source: own score low, neighbour high */
    float m2 = beam_mask_formula(0.1f, 4.0f, 0.1f, 0.1f, 0.05f, 0.25f);
    CHECK(m2 < m1, "mask neighbour=%.3f own=%.3f", m2, m1);
    /* gate: B <= norm_template -> factor 1 */
    CHECK(fabsf(beam_mask_formula(2.0f, 0.01f, 0.01f, 0.5f, 10.0f, 0.05f) - 1) < 1e-6,
          "mask gate");
    /* template: low bins ~1 (no directivity), mid bins < 1 */
    CHECK(beam_template_ratio(0, 8) > 0.5,
          "templ bin8=%.3f", beam_template_ratio(0, 8));
    CHECK(beam_template_ratio(0, 32) < beam_template_ratio(0, 8),
          "templ bin32=%.3f", beam_template_ratio(0, 32));
    printf("beam_mask done own=%.3f neighbour=%.3f\n", m1, m2);
}

static void test_selector(void)
{
    /* stock weight formula + clamps (8.4) */
    CHECK(fabs(selector_weight(0, 1, 4.5) - 0.01) < 1e-12,
          "sel weight low");
    CHECK(fabs(selector_weight(4.5, 1, 4.5) - 0.99) < 1e-12,
          "sel weight high");
    CHECK(fabs(selector_weight(3.375, 1, 4.5) - 0.5) < 1e-12,
          "sel weight mid=%.4f", selector_weight(3.375, 1, 4.5));
    /* stock hop semantics: quiet E=20000 (stock units) on
     * all beams opens no segment; beam3 at 7x quiet with
     * neighbours at 2.4x starts its segment (>=19/38 weights
     * >=0.5) and wins the block ranking */
    static selector_t s; selector_init(&s);
    float be[BEAM_NUM];
    for (int k = 0; k < BEAM_NUM; k++) be[k] = 20000.0f;
    for (int fr = 0; fr < 200; fr++) selector_hop(&s, be);
    CHECK(s.global_start < 0, "sel quiet global=%ld",
          s.global_start);
    for (int k = 0; k < BEAM_NUM; k++)
        be[k] = (k == 3) ? 140000.0f : 48000.0f;
    for (int fr = 0; fr < 200; fr++) selector_hop(&s, be);
    CHECK(s.global_start >= 0, "sel far no global segment");
    CHECK(s.vad_start[3] >= 0, "sel far beam3 not in segment");
    CHECK(s.selected == 3, "sel far selected=%d", s.selected);
    /* noise-start: baseline ring fills with the noise level,
     * weight does not saturate/pin (old prime bug) */
    selector_init(&s);
    for (int k = 0; k < BEAM_NUM; k++) be[k] = 200000.0f;
    for (int fr = 0; fr < 400; fr++) selector_hop(&s, be);
    CHECK(s.weight[0] < 0.5, "sel noise-start weight=%.2f",
          s.weight[0]);
    printf("selector done\n");
}

static void test_gain(void)
{
    /* One-shot 0.4 FS wake normalisation (step 3): init is
     * 1.0 (stock bf.out.scale, 11.6), each wake replaces it
     * from the history peak, clamped [1/300, 300], frozen
     * otherwise (no per-frame adaptation exists to test). */
    gain_t a; gain_init(&a, GAIN_INIT_DB);
    CHECK(a.gain_lin == 1.0 && a.gain_db == 0.0,
          "init gain=%.6f/%.1fdB", a.gain_lin, a.gain_db);
    /* far3m-like peak -39.1 dBFS (stock x2 mono) -> ~36x,
     * phrase peak 0.4 FS */
    double peak = pow(10.0, -39.1 / 20.0);
    double delta = gain_wake_update(&a, peak);
    CHECK(fabs(a.gain_lin * peak - 0.4) < 1e-12,
          "norm peak=%.6f", a.gain_lin * peak);
    CHECK(fabs(a.gain_db - 31.14) < 0.01, "gain_db=%.3f", a.gain_db);
    CHECK(fabs(delta - a.gain_db) < 1e-12,
          "delta=%.6f", delta);
    CHECK(a.updates == 1 && a.wake_peak == peak, "updates/peak");
    /* near loud peak clamps at 1/300, tiny peak at 300 */
    gain_wake_update(&a, 200.0);
    CHECK(fabs(a.gain_lin - 1.0 / 300.0) < 1e-15,
          "min clamp=%.8f", a.gain_lin);
    gain_wake_update(&a, 1e-6);
    CHECK(a.gain_lin == 300.0, "max clamp=%.3f", a.gain_lin);
    /* zero/NaN peak keeps the frozen gain */
    double before = a.gain_lin;
    CHECK(gain_wake_update(&a, 0.0) == 0.0 && a.gain_lin == before,
          "zero peak moved gain");
    CHECK(gain_wake_update(&a, NAN) == 0.0 && a.gain_lin == before,
          "NaN peak moved gain");
    /* manual-session one-shot (11.6): gated on a speech-like
     * history peak, only before the first wake */
    gain_t m; gain_init(&m, GAIN_INIT_DB);
    /* ambient peak -51 dBFS vs floor -57 + margin 12: skip */
    CHECK(gain_manual_update(&m, pow(10.0, -51.0 / 20.0),
                             -57.0, 12.0) == 0.0 &&
          m.gain_lin == 1.0 && m.updates == 0,
          "manual ambient pumped gain=%.3f", m.gain_lin);
    /* speech peak -39.1 dBFS above the gate: normalise */
    double md = gain_manual_update(&m, peak, -57.0, 12.0);
    CHECK(md > 0 && fabs(m.gain_lin * peak - 0.4) < 1e-12 &&
          m.updates == 1, "manual speech gain=%.3f", m.gain_lin);
    /* after that, manual entries never move the frozen gain */
    CHECK(gain_manual_update(&m, peak * 4, -57.0, 12.0) == 0.0,
          "manual moved frozen gain");
    printf("gain done\n");
}

static capture_t cap; /* large: keep static */

static void test_notch_and_refdecim(void)
{
    capture_init(&cap, 1);
    capture_notch_init(&cap);
    double in = 0, out = 0; uint64_t h = 0;
    for (int i = 0; i < 16000; i++) {
        double x = 0.3 * sin(2 * M_PI * 2833.33 * i / 16000)
                 + 0.3 * sin(2 * M_PI * 1000 * i / 16000);
        float v = capture_notch_frame(&cap, 0, (float)x);
        h = fnv(&v, sizeof v, h);
        if (i >= 8000) { in += x * x; out += (double)v * v; }
    }
    CHECK(h == 0xb1039cb4e9c70126ULL, "notch hash=%016llx",
          (unsigned long long)h);
    CHECK(fabs(10 * log10(out / in) - (-3.012)) < 0.01,
          "notch ratio=%.3f", 10 * log10(out / in));

    /* 48k stereo sine -> 16k ring: count + level, alias reject */
    for (int trial = 0; trial < 2; trial++) {
        capture_init(&cap, 1);
        double freq = trial == 0 ? 1000.0 : 12000.0;
        static int32_t buf[4800 * 2];
        for (int chunk = 0; chunk < 10; chunk++) {
            for (int i = 0; i < 4800; i++) {
                long t = chunk * 4800L + i;
                double v = 0.5 * sin(2 * M_PI * freq * t / 48000.0);
                int32_t s = (int32_t)lrint(v * 2147483648.0);
                buf[i * 2] = s; buf[i * 2 + 1] = s;
            }
            capture_ref_feed(&cap, buf, 4800);
        }
        CHECK(cap.ref_total == 16000, "ref_total=%ld", cap.ref_total);
        double ss = 0; int n = 8000;
        for (int i = 0; i < n; i++) {
            float v = cap.ref_ring[((cap.ref_total - n + i) &
                                    (REF_RING_SAMPLES - 1)) *
                                   REF_CHANNELS];
            ss += (double)v * v;
        }
        double rms = sqrt(ss / n);
        if (trial == 0)
            CHECK(fabs(rms - 0.3535) < 0.01, "ref 1k rms=%.4f", rms);
        else
            CHECK(rms < 0.03, "ref 12k rms=%.4f (alias leak)", rms);
    }
    printf("notch_refdecim done\n");
}

static void test_aec_mc(void)
{
    /* staging scale (11.6 gain ranging): common mic/ref
     * factor, relative gain preserved at any scale */
    CHECK(aec_mc_stage_s16(0.5, 1.0, 1.0) == 16384,
          "stage 0.5FS=%d", aec_mc_stage_s16(0.5, 1.0, 1.0));
    CHECK(aec_mc_stage_s16(2.0, 1.0, 0.25) == 16384,
          "stage 2FS@1/4=%d", aec_mc_stage_s16(2.0, 1.0, 0.25));
    CHECK(aec_mc_stage_s16(2.25, 1.0, 0.25) ==
          9 * aec_mc_stage_s16(0.25, 1.0, 0.25),
          "stage relative gain");
    /* 4-mic synthetic echo: per-mic taps at +9ms onset (the
     * ref_delay-shifted origin) + room taps to +84ms, gated
     * speech-like far end. Through the real 320->256->320
     * queue; ERLE per mic on time-aligned delayed raw. */
    enum { FR = 320, SECS = 8, N = 16000 * SECS };
    static float farb[N], micb[4][N];
    lcg = 424242; float lp = 0, lp2 = 0, elp[4] = {0};
    for (int i = 0; i < N; i++) {
        float gate = (fmodf(i / 16000.0f, 1.7f) < 1.25f) ? 1.0f : 0.08f;
        float am = 0.65f + 0.35f * sinf(2 * (float)M_PI * 3.1f * i / 16000.0f);
        lp += 0.28f * (frand() - lp); lp2 += 0.28f * (lp - lp2);
        farb[i] = 0.5f * gate * am * lp2 * 4.0f;
        for (int c = 0; c < 4; c++) {
            float e = 0; int d = 144 + c * 7;
            if (i >= d) e += (0.35f - 0.03f * c) * farb[i - d];
            if (i >= d + 176) e += 0.12f * farb[i - d - 176];
            if (i >= d + 592) e += 0.05f * farb[i - d - 592];
            if (i >= d + 1200) e += 0.025f * farb[i - d - 1200];
            elp[c] += 0.55f * (e - elp[c]);
            micb[c][i] = elp[c] + 0.0005f * frand();
        }
    }
    aec_mc_config_t cfg = { .use_ns = 1, .use_preprocess = 1,
                            .denoise = 1, .echo_suppress = -40,
                            .echo_suppress_active = -15,
                            .noise_suppress = -5,
                            .tail_samples = 1536 };
    static aec_mc_t aec;
    aec_mc_init(&aec, &cfg);
    CHECK(aec_mc_start(&aec) == 0, "aec_mc start");
    aec.active = 1;
    double raw[4] = {0}, clean[4] = {0};
    uint64_t h = 0;
    for (int fr = 0; fr < N / FR; fr++) {
        float ch[FR * 4], clean_ch[FR * 4], raw_ch[FR * 4];
        float ref_dly[FR * AEC_REFS], ref2[FR * AEC_REFS];
        for (int i = 0; i < FR; i++) {
            /* stock dual reference; mono far end => L==R */
            ref2[i * AEC_REFS] = ref2[i * AEC_REFS + 1] =
                farb[fr * FR + i];
            for (int c = 0; c < 4; c++)
                ch[i * 4 + c] = micb[c][fr * FR + i];
        }
        double ref_ss = 0;
        for (int i = 0; i < FR; i++) {
            double v = farb[fr * FR + i]; ref_ss += v * v;
        }
        aec_mc_ref_update(&aec, rms_db_of(ref_ss, FR));
        int aec_ran, ns_ran;
        aec_mc_process(&aec, ch, ref2, 1.0, 1.0,
                       rms_db_of(ref_ss, FR), -30.0,
                       clean_ch, raw_ch, ref_dly, &aec_ran, &ns_ran);
        CHECK(aec_ran == 1 && ns_ran == 1, "aec_mc frame %d ran %d/%d",
              fr, aec_ran, ns_ran);
        int16_t o[FR * 4];
        for (int i = 0; i < FR * 4; i++)
            o[i] = (int16_t)lrint(clean_ch[i] * 32768.0);
        h = fnv(o, sizeof o, h);
        /* steady window 4-7 s of output time */
        if (fr >= 4 * 50 && fr < 7 * 50)
            for (int i = 0; i < FR; i++)
                for (int c = 0; c < 4; c++) {
                    double r = raw_ch[i * 4 + c];
                    double v = clean_ch[i * 4 + c];
                    raw[c] += r * r; clean[c] += v * v;
                }
    }
    double erle[4];
    for (int c = 0; c < 4; c++) {
        erle[c] = 10 * log10(raw[c] / clean[c]);
        printf("aec_mc mic%d erle=%.2f\n", c, erle[c]);
    }
    printf("aec_mc hash=%016llx blocks=%ld underruns=%ld\n",
           (unsigned long long)h, aec.aec_blocks,
           aec.queue_underruns);
    CHECK(aec.queue_underruns == 0, "aec_mc underruns=%ld",
          aec.queue_underruns);
    /* measured 2026-12-11 step 2; re-measured 2026-12-11
     * late after stock dual-reference (L==R here) + per-mic
     * residual fork: identical refs split adaptation, ERLE
     * a few dB lower on this synthetic, still >54 dB.
     * Gain ranging must not move this normal-level result
     * (staging scale stays 1.0 -- checked below) */
    static const double want_erle[4] =
        {56.53, 55.85, 55.01, 54.15};
    for (int c = 0; c < 4; c++)
        CHECK(fabs(erle[c] - want_erle[c]) < 0.05,
              "aec_mc mic%d erle=%.3f want %.2f", c, erle[c],
              want_erle[c]);
    CHECK(h == 0x929cda95c7ff7eb5ULL, "aec_mc hash=%016llx",
          (unsigned long long)h);
    CHECK(aec.aec_blocks == 500, "aec_mc blocks=%ld",
          aec.aec_blocks);
    aec_mc_destroy(&aec);
    /* loud near speech (11.6): mic scaled x6 (echo path
     * gain x6, reference stays FS-bounded as loopback is),
     * so conditioned mic peaks exceed 1.0 FS -- full-scale
     * staging clipped these before the AEC. Gain ranging
     * must step the scale down and keep ERLE in range. */
    aec_mc_init(&aec, &cfg);
    CHECK(aec_mc_start(&aec) == 0, "aec_mc loud start");
    aec.active = 1;
    {
        double rawl[4] = {0}, cleanl[4] = {0}, mic_peak = 0;
        for (int fr = 0; fr < N / FR; fr++) {
            float ch[FR * 4], clean_ch[FR * 4], raw_ch[FR * 4],
                  ref_dly[FR * AEC_REFS], ref[FR * AEC_REFS];
            for (int i = 0; i < FR; i++) {
                ref[i * AEC_REFS] = ref[i * AEC_REFS + 1] =
                    farb[fr * FR + i];
                for (int c = 0; c < 4; c++) {
                    ch[i * 4 + c] = micb[c][fr * FR + i] * 6.0f;
                    double av = fabs((double)ch[i * 4 + c]);
                    if (av > mic_peak) mic_peak = av;
                }
            }
            double ref_ss = 0;
            for (int i = 0; i < FR; i++)
                ref_ss += (double)farb[fr * FR + i] *
                          farb[fr * FR + i];
            aec_mc_ref_update(&aec, rms_db_of(ref_ss, FR));
            int aec_ran, ns_ran;
            aec_mc_process(&aec, ch, ref, 1.0, 1.0,
                           rms_db_of(ref_ss, FR), -30.0,
                           clean_ch, raw_ch, ref_dly,
                           &aec_ran, &ns_ran);
            if (fr >= 4 * 50 && fr < 7 * 50)
                for (int i = 0; i < FR; i++)
                    for (int c = 0; c < 4; c++) {
                        double r = raw_ch[i * 4 + c];
                        double v = clean_ch[i * 4 + c];
                        rawl[c] += r * r; cleanl[c] += v * v;
                    }
        }
        printf("aec_mc loud mic_peak=%.2fFS scale=%.4f erle=",
               mic_peak, aec.stage_scale);
        CHECK(aec.stage_scale <= 0.25,
              "loud scale=%.4f", aec.stage_scale);
        for (int c = 0; c < 4; c++) {
            double e = 10 * log10(rawl[c] / cleanl[c]);
            printf("%.2f ", e);
            CHECK(mic_peak > 1.0, "loud mic_peak=%.2f", mic_peak);
            CHECK(e > 40.0, "aec_mc loud mic%d erle=%.2f", c, e);
        }
        printf("\n");
    }
    aec_mc_destroy(&aec);
    /* stock silent-reference shortcut: all-zero reference
     * blocks must not step the canceller (aec_blocks stays
     * 0, preprocess runs NS-only); first non-zero reference
     * block resumes it */
    aec_mc_init(&aec, &cfg);
    CHECK(aec_mc_start(&aec) == 0, "aec_mc silence start");
    aec.active = 1;
    for (int fr = 0; fr < 20; fr++) {
        float ch[FR * 4], clean_ch[FR * 4], raw_ch[FR * 4];
        float ref_dly[FR * AEC_REFS], ref[FR * AEC_REFS] = {0};
        for (int i = 0; i < FR * 4; i++)
            ch[i] = 0.01f * frand();
        if (fr >= 10)
            for (int i = 0; i < FR * AEC_REFS; i++)
                ref[i] = 0.1f * frand();
        int aec_ran, ns_ran;
        aec_mc_process(&aec, ch, ref, 1.0, 1.0, -120, -40,
                       clean_ch, raw_ch, ref_dly,
                       &aec_ran, &ns_ran);
        if (fr == 9)
            CHECK(aec.aec_blocks == 0,
                  "silent ref stepped AEC blocks=%ld",
                  aec.aec_blocks);
    }
    CHECK(aec.aec_blocks > 0,
          "non-zero ref did not resume AEC blocks=%ld",
          aec.aec_blocks);
    aec_mc_destroy(&aec);
    printf("aec_mc done\n");
}

static void test_aec_frame_order(void)
{
    /* Passthrough (no AEC, no preprocess): output must be the
     * input delayed exactly AEC_QUEUE_LATENCY samples, sample
     * order and channel order preserved across the 320/256
     * re-blocking; delayed raw/ref aligned to it. */
    aec_mc_config_t cfg = { .use_ns = 0, .use_preprocess = 0,
                            .denoise = 1, .echo_suppress = -40,
                            .echo_suppress_active = -15,
                            .noise_suppress = -5,
                            .tail_samples = 1536 };
    static aec_mc_t aec;
    aec_mc_init(&aec, &cfg);
    aec_mc_pre_init(&aec);
    long t = 0; int bad = 0;
    for (int fr = 0; fr < 25; fr++) {
        float ch[320 * 4], ref[320 * AEC_REFS], clean_ch[320 * 4];
        float raw_ch[320 * 4], ref_dly[320 * AEC_REFS];
        for (int i = 0; i < 320; i++) {
            ref[i * AEC_REFS] = (float)((t + i) % 1000) * 0.0005f;
            ref[i * AEC_REFS + 1] =
                (float)((t + i) % 700) * 0.0003f;
            for (int c = 0; c < 4; c++)
                ch[i * 4 + c] =
                    (float)(((t + i) * 4 + c) % 4000) * 0.0002f - 0.4f;
        }
        int aec_ran, ns_ran;
        aec_mc_process(&aec, ch, ref, 1.0, 1.0, -120, -30,
                       clean_ch, raw_ch, ref_dly, &aec_ran, &ns_ran);
        for (int i = 0; i < 320; i++) {
            long src = t + i - AEC_QUEUE_LATENCY;
            for (int c = 0; c < 4; c++) {
                float want = src < 0 ? 0.0f :
                    (float)((src * 4 + c) % 4000) * 0.0002f - 0.4f;
                /* s16 staging round-trip (scale 1.0 here) */
                want = (float)lrint(want * 32768.0) / 32768.0f;
                if (fabsf(clean_ch[i * 4 + c] - want) > 1e-6f) bad++;
                if (fabsf(raw_ch[i * 4 + c] -
                          (src < 0 ? 0.0f :
                           (float)((src * 4 + c) % 4000) * 0.0002f
                           - 0.4f)) > 1e-6f) bad++;
            }
            float want_ref = src < 0 ? 0.0f :
                (float)(src % 1000) * 0.0005f;
            float want_ref1 = src < 0 ? 0.0f :
                (float)(src % 700) * 0.0003f;
            if (fabsf(ref_dly[i * AEC_REFS] - want_ref) > 1e-6f)
                bad++;
            if (fabsf(ref_dly[i * AEC_REFS + 1] - want_ref1) > 1e-6f)
                bad++;
        }
        t += 320;
    }
    CHECK(bad == 0, "frame_order bad=%d", bad);
    CHECK(aec.queue_underruns == 0, "frame_order underruns=%ld",
          aec.queue_underruns);
    aec_mc_destroy(&aec);

    /* Preprocess on: impulse latency = queue + one AEC frame */
    cfg.use_ns = 1;
    aec_mc_init(&aec, &cfg);
    aec_mc_pre_init(&aec);
    long peak_at = -1; float peak = 0; t = 0;
    for (int fr = 0; fr < 25; fr++) {
        float ch[320 * 4] = {0}, ref[320 * AEC_REFS] = {0};
        float clean_ch[320 * 4], raw_ch[320 * 4];
        float ref_dly[320 * AEC_REFS];
        if (fr == 10) ch[0] = 0.6f;
        int aec_ran, ns_ran;
        aec_mc_process(&aec, ch, ref, 1.0, 1.0, -120, -30,
                       clean_ch, raw_ch, ref_dly, &aec_ran, &ns_ran);
        for (int i = 0; i < 320; i++) {
            float v = fabsf(clean_ch[i * 4]);
            if (v > peak) { peak = v; peak_at = t + i; }
        }
        t += 320;
    }
    printf("aec latency impulse peak_at=%ld want=%ld\n", peak_at,
           10L * 320 + AEC_QUEUE_LATENCY + AEC_PRE_LATENCY);
    CHECK(peak_at == 10L * 320 + AEC_QUEUE_LATENCY + AEC_PRE_LATENCY,
          "aec latency peak_at=%ld", peak_at);
    aec_mc_destroy(&aec);
    printf("aec_frame_order done\n");
}

static int led_calls, led_last;
static void led_cb(void *ctx, int v) { (void)ctx; led_calls++; led_last = v; }

static void test_vad(void)
{
    vad_t v; vad_init(&v, 12.0, 4.0, 25);
    vad_ctx_t ctx = { .use_led = 0, .led_set = led_cb };
    double now = 0;
    for (int i = 0; i < 25; i++) vad_frame(&v, -70, now += 0.02, &ctx);
    CHECK(v.phase == VAD_CAL, "vad phase after settle=%d", v.phase);
    for (int i = 0; i < 50; i++) vad_frame(&v, -70, now += 0.02, &ctx);
    CHECK(v.phase == VAD_RUN, "vad phase after cal=%d", v.phase);
    CHECK(fabs(v.floor_db - (-70)) < 1e-9, "floor=%.3f", v.floor_db);
    CHECK(fabs(vad_threshold(&v) - (-58)) < 1e-9,
          "thr=%.3f", vad_threshold(&v));
    for (int i = 0; i < 2; i++) vad_frame(&v, -40, now += 0.02, &ctx);
    CHECK(!v.in_speech, "vad onset early");
    vad_frame(&v, -40, now += 0.02, &ctx);
    CHECK(v.in_speech && v.events == 1 && v.segments == 1,
          "vad speech start events=%ld", v.events);
    for (int i = 0; i < 24; i++) vad_frame(&v, -70, now += 0.02, &ctx);
    CHECK(v.in_speech, "vad hangover early end");
    vad_frame(&v, -70, now += 0.02, &ctx);
    CHECK(!v.in_speech, "vad hangover end");

    /* CAL_LED path + LED offset */
    vad_init(&v, 12.0, 4.0, 25);
    ctx.use_led = 1; ctx.led_bright = 48; ctx.idle_bright = 0;
    led_calls = 0; now = 0;
    for (int i = 0; i < 25; i++) vad_frame(&v, -70, now += 0.02, &ctx);
    for (int i = 0; i < 50; i++) vad_frame(&v, -70, now += 0.02, &ctx);
    CHECK(v.phase == VAD_CAL_LED && led_last == 48,
          "cal_led phase=%d led=%d", v.phase, led_last);
    for (int i = 0; i < 25; i++) vad_frame(&v, -68, now += 0.02, &ctx);
    CHECK(v.phase == VAD_RUN, "cal_led done phase=%d", v.phase);
    CHECK(fabs(v.led_offset_db - 2.0) < 1e-9,
          "led_offset=%.3f", v.led_offset_db);

    /* Step 3: floor lives on the normalised BfOut scale.
     * A wake gain jump shifts floor+threshold by the same
     * delta (segmentation invariant), and the threshold cap
     * is -14 dBFS so a far-wake floor near -37 dBFS still
     * gets floor+margin instead of the old -26 cap. */
    vad_init(&v, 12.0, 4.0, 25);
    v.phase = VAD_RUN; v.floor_db = -70.0; v.floor_led_db = -68.0;
    vad_shift_floor(&v, 37.16);
    CHECK(fabs(v.floor_db - (-32.84)) < 1e-9 &&
          fabs(v.floor_led_db - (-30.84)) < 1e-9,
          "shifted floor=%.3f/%.3f", v.floor_db, v.floor_led_db);
    CHECK(fabs(vad_threshold(&v) - (-20.84)) < 1e-9,
          "shifted thr=%.3f", vad_threshold(&v));
    v.floor_db = -10.0;
    CHECK(vad_threshold(&v) == -14.0,
          "thr cap=%.3f", vad_threshold(&v));
    v.floor_db = -90.0;
    CHECK(vad_threshold(&v) == -72.0,
          "thr floor cap=%.3f", vad_threshold(&v));
    printf("vad done\n");
}

static void test_ipc(void)
{
    static ipc_t ipc;
    ipc_init(&ipc, NULL, NULL);
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    ipc.client_fd = sv[0];
    ipc_send_wake(&ipc, "小雅小雅", 24.0);
    float mono[FRAME];
    for (int i = 0; i < FRAME; i++) mono[i] = 0.5f;
    ipc_audio_frame(&ipc, mono, 1.0);
    ipc_audio_frame(&ipc, mono, 1.0);
    struct ipc_status st = { .aec = "bypass", .mww_triggers = 3,
                             .mww_rejects = 1, .sherpa_confirm = 1,
                             .gain_db = 37.2, .mww_lanes = 8,
                             .mww_trigger_lane = 2,
                             .mww_probs = {0, 0.1f, 0.996f, 0, 0,
                                           0, 0.012f, 0} };
    ipc_send_status(&ipc, &st);
    ipc_flush(&ipc);
    static uint8_t buf[8192];
    ssize_t n = read(sv[1], buf, sizeof buf);
    CHECK(n > 0, "ipc read %zd", n);
    size_t off = 0; int types[4] = {0}; int nt = 0;
    char status_json[1024] = {0};
    while (off + 16 <= (size_t)n && nt < 4) {
        uint16_t magic, len;
        memcpy(&magic, buf + off, 2);
        memcpy(&len, buf + off + 4, 2);
        CHECK(magic == 0x5841, "ipc magic %04x", magic);
        types[nt++] = buf[off + 3];
        if (buf[off + 3] == 3) { /* AUDIO */
            uint32_t seq; memcpy(&seq, buf + off + 8, 4);
            CHECK(len == FRAME * 4 && seq == 1,
                  "audio len=%u seq=%u", len, seq);
            int16_t s0; memcpy(&s0, buf + off + 16, 2);
            CHECK(s0 == 16384, "audio sample=%d", s0);
        }
        if (buf[off + 3] == 4) { /* STATUS */
            size_t c = len < sizeof status_json - 1
                     ? len : sizeof status_json - 1;
            memcpy(status_json, buf + off + 16, c);
        }
        off += 16 + len;
    }
    CHECK(nt == 3 && types[0] == 2 && types[1] == 3 && types[2] == 4,
          "ipc types %d %d %d %d", nt, types[0], types[1], types[2]);
    CHECK(strstr(status_json, "\"mww_triggers\":3") != NULL,
          "status json: %s", status_json);
    CHECK(strstr(status_json, "\"sherpa_confirm\":true") != NULL,
          "status json sherpa: %s", status_json);
    CHECK(strstr(status_json, "\"gain_db\":37.2") != NULL,
          "status json gain: %s", status_json);
    CHECK(strstr(status_json, "\"mww_lanes\":8") != NULL &&
          strstr(status_json, "\"mww_trigger_lane\":2") != NULL &&
          strstr(status_json,
                 "\"mww_probs\":[0.000,0.100,0.996,0.000,"
                 "0.000,0.000,0.012,0.000]") != NULL,
          "status json lanes: %s", status_json);
    CHECK(strstr(status_json, "\"\"") == NULL &&
          status_json[strlen(status_json) - 1] == 125,
          "status json malformed: %s", status_json);
    /* soft knee: identity below, asymptote at ceil, never
     * hard-clips (11.6 IPC/feed last defence) */
    CHECK(soft_knee(0.5, 0.732, 1.0) == 0.5, "knee identity");
    CHECK(soft_knee(100.0, 0.732, 1.0) <= 1.0 &&
          soft_knee(100.0, 0.732, 1.0) > 0.999, "knee asymptote");
    CHECK(soft_knee(-100.0, 24000.0, 32767.0) > -32767.0,
          "knee negative asymptote");
    /* loud IPC frame (pre-normalisation near speech at
     * gain 1.0): compressed below full scale, not clipped */
    for (int i = 0; i < FRAME; i++) mono[i] = 2.0f;
    ipc_audio_frame(&ipc, mono, 1.0);
    ipc_audio_frame(&ipc, mono, 1.0);
    ipc_flush(&ipc);
    n = read(sv[1], buf, sizeof buf);
    CHECK(n >= 16 + FRAME * 4, "ipc loud read %zd", n);
    if (n >= 16 + FRAME * 4) {
        int16_t s0; memcpy(&s0, buf + 16, 2);
        CHECK(s0 > 32000 && s0 < 32767, "ipc loud sample=%d", s0);
    }
    close(sv[0]); close(sv[1]);
    printf("ipc done\n");
}

static uint64_t fe_hash;
static long fe_frames;
static void fe_cb(void *ctx, const float feat[MWW_FE_CHANNELS])
{
    (void)ctx; fe_frames++;
    fe_hash = fnv(feat, sizeof(float) * MWW_FE_CHANNELS, fe_hash);
}
static void test_mww_frontend(void)
{
    static mww_frontend_t fe;
    mww_fe_init(&fe);
    fe_hash = 1469598103934665603ULL; fe_frames = 0;
    static int16_t s[320];
    for (int fr = 0; fr < 100; fr++) {
        for (int i = 0; i < 320; i++) {
            long t = fr * 320L + i;
            double v = 0.3 * sin(2 * M_PI * (200 + 3 * t / 32.0) * t / 16000.0)
                     + 0.1 * sin(2 * M_PI * 1200 * t / 16000.0);
            s[i] = (int16_t)(v * 32767);
        }
        mww_fe_push(&fe, s, 320, fe_cb, NULL);
    }
    CHECK(fe_frames == 198, "mww_fe frames=%ld", fe_frames);
    CHECK(fe_hash == 0x7c365d6654d74663ULL, "mww_fe hash=%016llx",
          (unsigned long long)fe_hash);
    printf("mww_frontend done\n");
}

static void test_config(void)
{
    frontend_config_t cfg;
    frontend_config_defaults(&cfg);
    CHECK(cfg.beam_mode == BEAM_EIGHT && cfg.ref_delay_ms == 40 &&
          cfg.aec_tail_ms == 96 && cfg.aec_echo_suppress == -40 &&
          cfg.aec_echo_suppress_active == -15 &&
          cfg.aec_noise_suppress == -5 && cfg.use_ns == 1 &&
          cfg.use_notch == 1 && cfg.use_aec == 1 &&
          fabs(cfg.mww_cutoff - 0.92) < 1e-6 && cfg.mww_window == 5 &&
          fabs(cfg.mww_gain_db - 0.0) < 1e-9,
          "config defaults");
    char *argv[] = {"xiaoya-frontend", "--beam-mode", "eight",
                    "--stats-sec", "2", "--aec-tail-ms", "999", NULL};
    CHECK(frontend_config_parse(&cfg, 7, argv) == 0, "config parse");
    CHECK(cfg.beam_mode == BEAM_EIGHT && cfg.stats_sec == 2 &&
          cfg.aec_tail_ms == 500, "config parse values");
    /* WAKE_BEAM_MODE=single must really be single (one mww
     * lane on the mono), not silently eight. */
    setenv("WAKE_BEAM_MODE", "single", 1);
    frontend_config_defaults(&cfg);
    frontend_config_from_env(&cfg);
    CHECK(cfg.beam_mode == BEAM_SINGLE,
          "env single beam_mode=%d", cfg.beam_mode);
    setenv("WAKE_BEAM_MODE", "eight", 1);
    frontend_config_defaults(&cfg);
    frontend_config_from_env(&cfg);
    CHECK(cfg.beam_mode == BEAM_EIGHT,
          "env eight beam_mode=%d", cfg.beam_mode);
    unsetenv("WAKE_BEAM_MODE");
    printf("config done\n");
}

/* Performance governance (2026-12-11): sherpa scheduling
 * policy + capture accumulator offset behaviour. The worker
 * thread itself is on-device only (sherpa lib is aarch64);
 * the pure policy it obeys is locked here. */
static void test_perf_policy(void)
{
    /* segment cadence: 1 s floor, then <=50% duty */
    CHECK(wake_sherpa_segment_interval(0) == 1.0, "interval 0");
    CHECK(wake_sherpa_segment_interval(300) == 1.0, "interval 300ms");
    CHECK(fabs(wake_sherpa_segment_interval(600) - 1.2) < 1e-9,
          "interval 600ms=%.3f", wake_sherpa_segment_interval(600));
    CHECK(fabs(wake_sherpa_segment_interval(1500) - 3.0) < 1e-9,
          "interval 1500ms=%.3f", wake_sherpa_segment_interval(1500));
    /* 8-lane topology policy (12.3): eight -> 8 lanes,
     * single/mean -> 1 mono lane; first lane over cutoff
     * wins, pending/ignore window blocks the rest. */
    CHECK(wake_lanes_for_beam_mode(BEAM_EIGHT) == 8 &&
          wake_lanes_for_beam_mode(BEAM_SINGLE) == 1 &&
          wake_lanes_for_beam_mode(BEAM_MEAN) == 1,
          "lanes eight/single/mean");
    CHECK(wake_trigger_accept(0, 10.0, 10.0) &&
          !wake_trigger_accept(1, 0.0, 99.0) &&
          !wake_trigger_accept(0, 10.0, 9.99),
          "trigger arbitration");
    /* cross-beam arbiter: strong alone, joint with neighbour,
     * lone mid spike rejected, cyclic neighbour, partial
     * window excluded */
    {
        float a1[8] = {0,0,0.82f,0,0,0,0,0};
        float a2[8] = {0,0.40f,0.70f,0.10f,0,0,0,0};
        float a3[8] = {0,0.10f,0.70f,0.20f,0,0,0,0};
        float a4[8] = {0.70f,0,0,0,0,0,0,0.40f};
        float a5[8] = {0,0,0.99f,0,0,0,0,0};
        int rdy[8] = {1,1,1,1,1,1,1,1};
        int rdy5[8] = {1,1,0,1,1,1,1,1};
        int lane = -9, joint = -9;
        CHECK(wake_arbiter(a1, rdy, 8, 0.85f, &lane, &joint) &&
              lane == 2 && joint == 0, "arbiter strong");
        CHECK(wake_arbiter(a2, rdy, 8, 0.85f, &lane, &joint) &&
              lane == 2 && joint == 1, "arbiter joint");
        CHECK(!wake_arbiter(a3, rdy, 8, 0.85f, &lane, &joint),
              "arbiter lone mid rejected");
        CHECK(wake_arbiter(a4, rdy, 8, 0.85f, &lane, &joint) &&
              lane == 0 && joint == 1, "arbiter cyclic neighbour");
        CHECK(!wake_arbiter(a5, rdy5, 8, 0.85f, &lane, &joint),
              "arbiter partial window excluded");
        /* cutoff 0.92 tightens arbiter to 0.87/0.72/0.42:
         * the 0.85-era strong/joint cases no longer fire */
        CHECK(!wake_arbiter(a1, rdy, 8, 0.92f, &lane, &joint),
              "arbiter strong tightened by cutoff");
        CHECK(!wake_arbiter(a2, rdy, 8, 0.92f, &lane, &joint),
              "arbiter joint tightened by cutoff");
    }
    /* result freshness horizon */
    CHECK(wake_sherpa_fresh(0) && wake_sherpa_fresh(2.5) &&
          !wake_sherpa_fresh(2.51) && !wake_sherpa_fresh(-0.1),
          "freshness");

    /* capture accumulator: frames pop by offset, order is
     * preserved across compaction, backlog accounting holds */
    static capture_t cap;
    capture_init(&cap, 0);
    int32_t frame[FRAME * CHANNELS];
    long seq = 0, popped = 0;
    for (int round = 0; round < 300; round++) {
        uint8_t *ptr;
        size_t space = capture_mic_space(&cap, &ptr);
        int want = 3; /* frames per round, uneven vs pops */
        if (space >= (size_t)want * MIC_FRAME_BYTES) {
            for (int f = 0; f < want; f++) {
                int32_t *dst = (int32_t *)(ptr + f * MIC_FRAME_BYTES);
                for (int i = 0; i < FRAME * CHANNELS; i++)
                    dst[i] = (int32_t)(seq * 100000 + i);
                seq++;
            }
            capture_mic_commit(&cap, (size_t)want * MIC_FRAME_BYTES);
        }
        while (cap.mic_len >= MIC_FRAME_BYTES) {
            capture_next_frame(&cap, frame);
            cap.mic_total += FRAME;
            CHECK(frame[0] == popped * 100000 &&
                  frame[FRAME * CHANNELS - 1] ==
                      popped * 100000 + FRAME * CHANNELS - 1,
                  "accum order popped=%ld first=%d", popped, frame[0]);
            popped++;
            if (popped % 2 == 0) break; /* let backlog build */
        }
        CHECK(cap.mic_recv_total - cap.mic_total ==
                  (long)(cap.mic_len / (CHANNELS * sizeof(int32_t))),
              "accum backlog accounting round=%d", round);
    }
    while (cap.mic_len >= MIC_FRAME_BYTES) {
        capture_next_frame(&cap, frame);
        cap.mic_total += FRAME;
        CHECK(frame[0] == popped * 100000, "accum drain %ld", popped);
        popped++;
    }
    CHECK(popped == seq && cap.mic_len == 0 && cap.mic_off == 0,
          "accum final popped=%ld seq=%ld len=%zu off=%zu",
          popped, seq, cap.mic_len, cap.mic_off);
    printf("perf_policy done (accum frames=%ld)\n", popped);
}

int main(void)
{
    fe_time_init();
    test_beam_eight();
    test_beam_mean_single();
    test_beam_mask();
    test_selector();
    test_gain();
    test_notch_and_refdecim();
    test_aec_mc();
    test_aec_frame_order();
    test_vad();
    test_ipc();
    test_mww_frontend();
    test_config();
    test_perf_policy();
    if (failures) { printf("GOLDEN FAIL failures=%d\n", failures); return 1; }
    printf("GOLDEN PASS\n");
    return 0;
}
