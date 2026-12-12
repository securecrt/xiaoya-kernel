import glob, sys, wave
import numpy as np
sys.path.insert(0, "microWakeWord")
from microwakeword.inference import Model
def load(p):
    w = wave.open(p); return np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16)
for path in sys.argv[1:]:
    print("MODEL", path)
    for label, pat in (("beam2-pos","data/beam3/test/positive/*.wav"),
                       ("beam2-neg","data/beam3/test/negative/*.wav"),
                       ("orig-pos","data/test/positive/*.wav"),
                       ("orig-neg","data/test/negative/*.wav")):
        files = sorted(glob.glob(pat))[:900]
        s = []
        for f in files:
            m = Model(path); sc = m.predict_clip(load(f), step_ms=10)
            s.append(max(sc) if len(sc) else 0)
        s = np.array(s)
        print(f"  {label}: n={len(s)} @0.78={np.mean(s>=0.78):.3f} @0.5={np.mean(s>=0.5):.3f} median={np.median(s):.3f}")
    out = np.load("/tmp/user1/replay-out.npy")
    for k in range(9):
        m = Model(path)
        x = (np.clip(out[:,k],-1,1)*32767).astype(np.int16)
        s = np.array(m.predict_clip(x, step_ms=10))
        avg8 = np.convolve(s, np.ones(8)/8, mode="valid")
        avg5 = np.convolve(s, np.ones(5)/5, mode="valid")
        trig = np.where(avg8 >= 0.78)[0]
        print(f"  lane{k if k<8 else 'mono'}: max={s.max():.3f} avg8={avg8.max():.3f} avg5={avg5.max():.3f} {'TRIG@'+format(trig[0]*0.03,'.1f')+'s' if len(trig) else 'no-trig'}")
