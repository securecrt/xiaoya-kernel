#!/usr/bin/env python3
"""QC beam clips: speech duration 0.65-1.35s (manifest), tail
last-100ms RMS vs peak frame <= -20dB, log-spectral distance to
median positive template (outlier flag). Usage qc_beam.py data/beam4"""
import csv, glob, sys, wave
import numpy as np
root = sys.argv[1] if len(sys.argv) > 1 else "data/beam4"
rows = list(csv.DictReader(open(f"{root}/manifest.csv")))
pos = [r for r in rows if r["label"] == "positive"]
sp = np.array([float(r["speech_s"]) for r in pos])
print(f"pos n={len(pos)} speech_s in[0.65,1.35] frac={np.mean((sp>=0.65)&(sp<=1.35)):.3f} "
      f"median={np.median(sp):.2f} p5={np.percentile(sp,5):.2f} p95={np.percentile(sp,95):.2f}")
user = [r for r in pos if "user" in r["name"] and r["split"] == "train"]
train = [r for r in pos if r["split"] == "train"]
print(f"user train share={len(user)}/{len(train)}={len(user)/len(train):.3f}")
lanes = np.array([int(r["lane"]) == int(r["axis"]) for r in pos])
print(f"pos lane==axis(main beam) frac={lanes.mean():.3f}")
def load(p):
    w = wave.open(p)
    return np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16).astype(float)
files = sorted(glob.glob(f"{root}/train/positive/*.wav"))
tail_db, specs = [], []
for f in files:
    x = load(f); hop = 1600
    r = np.sqrt(np.mean(x[:len(x)//hop*hop].reshape(-1, hop)**2, axis=1))
    tail_db.append(20*np.log10((r[-1]+1e-9)/(r.max()+1e-9)))
    X = np.abs(np.fft.rfft(x*np.hanning(len(x)), 4096)) + 1e-6
    specs.append(np.log(X / X.max()))
tail_db = np.array(tail_db); specs = np.array(specs)
print(f"tail last100ms dB rel peak: median={np.median(tail_db):.1f} p90={np.percentile(tail_db,90):.1f} "
      f"frac<=-20dB={np.mean(tail_db<=-20):.3f}")
med = np.median(specs, axis=0)
dist = np.sqrt(np.mean((specs-med)**2, axis=1))
print(f"log-spec dist to median: median={np.median(dist):.2f} p95={np.percentile(dist,95):.2f} "
      f"max={dist.max():.2f} frac>2.0={np.mean(dist>2.0):.4f}")
