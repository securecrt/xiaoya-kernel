#!/usr/bin/env python3
import glob, os, random, tarfile, wave
import numpy as np
random.seed(3)
os.makedirs("data/raw_aishell/negative", exist_ok=True)
idx = 0
for tar in sorted(glob.glob("data/aishell_tar/*.tar.gz")):
    try:
        tf = tarfile.open(tar)
    except Exception as e:
        print("bad tar", tar, e); continue
    members = [m for m in tf.getmembers() if m.name.endswith(".wav")]
    random.shuffle(members)
    for m in members[:22]:
        f = tf.extractfile(m)
        if f is None:
            continue
        data = f.read()
        # parse wav via temp
        tmp = "/tmp/aishell_tmp.wav"
        open(tmp, "wb").write(data)
        try:
            w = wave.open(tmp)
            n = w.getnframes(); sr = w.getframerate()
            x = np.frombuffer(w.readframes(n), dtype=np.int16)
            w.close()
        except Exception:
            continue
        if sr != 16000 or len(x) < int(1.2 * sr):
            continue
        seg = int(random.uniform(1.2, 1.5) * sr)
        start = random.randint(0, len(x) - seg)
        y = x[start:start + seg]
        if np.sqrt(np.mean(y.astype(float) ** 2)) < 200:
            continue
        with wave.open(f"data/raw_aishell/negative/aishell_{idx:04d}.wav", "wb") as o:
            o.setnchannels(1); o.setsampwidth(2); o.setframerate(16000)
            o.writeframes(y.tobytes())
        idx += 1
    print(tar, "total", idx, flush=True)
print("AISHELL_DONE", idx)
