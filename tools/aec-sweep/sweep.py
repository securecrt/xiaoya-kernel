#!/usr/bin/env python3
"""AEC volume-curve sweep, clean isolated environment (no wake-demo).

Stage 1: stop ai/wake/mic-vad on speaker, arecord dual-track
(PDM 4ch 16k hw:0,3 + loopback 2ch 48k hw:0,4) while aplay plays a
fixed material at each Master volume. Offline SpeexDSP (host build,
same sources as on-box) over parameter variants -> CSV curve.

Usage: sweep.py [--vols 120,140,...] [--dur 16] [--skip-capture]
Output: tools/aec-sweep/out-<ts>/curve.csv + raw wavs kept there.
Restores Master 170 + services on exit.
"""
import argparse, ctypes, csv, hashlib, os, subprocess, time
import numpy as np

SP = "root@10.0.0.111"
ROOT = os.path.expanduser("~/workspace/xiaoya-kernel")
SSH = ["ssh", "-o", "StrictHostKeyChecking=no",
       "-o", "UserKnownHostsFile=/dev/null", "-o", "ConnectTimeout=8", SP]
ENV = "export PATH=/usr/local/bin:/usr/bin:/bin:/sbin:/usr/sbin; "
DESKTOP_SRC = "alsa_input.usb-Plantronics_Plantronics_C320-M_09782FA76BC04D7894DA7DE8CCC89EED-00.analog-stereo"
REF_FIR = np.array([
 0.00051607,0.00087238,0.00061659,-0.00023854,-0.00122984,-0.00153857,
 -0.00053442,0.00148622,0.00307777,0.00249771,-0.00070227,-0.00464278,
 -0.00593695,-0.00231686,0.00478832,0.01020568,0.00843802,-0.00144644,
 -0.01343372,-0.01762311,-0.00768756,0.01244570,0.02865032,0.02529498,
 -0.00211216,-0.03931378,-0.05783953,-0.03110725,0.04707320,0.15394788,
 0.24636812,0.28284965,0.24636812,0.15394788,0.04707320,-0.03110725,
 -0.05783953,-0.03931378,-0.00211216,0.02529498,0.02865032,0.01244570,
 -0.00768756,-0.01762311,-0.01343372,-0.00144644,0.00843802,0.01020568,
 0.00478832,-0.00231686,-0.00593695,-0.00464278,-0.00070227,0.00249771,
 0.00307777,0.00148622,-0.00053442,-0.00153857,-0.00122984,-0.00023854,
 0.00061659,0.00087238,0.00051607])

def sh(cmd, inp=None, timeout=120):
    return subprocess.run(SSH + [ENV + cmd], input=inp,
                          capture_output=True, timeout=timeout)

def db(x):
    return 20*np.log10(np.sqrt(np.mean(np.asarray(x, float)**2))+1e-12)

def hp(x, a=0.98):
    y = np.empty_like(x); xp = yp = 0.0
    for i, v in enumerate(x):
        yp = v - xp + a*yp; xp = v; y[i] = yp
    return y

def load_speex():
    so = os.path.join(ROOT, "tools/aec-sweep/libspeexdsp.so")
    if not os.path.exists(so):
        subprocess.run(["gcc", "-shared", "-o", so, "-Wl,--whole-archive",
                        os.path.join(ROOT, "rootfs/aec/build-host/libspeexdsp.a"),
                        "-Wl,--no-whole-archive", "-lm"], check=True)
    lib = ctypes.CDLL(so)
    lib.speex_echo_state_init.restype = ctypes.c_void_p
    lib.speex_preprocess_state_init.restype = ctypes.c_void_p
    return lib

def speex_run(lib, mic, ref, tail_ms, preprocess, suppress=-40, suppress_active=-15):
    FRAME = 320
    st = lib.speex_echo_state_init(FRAME, int(tail_ms*16))
    rate = ctypes.c_int(16000)
    lib.speex_echo_ctl(ctypes.c_void_p(st), 24, ctypes.byref(rate))
    pre = None
    if preprocess:
        pre = lib.speex_preprocess_state_init(FRAME, 16000)
        # DENOISE=0 AGC=2 VAD=4 ECHO_SUPPRESS=20 ECHO_SUPPRESS_ACTIVE=22
        for ctl, val in [(0,0),(2,0),(4,0),(20,suppress),(22,suppress_active)]:
            v = ctypes.c_int(val)
            lib.speex_preprocess_ctl(ctypes.c_void_p(pre), ctl, ctypes.byref(v))
        lib.speex_preprocess_ctl(ctypes.c_void_p(pre), 24, ctypes.c_void_p(st))
    n = min(len(mic), len(ref)) // FRAME * FRAME
    out = np.zeros(n)
    for s in range(0, n, FRAME):
        m = np.clip(mic[s:s+FRAME]*32768, -32768, 32767).astype('<i2')
        r = np.clip(ref[s:s+FRAME]*32768, -32768, 32767).astype('<i2')
        o = np.zeros(FRAME, dtype='<i2')
        lib.speex_echo_cancellation(ctypes.c_void_p(st),
            m.ctypes.data_as(ctypes.c_void_p),
            r.ctypes.data_as(ctypes.c_void_p),
            o.ctypes.data_as(ctypes.c_void_p))
        if pre:
            lib.speex_preprocess_run(ctypes.c_void_p(pre),
                o.ctypes.data_as(ctypes.c_void_p))
        out[s:s+FRAME] = o.astype(float)/32768.0
    if pre: lib.speex_preprocess_state_destroy(ctypes.c_void_p(pre))
    lib.speex_echo_state_destroy(ctypes.c_void_p(st))
    return out

def xcorr_lag(mic, ref, maxlag=4000):
    a = mic - mic.mean(); b = ref - ref.mean()
    n = 1 << int(np.ceil(np.log2(len(a)+len(b))))
    c = np.fft.irfft(np.fft.rfft(a, n)*np.conj(np.fft.rfft(b, n)), n)
    lags = np.concatenate([np.arange(maxlag+1), np.arange(-maxlag, 0)])
    vals = np.concatenate([c[:maxlag+1], c[-maxlag:]])
    vals = vals/np.sqrt(np.sum(a*a)*np.sum(b*b))
    k = int(np.argmax(np.abs(vals)))
    return int(lags[k]), float(vals[k])


def desktop_record(path, dur):
    env = dict(os.environ, PIPEWIRE_REMOTE="/run/user/1000/pipewire-0")
    return subprocess.Popen(["timeout", str(dur+3), "pw-record",
        "--target", DESKTOP_SRC, path], env=env,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def dup_block_ratio(x, block=64):
    n = len(x)//block*block
    b = x[:n].reshape(-1, block)
    if len(b) < 2: return 0.0
    return float(np.mean(np.all(b[1:] == b[:-1], axis=1)))

def validate_wav(path, ch, rate):
    a = np.fromfile(path, dtype='<i4', offset=44).reshape(-1, ch).astype(float)/2**31
    peak = np.abs(a).max()
    return dict(rms_db=round(db(a),1), peak_db=round(20*np.log10(peak+1e-12),1),
                clipped=int(np.sum(np.abs(a) > 0.999)),
                dup_ratio=round(dup_block_ratio(a[len(a)//3:,0]),4))  # active segment only, skip pre-play silence


def one_capture(name, vol, dur, outdir, play=True, desktop=False, play_delay=1):
    # volume set + readback verify
    sh(f"volume {vol}")
    rb = sh("volume get").stdout.decode()
    assert f"= {vol}/" in rb, f"volume readback mismatch: {rb.strip()} want {vol}"
    desk = desktop_record(os.path.join(outdir, f"desktop-{name}.wav"), dur) if desktop else None
    play_cmd = (f"sleep {play_delay}; aplay -q -D hw:0,2 -f S16_LE -r 48000 -c 2 -t raw mat.raw & AP=$!; "
                if play else "AP=; ")
    cmd = (f"cd /tmp/aecs; "
      f"arecord -q -D hw:0,3 -r 16000 -c 4 -f S32_LE --period-size=2000 --buffer-size=8000 -d {dur} mic.wav 2>mic.err & MP=$!; "
      f"arecord -q -D hw:0,4 -r 48000 -c 2 -f S32_LE --period-size=6000 --buffer-size=24000 -d {dur} ref.wav 2>ref.err & RP=$!; "
      + play_cmd +
      f"wait $MP; mrc=$?; wait $RP; rrc=$?; [ -n \"$AP\" ] && kill $AP 2>/dev/null; "
      f"echo mic_rc=$mrc ref_rc=$rrc; cat mic.err ref.err")
    r = sh(cmd, timeout=dur+60)
    print(f"{name} vol={vol}:", r.stdout.decode().strip().replace("\n"," | "), flush=True)
    if desk: desk.wait(timeout=dur+10)
    vals = {}
    for kind, ch, exp in [("mic",4,dur*16000*16+44), ("ref",2,dur*48000*8+44)]:
        r = sh(f"cat /tmp/aecs/{kind}.wav", timeout=120)
        pth = os.path.join(outdir, f"{kind}-{name}.wav")
        open(pth,'wb').write(r.stdout)
        assert len(r.stdout)==exp, f"{pth} size {len(r.stdout)}!={exp}"
        vals[kind] = validate_wav(pth, ch, 0)
    sh("rm -f /tmp/aecs/mic.wav /tmp/aecs/ref.wav")
    if desktop:
        dp = os.path.join(outdir, f"desktop-{name}.wav")
        assert os.path.exists(dp) and os.path.getsize(dp) > 100000, f"desktop rec missing {dp}"
        a = np.fromfile(dp, dtype='<i2', offset=44).astype(float)/32768
        vals["desktop"] = dict(rms_db=round(db(a),1),
                               peak_db=round(20*np.log10(np.abs(a).max()+1e-12),1),
                               clipped=int(np.sum(np.abs(a)>0.999)))
    print(f"  validate {name}: {vals}", flush=True)
    # gates
    if play:
        assert vals["ref"]["rms_db"] > -60, "ref silent - playback failed"
        assert vals["ref"]["dup_ratio"] < 0.05, f"ref dup blocks {vals['ref']['dup_ratio']}"
    assert vals["mic"]["clipped"] == 0, "mic clipped"
    assert not desktop or vol > 220 or vals["desktop"]["clipped"] == 0, "desktop mic clipped"
    return vals

def capture(vols, dur, outdir, material, repeats=2):
    data = open(material,'rb').read()
    # material must be broadband: reject sine/tone (dominant-bin energy)
    a = np.frombuffer(data, dtype='<i2').astype(float)
    X = np.abs(np.fft.rfft(a*np.hanning(len(a))))**2
    dom = X.max()/X.sum()
    print(f"material dominant-bin energy ratio {dom:.4f}", flush=True)
    assert dom < 0.05, f"material is tonal (dom={dom:.3f}), not broadband"
    sha = hashlib.sha256(data).hexdigest()
    open(os.path.join(outdir,"material.sha256"),"w").write(f"{sha}  {material}\n")
    print(f"material {material} {len(data)}B sha256={sha}", flush=True)
    sh("mkdir -p /tmp/aecs"); sh("cat > /tmp/aecs/mat.raw", inp=data)
    sz = sh("stat -c %s /tmp/aecs/mat.raw").stdout.decode().strip()
    assert sz == str(len(data)), f"material transfer {sz}!={len(data)}"
    sh("ai-service stop; wake-service stop; mic-vad-service stop; sleep 1; audio-route")
    busy = sh("pidof wake-demo mic-vad xiaoya-ai").stdout.decode().strip()
    assert not busy, f"interference pids={busy}"
    # silence baseline first
    base = one_capture("silence", 170, 4, outdir, play=False)
    print(f"SILENCE BASELINE mic={base['mic']['rms_db']} ref={base['ref']['rms_db']}", flush=True)
    assert base["ref"]["rms_db"] < -70, "ref not silent in baseline"
    allvals = {}
    for vol in vols:
        for run in range(1, repeats+1):
            name = f"{vol}r{run}"
            for attempt in (1,2):
                try:
                    allvals[name] = one_capture(name, vol, dur, outdir)
                    break
                except AssertionError as e:
                    print(f"  INVALID {name} attempt{attempt}: {e}", flush=True)
                    if attempt == 2: raise
                    time.sleep(2)
            time.sleep(1)
        if repeats < 2: continue
        d = abs(allvals[f"{vol}r1"]["mic"]["rms_db"] - allvals[f"{vol}r2"]["mic"]["rms_db"])
        print(f"  consistency vol={vol} mic_diff={d:.1f}dB", flush=True)
        assert d < 3, f"repeat inconsistency vol={vol}"
    import json; json.dump(allvals, open(os.path.join(outdir,"validation.json"),"w"), indent=1)

def restore():
    r = sh("killall aplay arecord 2>/dev/null; volume 170; wake-service start; "
           "sleep 3; ai-service start; sleep 3; volume get; pidof wake-demo xiaoya-ai",
           timeout=60)
    print("RESTORE:", r.stdout.decode().strip().replace("\n"," | "), flush=True)

def analyze(name, vol, outdir, lib):
    mic4 = np.fromfile(os.path.join(outdir, f"mic-{name}.wav"),
                       dtype='<i4', offset=44).reshape(-1,4).astype(float)/2**31
    ref2 = np.fromfile(os.path.join(outdir, f"ref-{name}.wav"),
                       dtype='<i4', offset=44).reshape(-1,2).astype(float)/2**31
    dp = os.path.join(outdir, f"desktop-{name}.wav")
    desk = (np.fromfile(dp, dtype='<i2', offset=44).astype(float)/32768
            if os.path.exists(dp) else np.zeros(0))
    mic = np.mean([hp(mic4[:,i]) for i in range(4)], axis=0)
    ref48 = np.mean([hp(ref2[:,i]) for i in range(2)], axis=0)
    ref = np.convolve(ref48, REF_FIR, mode='same')[::3]
    n = min(len(mic), len(ref)); mic, ref = mic[:n], ref[:n]
    lag, corr = xcorr_lag(mic[2*16000:], ref[2*16000:])
    shift = lag - 160
    ref_al = np.zeros_like(ref)
    if shift >= 0: ref_al[shift:] = ref[:n-shift]
    else: ref_al[:shift] = ref[-shift:]
    seg = slice(n-3*16000, n) if n <= 7*16000 else slice(min(6*16000, n//2), n-16000)  # short cap: last 3s steady
    dseg = desk[min(6*48000,len(desk)//2):len(desk)-48000] if len(desk) > 4*48000 else desk
    rows = []
    base = dict(vol=vol, run=name, mic_db=round(db(mic[seg]),1),
                ref_db=round(db(ref[seg]),1), desktop_db=round(db(dseg),1) if len(dseg) else "",
                lag=lag, corr=round(corr,3))
    variants = []
    for tail in (64,100,200):
        variants.append((f"tail{tail}", dict(tail_ms=tail, preprocess=False), 1.0))
        variants.append((f"tail{tail}+pre", dict(tail_ms=tail, preprocess=True), 1.0))
    scale = 10**((vol-170)*0.5/20)
    variants.append(("tail100+pre+volscale", dict(tail_ms=100, preprocess=True), scale))
    variants.append(("tail200+pre+volscale", dict(tail_ms=200, preprocess=True), scale))
    for vname, kw, sc in variants:
        clean = speex_run(lib, mic, np.clip(ref_al*sc,-1,1), **kw)
        rows.append({**base, "variant":vname, "ref_scale_db":round(20*np.log10(sc),1),
                     "clean_db":round(db(clean[seg]),1),
                     "erle_db":round(db(mic[seg])-db(clean[seg]),2)})
        print(rows[-1], flush=True)
    return rows

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vols", default="120,140,160,180,200,210,220")
    ap.add_argument("--dur", type=int, default=16)
    ap.add_argument("--material", default=os.path.join(ROOT,"tools/aec-sweep/material-broadband48.raw"))
    ap.add_argument("--skip-capture", action="store_true")
    ap.add_argument("--repeats", type=int, default=2)
    ap.add_argument("--outdir", default=None)
    a = ap.parse_args()
    vols = [int(v) for v in a.vols.split(",")]
    outdir = a.outdir or os.path.join(ROOT, "tools/aec-sweep",
                                      "out-"+time.strftime("%Y%m%d-%H%M%S"))
    os.makedirs(outdir, exist_ok=True)
    lib = load_speex()
    try:
        if not a.skip_capture:
            capture(vols, a.dur, outdir, a.material, repeats=a.repeats)
    finally:
        if not a.skip_capture:
            restore()
    rows = []
    for vol in vols:
        for run in range(1, a.repeats+1):
            rows += analyze(f"{vol}r{run}", vol, outdir, lib)
    csvp = os.path.join(outdir, "curve.csv")
    with open(csvp,"w",newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader(); w.writerows(rows)
    print("CSV", csvp)

if __name__ == "__main__":
    main()
