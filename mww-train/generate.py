#!/usr/bin/env python3
"""Generate Chinese '小雅小雅' microWakeWord training data.
Stages: Piper raw positives/negatives + espeak negatives + user segments
        -> numpy augmentation -> 16kHz mono wav, 1.5-2.0s, manifest.csv
Deterministic seed. Run with ../.venv/bin/python generate.py
"""
import os
for _v in ("OMP_NUM_THREADS","OPENBLAS_NUM_THREADS","MKL_NUM_THREADS","ORT_NUM_THREADS"):
    os.environ.setdefault(_v, "1")
os.environ.setdefault("HF_HUB_OFFLINE", "1")
os.environ.setdefault("TRANSFORMERS_OFFLINE", "1")
import csv, json, math, random, subprocess, sys, time, wave
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from multiprocessing import Pool
from pathlib import Path
import numpy as np

ROOT = Path(__file__).resolve().parent / "data"
SR = 16000
SEED = 20261211
VOICES = ["huayan", "chaowen", "xiao_ya"]
POS_RAW_PER_VOICE = 700            # 2100 raw
POS_FINAL_PIPER = 10000
POS_FINAL_USER = 500
NEG_PHRASES = [
    "小爱同学","小艺小艺","小米小米","小雅","小雅同学","小丫小丫","小亚小亚","晓雅晓雅",
    "小雅小","雅小雅","小小雅","小雅雅","小燕小燕","小杨小杨","小姚小姚","小月小月",
    "小夜小夜","小牙小牙","小鸭小鸭","小家小家","小甲小甲","魔镜魔镜","贾维斯","播放音乐",
    "今天天气怎么样","现在几点","打开空调","关闭灯光","调高音量","下一首歌",
    "讲个故事","设置闹钟","明天会下雨吗","你好你好","谢谢谢谢","小度小度",
    "天猫精灵","小爱小爱","小艺同学","小雅在吗",
]  # 40
assert len(NEG_PHRASES) == 40
NEG_PIPER_PER = 15                 # 3*40*15 = 1800
NEG_ESPEAK_PER = 15                # 40*15 = 600
BG_FINAL = 1200
POS_TEXTS = ["小雅小雅","小雅小雅","小雅小雅","小雅，小雅","小雅 小雅","小雅、小雅","小雅小雅。","小雅小雅！"]

# ---------- wav io ----------
def write_wav(path, x, sr=SR):
    path.parent.mkdir(parents=True, exist_ok=True)
    x = np.clip(x, -1.0, 1.0)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(sr)
        w.writeframes((x * 32767).astype(np.int16).tobytes())

def read_wav(path):
    with wave.open(str(path), "rb") as w:
        sr, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
        a = np.frombuffer(w.readframes(n), dtype=np.int16).astype(np.float64) / 32768.0
    if ch > 1:
        a = a.reshape(-1, ch).mean(1)
    return a, sr

# ---------- DSP (numpy only) ----------
def resample_fft(x, sr_in, sr_out=SR):
    if sr_in == sr_out:
        return x.copy()
    n_out = int(round(len(x) * sr_out / sr_in))
    X = np.fft.rfft(x)
    Y = np.zeros(n_out // 2 + 1, dtype=complex)
    m = min(len(X), len(Y)); Y[:m] = X[:m]
    return np.fft.irfft(Y, n_out) * (n_out / len(x))

def trim_silence(x, sr=SR, pad_ms=80):
    if len(x) == 0: return x
    hop = sr // 100
    n = len(x) // hop
    if n == 0: return x
    rms = np.sqrt(np.mean(x[:n*hop].reshape(n, hop)**2, axis=1) + 1e-12)
    thr = max(rms.max() * 10**(-42/20), 1e-4)
    idx = np.where(rms > thr)[0]
    if len(idx) == 0: return x
    pad = int(sr * pad_ms / 1000)
    return x[max(0, idx[0]*hop - pad): min(len(x), (idx[-1]+1)*hop + pad)]

def pv_stretch(x, rate):
    """Phase-vocoder time stretch; rate>1 => longer."""
    if abs(rate - 1.0) < 0.01 or len(x) < 2048:
        return x.copy()
    N, H = 1024, 256
    win = np.hanning(N)
    xp = np.pad(x, N//2)
    n_frames = 1 + (len(xp) - N) // H
    frames = np.lib.stride_tricks.as_strided(
        xp, shape=(n_frames, N), strides=(xp.strides[0]*H, xp.strides[0])).copy()
    S = np.fft.rfft(frames * win, axis=1)
    mag, phase = np.abs(S), np.angle(S)
    # interpolate magnitude at stretched time positions
    steps = np.arange(0, n_frames - 1, 1.0 / rate)
    i0 = np.floor(steps).astype(int); frac = (steps - i0)[:, None]
    mag_out = mag[i0] * (1 - frac) + mag[np.minimum(i0+1, n_frames-1)] * frac
    # phase propagation
    dphi = phase[1:] - phase[:-1]
    expected = 2 * np.pi * H * np.arange(N//2 + 1) / N
    dphi = dphi - expected
    dphi = dphi - 2 * np.pi * np.round(dphi / (2 * np.pi))
    true_freq = expected + dphi
    phase_out = np.zeros_like(mag_out)
    phase_out[0] = phase[0]
    # true_freq indexed by floor(step)
    inc = true_freq[np.minimum(i0, n_frames-2)] / rate
    phase_out[1:] = phase[0] + np.cumsum(inc[:-1], axis=0) if len(steps) > 1 else phase_out[1:]
    Y = mag_out * np.exp(1j * phase_out)
    y_frames = np.fft.irfft(Y, N, axis=1) * win
    out_len = int(len(x) * rate) + N
    y = np.zeros(out_len); wsum = np.zeros(out_len)
    for i in range(len(y_frames)):
        s = i * H
        y[s:s+N] += y_frames[i]; wsum[s:s+N] += win**2
    y /= np.maximum(wsum, 1e-8)
    y = y[N//2: N//2 + int(len(x) * rate)]
    return y

def pitch_speed(x, rng):
    """Return (y, desc)."""
    mode = rng.random()
    if mode < 0.30:  # resample speed+pitch together, slight
        f = rng.uniform(0.90, 1.12)
        idx = np.arange(0, len(x), f)
        return np.interp(idx, np.arange(len(x)), x), f"resample{f:.2f}"
    if mode < 0.65:  # pitch shift, duration restored, then tempo
        st = rng.choice([-1, 1]) * rng.uniform(0.7, 4.0)
        f = 2 ** (st / 12.0)
        idx = np.arange(0, len(x), f)
        y = np.interp(idx, np.arange(len(x)), x)
        tempo = rng.uniform(0.88, 1.15)
        y = pv_stretch(y, f * tempo)
        return y, f"pitch{st:+.1f}st_tempo{tempo:.2f}"
    tempo = rng.uniform(0.82, 1.22)  # tempo only
    return pv_stretch(x, tempo), f"tempo{tempo:.2f}"

def eq_fft(x, rng, sr=SR):
    X = np.fft.rfft(x); freqs = np.fft.rfftfreq(len(x), 1/sr)
    g = np.ones_like(freqs)
    low_db = rng.uniform(-7, 7); pres_db = rng.uniform(-6, 6); high_db = rng.uniform(-10, 4)
    g *= 10 ** ((low_db / 20) * np.exp(-((np.log2(np.maximum(freqs,20)/200))**2)))
    g *= 10 ** ((pres_db / 20) * np.exp(-((np.log2(np.maximum(freqs,20)/3000))**2) / 0.7))
    g *= 10 ** ((high_db / 20) / (1 + np.exp(-(freqs - 5500) / 800)))
    if rng.random() < 0.35:  # mic-like band limit
        hp = rng.uniform(70, 220); lp = rng.uniform(3800, 7500)
        g *= 1 / (1 + (hp / np.maximum(freqs, 1))**4)
        g *= 1 / (1 + (freqs / lp)**6)
    desc = f"eq{low_db:+.0f}/{pres_db:+.0f}/{high_db:+.0f}dB"
    return np.fft.irfft(X * g, len(x)), desc

def colored_noise(n, rng, kind):
    w = rng.standard_normal(n)
    if kind == "white":
        return w
    X = np.fft.rfft(w); f = np.fft.rfftfreq(n, 1/SR); f[0] = f[1] if len(f) > 1 else 1
    if kind == "pink":   X = X / np.sqrt(f / 1000.0)
    elif kind == "brown": X = X / (f / 1000.0)
    elif kind == "fan":  X = X / (1 + (f / 400.0)**2)
    elif kind == "rain": X = X * (f > 800) / (1 + (f / 6000.0)**2)
    y = np.fft.irfft(X, n)
    if kind == "fan":
        t = np.arange(n) / SR
        y *= 0.75 + 0.25 * np.sin(2*np.pi*rng.uniform(8, 15)*t + rng.uniform(0, 6))
    if kind == "babble":
        y = np.fft.irfft(np.fft.rfft(w) / (1 + ((f-900)/700.0)**4), n)
        env = np.abs(np.convolve(rng.standard_normal(n), np.ones(1600)/1600, mode="same"))
        y *= env / (env.mean() + 1e-9)
    return y / (np.sqrt(np.mean(y**2)) + 1e-12)

def add_reverb(x, rng):
    dur = rng.uniform(0.08, 0.45); n = int(dur * SR)
    ir = rng.standard_normal(n) * np.exp(-np.arange(n) / (rng.uniform(0.03, 0.12) * SR))
    # lowpass the IR progressively (simple one-pole, few passes)
    for _ in range(3):
        ir = np.convolve(ir, [0.25, 0.5, 0.25], mode="same")
    ir[0] += 1.0
    wet = rng.uniform(0.05, 0.28)
    y = np.convolve(x, ir)[:len(x) + n//2]
    y = y / (np.max(np.abs(y)) + 1e-12) * (np.max(np.abs(x)) + 1e-12)
    return (1-wet) * np.pad(x, (0, len(y)-len(x))) + wet * y, f"reverb{wet:.2f}/{dur:.2f}s"

def augment(x_in, sr_in, rng, mild=False):
    x = resample_fft(x_in, sr_in)
    x = trim_silence(x)
    peak = np.max(np.abs(x)) if len(x) else 0
    if peak > 0: x = x / peak * 0.85
    descs = []
    x, d = pitch_speed(x, rng); descs.append(d)
    if rng.random() < 0.75:
        x, d = eq_fft(x, rng); descs.append(d)
    if rng.random() < (0.25 if mild else 0.40):
        x, d = add_reverb(x, rng); descs.append(d)
    if rng.random() < (0.35 if mild else 0.55):
        kind = rng.choice(["white","pink","brown","fan","babble","rain"])
        snr = rng.uniform(8, 30) if rng.random() < 0.8 else rng.uniform(3, 10)
        sig_rms = np.sqrt(np.mean(x**2)) + 1e-12
        noise = colored_noise(len(x), rng, kind) * sig_rms * 10**(-snr/20)
        x = x + noise; descs.append(f"noise:{kind}@{snr:.0f}dB")
    if rng.random() < 0.12:  # mains hum
        t = np.arange(len(x)) / SR; f0 = rng.choice([50, 60])
        x = x + rng.uniform(0.002, 0.02) * np.sin(2*np.pi*f0*t) \
              + rng.uniform(0.001, 0.008) * np.sin(2*np.pi*2*f0*t)
        descs.append(f"hum{f0}")
    if rng.random() < 0.10:
        x = np.tanh(x * rng.uniform(1.2, 2.5)) / np.tanh(rng.uniform(1.2, 2.5))
        descs.append("softclip")
    # place into 1.5-2.0 s window
    target = rng.uniform(1.5, 2.0)
    if len(x) / SR > target - 0.04:
        if len(x) / SR <= 1.96:
            target = min(2.0, len(x)/SR + rng.uniform(0.04, 0.12))
        else:
            x = pv_stretch(x, 1.90 / (len(x)/SR)); target = rng.uniform(1.94, 2.0)
            descs.append("fit1.9s")
    n_out = int(round(target * SR))
    pad_level = 0.0 if rng.random() < 0.5 else 10**(rng.uniform(-62, -46)/20)
    out = colored_noise(n_out, rng, rng.choice(["pink","brown","fan"])) * pad_level \
          if pad_level > 0 else np.zeros(n_out)
    max_off = max(0, n_out - len(x))
    off = int(rng.uniform(0.05, 0.95) * max_off) if max_off else 0
    out[off:off+len(x)] += x[:n_out-off]
    # final level
    peak = np.max(np.abs(out)) + 1e-12
    tgt_db = rng.uniform(-18, -1) if rng.random() < 0.9 else rng.uniform(-26, -18)
    out = out / peak * 10**(tgt_db/20)
    descs.append(f"peak{tgt_db:.0f}dB_off{off/SR:.2f}s")
    return out, ";".join(descs)

# ---------- background synthesis ----------
def make_background(rng):
    dur = rng.uniform(1.5, 2.0); n = int(dur * SR); t = np.arange(n) / SR
    kind = rng.choice(["pink","white","brown","fan","rain","hum_noise","music","music",
                       "tv_babble","room_tone","clicks","traffic"])
    if kind in ("pink","white","brown","fan","rain"):
        x = colored_noise(n, rng, kind) * rng.uniform(0.03, 0.35)
    elif kind == "hum_noise":
        x = colored_noise(n, rng, "pink") * rng.uniform(0.01, 0.08) \
            + rng.uniform(0.01, 0.06) * np.sin(2*np.pi*rng.choice([50,60])*t) \
            + rng.uniform(0.003, 0.02) * np.sin(2*np.pi*rng.choice([100,120])*t)
    elif kind == "room_tone":
        x = colored_noise(n, rng, "brown") * rng.uniform(0.002, 0.02)
    elif kind == "traffic":
        x = colored_noise(n, rng, "brown") * rng.uniform(0.05, 0.25)
        x *= 0.6 + 0.4 * np.sin(2*np.pi*rng.uniform(0.1, 0.4)*t + rng.uniform(0, 6))
    elif kind == "tv_babble":
        x = colored_noise(n, rng, "babble") * rng.uniform(0.03, 0.18)
    elif kind == "clicks":
        x = colored_noise(n, rng, "pink") * 0.01
        for _ in range(rng.randint(1, 6)):
            s = rng.randint(0, n - 800); ln = rng.randint(80, 700)
            x[s:s+ln] += rng.standard_normal(ln) * np.exp(-np.arange(ln)/80) * rng.uniform(0.05, 0.4)
    else:  # music: chord arpeggio / melody, sine+harmonics
        x = np.zeros(n)
        root = rng.choice([220.0, 261.63, 293.66, 329.63, 392.0])
        scale = [0, 2, 4, 7, 9, 12, 14, 16]
        step = rng.uniform(0.16, 0.34); pos = 0.0
        while pos < dur:
            f0 = root * 2**(rng.choice(scale)/12)
            ln = int(step * rng.choice([1, 1, 2]) * SR)
            tt = np.arange(min(ln, n - int(pos*SR))) / SR
            env = (1 - np.exp(-tt*60)) * np.exp(-tt*rng.uniform(2, 6))
            note = sum((1.0/k) * np.sin(2*np.pi*f0*k*tt + rng.uniform(0, 0.3))
                       for k in (1, 2, 3, 4))
            s = int(pos * SR); x[s:s+len(tt)] += note * env * 0.16
            if rng.random() < 0.5:  # bass note
                x[s:s+len(tt)] += np.sin(2*np.pi*f0/2*tt) * env * 0.08
            pos += step
        if rng.random() < 0.4:
            x, _ = add_reverb(x, rng); x = x[:n] if len(x) >= n else np.pad(x, (0, n-len(x)))
    peak = np.max(np.abs(x)) + 1e-12
    if peak > 0.9: x = x / peak * 0.9
    return x, kind

# ---------- Piper raw synthesis (worker) ----------
_voices = {}
def piper_task(task):
    kind, voice, text, out, ls, ns, nw = task
    if Path(out).exists() and Path(out).stat().st_size > 2000:
        a, sr = read_wav(out); return out, len(a)/sr
    if voice not in _voices:
        from piper_tts import PiperVoice
        _voices[voice] = PiperVoice.load(str(ROOT / "voices" / f"zh_CN-{voice}-medium.onnx"))
    from piper_tts import SynthesisConfig
    v = _voices[voice]
    chunks = list(v.synthesize(text, SynthesisConfig(
        length_scale=ls, noise_scale=ns, noise_w_scale=nw, volume=1.0)))
    a = np.concatenate([c.audio_int16_array.astype(np.float64)/32768.0 for c in chunks])
    write_wav(Path(out), a, sr=chunks[0].sample_rate)
    return out, len(a)/chunks[0].sample_rate

def espeak_task(task):
    text, out, voice, speed, pitch = task
    if Path(out).exists() and Path(out).stat().st_size > 2000:
        a, sr = read_wav(out); return out, len(a)/sr
    subprocess.run(["espeak-ng", "-v", voice, "-s", str(speed), "-p", str(pitch),
                    "-a", "160", "-w", out, text], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    a, sr = read_wav(out)
    return out, len(a)/sr

# ---------- final augmentation (worker) ----------
def final_task(task):
    src, sr_hint, out, seed, mild = task
    rng = random.Random(seed); nrng = np.random.default_rng(seed)
    # bridge: augment() uses rng for choices and np Generator-compatible calls via adapter
    class R:
        def random(self): return rng.random()
        def uniform(self, a, b): return rng.uniform(a, b)
        def choice(self, seq): return seq[rng.randrange(len(seq))]
        def randint(self, a, b): return rng.randint(a, b)
        def standard_normal(self, n): return nrng.standard_normal(n)
    a, sr = read_wav(src)
    y, desc = augment(a, sr, R(), mild=mild)
    write_wav(Path(out), y)
    return out, len(y)/SR, desc

def bg_task(task):
    out, seed = task
    rng = random.Random(seed); nrng = np.random.default_rng(seed)
    class R:
        def random(self): return rng.random()
        def uniform(self, a, b): return rng.uniform(a, b)
        def choice(self, seq): return seq[rng.randrange(len(seq))]
        def randint(self, a, b): return rng.randint(a, b)
        def standard_normal(self, n): return nrng.standard_normal(n)
    y, kind = make_background(R())
    write_wav(Path(out), y)
    return out, len(y)/SR, kind

def split_assign(items, rng):
    """items: list of keys -> dict key->split, exact-ish 8/1/1 shuffled."""
    items = list(items); rng.shuffle(items)
    n = len(items); n_val = round(n*0.1); n_test = round(n*0.1)
    d = {}
    for i, k in enumerate(items):
        d[k] = "val" if i < n_val else ("test" if i < n_val+n_test else "train")
    return d

def main():
    t0 = time.time(); rng = random.Random(SEED)
    os.chdir(Path(__file__).resolve().parent)  # piper zh g2pW/ lookup is cwd-relative
    ROOT.mkdir(parents=True, exist_ok=True)
    meta = []   # dicts for manifest+metadata
    # ----- build raw task lists -----
    pos_raw = []  # (voice, path)
    tasks = []
    for voice in VOICES:
        for i in range(POS_RAW_PER_VOICE):
            out = ROOT/"raw_positive"/voice/f"pos_raw_{voice}_{i:04d}.wav"
            text = rng.choice(POS_TEXTS)
            ls = rng.uniform(0.72, 1.30)
            ns = rng.uniform(0.25, 0.75) if voice == "chaowen" else rng.uniform(0.35, 0.95)
            nw = rng.uniform(0.15, 0.60) if voice == "chaowen" else rng.uniform(0.25, 1.0)
            tasks.append(("pos", voice, text, str(out), ls, ns, nw))
            pos_raw.append((voice, str(out)))
    neg_raw = []  # (source, phrase_idx, path)
    for voice in VOICES:
        for pi, phrase in enumerate(NEG_PHRASES):
            for i in range(NEG_PIPER_PER):
                out = ROOT/"raw_negative"/f"piper_{voice}"/f"neg_raw_{voice}_{pi:02d}_{i:02d}.wav"
                ls = rng.uniform(0.80, 1.25)
                ns = rng.uniform(0.25, 0.75) if voice == "chaowen" else rng.uniform(0.35, 0.95)
                nw = rng.uniform(0.15, 0.60) if voice == "chaowen" else rng.uniform(0.25, 1.0)
                tasks.append(("neg", voice, phrase, str(out), ls, ns, nw))
                neg_raw.append((f"piper_{voice}", pi, str(out)))
    print(f"piper raw tasks: {len(tasks)}", flush=True)
    with Pool(14) as pool:
        for j, _ in enumerate(pool.imap_unordered(piper_task, tasks, chunksize=8)):
            if j % 500 == 0: print(f"  piper {j}/{len(tasks)} {time.time()-t0:.0f}s", flush=True)
    print(f"piper raw done {time.time()-t0:.0f}s", flush=True)

    # ----- espeak negatives -----
    es_voices = ["cmn","cmn+f1","cmn+f2","cmn+f3","cmn+f4","cmn+m1","cmn+m2","cmn+m3",
                 "cmn+m4","cmn+m5","cmn+m6","cmn+m7"]
    etasks = []
    for pi, phrase in enumerate(NEG_PHRASES):
        for i in range(NEG_ESPEAK_PER):
            out = ROOT/"raw_negative"/"espeak"/f"neg_raw_espeak_{pi:02d}_{i:02d}.wav"
            out.parent.mkdir(parents=True, exist_ok=True)
            etasks.append((phrase, str(out), rng.choice(es_voices),
                           rng.randint(115, 225), rng.randint(15, 85)))
            neg_raw.append(("espeak", pi, str(out)))
    with ThreadPoolExecutor(24) as ex:
        list(ex.map(espeak_task, etasks))
    print(f"espeak raw done {time.time()-t0:.0f}s", flush=True)

    # ----- user sample segments -----
    user_src = Path("/tmp/xin-xiaoya2.wav")
    a, sr = read_wav(user_src)
    a16 = resample_fft(a, sr)
    # energy segmentation: 50ms RMS, thr -55 dBFS, merge gaps <0.35s, min dur 0.3s
    hop = SR//20; nfr = len(a16)//hop
    rms = np.sqrt(np.mean(a16[:nfr*hop].reshape(nfr, hop)**2, axis=1) + 1e-12)
    active = rms > 10**(-55/20)
    segs = []; i = 0
    while i < nfr:
        if active[i]:
            j = i; last = i
            while j < nfr and j - last <= 7:
                if active[j]: last = j
                j += 1
            if (last - i) * 0.05 >= 0.30:
                segs.append((max(0.0, i*0.05 - 0.12), min(len(a16)/SR, (last+1)*0.05 + 0.15)))
            i = j
        else:
            i += 1
    print("user segments:", [(round(s,2), round(e,2)) for s, e in segs], flush=True)
    user_raw = []
    for k, (s, e) in enumerate(segs):
        seg = a16[int(s*SR):int(e*SR)].copy()
        # gentle highpass (one-pole diff blend) + normalize (orig peak -23.5dB)
        seg = seg - np.convolve(seg, np.ones(160)/160, mode="same")
        seg = seg / (np.max(np.abs(seg)) + 1e-12) * 0.85
        out = ROOT/"raw_user"/f"user_seg{k}.wav"
        write_wav(out, seg); user_raw.append(str(out))

    # ----- final positives from piper raw -----
    # split by raw id per voice (no augmented-copy leakage across splits)
    raw_split = {}
    for voice in VOICES:
        keys = [p for v, p in pos_raw if v == voice]
        raw_split.update(split_assign(keys, rng))
    # augments per raw: 10000 over 2100 -> base 4, extra 1 for 1600 raws
    order = [p for _, p in pos_raw]; rng.shuffle(order)
    extra = set(order[:POS_FINAL_PIPER - 4*len(order)])
    ftasks, fmeta = [], []
    idx = 0
    voice_of = dict((p, v) for v, p in pos_raw)
    for src in [p for _, p in pos_raw]:
        for _ in range(4 + (1 if src in extra else 0)):
            split = raw_split[src]
            out = ROOT/split/"positive"/f"pos_{idx:05d}.wav"
            ftasks.append((src, None, str(out), SEED + idx, False))
            fmeta.append(dict(path=str(out.relative_to(ROOT)), label="positive",
                              split=split, source=f"piper_{voice_of[src]}", base=Path(src).name))
            idx += 1
    assert idx == POS_FINAL_PIPER, idx
    # ----- user positives: seg0..n-2 train, last seg val/test (real-voice check) -----
    per = POS_FINAL_USER // len(user_raw)
    counts = [per]*len(user_raw); counts[-1] += POS_FINAL_USER - per*len(user_raw)
    for k, src in enumerate(user_raw):
        for j in range(counts[k]):
            if k < len(user_raw) - 1:
                split = "train"
            else:
                split = "val" if j % 2 == 0 else "test"
            out = ROOT/split/"positive"/f"pos_user_{idx:05d}.wav"
            ftasks.append((src, None, str(out), SEED + 500000 + idx, True))
            fmeta.append(dict(path=str(out.relative_to(ROOT)), label="positive",
                              split=split, source="user_xin", base=Path(src).name))
            idx += 1
    # ----- negatives: 1 augmented final per raw, split stratified by source+phrase -----
    neg_split = {}
    groups = defaultdict(list)
    for source, pi, p in neg_raw:
        groups[(source, pi)].append(p)
    for g, keys in groups.items():
        neg_split.update(split_assign(keys, rng))
    nidx = 0
    for source, pi, src in neg_raw:
        split = neg_split[src]
        out = ROOT/split/"negative"/f"neg_{nidx:05d}.wav"
        ftasks.append((src, None, str(out), SEED + 900000 + nidx, False))
        fmeta.append(dict(path=str(out.relative_to(ROOT)), label="negative", split=split,
                          source=f"{source}:{NEG_PHRASES[pi]}", base=Path(src).name))
        nidx += 1
    print(f"final speech tasks: {len(ftasks)}", flush=True)
    with Pool(24) as pool:
        results = pool.map(final_task, ftasks, chunksize=32)
    for m, (_, dur, desc) in zip(fmeta, results):
        m["duration"] = round(dur, 3); m["aug"] = desc
    meta.extend(fmeta)
    print(f"final speech done {time.time()-t0:.0f}s", flush=True)

    # ----- background -----
    btasks, bmeta = [], []
    splits = (["train"]*int(BG_FINAL*0.8) + ["val"]*int(BG_FINAL*0.1)
              + ["test"]*(BG_FINAL - int(BG_FINAL*0.8) - int(BG_FINAL*0.1)))
    rng.shuffle(splits)
    for i in range(BG_FINAL):
        out = ROOT/splits[i]/"negative"/f"bg_{i:05d}.wav"
        btasks.append((str(out), SEED + 2000000 + i))
        bmeta.append(dict(path=str(out.relative_to(ROOT)), label="negative",
                          split=splits[i], source="background", base="synth"))
    with Pool(24) as pool:
        bres = pool.map(bg_task, btasks, chunksize=32)
    for m, (_, dur, kind) in zip(bmeta, bres):
        m["duration"] = round(dur, 3); m["aug"] = kind; m["source"] = f"background:{kind}"
    meta.extend(bmeta)

    # ----- manifest + metadata + stats -----
    meta.sort(key=lambda m: m["path"])
    with open(ROOT/"manifest.csv", "w", newline="") as f:
        w = csv.writer(f); w.writerow(["path","label","split","source"])
        for m in meta: w.writerow([m["path"], m["label"], m["split"], m["source"]])
    with open(ROOT/"metadata.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=["path","label","split","source","base","duration","aug"])
        w.writeheader()
        for m in meta: w.writerow(m)
    durs = np.array([m["duration"] for m in meta])
    stats = {
        "seed": SEED, "sample_rate": SR, "channels": 1,
        "total_final": len(meta),
        "by_label": dict(Counter(m["label"] for m in meta)),
        "by_split": dict(Counter(m["split"] for m in meta)),
        "by_label_split": {f"{k[0]}/{k[1]}": v for k, v in
                           sorted(Counter((m["label"], m["split"]) for m in meta).items())},
        "by_source_prefix": dict(Counter(m["source"].split(":")[0] for m in meta)),
        "raw_positive_piper": len(pos_raw),
        "raw_positive_per_voice": dict(Counter(v for v, _ in pos_raw)),
        "raw_negative": len(neg_raw),
        "user_segments": [{"file": Path(p).name, "start_s": round(s,3), "end_s": round(e,3)}
                          for p, (s, e) in zip(user_raw, segs)],
        "duration_s": {"min": float(durs.min()), "max": float(durs.max()),
                       "mean": float(durs.mean()), "median": float(np.median(durs)),
                       "hist_1.5-1.6/1.6-1.7/1.7-1.8/1.8-1.9/1.9-2.0":
                           [int(((durs>=a)&(durs<b)).sum()) for a, b in
                            [(1.5,1.6),(1.6,1.7),(1.7,1.8),(1.8,1.9),(1.9,2.01)]]},
        "total_audio_hours": float(durs.sum()/3600),
        "elapsed_s": round(time.time()-t0, 1),
    }
    (ROOT/"stats.json").write_text(json.dumps(stats, ensure_ascii=False, indent=2))
    print(json.dumps(stats, ensure_ascii=False, indent=2))

if __name__ == "__main__":
    main()
