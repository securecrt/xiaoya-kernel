#!/usr/bin/env python3
"""Reprocess cont sweep v3 (audit AUDIT-V2 fixes).

1. chunk0: skip marker steps like every chunk (markers disturbed filter,
   vol0-5 were fake points).
2. Block-head convergence (180/210 still low in v2): warmup = previous
   chunk's last WARM_TAIL_S repeated WARM_REPEATS times, ending at prev
   last vol, then current chunk from first vol boundary (markers skipped).
   v2 single full-prev-chunk warmup left 180/210 under-converged, likely
   due to mic/ref capture-offset discontinuity at the join.
3. Silence floor: apply same-chunk noise marker offset to silence chunk
   boundaries (silence pass has no markers; v2 used offset=0, windows
   ~0.65s late / cross-volume). Rolling-median outliers flagged and
   excluded from plot.
4. Ref alignment shift = lag-320 (v2 lag-160 was ~80-160 samples from
   the ERLE cliff; audit: -480..+80 delta flat, lag-320 same value,
   larger margin).
5. Validation assertions: step sequence, dwell, set latency, clipping,
   sample counts, dup blocks, offset residual, lag/corr sanity,
   window bounds. Fail loud, never silently emit bad points.
Metadata: set_latency_us preserved from capture log.
"""
import argparse, csv, json, os, sys
import numpy as np
sys.path.insert(0, os.path.expanduser("~/workspace/xiaoya-kernel/tools/aec-sweep"))
import sweep as S
import sweep_cont as C

OUT = os.path.expanduser("~/workspace/xiaoya-kernel/tools/aec-sweep/out-cont-20261211-130725")
RATE = 16000
LAG_MARGIN = 320
WARM_TAIL_S = 12.0
WARM_REPEATS = 4

ap = argparse.ArgumentParser()
ap.add_argument("--warm-mode", default="full",
                choices=["tail-repeat", "full", "full-repeat", "prev-markers"])
ap.add_argument("--warm-repeats", type=int, default=WARM_REPEATS)
ap.add_argument("--only-chunks", default=None, help="e.g. 6,7 (diagnostic)")
ap.add_argument("--out-tag", default="v3")
ap.add_argument("--lag-margin", type=int, default=LAG_MARGIN)
ap.add_argument("--outdir", default=OUT)
ap.add_argument("--chunk-vols", type=int, default=30)
a = ap.parse_args()
OUT = os.path.expanduser(a.outdir)

meta = json.load(open(os.path.join(OUT, "meta.json")))
vols, dwell, settle = meta["vols"], meta["dwell"], meta["settle"]
sil_dwell = meta.get("silence_dwell", dwell)
chunks = [vols[i:i+a.chunk_vols] for i in range(0, len(vols), a.chunk_vols)]
lib = S.load_speex()

def validate(ci, mode, cvols, steps, vlog, mic4, ref2, mic):
    assert [v for v, _, _ in vlog] == [v for v, _ in steps], \
        f"{mode} chunk{ci}: step sequence mismatch"
    for (v, tb, ta), (_, d) in zip(vlog, steps):
        assert 0 <= ta - tb < 50_000_000, f"{mode} chunk{ci} vol{v}: set latency {ta-tb}ns"
    dwells = [(vlog[i+1][1] - vlog[i][1]) / 1e9 for i in range(len(vlog) - 1)]
    assert all(abs(d - dwell) < 0.05 for d in dwells), \
        f"{mode} chunk{ci}: dwell out of range {min(dwells):.3f}..{max(dwells):.3f}"
    peak = float(np.abs(mic4).max())
    assert peak < 0.999, f"{mode} chunk{ci}: mic clipped peak={peak:.3f}"
    exp_s = 2 + sum(d for _, d in steps) + 2
    assert abs(len(mic4) / RATE - exp_s) < 3.0, \
        f"{mode} chunk{ci}: mic samples {len(mic4)/RATE:.2f}s vs expected ~{exp_s:.0f}s"
    assert abs(len(ref2) / 48000 - exp_s) < 3.0, \
        f"{mode} chunk{ci}: ref samples {len(ref2)/48000:.2f}s vs expected ~{exp_s:.0f}s"
    # duplicate 64-sample blocks in processed mic (capture drop signature)
    n = len(mic) // 64 * 64
    blocks = mic[:n].reshape(-1, 64)
    dup = float(np.mean(np.all(blocks[1:] == blocks[:-1], axis=1))) if len(blocks) > 1 else 0.0
    assert dup < 0.01, f"{mode} chunk{ci}: mic dup64 ratio {dup:.3f}"
    return peak, dup

def chunk_data(ci, mode="noise"):
    cdir = os.path.join(OUT, f"{mode}-chunk{ci:02d}")
    steps = (C.MARKERS if mode == "noise" else []) + \
            [(v, dwell if mode == "noise" else sil_dwell) for v in chunks[ci]]
    log = open(os.path.join(cdir, f"cont-{mode}.log")).read()
    ev, vlog = C.parse_log(log)
    mic, ref, mic4, ref2 = C.load_tracks(cdir, mode)
    peak, dup = validate(ci, mode, chunks[ci], steps, vlog, mic4, ref2, mic)
    t_rec = ev["t_rec_spawn"]
    offset = None
    if mode == "noise":
        env, hop = C.envelope_db(mic)
        offs = []
        for i in range(1, len(C.MARKERS)):
            exp = int((vlog[i][1] - t_rec) / 1e9 * RATE)
            det, jump = C.detect_step(env, hop, exp,
                                      sign=1 if vlog[i][0] > vlog[i-1][0] else -1)
            assert abs(jump) > 3.0, f"chunk{ci}: marker jump too small {jump:+.1f}dB"
            offs.append((det - exp) / RATE)
        offset = float(np.mean(offs))
        resid = float(np.max(np.abs(np.array(offs) - offset)))
        assert resid < 0.05, f"chunk{ci}: offset residual {resid*1000:.0f}ms"
        assert abs(offset) < 2.0, f"chunk{ci}: offset implausible {offset:.3f}s"
    return dict(mic=mic, ref=ref, vlog=vlog, t_rec=t_rec, offset=offset,
                peak=peak, dup=dup)

def bounds_of(d, offset):
    return [int(((tb - d["t_rec"]) / 1e9 + offset) * RATE) for _, tb, _ in d["vlog"]]

noise = []
for ci in range(len(chunks)):
    d = chunk_data(ci, "noise")
    bounds = bounds_of(d, d["offset"])
    loud_i = min(range(len(d["vlog"])), key=lambda i: abs(d["vlog"][i][0] - 210))
    ls = bounds[loud_i] + RATE
    assert 0 <= ls and ls + 3 * RATE <= len(d["mic"]), f"chunk{ci}: lag window OOB"
    lag, corr = S.xcorr_lag(d["mic"][ls:ls+3*RATE], d["ref"][ls:ls+3*RATE])
    assert abs(corr) > 0.3, f"chunk{ci}: lag corr too low {corr:.3f}"
    assert abs(lag) < 8000, f"chunk{ci}: lag implausible {lag}"
    shift = lag - a.lag_margin
    ref_al = np.zeros_like(d["ref"])
    if shift >= 0: ref_al[shift:] = d["ref"][:len(d["ref"])-shift]
    else: ref_al[:shift] = d["ref"][-shift:]
    d.update(bounds=bounds, ref_al=ref_al, lag=lag, corr=corr)
    noise.append(d)
    print(f"noise chunk{ci} vols{chunks[ci][0]}-{chunks[ci][-1]} "
          f"offset={d['offset']*1000:+.0f}ms lag={lag} corr={corr:.3f} "
          f"peak={d['peak']:.3f} dup={d['dup']:.4f}", flush=True)

only = [int(x) for x in a.only_chunks.split(",")] if a.only_chunks else None
rows = []
for ci, cvols in enumerate(chunks):
    if only is not None and ci not in only and (ci + 1) not in only:
        continue
    d = noise[ci]
    mic, ref, ref_al, bounds = d["mic"], d["ref"], d["ref_al"], d["bounds"]
    first = bounds[len(C.MARKERS)]
    assert 0 < first < len(mic), f"chunk{ci}: first boundary OOB"
    if ci == 0:
        # skip markers: cold start at first real vol (audit fix 1)
        clean_seg = S.speex_run(lib, mic[first:], np.clip(ref_al[first:], -1, 1),
                                tail_ms=200, preprocess=True)
        clean_full = np.zeros_like(mic)
        clean_full[first:first+len(clean_seg)] = clean_seg
    else:
        p = noise[ci-1]
        warm_end = p["bounds"][-1] + int(dwell * RATE)
        if a.warm_mode == "tail-repeat":
            warm_start = warm_end - int(WARM_TAIL_S * RATE)
            reps = a.warm_repeats
        elif a.warm_mode == "full-repeat":
            warm_start = p["bounds"][len(C.MARKERS)]
            reps = a.warm_repeats
        else:
            warm_start = p["bounds"][len(C.MARKERS)]
            reps = 1
        assert 0 <= warm_start < warm_end <= len(p["mic"]), f"chunk{ci}: warmup OOB"
        warm_mic = np.tile(p["mic"][warm_start:warm_end], reps)
        warm_ref = np.tile(p["ref_al"][warm_start:warm_end], reps)
        cur_start = 0 if a.warm_mode == "prev-markers" else first
        joined_mic = np.concatenate([warm_mic, mic[cur_start:]])
        joined_ref = np.concatenate([warm_ref, ref_al[cur_start:]])
        clean_joined = S.speex_run(lib, joined_mic, np.clip(joined_ref, -1, 1),
                                   tail_ms=200, preprocess=True)
        clean_full = np.zeros_like(mic)
        off = len(warm_mic) + (first - cur_start)
        n = min(len(clean_joined) - off, len(mic) - first)
        assert n > 0, f"chunk{ci}: clean segment empty"
        clean_full[first:first+n] = clean_joined[off:off+n]
        print(f"chunk{ci} warmup {a.warm_mode} {len(warm_mic)/RATE:.0f}s "
              f"({reps}x{(warm_end-warm_start)/RATE:.0f}s prev tail)", flush=True)
    if only is not None and ci not in only:
        continue
    for j, vol in enumerate(cvols):
        b = bounds[len(C.MARKERS) + j]
        st = min(settle, dwell - 0.5)
        w0, w1 = b + int(st * RATE), b + int((dwell - 0.25) * RATE)
        assert 0 <= w0 < w1 <= len(mic), f"vol{vol}: window OOB {w0}..{w1}/{len(mic)}"
        subs = []
        for k in range(int(dwell * 2)):
            s0, s1 = b + k * RATE // 2, b + (k + 1) * RATE // 2
            subs.append(round(S.db(mic[s0:s1]) - S.db(clean_full[s0:s1]), 1))
        _, tb, ta = d["vlog"][len(C.MARKERS) + j]
        rows.append(dict(mode="noise", vol=vol, boundary_s=round(b / RATE, 3),
                         set_latency_us=round((ta - tb) / 1000),
                         mic_db=round(S.db(mic[w0:w1]), 2),
                         ref_db=round(S.db(ref[w0:w1]), 2),
                         erle_db=round(S.db(mic[w0:w1]) - S.db(clean_full[w0:w1]), 2),
                         sub_erle=" ".join(map(str, subs)), outlier=0))

# silence: same-chunk noise offset calibration + outlier flagging (fix 3)
sil_rows = []
for ci, cvols in enumerate(chunks):
    d = chunk_data(ci, "silence")
    offset = noise[ci]["offset"]
    bounds = bounds_of(d, offset)
    print(f"silence chunk{ci} vols{cvols[0]}-{cvols[-1]} offset={offset*1000:+.0f}ms "
          f"(from noise chunk) peak={d['peak']:.3f}", flush=True)
    for j, vol in enumerate(cvols):
        b = bounds[j]
        st = min(settle, sil_dwell - 0.5)
        w0, w1 = b + int(st * RATE), b + int((sil_dwell - 0.25) * RATE)
        assert 0 <= w0 < w1 <= len(d["mic"]), f"silence vol{vol}: window OOB"
        _, tb, ta = d["vlog"][j]
        sil_rows.append(dict(mode="silence", vol=vol, boundary_s=round(b / RATE, 3),
                             set_latency_us=round((ta - tb) / 1000),
                             mic_db=round(S.db(d["mic"][w0:w1]), 2),
                             ref_db=round(S.db(d["ref"][w0:w1]), 2),
                             erle_db="", sub_erle="", outlier=0))
sil_rows.sort(key=lambda r: r["vol"])
vals = np.array([r["mic_db"] for r in sil_rows])
for i, r in enumerate(sil_rows):
    lo, hi = max(0, i - 5), min(len(vals), i + 6)
    med = float(np.median(vals[lo:hi]))
    if abs(r["mic_db"] - med) > 3.0:
        r["outlier"] = 1
        print(f"silence outlier vol{r['vol']}: {r['mic_db']:.2f}dB vs rolling median {med:.2f}",
              flush=True)

if only is not None:
    for r in rows:
        print(r["vol"], r["erle_db"], r["sub_erle"])
    sys.exit(0)

assert len(rows) == len(vols) and len(sil_rows) == len(vols), "row count mismatch"
allrows = sil_rows + rows
keys = ["mode", "vol", "boundary_s", "set_latency_us", "mic_db", "ref_db",
        "erle_db", "sub_erle", "outlier"]
with open(os.path.join(OUT, f"cont-{a.out_tag}.csv"), "w", newline="") as f:
    w = csv.DictWriter(f, fieldnames=keys); w.writeheader(); w.writerows(allrows)

old_csv = os.path.expanduser("~/workspace/xiaoya-kernel/tools/aec-sweep/final-curve.csv")
C.draw_svg(rows, [r for r in sil_rows if not r["outlier"]], old_csv,
           os.path.join(OUT, f"curve-{a.out_tag}.svg"))

v2 = {int(r["vol"]): float(r["erle_db"]) for r in
      csv.DictReader(open(os.path.join(OUT, "cont-v2.csv"))) if r["mode"] == "noise"}
print("\nhead points v2 -> v3:")
for ci, cvols in enumerate(chunks):
    for v in cvols[:3]:
        new = [r for r in rows if r["vol"] == v][0]["erle_db"]
        print(f"vol{v}: {v2[v]:.2f} -> {new:.2f}")
diffs = [r["erle_db"] - v2[r["vol"]] for r in rows
         if r["vol"] not in [c[0] for c in chunks] and r["vol"] > 5]
print(f"non-head vol>5: median change {np.median(diffs):+.2f}dB, "
      f"p90 |change| {np.percentile(np.abs(diffs),90):.2f}dB, "
      f"max |change| {np.max(np.abs(diffs)):.2f}dB")
old214 = {}
for r in csv.DictReader(open(old_csv)):
    old214.setdefault(int(r["vol"]), []).append(float(r["erle_db"]))
for lo, hi in [(120, 220), (170, 220), (221, 255)]:
    d = [r["erle_db"] - np.mean(old214[r["vol"]]) for r in rows
         if lo <= r["vol"] <= hi and r["vol"] in old214]
    print(f"vs old214 {lo}-{hi}: median {np.median(d):+.2f}dB n={len(d)}")
for lo, hi in [(0, 119), (120, 169), (170, 220), (221, 255)]:
    v = [r["erle_db"] for r in rows if lo <= r["vol"] <= hi]
    print(f"ERLE median {lo}-{hi}: {np.median(v):.1f}dB")
sil_ok = [r["mic_db"] for r in sil_rows if not r["outlier"]]
print(f"silence floor median {np.median(sil_ok):.2f}dBFS, "
      f"outliers {[r['vol'] for r in sil_rows if r['outlier']]}")
