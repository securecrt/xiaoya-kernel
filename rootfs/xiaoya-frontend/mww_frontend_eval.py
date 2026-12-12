#!/usr/bin/env python3
"""Compare mww_frontend (C) against pymicro-features and check that
the TFLite microWakeWord model still detects with C features.

Run on the desktop with the mww-train venv, from anywhere:

  ~/workspace/xiaoya-kernel/mww-train/.venv/bin/python \
      mww_frontend_eval.py [--pos N] [--neg N] [--chunk N]

Builds ./mww_frontend_test with host gcc first if missing/stale.
For each data/test clip: reference features from the installed
pymicro-features package (black box), C features from the harness,
per-frame correlation / MAE pooled over clips; then both feature
sets are fed to models/xiaoya_xiaoya.tflite via microwakeword's
Model.predict_spectrogram (3-frame chunks, stride 3, same
quantisation as eval_offline.py) and the max score per clip is
compared at several cutoffs.  Note predict_spectrogram quantises
by truncation; the C helper mww_fe_quantize_int8 rounds - at most
1 LSB difference, not exercised here.

Measured 2026-12-11 (this script, defaults pos=200 neg=200,
fresh model state per clip):
  positive: corr=0.9881 MAE=0.408 bias=+0.057;
    detect@0.5 ref=0.995 C=0.990, @0.85 ref=0.990 C=0.975,
    @0.94 ref=0.980 C=0.970
  negative: corr=0.9628 MAE=0.728 bias=+0.208;
    detect@0.5 ref=0.020 C=0.020, @0.85/@0.94 both 0.015
Re-run after any frontend change instead of trusting that line.
"""
import argparse, glob, os, subprocess, sys, tempfile, wave
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
MWW_TRAIN = os.path.normpath(os.path.join(HERE, "..", "..", "mww-train"))


def build_harness():
    exe = os.path.join(HERE, "mww_frontend_test")
    srcs = [os.path.join(HERE, s) for s in
            ("mww_frontend_test.c", "mww_frontend.c", "mww_frontend.h")]
    if (not os.path.exists(exe)
            or os.path.getmtime(exe) < max(os.path.getmtime(s) for s in srcs)):
        subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-o", exe,
                        srcs[0], srcs[1], "-lm"], check=True)
    return exe


def load_wav(path):
    with wave.open(path) as w:
        assert w.getframerate() == 16000 and w.getnchannels() == 1
        return np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16)


def ref_features(samples):
    from pymicro_features import MicroFrontend
    fe = MicroFrontend()
    out, b = [], samples.astype(np.int16).tobytes()
    for i in range(0, len(samples) - 159, 160):
        r = fe.process_samples(b[i * 2:(i + 160) * 2])
        if r.features:
            out.append(r.features)
    return np.array(out, dtype=np.float64)


def c_features(exe, wav_path, chunk, tmp):
    out_path = os.path.join(tmp, "feat.f32")
    subprocess.run([exe, "--chunk", str(chunk), wav_path, out_path],
                   check=True, capture_output=True)
    return np.fromfile(out_path, dtype=np.float32).reshape(-1, 40).astype(np.float64)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pos", type=int, default=200)
    ap.add_argument("--neg", type=int, default=200)
    ap.add_argument("--chunk", type=int, default=160)
    ap.add_argument("--model", default=os.path.join(
        MWW_TRAIN, "models", "xiaoya_xiaoya.tflite"))
    args = ap.parse_args()

    exe = build_harness()
    sys.path.insert(0, MWW_TRAIN)
    sys.path.insert(0, os.path.join(MWW_TRAIN, "microWakeWord"))
    from microwakeword.inference import Model

    with tempfile.TemporaryDirectory() as tmp:
        for label, count in (("positive", args.pos), ("negative", args.neg)):
            files = sorted(glob.glob(os.path.join(
                MWW_TRAIN, "data", "test", label, "*.wav")))[:count]
            refs, mines, ref_scores, my_scores = [], [], [], []
            model_ref, model_my = Model(args.model), Model(args.model)
            for path in files:
                samples = load_wav(path)
                r = ref_features(samples)
                m = c_features(exe, path, args.chunk, tmp)
                n = min(len(r), len(m))
                refs.append(r[:n]); mines.append(m[:n])
                # fresh streaming state per clip, like eval_offline
                model_ref = Model(args.model); model_my = Model(args.model)
                ref_scores.append(max(model_ref.predict_spectrogram(
                    r.astype(np.float32)), default=0.0))
                my_scores.append(max(model_my.predict_spectrogram(
                    m.astype(np.float32)), default=0.0))
            r = np.concatenate(refs); m = np.concatenate(mines)
            corr = np.corrcoef(m.ravel(), r.ravel())[0, 1]
            print(f"{label}: {len(files)} clips, {len(r)} frames, "
                  f"corr={corr:.4f} MAE={np.abs(m-r).mean():.4f} "
                  f"bias={(m-r).mean():+.3f} "
                  f"zero_frac={np.mean(m==0):.3f}/{np.mean(r==0):.3f} "
                  f"max={m.max():.2f}/{r.max():.2f}")
            rs, ms = np.array(ref_scores), np.array(my_scores)
            for cut in (0.5, 0.85, 0.94):
                print(f"  cutoff {cut}: detect ref={np.mean(rs>=cut):.3f} "
                      f"C={np.mean(ms>=cut):.3f} "
                      f"(median score ref={np.median(rs):.3f} "
                      f"C={np.median(ms):.3f})")


if __name__ == "__main__":
    main()
