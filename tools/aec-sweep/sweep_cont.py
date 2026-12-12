#!/usr/bin/env python3
"""AEC continuous volume sweep (full pipeline).

Capture: on-box C runner (cont_runner) - one long mic+ref capture per pass,
volume stepped by direct ALSA ioctl, every event timestamped with
CLOCK_MONOTONIC ns. Marker steps (130->210->130) at noise-pass head
calibrate capture-start offset against mic-envelope step detection.
Segmentation: calibrated boundaries, measure window [settle, dwell-0.25s].
ERLE: Speex once over whole noise capture (continuous state).
Plot: discrete points, new vs old 214pt overlay, no lines, no fitting.
Raw wavs + logs retained. Restore only with --restore.
"""
import argparse, csv, hashlib, json, os, sys, time
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sweep as S

ROOT = S.ROOT
RATE = 16000
MARKERS = [(130, 2.0), (210, 2.0), (130, 2.0)]

def upload_runner():
    binp = os.path.join(ROOT, "tools/aec-sweep/cont_runner")
    data = open(binp, "rb").read()
    S.sh("mkdir -p /tmp/aecs; cat > /tmp/aecs/cont_runner; chmod +x /tmp/aecs/cont_runner; rm -f /tmp/aecs/mic.wav /tmp/aecs/ref.wav",
         inp=data, timeout=60)

def run_pass(mode, steps, outdir):
    spec = ",".join(f"{v}:{d}" for v, d in steps)
    total = 2 + sum(d for _, d in steps) + 2
    print(f"pass {mode}: {len(steps)} steps capture~{total:.0f}s", flush=True)
    r = S.sh(f"/tmp/aecs/cont_runner {mode} {spec}", timeout=int(total) + 120)
    log = r.stdout.decode()
    print(log, flush=True)
    open(os.path.join(outdir, f"cont-{mode}.log"), "w").write(log)
    assert "mic_rc 0" in log and "ref_rc 0" in log, "capture failed"
    for kind in ("mic", "ref"):
        rr = S.sh(f"cat /tmp/aecs/{kind}.wav", timeout=300)
        open(os.path.join(outdir, f"{kind}-{mode}.wav"), "wb").write(rr.stdout)
        print(kind, len(rr.stdout), "bytes", flush=True)
    return log

def parse_log(log):
    ev, steps = {}, []
    for line in log.splitlines():
        p = line.split()
        if len(p) == 2 and p[0].startswith("t_"):
            ev[p[0]] = int(p[1])
        elif len(p) == 5 and p[0] == "vol":
            steps.append((int(p[1]), int(p[2]), int(p[3])))  # vol, t_before, t_after
    return ev, steps

def load_tracks(outdir, mode):
    mic4 = np.fromfile(os.path.join(outdir, f"mic-{mode}.wav"),
                       dtype='<i4', offset=44).reshape(-1, 4).astype(float) / 2**31
    ref2 = np.fromfile(os.path.join(outdir, f"ref-{mode}.wav"),
                       dtype='<i4', offset=44).reshape(-1, 2).astype(float) / 2**31
    mic = np.mean([S.hp(mic4[:, i]) for i in range(4)], axis=0)
    ref48 = np.mean([S.hp(ref2[:, i]) for i in range(2)], axis=0)
    ref = np.convolve(ref48, S.REF_FIR, mode='same')[::3]
    n = min(len(mic), len(ref))
    return mic[:n], ref[:n], mic4, ref2

def envelope_db(mic, hop_ms=25):
    hop = RATE * hop_ms // 1000
    n = len(mic) // hop
    seg = mic[:n*hop].reshape(n, hop)
    return 20*np.log10(np.sqrt(np.mean(seg**2, axis=1)) + 1e-12), hop

def detect_step(env, hop, expected_samp, search_s=2.0, sign=1):
    c = expected_samp // hop
    lo, hi = max(1, c - int(search_s*RATE/hop)), min(len(env)-1, c + int(search_s*RATE/hop))
    d = sign*np.diff(env[lo:hi])
    k = int(np.argmax(d))
    return (lo + k + 1) * hop, float(env[lo+k+1] - env[lo+k])

def analyze(mode, steps, dwell, settle, outdir, lib, force_offset=None):
    log = open(os.path.join(outdir, f"cont-{mode}.log")).read()
    ev, vlog = parse_log(log)
    assert [v for v, _, _ in vlog] == [v for v, _ in steps], "step log mismatch"
    mic, ref, mic4, ref2 = load_tracks(outdir, mode)
    # sample-count validation
    print(f"{mode}: mic_frames={len(mic4)} ({len(mic4)/RATE:.3f}s) "
          f"ref_frames={len(ref2)} ({len(ref2)/48000:.3f}s) "
          f"mic_peak={np.abs(mic4).max():.3f}", flush=True)
    assert np.abs(mic4).max() < 0.999, "mic clipped"
    t_rec = ev["t_rec_spawn"]
    # ref onset (play start in ref samples) vs log
    ref_raw = ref2[:, 0]
    on = np.argmax(np.abs(ref_raw) > 0.01)
    print(f"ref_onset_samp={on} ({on/48000:.3f}s) log_play={(ev['t_play_spawn']-t_rec)/1e9:.3f}s",
          flush=True)
    # alignment calibration from marker steps (noise only)
    offset_s, offset_err = 0.0, None
    n_mark = len(MARKERS) if mode == "noise" else 0
    if n_mark:
        env, hop = envelope_db(mic)
        offs = []
        for i in range(1, n_mark):
            exp = int((vlog[i][1] - t_rec) / 1e9 * RATE)
            det, jump = detect_step(env, hop, exp, sign=1 if vlog[i][0]>vlog[i-1][0] else -1)
            off = (det - exp) / RATE
            offs.append(off)
            print(f"marker step {vlog[i-1][0]}->{vlog[i][0]}: jump={jump:+.1f}dB "
                  f"detected_offset={off*1000:+.0f}ms", flush=True)
        offset_s = force_offset if force_offset is not None else float(np.mean(offs))
        offset_err = float(np.max(np.abs(np.array(offs) - offset_s)))
        print(f"alignment offset={offset_s*1000:+.0f}ms residual_err=±{offset_err*1000:.0f}ms",
              flush=True)
    clean = lag = corr = None
    if mode == "noise":
        # lag from a loud sweep segment (vol>=200 if present else last)
        loud_i = min(range(len(vlog)), key=lambda i: abs(vlog[i][0]-210))
        ls = int(((vlog[loud_i][1] - t_rec) / 1e9 + offset_s + 1) * RATE)
        lag, corr = S.xcorr_lag(mic[ls:ls+3*RATE], ref[ls:ls+3*RATE])
        shift = lag - 320  # audit: larger margin from ERLE cliff
        ref_al = np.zeros_like(ref)
        if shift >= 0: ref_al[shift:] = ref[:len(ref)-shift]
        else: ref_al[:shift] = ref[-shift:]
        clean = S.speex_run(lib, mic, np.clip(ref_al, -1, 1),
                            tail_ms=200, preprocess=True)
        print(f"lag={lag} corr={corr:.3f}", flush=True)
    rows = []
    for i, ((vol, dwell_i), (_, tb, ta)) in enumerate(zip(steps, vlog)):
        if i < n_mark:
            continue
        b = int(((tb - t_rec) / 1e9 + offset_s) * RATE)
        st = min(settle, dwell_i - 0.5)
        w0, w1 = b + int(st * RATE), b + int((dwell_i - 0.25) * RATE)
        row = dict(mode=mode, vol=vol, boundary_s=round(b / RATE, 3),
                   set_latency_us=round((ta - tb) / 1000),
                   mic_db=round(S.db(mic[w0:w1]), 2),
                   ref_db=round(S.db(ref[w0:w1]), 2))
        if mode == "noise":
            row["erle_db"] = round(S.db(mic[w0:w1]) - S.db(clean[w0:w1]), 2)
            subs = []
            for k in range(int(dwell_i * 2)):
                s0, s1 = b + k * RATE // 2, b + (k + 1) * RATE // 2
                subs.append(round(S.db(mic[s0:s1]) - S.db(clean[s0:s1]), 1))
            row["sub_erle"] = " ".join(map(str, subs))
        rows.append(row)
    return rows, offset_s, offset_err

def draw_svg(noise_rows, silence_rows, old_csv, path):
    W, H = 1200, 900
    def panel(y0, h, title, series, ymin, ymax, ylab):
        L, R, T, B = 80, 40, y0 + 40, y0 + h - 50
        px = lambda v: L + (W - L - R) * v / 255
        py = lambda e: T + (B - T) * (1 - (e - ymin) / (ymax - ymin))
        p = [f'<text x="{W//2}" y="{y0+25}" font-size="18" text-anchor="middle">{title}</text>']
        for e in np.arange(ymin, ymax + 1, (ymax - ymin) / 4):
            p.append(f'<line x1="{L}" y1="{py(e):.0f}" x2="{W-R}" y2="{py(e):.0f}" stroke="#e5e7eb"/>'
                     f'<text x="{L-8}" y="{py(e)+4:.0f}" font-size="12" text-anchor="end">{e:.0f}</text>')
        for v in range(0, 256, 32):
            p.append(f'<text x="{px(v):.0f}" y="{B+20}" font-size="12" text-anchor="middle">{v}</text>')
        for pts, color, r, op in series:
            for v, e in pts:
                if ymin <= e <= ymax:
                    p.append(f'<circle cx="{px(v):.1f}" cy="{py(e):.1f}" r="{r}" fill="{color}" fill-opacity="{op}"/>')
        p.append(f'<text x="22" y="{(T+B)//2}" transform="rotate(-90 22 {(T+B)//2})" text-anchor="middle">{ylab}</text>')
        return p
    old = []
    if old_csv and os.path.exists(old_csv):
        for r in csv.DictReader(open(old_csv)):
            old.append((int(r["vol"]), float(r["erle_db"])))
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" style="background:white;font-family:sans-serif">']
    parts += panel(0, 450, "AEC continuous sweep ERLE (blue=new, grey=old 214pt)",
                   [(old, "#9ca3af", 2.2, 0.6),
                    ([(r["vol"], r["erle_db"]) for r in noise_rows], "#2563eb", 3.2, 0.85)],
                   -5, 40, "ERLE dB")
    parts += panel(450, 450, "Mic level: noise (blue) / silence floor (orange)",
                   [([(r["vol"], r["mic_db"]) for r in noise_rows], "#2563eb", 3.2, 0.85),
                    ([(r["vol"], r["mic_db"]) for r in silence_rows], "#ea580c", 3.2, 0.85)],
                   -90, -10, "mic dBFS")
    parts.append(f'<text x="{W//2}" y="{H-8}" text-anchor="middle">Master volume 0-255</text></svg>')
    open(path, "w").write("\n".join(parts))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vols", default="0-255")
    ap.add_argument("--dwell", type=float, default=2.0)
    ap.add_argument("--silence-dwell", type=float, default=2.0)
    ap.add_argument("--settle", type=float, default=1.0)
    ap.add_argument("--modes", default="silence,noise")
    ap.add_argument("--outdir", default=None)
    ap.add_argument("--skip-capture", action="store_true")
    ap.add_argument("--restore", action="store_true")
    ap.add_argument("--force-offset", type=float, default=None)
    ap.add_argument("--chunk-vols", type=int, default=30)
    a = ap.parse_args()
    if "-" in a.vols and "," not in a.vols:
        lo, hi = a.vols.split("-"); vols = list(range(int(lo), int(hi) + 1))
    else:
        vols = [int(x) for x in a.vols.split(",")]
    outdir = a.outdir or os.path.join(ROOT, "tools/aec-sweep",
                                      "out-cont-" + time.strftime("%Y%m%d-%H%M%S"))
    os.makedirs(outdir, exist_ok=True)
    print("OUTDIR", outdir, flush=True)
    if a.restore:
        import atexit; atexit.register(S.restore)

    meta_path = os.path.join(outdir, "meta.json")
    if a.skip_capture and os.path.exists(meta_path):
        meta = json.load(open(meta_path))
        vols = meta["vols"]; a.dwell = meta["dwell"]
        a.silence_dwell = meta["silence_dwell"]; a.settle = meta["settle"]
        a.modes = ",".join(meta["modes"])
        print("meta loaded:", meta, flush=True)
    else:
        mat = os.path.join(ROOT, "tools/aec-sweep/material-broadband48.raw")
        meta = dict(vols=vols, dwell=a.dwell, silence_dwell=a.silence_dwell,
                    settle=a.settle, modes=a.modes.split(","),
                    markers=MARKERS, mic_rate=RATE, ref_rate=48000,
                    material_sha256=hashlib.sha256(open(mat,"rb").read()).hexdigest())
        json.dump(meta, open(meta_path, "w"), indent=1)
        print("meta written:", meta_path, flush=True)
    lib = S.load_speex()
    if not a.skip_capture:
        upload_runner()
        S.sh("ai-service stop; wake-service stop; mic-vad-service stop; sleep 1; audio-route",
             timeout=60)
        busy = S.sh("pidof wake-demo mic-vad xiaoya-ai").stdout.decode().strip()
        assert not busy, f"interference pids={busy}"
    rows = []
    for mode in a.modes.split(","):
        dwell = a.silence_dwell if mode == "silence" else a.dwell
        chunks = [vols[i:i+a.chunk_vols] for i in range(0, len(vols), a.chunk_vols)]
        for ci, cvols in enumerate(chunks):
            cdir = os.path.join(outdir, f"{mode}-chunk{ci:02d}")
            os.makedirs(cdir, exist_ok=True)
            steps = (MARKERS if mode == "noise" else []) + [(v, dwell) for v in cvols]
            if not a.skip_capture:
                run_pass(mode, steps, cdir)
            r, off, err = analyze(mode, steps, dwell, a.settle, cdir, lib, a.force_offset)
            rows += r
            for row in r:
                print(row, flush=True)
    csvp = os.path.join(outdir, "cont.csv")
    keys = sorted({k for r in rows for k in r})
    with open(csvp, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=keys); w.writeheader(); w.writerows(rows)
    old_csv = os.path.join(ROOT, "tools/aec-sweep/final-curve.csv")
    draw_svg([r for r in rows if r["mode"] == "noise"],
             [r for r in rows if r["mode"] == "silence"],
             old_csv, os.path.join(outdir, "curve.svg"))
    print("CSV", csvp, "SVG", os.path.join(outdir, "curve.svg"), flush=True)

if __name__ == "__main__":
    main()
