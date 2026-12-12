/* aec3-test.cpp - synthetic echo test for webrtc-audio-processing 2.1 (AEC3),
 * same signal model as rootfs/aec/aec-test.c (SpeexDSP) for comparability:
 * 16 kHz mono, far = gated AM low-passed noise, echo = delay + taps + LP.
 * APM frames are 10 ms (160 samples). Variants probe the failure modes that
 * matter on the box: large bulk delay, speaker nonlinearity (soft clip),
 * and clock drift (mic resampled at +200 ppm vs reference).
 * Also times steady-state CPU over repeated 14 s runs.
 */
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <vector>
#include "api/scoped_refptr.h"
#include <webrtc/modules/audio_processing/include/audio_processing.h>

#define RATE 16000
#define FRAME 160 /* 10 ms */
#define FAR_SECS 10
#define DT_SECS 4
#define TOTAL (RATE * (FAR_SECS + DT_SECS))

static uint32_t lcg;
static float frand() {
  lcg = lcg * 1664525u + 1013904223u;
  return (float)((lcg >> 9) & 0x7fffffu) / 4194304.0f - 1.0f;
}
static int16_t clip16(float v) {
  if (v > 32767.0f) return 32767;
  if (v < -32768.0f) return -32768;
  return (int16_t)lrintf(v);
}

struct Sig { std::vector<float> far, mic, near; };

/* delay_ms: bulk echo delay; nonlin: 0=linear, else soft-clip drive;
 * drift_ppm: mic clock offset vs far (echo path sampled at drifted rate) */
static Sig synth(int delay_ms, float nonlin, double drift_ppm) {
  lcg = 123456789u;
  Sig s; s.far.assign(TOTAL + RATE, 0); s.mic.assign(TOTAL, 0); s.near.assign(TOTAL, 0);
  float lp = 0, lp2 = 0, nlp = 0;
  for (int i = 0; i < TOTAL + RATE; i++) {
    float t = (float)i / RATE;
    float gate = (fmodf(t, 1.7f) < 1.25f) ? 1.0f : 0.08f;
    float am = 0.65f + 0.35f * sinf(2.0f * (float)M_PI * 3.1f * t);
    lp += 0.28f * (frand() - lp);
    lp2 += 0.28f * (lp - lp2);
    s.far[i] = 26000.0f * gate * am * lp2;
  }
  int delay = delay_ms * RATE / 1000;
  float echo_lp = 0;
  for (int i = 0; i < TOTAL; i++) {
    /* position in far timeline, drifted */
    double pos = i * (1.0 + drift_ppm * 1e-6);
    auto far_at = [&](double p) -> float {
      if (p < 0) return 0;
      int j = (int)p; float f = (float)(p - j);
      if (j + 1 >= (int)s.far.size()) return 0;
      return s.far[j] * (1 - f) + s.far[j + 1] * f;
    };
    float e = 0.35f * far_at(pos - delay)
            + 0.12f * far_at(pos - delay - 176)
            + 0.05f * far_at(pos - delay - 592);
    if (nonlin > 0) e = 9000.0f * tanhf(nonlin * e / 9000.0f);
    echo_lp += 0.55f * (e - echo_lp);
    s.mic[i] = echo_lp;
    float t = (float)i / RATE;
    float f0 = 130.0f + 18.0f * sinf(2.0f * (float)M_PI * 0.7f * t);
    float ph = 2.0f * (float)M_PI * f0 * t;
    nlp += 0.15f * (frand() - nlp);
    s.near[i] = 5200.0f * sinf(ph) + 2600.0f * sinf(2 * ph)
              + 1300.0f * sinf(3 * ph) + 2600.0f * nlp;
  }
  return s;
}

struct Res { double erle, corr, ratio; };

static Res run(const Sig& s, bool ns, bool hpf) {
  rtc::scoped_refptr<webrtc::AudioProcessing> apm =
      webrtc::AudioProcessingBuilder().Create();
  webrtc::AudioProcessing::Config cfg;
  cfg.echo_canceller.enabled = true;
  cfg.echo_canceller.mobile_mode = false; /* AEC3, not AECM */
  cfg.noise_suppression.enabled = ns;
  cfg.high_pass_filter.enabled = hpf;
  cfg.gain_controller1.enabled = false;
  cfg.gain_controller2.enabled = false;
  apm->ApplyConfig(cfg);
  webrtc::StreamConfig sc(RATE, 1);
  int far_n = RATE * FAR_SECS;
  double p_mic = 0, p_out = 0;
  std::vector<float> out_dt;
  for (int i = 0; i + FRAME <= TOTAL; i += FRAME) {
    int16_t play[FRAME], rec[FRAME];
    bool dt = i >= far_n;
    for (int j = 0; j < FRAME; j++) {
      play[j] = clip16(s.far[i + j]);
      rec[j] = clip16(s.mic[i + j] + (dt ? s.near[i + j] : 0.0f));
    }
    apm->ProcessReverseStream(play, sc, sc, play);
    apm->ProcessStream(rec, sc, sc, rec);
    if (!dt && i >= far_n - 3 * RATE)
      for (int j = 0; j < FRAME; j++) {
        p_mic += (double)s.mic[i + j] * s.mic[i + j];
        p_out += (double)rec[j] * rec[j];
      }
    if (dt) for (int j = 0; j < FRAME; j++) out_dt.push_back(rec[j]);
  }
  Res r;
  double floor_p = 3.0 * RATE * 0.25;
  r.erle = 10.0 * log10(p_mic / (p_out > floor_p ? p_out : floor_p));
  /* double-talk: lag-searched correlation, skip first 1 s */
  double best = -2, sxx = 0, syy = 0;
  int start = RATE, end = (int)out_dt.size() - 320;
  for (int lag = -320; lag <= 320; lag++) {
    double sxy = 0, a = 0, b = 0;
    for (int i = start; i < end; i++) {
      double x = s.near[far_n + i - lag], y = out_dt[i];
      sxy += x * y; a += x * x; b += y * y;
    }
    double c = sxy / sqrt(a * b);
    if (c > best) { best = c; sxx = a; syy = b; }
  }
  r.corr = best; r.ratio = sqrt(syy / sxx);
  return r;
}

int main() {
  struct Case { const char* name; int delay; float nonlin; double drift; };
  Case cases[] = {
    {"base delay32ms linear      ", 32, 0, 0},
    {"delay150ms                 ", 150, 0, 0},
    {"delay300ms                 ", 300, 0, 0},
    {"delay32ms softclip x2.5    ", 32, 2.5f, 0},
    {"delay32ms drift +200ppm    ", 32, 0, 200},
    {"delay150ms clip+drift200   ", 150, 2.5f, 200},
  };
  for (auto& c : cases) {
    Sig s = synth(c.delay, c.nonlin, c.drift);
    Res a = run(s, false, false);
    Res b = run(s, true, true);
    printf("%s AEC3-only ERLE %6.2f dB dt_corr %.3f ratio %.2f | +NS+HPF ERLE %6.2f dB dt_corr %.3f ratio %.2f\n",
           c.name, a.erle, a.corr, a.ratio, b.erle, b.corr, b.ratio);
  }
  /* CPU: 20 repeats of the 14 s base case, AEC3-only and +NS+HPF */
  Sig s = synth(32, 0, 0);
  for (int variant = 0; variant < 2; variant++) {
    auto t0 = std::chrono::steady_clock::now();
    for (int k = 0; k < 20; k++) run(s, variant == 1, variant == 1);
    auto t1 = std::chrono::steady_clock::now();
    double sec = std::chrono::duration<double>(t1 - t0).count();
    double audio = 20.0 * (FAR_SECS + DT_SECS);
    printf("CPU %s: %.3f s for %.0f s audio = %.1fx realtime, %.2f%% of one core (host)\n",
           variant ? "AEC3+NS+HPF" : "AEC3-only  ", sec, audio,
           audio / sec, 100.0 * sec / audio);
  }
  return 0;
}
