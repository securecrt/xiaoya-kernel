"""Decode sodam-cache music (mp3 on desktop; m4a cache lives on NUC)
into 3.2 s 16 kHz mono segments for AEC-residual mixing."""
import glob, subprocess, wave
from pathlib import Path
import numpy as np
OUT = Path("data/music_resid"); OUT.mkdir(parents=True, exist_ok=True)
SR, N = 16000, int(3.2 * 16000)
kept = 0
for f in sorted(glob.glob("/home/muse/workspace/sodam-test/data/cache/mp3/*.mp3")):
    raw = subprocess.run(["ffmpeg","-v","error","-i",f,"-ac","1","-ar","16000",
                          "-f","s16le","-"], capture_output=True).stdout
    x = np.frombuffer(raw, dtype=np.int16).astype(np.float64) / 32768
    if len(x) < N: continue
    starts = np.linspace(0.05, 0.9, 10) * (len(x) - N)
    for s in starts:
        seg = x[int(s):int(s)+N]
        rms = np.sqrt(np.mean(seg**2))
        if rms < 0.02:  # skip intros/silence
            continue
        seg = seg / rms * 0.1
        with wave.open(str(OUT / f"music_{kept:04d}.wav"), "wb") as w:
            w.setnchannels(1); w.setsampwidth(2); w.setframerate(SR)
            w.writeframes((np.clip(seg,-1,1)*32767).astype(np.int16).tobytes())
        kept += 1
print("music segments", kept)
