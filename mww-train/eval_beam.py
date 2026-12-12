#!/usr/bin/env python3
"""Eval old vs beam-retrained mww: beam test clips, original test
clips, and the real-voice dump replay (continuous, per lane,
avg5 trigger rule). Usage: eval_beam.py NEW_TFLITE [OLD_TFLITE]"""
import glob, sys, wave
import numpy as np
sys.path.insert(0, "microWakeWord")
from microwakeword.inference import Model


def load(p):
    w = wave.open(p)
    return np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16)


def clip_score(path_model, x):
    m = Model(path_model)
    s = m.predict_clip(x, step_ms=10)
    return max(s) if len(s) else 0.0


def eval_clips(model, pattern, limit=900):
    files = sorted(glob.glob(pattern))[:limit]
    scores = np.array([clip_score(model, load(f)) for f in files])
    return files, scores


def main():
    new = sys.argv[1]
    old = sys.argv[2] if len(sys.argv) > 2 else "models/xiaoya_xiaoya.tflite"
    for name, model in (("old", old), ("new", new)):
        for label, pat in (
                ("beam-pos", "data/beam/test/positive/*.wav"),
                ("beam-neg", "data/beam/test/negative/*.wav"),
                ("orig-pos", "data/test/positive/*.wav"),
                ("orig-neg", "data/test/negative/*.wav")):
            files, s = eval_clips(model, pat)
            print(f"{name} {label}: n={len(files)} "
                  f"detect@0.85={np.mean(s >= 0.85):.3f} "
                  f"detect@0.5={np.mean(s >= 0.5):.3f} "
                  f"median={np.median(s):.3f}")
        # real dump replay, continuous per lane
        out = np.load("/tmp/user1/replay-out.npy")
        print(f"{name} dump lanes (max/avg5):")
        for k in range(9):
            m = Model(model)
            x = (np.clip(out[:, k], -1, 1) * 32767).astype(np.int16)
            s = np.array(m.predict_clip(x, step_ms=10))
            avg = np.convolve(s, np.ones(5) / 5, mode="valid")
            trig = np.where(avg >= 0.85)[0]
            print(f"  lane{k if k < 8 else 'mono'}: max={s.max():.3f} "
                  f"avg5={avg.max():.3f} "
                  f"trig_t={trig[0] * 0.03:.1f}s" if len(trig)
                  else f"  lane{k if k < 8 else 'mono'}: "
                       f"max={s.max():.3f} avg5={avg.max():.3f} no-trig")


if __name__ == "__main__":
    main()
