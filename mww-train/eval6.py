"""Stratified offline eval: beam3 vs beam6 on beam6 test manifest.
Metric: max prob over clip (step 10ms) + avg5 max; recall@0.85/0.78,
negative FPR@0.85/0.78. Also user segs + xiaodu hard negatives."""
import csv, glob, sys, wave
import numpy as np
sys.path.insert(0, "microWakeWord")
from microwakeword.inference import Model

MODELS = {
 "beam3": "trained_models/xiaoya_beam3/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite",
 "beam6": "trained_models/xiaoya_beam6/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite",
}
def load(p):
    w = wave.open(p)
    return np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16)
def score(path, x):
    x = np.concatenate([x[:8000], x, x[:16000]])  # ambient wrap: continuous stream
    m = Model(path)  # stride=3 (30ms) as trained; tail pad lets prob peak develop
    s = np.array(m.predict_clip(x, step_ms=10), dtype=float)
    if len(s) == 0: return 0.0, 0.0
    avg5 = np.convolve(s, np.ones(5)/5, mode="valid") if len(s) >= 5 else s
    return float(s.max()), float(avg5.max())

rows = [r for r in csv.DictReader(open("data/beam6/manifest.csv"))
        if r["split"] == "test"]
res = {k: [] for k in MODELS}
for r in rows:
    x = load("data/beam6/test/%s/%s" % (r["label"], r["name"]))
    for k, p in MODELS.items():
        mx, a5 = score(p, x)
        res[k].append((mx, a5))
for k in MODELS:
    for i, r in enumerate(rows):
        r[k] = res[k][i][0]; r[k+"_avg5"] = res[k][i][1]

def summ(sel, label):
    sel = list(sel)
    if not sel: return
    out = [f"{label:34s} n={len(sel):5d}"]
    for k in MODELS:
        v = np.array([r[k] for r in sel]); a = np.array([r[k+"_avg5"] for r in sel])
        out.append(f"{k}: med={np.median(v):.3f} @.85={np.mean(v>=.85):.3f} @.78={np.mean(v>=.78):.3f} avg5@.78={np.mean(a>=.78):.3f}")
    print(" | ".join(out))

pos = [r for r in rows if r["label"] == "positive"]
neg = [r for r in rows if r["label"] == "negative"]
print("== POSITIVE recall ==")
summ(pos, "all positive")
for lo, hi, nm in [(0.55,0.75,"speed fast 0.55-0.75"),(0.75,0.95,"speed mid 0.75-0.95"),(0.95,1.16,"speed slow 0.95-1.15")]:
    summ([r for r in pos if lo <= float(r["speech_s"]) < hi], nm)
for lo, hi, nm in [(0,1.5,"dist 0.5-1.5m"),(1.5,3,"dist 1.5-3m"),(3,5.1,"dist 3-5m")]:
    summ([r for r in pos if lo <= float(r["dist"]) < hi], nm)
summ([r for r in pos if r["occluded"] == "1"], "occluded")
summ([r for r in pos if r["occluded"] == "0"], "not occluded")
summ([r for r in pos if r["music"] == "1"], "music bg")
summ([r for r in pos if r["music"] == "1" and float(r["music_snr_db"]) < 10], "music bg SNR<10dB")
summ([r for r in pos if "raw_user" in r["src"]], "user-voice derived")
print("== NEGATIVE FPR (fraction >= cutoff) ==")
summ(neg, "all negative")
summ([r for r in neg if r["music"] == "1"], "negative music")
summ([r for r in neg if not r["src"]], "negative background-only")
summ([r for r in neg if r["src"]], "negative speech")
print("== user raw segs (mono, padded 1s lead) ==")
for f in sorted(glob.glob("data/raw_user/*.wav")):
    x = np.concatenate([np.zeros(16000, np.int16), load(f), np.zeros(8000, np.int16)])
    print(f, {k: tuple(round(v,3) for v in score(p, x)) for k,p in MODELS.items()})
def phrase_group(r):
    src=r["src"]
    if not src: return "bg-only"
    if "raw_aishell" in src: return "aishell-speech"
    if "raw_kokoro" in src:
        idx=int(src.rsplit("_",1)[1].split(".")[0]); pi=(idx%60)//2
        return "xiaodu" if pi==0 else ("near-homophone" if pi<18 else "other-speech")
    if "raw_edge" in src: return "edge-mixed"
    parts=src.rsplit("_",2)
    try: pi=int(parts[1])
    except Exception: return "other"
    return "xiaodu" if pi==35 else ("near-homophone" if pi<24 else "other-speech")
for g in ["xiaodu","near-homophone","other-speech","aishell-speech","edge-mixed","bg-only"]:
    summ([r for r in neg if phrase_group(r)==g], "neg "+g)
print("== xiaodu hard negatives (edge neg, phrase order unknown: use beam6 test neg speech top scores) ==")
top = sorted([r for r in neg if r["src"]], key=lambda r: -r["beam6"])[:5]
for r in top: print(r["name"], r["src"].split("/")[-2:], round(r["beam3"],3), round(r["beam6"],3))
