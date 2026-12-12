#!/usr/bin/env python3
"""Beam-domain mww training data: room-acoustic simulation of the
3 cm cross array + the real product chain (beam_replay C harness:
capture conditioning -> per-mic AEC/NS -> 8-beam superdirective
-> selector), so training clips have the spectrum the model
actually sees on device. Root cause this fixes: model trained on
mono headset/TTS spectrum, axis beam output spectrum differs,
real-voice prob ~0 (AUDIO-FRONTEND.md sec.13).

Scene: shoebox image-source room (order<=3 reflections, per-wall
absorption from RT60), source 0.5-5 m any azimuth, array
ch0(-3,0) ch1(0,-3) ch2(3,0) ch3(0,3) cm, diffuse + directional
interferers (babble/fan/music/piano), PDM tones, mic self-noise.
Level calibrated to the real dump: raw mic speech RMS about
-41 dBFS at 1 m, 1/r scaling.

Output: data/beam/{train,val,test}/{positive,negative}/*.wav
(1.92 s, lane sampled axis-heavy for positives, uniform for
negatives) + data/beam/manifest.csv with scene parameters.
Splits are by raw base clip, no leakage.
"""
import csv, glob, math, os, struct, subprocess, sys, wave
from multiprocessing import Pool
from pathlib import Path
import numpy as np

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))
from generate import (read_wav, resample_fft, trim_silence,
                      pitch_speed, eq_fft, colored_noise, pv_stretch)

SR = 16000
SCENE_S = 3.20
CROP_S = 1.92
N_SCENE = int(SCENE_S * SR) // 320 * 320
N_CROP = int(CROP_S * SR)
MIC_XY = np.array([[-0.03, 0], [0, -0.03], [0.03, 0], [0, 0.03]])
REPLAY = "/tmp/beam_replay"
OUT = ROOT / "data" / "beam5"


def active_rms(x):
    hop = 160
    n = len(x) // hop
    if n == 0:
        return np.sqrt(np.mean(x ** 2) + 1e-12)
    r = np.sqrt(np.mean(x[:n * hop].reshape(n, hop) ** 2, axis=1))
    thr = max(r.max() * 0.1, 1e-4)
    act = r[r > thr]
    return np.sqrt(np.mean(act ** 2)) if len(act) else r.max()


def load_speech(path, rng, mild=False):
    x, sr = read_wav(path)
    x = resample_fft(x, sr)
    x = trim_silence(x)
    if len(x) == 0:
        x = np.zeros(SR)
    if "raw_user" in str(path):
        if rng.random() < 0.8:
            st = rng.choice([-1, 1]) * rng.uniform(2.0, 4.0)
            f = 2 ** (st / 12.0)
            idx = np.arange(0, len(x), f)
            x = np.interp(idx, np.arange(len(x)), x)
            x = pv_stretch(x, f)
        x = pv_stretch(x, rng.uniform(0.9, 1.1))
    elif rng.random() < 0.5:
        x, _ = pitch_speed(x, rng)
    if rng.random() < 0.5:
        x, _ = eq_fft(x, rng)
    if len(x) > int(1.15 * SR):
        x = pv_stretch(x, 1.12 * SR / len(x))
    x = x / (active_rms(x) + 1e-12)
    return x


def image_sources(src, room, beta, order=3):
    """Recursive shoebox images. Returns (pos Nx3, amp N)."""
    walls = [(0, 0.0), (0, room[0]), (1, 0.0), (1, room[1]),
             (2, 0.0), (2, room[2])]
    seen = {tuple(np.round(src, 3)): 1.0}
    frontier = [(src.copy(), 1.0, -1)]
    for _ in range(order):
        nxt = []
        for pos, amp, last in frontier:
            for wi, (ax, wpos) in enumerate(walls):
                if wi == last:
                    continue
                p = pos.copy()
                p[ax] = 2 * wpos - p[ax]
                a = amp * beta[wi]
                key = tuple(np.round(p, 3))
                if key not in seen or a > seen[key]:
                    seen[key] = a
                    nxt.append((p, a, wi))
        frontier = nxt
    pos = np.array(list(seen.keys()))
    amp = np.array([seen[tuple(p)] for p in pos])
    return pos, amp


def rir_4ch(src, array_xyz, room, beta, rng, table=False):
    """RIRs (4, L) for a point source; direct amp = 1/r."""
    pos, amp = image_sources(src, room, beta)
    if table:
        p = src.copy(); p[2] = 2 * (array_xyz[2] - 0.02) - p[2]
        pos = np.vstack([pos, p]); amp = np.append(amp, 0.7)
    mics = np.zeros((4, 3))
    mics[:, :2] = MIC_XY + rng.normal(0, 0.0005, (4, 2))
    mics[:, 2] = rng.normal(0, 0.001, 4)
    mics += array_xyz
    d = np.linalg.norm(pos[:, None, :] - mics[None, :, :], axis=2)
    delay = d / 343.0 * SR + rng.normal(0, 0.15, 4)[None, :]
    gain = amp[:, None] / np.maximum(d, 0.1)
    gain *= 10 ** (rng.normal(0, 1.0, 4)[None, :] / 20)
    L = int(0.65 * SR)
    rir = np.zeros((4, L))
    half = 16
    taps = np.arange(-half, half + 1)
    for c in range(4):
        idx = np.floor(delay[:, c]).astype(int)
        frac = delay[:, c] - idx
        sinc = np.sinc(taps[None, :] - frac[:, None])
        sinc *= np.hanning(2 * half + 1)[None, :]
        cols = idx[:, None] + taps[None, :]
        ok = (cols >= 0) & (cols < L)
        np.add.at(rir[c], cols[ok],
                  (gain[:, c][:, None] * sinc)[ok])
    # wall/air HF loss on the reverberant tail
    fc = rng.uniform(3200, 6500)
    f = np.fft.rfftfreq(L, 1 / SR)
    tail = np.fft.irfft(np.fft.rfft(rir, axis=1) /
                         (1 + (f / fc) ** 2)[None, :], L, axis=1)
    keep = np.exp(-np.arange(L) / (0.012 * SR))
    rir = rir * keep[None, :] + tail * (1 - keep[None, :])
    return rir


def conv4(x, rir):
    n = len(x) + rir.shape[1]
    nfft = 1 << int(np.ceil(np.log2(n)))
    X = np.fft.rfft(x, nfft)
    y = np.fft.irfft(np.fft.rfft(rir, nfft, axis=1) * X[None, :],
                      nfft, axis=1)
    return y[:, :len(x) + rir.shape[1] - 1].T  # (T,4)


def piano_noise(n, rng):
    y = np.zeros(n)
    t = np.arange(n) / SR
    pos = 0
    while pos < n:
        f0 = 220 * 2 ** (rng.integers(-12, 24) / 12)
        dur = rng.uniform(0.25, 0.9)
        m = min(n - pos, int(dur * SR))
        tt = t[:m]
        note = sum((1.0 / h) * np.sin(2 * np.pi * f0 * h * tt +
                                      rng.uniform(0, 6))
                   for h in range(1, 7))
        y[pos:pos + m] += note * np.exp(-tt / rng.uniform(0.15, 0.5))
        pos += int(rng.uniform(0.18, 0.55) * SR)
    return y / (np.sqrt(np.mean(y ** 2)) + 1e-12)


def interferer(n, rng):
    kind = rng.choice(["babble", "pink", "fan", "piano", "brown"])
    if kind == "piano":
        return piano_noise(n, rng)
    return colored_noise(n, np.random.default_rng(rng.integers(1 << 31)),
                         kind)


def make_scene(speech, rng, user=False):
    """Returns (scene (N_SCENE,4) float FS, params dict)."""
    room = np.array([rng.uniform(3.5, 7.0), rng.uniform(3.0, 6.0),
                     rng.uniform(2.4, 3.2)])
    hard = rng.random() < 0.45
    rt60 = rng.uniform(0.12, 0.25) if user else (rng.uniform(0.35, 0.85) if hard else rng.uniform(0.18, 0.65))
    vol = np.prod(room)
    surf = 2 * (room[0] * room[1] + room[0] * room[2] +
                room[1] * room[2])
    alpha = np.clip(0.161 * vol / (rt60 * surf), 0.05, 0.85)
    beta = np.sqrt(1 - alpha) * rng.uniform(0.85, 1.05, 6)
    beta = np.clip(beta, 0.1, 0.97)
    array = np.array([room[0] / 2 + rng.uniform(-0.8, 0.8),
                      room[1] / 2 + rng.uniform(-0.8, 0.8),
                      rng.uniform(0.7, 1.05)])
    for _ in range(50):
        az = rng.uniform(0, 2 * np.pi)
        dist = float(np.exp(rng.uniform(np.log(0.5), np.log(1.5 if user else 5.0))))
        src = array + np.array([dist * np.cos(az), dist * np.sin(az),
                                rng.uniform(-0.2, 1.0)])
        if np.all(src > 0.3) and np.all(src < room - 0.3):
            break
    # distance HF loss + source directivity EQ
    if speech is not None and len(speech):
        fc = rng.uniform(4500, 8000) / (1 + 0.12 * dist)
        X = np.fft.rfft(speech)
        f = np.fft.rfftfreq(len(speech), 1 / SR)
        speech = np.fft.irfft(X / (1 + (f / fc) ** 3), len(speech))
    scene = np.zeros((N_SCENE, 4))
    speech_rms_mic = 0.0
    if speech is not None and len(speech):
        rir = rir_4ch(src, array, room, beta, rng,
                      table=rng.random() < 0.5)
        y = conv4(speech, rir)
        # End-align: speech ends 0.09-0.21 s before crop end so the
        # last syllable is never truncated and the 1.5 s training
        # window (truncate_start) contains the whole phrase.
        crop_start = N_SCENE - N_CROP
        end_in_crop = N_CROP - int(rng.uniform(0.09, 0.21) * SR)
        off = crop_start + end_in_crop - len(speech)
        m = min(len(y), N_SCENE - off)
        # level: direct RMS at 1 m ~ -41 dBFS (real dump)
        lvl = 10 ** ((-41 + rng.normal(0, 4)) / 20)
        scene[off:off + m] += y[:m] * lvl
        speech_rms_mic = lvl / dist  # active RMS, direct path
    # noise: SNR relative to direct speech RMS at mic
    if speech_rms_mic > 0:
        snr = float(np.clip(rng.normal(4, 6) if hard else rng.normal(13, 8), -8, 32))
        noise_rms = speech_rms_mic * 10 ** (-snr / 20)
    else:
        snr = 99.0
        noise_rms = 10 ** (rng.uniform(-62, -42) / 20)
    # diffuse (uncorrelated per mic)
    diff_frac = rng.uniform(0.3, 0.9)
    for c in range(4):
        kind = rng.choice(["pink", "fan", "brown"])
        nz = colored_noise(N_SCENE,
                           np.random.default_rng(rng.integers(1 << 31)),
                           kind)
        scene[:, c] += nz * noise_rms * np.sqrt(diff_frac)
    # directional interferers through the room
    n_int = rng.choice([0, 1, 1, 2])
    for _ in range(n_int):
        az2 = az + rng.choice([-1, 1]) * rng.uniform(0.5, 3.1)
        d2 = rng.uniform(1.0, 5.0)
        src2 = array + np.array([d2 * np.cos(az2), d2 * np.sin(az2),
                                 rng.uniform(0, 0.7)])
        src2 = np.clip(src2, 0.3, room - 0.3)
        rir2 = rir_4ch(src2, array, room, beta, rng)
        y2 = conv4(interferer(N_SCENE, rng), rir2)[:N_SCENE]
        r = np.sqrt(np.mean(y2 ** 2)) + 1e-12
        scene += y2 / r * noise_rms * np.sqrt((1 - diff_frac) / n_int)
    # mic/enclosure response (all acoustic sources): random
    # band-limit, hard scenes get the dull-port treatment the
    # real dump spectrum shows (HF>2k only ~1%)
    fc = float(np.exp(rng.uniform(np.log(2400 if hard else 3800),
                                   np.log(9500))))
    hp = rng.uniform(70, 320)
    X = np.fft.rfft(scene, axis=0)
    f = np.fft.rfftfreq(N_SCENE, 1 / SR)
    g = 1 / (1 + (f / fc) ** 4) / (1 + (hp / np.maximum(f, 1)) ** 4)
    dip_f = rng.uniform(1200, 3500)
    g *= 1 - rng.uniform(0, 0.55) * np.exp(
        -((np.log2(np.maximum(f, 20) / dip_f)) ** 2) / 0.5)
    scene = np.fft.irfft(X * g[:, None], N_SCENE, axis=0)
    # PDM tones + mic self-noise
    t = np.arange(N_SCENE) / SR
    for f0 in (2833.33, 5666.67):
        scene += (10 ** (rng.uniform(-68, -54) / 20) *
                  np.sin(2 * np.pi * f0 * t + rng.uniform(0, 6)))[:, None]
    scene += rng.normal(0, 10 ** (rng.uniform(-70, -60) / 20),
                        scene.shape)
    onset_clip = (off - (N_SCENE - N_CROP)) / SR if speech is not None and len(speech) else -1
    params = dict(dist=round(dist, 2), az_deg=round(math.degrees(az) % 360),
                  rt60=round(rt60, 2), snr=round(snr, 1),
                  onset=round(float(onset_clip), 3),
                  speech_s=round(len(speech)/SR,3) if speech is not None else 0)
    return scene.astype(np.float32), params


class Replay:
    def __init__(self):
        self.p = subprocess.Popen([REPLAY], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL)

    def run(self, scene):
        n = len(scene)
        self.p.stdin.write(struct.pack("<I", n) + scene.tobytes())
        self.p.stdin.flush()
        buf = self.p.stdout.read(n * 9 * 4)
        assert len(buf) == n * 9 * 4, f"beam_replay short read {len(buf)} != {n*36}"
        return np.frombuffer(buf, dtype=np.float32).reshape(n, 9)


_replay = None


def worker(tasks):
    global _replay
    if _replay is None:
        _replay = Replay()
    rows = []
    for task in tasks:
        rng = np.random.default_rng(task["seed"])
        speech = None
        if task["src"]:
            speech = load_speech(task["src"],
                                 np.random.default_rng(task["seed"] + 1))
        scene, params = make_scene(speech, rng, user=bool(task["src"] and "raw_user" in task["src"]))
        out = _replay.run(scene)
        clip = out[-N_CROP:]
        if task["label"] == "positive":
            axis = int(round(params["az_deg"] / 45)) % 8
            delta = rng.choice([0, 1, -1], p=[0.6, 0.2, 0.2])
            lane = (axis + int(delta)) % 8
        else:
            lane = int(rng.integers(0, 8))
            axis = -1
        x = clip[:, lane].astype(np.float64)
        # Gemini-scheme aug: beam fade-in (mask convergence at onset)
        if rng.random() < 0.55:
            onset = int(max(0.0, params.get("onset", 0.6) - 0.03) * SR)
            fade = int(rng.uniform(0.0, 0.15) * SR)
            ramp = np.ones(len(x))
            ramp[onset:onset+fade] = np.linspace(
                rng.uniform(0.05, 0.4), 1.0, fade)
            ramp[:onset] = ramp[onset]
            x = x * ramp
        # highpass aug (port/mic LF variability)
        if rng.random() < 0.55:
            fc = rng.uniform(100, 120)
            X = np.fft.rfft(x); f = np.fft.rfftfreq(len(x), 1/SR)
            x = np.fft.irfft(X / (1 + (fc/np.maximum(f,1))**4), len(x))
        x = x * 10 ** (rng.normal(0, 3) / 20)
        x = np.clip(x, -1, 1)
        path = OUT / task["split"] / task["label"] / task["name"]
        path.parent.mkdir(parents=True, exist_ok=True)
        with wave.open(str(path), "wb") as w:
            w.setnchannels(1); w.setsampwidth(2); w.setframerate(SR)
            w.writeframes((x * 32767).astype(np.int16).tobytes())
        rows.append({**task, **params, "lane": lane, "axis": axis,
                     "rms_db": round(float(20 * np.log10(
                         np.sqrt(np.mean(x ** 2)) + 1e-12)), 1)})
    return rows


def build_tasks():
    tasks = []
    seed = 20261216
    def add(src, label, split, name, reps):
        nonlocal seed
        for i in range(reps):
            tasks.append(dict(src=src, label=label, split=split,
                              name=f"{name}_{i}.wav", seed=seed))
            seed += 1
    pos = sorted(glob.glob(str(ROOT / "data/raw_positive/*/*.wav")))
    for f in pos:
        base = Path(f).stem
        idx = int(base.rsplit("_", 1)[1])
        split = "train" if idx % 10 < 8 else ("val" if idx % 10 == 8
                                              else "test")
        add(f, "positive", split, f"beam_{base}", 4)
    for i in range(4):
        f = str(ROOT / f"data/raw_user/user_seg{i}.wav")
        if i < 3:
            add(f, "positive", "train", f"beam_user{i}", 40)
        else:
            add(f, "positive", "val", f"beam_user{i}", 60)
            add(f, "positive", "test", f"beam_user{i}t", 60)
    neg = sorted(glob.glob(str(ROOT / "data/raw_negative/*/*.wav")))
    for j, f in enumerate(neg):
        base = Path(f).stem
        split = "train" if j % 10 < 8 else ("val" if j % 10 == 8
                                            else "test")
        add(f, "negative", split, f"beam_{base}", 2)
    for src_dir, tag in (("data/raw_edge/positive", "edge"),
                         ("data/raw_kokoro/positive", "kokoro")):
        files = sorted(glob.glob(str(ROOT / src_dir / "*.wav")))
        for j, f in enumerate(files):
            split = "train" if j % 10 < 8 else ("val" if j % 10 == 8
                                                else "test")
            add(f, "positive", split, f"beam_{tag}_{Path(f).stem}", 2)
    for src_dir, tag, reps in (("data/raw_edge/negative", "edge", 2),
                               ("data/raw_kokoro/negative", "kokoro", 2),
                               ("data/raw_aishell/negative", "aishell", 1)):
        files = sorted(glob.glob(str(ROOT / src_dir / "*.wav")))
        for j, f in enumerate(files):
            split = "train" if j % 10 < 8 else ("val" if j % 10 == 8
                                                else "test")
            add(f, "negative", split, f"beam_{tag}_{Path(f).stem}", reps)
    for split, reps in (("train", 1200), ("val", 150), ("test", 150)):
        add(None, "negative", split, "beam_bg", reps)
    return tasks


def main():
    tasks = build_tasks()
    print(f"{len(tasks)} clips", flush=True)
    chunks = [tasks[i::16] for i in range(16)]
    rows = []
    with Pool(16) as pool:
        for i, r in enumerate(pool.imap_unordered(worker, chunks)):
            rows += r
            print(f"chunk {i+1}/16 done, {len(rows)} clips", flush=True)
    OUT.mkdir(parents=True, exist_ok=True)
    with open(OUT / "manifest.csv", "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
        w.writeheader(); w.writerows(rows)
    from collections import Counter
    print(Counter((r["split"], r["label"]) for r in rows))
    rms = [r["rms_db"] for r in rows if r["label"] == "positive"]
    print("pos rms_db median/p10/p90",
          np.round(np.percentile(rms, [50, 10, 90]), 1))


if __name__ == "__main__":
    main()
