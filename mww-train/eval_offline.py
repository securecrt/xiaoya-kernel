import glob, wave, numpy as np
from microwakeword.inference import Model
m = Model("trained_models/xiaoya_xiaoya/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite")
def load(p):
    w=wave.open(p); n=w.getnframes(); d=np.frombuffer(w.readframes(n),dtype=np.int16); return d
for label in ["positive","negative"]:
    files=sorted(glob.glob(f"data/test/{label}/*.wav"))[:200]
    scores=[]
    for f in files:
        pred=m.predict_clip(load(f), step_ms=10)
        scores.append(max(pred) if len(pred) else 0)
    s=np.array(scores)
    for cut in [0.5,0.8,0.9,0.94]:
        print(label, f"cut={cut}", f"detect_rate={(s>=cut).mean():.3f}", f"median={np.median(s):.3f}", f"max={s.max():.3f}")
