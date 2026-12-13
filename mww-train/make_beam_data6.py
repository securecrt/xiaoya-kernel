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
OUT = ROOT / "data" / "beam6"
MUSIC = sorted(glob.glob(str(ROOT / "data/music_resid/*.wav")))


def active_rms(x):
    hop = 160
    n = len(x) // hop
    if n == 0:
        return np.sqrt(np.mean(x ** 2) + 1e-12)
    r = np.sqrt(np.mean(x[:n * hop].reshape(n, hop) ** 2, axis=1))
    thr = max(r.max() * 0.1, 1e-4)
    act = r[r > thr]
    return np.sqrt(np.mean(act ** 2)) if len(act) else r.max()


def load_speech(path, rng, target_s=None):
    x, sr = read_wav(path)
    x = resample_fft(x, sr)
    x = trim_silence(x)
    if len(x) == 0:
        x = np.zeros(SR)
    if rng.random() < 0.5:
        x, _ = pitch_speed(x, rng)
    if rng.random() < 0.5:
        x, _ = eq_fft(x, rng)
    if target_s:
        # beam6: full speaking-rate distribution, target word length
        # stratified 0.55-1.15 s (beam3 collapsed everything to
        # ~1.12 s; real user ~0.70 s). Rate clamp avoids pv artifacts.
        rate = float(np.clip(target_s * SR / len(x), 0.40, 1.40))
        x = pv_stretch(x, rate)
    elif len(x) > int(1.15 * SR):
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


def rir_4ch(src, array_xyz, room, beta, rng, table=False,
            direct_gain=1.0):
    """RIRs (4, L) for a point source; direct amp = 1/r."""
    pos, amp = image_sources(src, room, beta)
    amp[0] *= direct_gain  # first image is the direct path
    if table:
        p = src.copy(); p[2] = 2 * (array_xyz[2] - 0.02) - p[2]
        pos = np.vstack([pos, p]); amp = np.append(amp, 0.7)
    mics = np.zeros((4, 3))
    mics[:, :2] = MIC_XY + rng.normal(0, 0.002, (4, 2))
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



def coherent_diffuse_4ch(n_samples, mic_xy, rng):
    d_mat = np.linalg.norm(mic_xy[:, None, :] - mic_xy[None, :, :], axis=2)
    f = np.fft.rfftfreq(n_samples, 1.0 / SR)
    gamma = np.sinc(2.0 * f[:, None, None] * d_mat[None, :, :] / 343.0)
    gamma += 1e-3 * np.eye(4)[None, :, :]
    L = np.linalg.cholesky(gamma)
    z = np.column_stack([colored_noise(n_samples, np.random.default_rng(rng.integers(1 << 31)), rng.choice(["pink", "fan", "brown"])) for _ in range(4)])
    zf = np.fft.rfft(z, axis=0)
    yf = np.einsum("fij,fj->fi", L, zf)
    return np.fft.irfft(yf, n_samples, axis=0)

def make_scene(speech, rng, occluded=False, music=None,
               music_snr_db=None):
    """Returns (scene (N_SCENE,4) float FS, params dict)."""
    # beam6 distance: log-uniform 0.5-5 m, 3-5 m forced to ~25%
    if rng.random() < 0.25:
        dist = float(np.exp(rng.uniform(np.log(3.0), np.log(5.0))))
    else:
        dist = float(np.exp(rng.uniform(np.log(0.5), np.log(3.0))))
    room = np.array([max(rng.uniform(3.5, 7.0), 1.35 * dist + 1.2),
                     max(rng.uniform(3.0, 6.0), 1.35 * dist + 1.2),
                     rng.uniform(2.4, 3.2)])
    hard = rng.random() < 0.25
    rt60 = rng.uniform(0.35, 0.85) if hard else rng.uniform(0.18, 0.65)
    if occluded:  # body-shadowed: reverb-dominated
        rt60 = rng.uniform(0.6, 0.9)
    vol = np.prod(room)
    surf = 2 * (room[0] * room[1] + room[0] * room[2] +
                room[1] * room[2])
    alpha = np.clip(0.161 * vol / (rt60 * surf), 0.05, 0.85)
    beta = np.sqrt(1 - alpha) * rng.uniform(0.85, 1.05, 6)
    beta = np.clip(beta, 0.1, 0.97)
    array = np.array([room[0] / 2 + rng.uniform(-0.8, 0.8),
                      room[1] / 2 + rng.uniform(-0.8, 0.8),
                      rng.uniform(0.7, 1.05)])
    for _ in range(200):
        az = rng.uniform(0, 2 * np.pi)
        src = array + np.array([dist * np.cos(az), dist * np.sin(az),
                                rng.uniform(-0.2, 1.0)])
        if np.all(src > 0.3) and np.all(src < room - 0.3):
            break
    src = np.clip(src, 0.31, room - 0.31)
    dist = float(np.linalg.norm(src[:2] - array[:2]))
    # distance HF loss + source directivity EQ
    occ_fc = rng.uniform(1800, 2500) if occluded else 0.0
    direct_gain = 10 ** (-rng.uniform(6, 12) / 20) if occluded else 1.0
    if speech is not None and len(speech):
        fc = rng.uniform(4500, 8000) / (1 + 0.12 * dist)
        if occluded:
            fc = min(fc, occ_fc)
        X = np.fft.rfft(speech)
        f = np.fft.rfftfreq(len(speech), 1 / SR)
        speech = np.fft.irfft(X / (1 + (f / fc) ** 3), len(speech))
    scene = np.zeros((N_SCENE, 4))
    speech_rms_mic = 0.0
    if speech is not None and len(speech):
        rir = rir_4ch(src, array, room, beta, rng,
                      table=rng.random() < 0.5,
                      direct_gain=direct_gain)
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
        speech_rms_mic = lvl / dist * direct_gain
    # noise: SNR relative to direct speech RMS at mic
    if speech_rms_mic > 0:
        snr = float(np.clip(rng.normal(10, 4) if hard else rng.normal(18, 5), 4, 35))
        noise_rms = speech_rms_mic * 10 ** (-snr / 20)
    else:
        snr = 99.0
        noise_rms = 10 ** (rng.uniform(-62, -42) / 20)
    diff_frac = rng.uniform(0.3, 0.9)
    scene += coherent_diffuse_4ch(N_SCENE, MIC_XY, rng) * noise_rms * np.sqrt(diff_frac)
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
    if music is not None:
        # AEC residual of own playback: coherent across mics (same
        # speaker), ~-20 dB below playback at mic; modelled as
        # speech-to-music SNR 0-20 dB, or absolute level if no speech
        if speech_rms_mic > 0 and music_snr_db is not None:
            m_lvl = speech_rms_mic * 10 ** (-music_snr_db / 20)
        else:
            m_lvl = 10 ** (rng.uniform(-52, -38) / 20)
        for c in range(4):
            scene[:, c] += (np.roll(music, int(rng.integers(0, 3)))
                            * m_lvl * rng.uniform(0.8, 1.2))
    # mic/enclosure response (all acoustic sources): random
    # band-limit, hard scenes get the dull-port treatment the
    # real dump spectrum shows (HF>2k only ~1%)
    fc = float(np.exp(rng.uniform(np.log(3200 if hard else 3800),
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
        scene += (10 ** (rng.uniform(-78, -66) / 20) *
                  np.sin(2 * np.pi * f0 * t + rng.uniform(0, 6)))[:, None]
    scene += rng.normal(0, 10 ** (rng.uniform(-80, -72) / 20),
                        scene.shape)
    onset_clip = (off - (N_SCENE - N_CROP)) / SR if speech is not None and len(speech) else -1
    params = dict(dist=round(dist, 2), az_deg=round(math.degrees(az) % 360),
                  rt60=round(rt60, 2), snr=round(snr, 1),
                  onset=round(float(onset_clip), 3),
                  occluded=int(occluded),
                  music=int(music is not None),
                  music_snr_db=(round(float(music_snr_db), 1)
                                if music is not None
                                and music_snr_db is not None else -1),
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
        assert len(buf) == n * 9 * 4, f"beam_replay short read: {len(buf)}"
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
                                 np.random.default_rng(task["seed"] + 1),
                                 target_s=task.get("target_s") or None)
        occluded = (task["label"] == "positive"
                    and rng.random() < 0.125)
        music = None; music_snr = None
        p_music = 0.25 if task["label"] == "positive" else 0.30
        if MUSIC and rng.random() < p_music:
            mf = MUSIC[int(rng.integers(0, len(MUSIC)))]
            mx, _ = read_wav(mf)
            mx = mx[:N_SCENE] if len(mx) >= N_SCENE else np.pad(
                mx, (0, N_SCENE - len(mx)))
            mx = np.roll(mx, int(rng.integers(0, N_SCENE)))
            music = mx / (np.sqrt(np.mean(mx ** 2)) + 1e-12)
            if task["src"]:
                music_snr = float(rng.uniform(0, 20))
        scene, params = make_scene(speech, rng, occluded=occluded,
                                   music=music,
                                   music_snr_db=music_snr)
        out = _replay.run(scene)
        clip = out[-N_CROP:]
        if task["label"] == "positive":
            axis = int(round(params["az_deg"] / 45)) % 8
            delta = rng.choice([0, 1, -1], p=[0.60, 0.20, 0.20])
            lane = (axis + int(delta)) % 8
        else:
            lane = int(rng.integers(0, 8))
            axis = -1
        x = clip[:, lane].astype(np.float64)
        # Gemini-scheme aug: beam fade-in (mask convergence at onset)
        if rng.random() < 0.55:
            onset = int(max(0.0, params.get("onset", 0.6) - 0.03) * SR)
            fade = min(int(rng.uniform(0.06, 0.20) * SR), len(x) - onset)
            ramp = np.ones(len(x))
            ramp[onset:onset+fade] = np.linspace(
                rng.uniform(0.05, 0.4), 1.0, fade)
            ramp[:onset] = ramp[onset]
            x = x * ramp
        # highpass aug (port/mic LF variability)
        if rng.random() < 0.55:
            fc = float(np.exp(rng.uniform(np.log(120), np.log(220))))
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
    seed = 20261220
    stratum = [0]  # round-robin over 12 x 0.05 s bins, 0.55-1.15
    def add(src, label, split, name, reps, user=False):
        nonlocal seed
        for i in range(reps):
            target = 0.0
            if label == "positive" and not (user and i % 2 == 0):
                b = stratum[0] % 12; stratum[0] += 1
                jrng = np.random.default_rng(seed)
                target = round(0.55 + 0.05 * b
                               + float(jrng.uniform(0, 0.05)), 3)
            tasks.append(dict(src=src, label=label, split=split,
                              name=f"{name}_{i}.wav", seed=seed,
                              target_s=target))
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
            add(f, "positive", "train", f"beam_user{i}", 60, user=True)
        else:
            add(f, "positive", "val", f"beam_user{i}", 20, user=True)
            add(f, "positive", "test", f"beam_user{i}t", 20, user=True)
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
    for split, reps in (("train", 1600), ("val", 200), ("test", 200)):
        add(None, "negative", split, "beam_bg", reps)
    return tasks


def main():
    tasks = build_tasks()
    print(f"{len(tasks)} clips", flush=True)
    chunks = [tasks[i::24] for i in range(24)]
    rows = []
    with Pool(24) as pool:
        for i, r in enumerate(pool.imap_unordered(worker, chunks)):
            rows += r
            print(f"chunk {i+1}/24 done, {len(rows)} clips", flush=True)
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
