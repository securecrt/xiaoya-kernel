#!/usr/bin/env python3
"""Offline AEC analysis for Xiaoya (pure numpy, no scipy).

Data (host /tmp, recorded 2026-12-11):
  aec-dump-{170,120}.raw : xiaoya-frontend --aec-dump, interleaved s16le 3ch
      raw/ref/clean @16k. raw = 4-mic mean after per-ch HP (a=0.98),
      ref = stereo mean, per-ch HP a=0.98 @48k, 63-tap FIR decimate 3:1,
      clean = SpeexDSP echo+preprocess output (bypass copy when ref silent).
      (Format read from rootfs/xiaoya-frontend/xiaoya-frontend.c dump code, read-only.)
  mic4.wav  : arecord hw:0,3 4ch S32_LE 16k, 20 s
  ref48.wav : arecord hw:0,4 loopback 2ch S32_LE 48k, 20 s (same playback)

Lag convention: lag L means mic[t] ~= ref[t-L].  arecord L~-849 (file start
offsets are arbitrary), dump170 L~+752/+1008 (daemon sample-count pairing).

All ERLE numbers are echo-only (no near-end speech in the data) and, unless
labelled in-sample, cross-validated train/test on disjoint chunks.
"""
import json, math, os, sys, wave
import numpy as np

FS = 16000
BANDS = [(0,100),(100,250),(250,500),(500,1000),(1000,2000),(2000,4000),
         (4000,6000),(6000,8000)]
# exact 63-tap decimation FIR from xiaoya-frontend.c (read-only reference)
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
R = {}          # results dict -> results.json
def log(*a): print(*a, flush=True)
def db(x): return 20*np.log10(np.sqrt(np.mean(np.asarray(x,float)**2))+1e-12)
def pdb(p): return 10*np.log10(p+1e-30)

def read_wav(p):
    w = wave.open(p)
    a = np.frombuffer(w.readframes(w.getnframes()), dtype="<i4")
    return a.reshape(-1, w.getnchannels()).astype(float)/2147483648.0, w.getframerate()

def read_dump(p):
    a = np.fromfile(p, dtype="<i2"); a = a[:len(a)//3*3]
    return a.reshape(-1,3).astype(float)/32768.0

def hp_iir(x, a=0.98):
    """xiaoya-frontend per-channel HP: y = x - x_prev + a*y_prev (exact replica)."""
    y = np.empty_like(x); xp = yp = 0.0
    for i, v in enumerate(x):
        yp = v - xp + a*yp; xp = v; y[i] = yp
    return y

def fftconv(x, h):
    n = 1 << int(np.ceil(np.log2(len(x)+len(h))))
    return np.fft.irfft(np.fft.rfft(x,n)*np.fft.rfft(h,n), n)[:len(x)+len(h)-1]

def shift(x, s):
    """y[t] = x[t-s] (zero padded)."""
    y = np.zeros_like(x)
    if s >= 0: y[s:] = x[:len(x)-s]
    else: y[:s] = x[-s:]
    return y

def xcorr_peak(a, b, maxlag=4000, phat=False):
    """peak of sum_t a[t+k] b[t]; k=lag with a[t] ~= b[t-k]."""
    a = a-a.mean(); b = b-b.mean()
    n = 1 << int(np.ceil(np.log2(len(a)+len(b))))
    C = np.fft.rfft(a,n)*np.conj(np.fft.rfft(b,n))
    if phat: C = C/(np.abs(C)+1e-12)
    c = np.fft.irfft(C, n)
    lags = np.concatenate([np.arange(maxlag+1), np.arange(-maxlag,0)])
    vals = np.concatenate([c[:maxlag+1], c[-maxlag:]])
    if not phat: vals = vals/np.sqrt(np.sum(a*a)*np.sum(b*b))
    k = int(np.argmax(np.abs(vals)))
    return int(lags[k]), float(vals[k])

def welch(x, y=None, N=1024):
    win = np.hanning(N); Sxx = Syy = Sxy = 0; cnt = 0
    m = min(len(x), len(y)) if y is not None else len(x)
    for s in range(0, m-N+1, N//2):
        X = np.fft.rfft(x[s:s+N]*win); Sxx = Sxx+np.abs(X)**2
        if y is not None:
            Y = np.fft.rfft(y[s:s+N]*win)
            Syy = Syy+np.abs(Y)**2; Sxy = Sxy+X*np.conj(Y)
        cnt += 1
    return Sxx/cnt, (Syy/cnt if y is not None else None), \
           (Sxy/cnt if y is not None else None), np.fft.rfftfreq(N, 1/FS)

def band_vals(f, v):
    return {f"{lo}-{hi}": float(np.mean(v[(f>=lo)&(f<hi)])) for lo,hi in BANDS}

def coherence_report(name, mic, ref_aligned, N=1024):
    Sxx, Syy, Sxy, f = welch(mic, ref_aligned, N)
    coh = np.abs(Sxy)**2/(Sxx*Syy+1e-30)
    w = float(np.sum(coh*Sxx)/np.sum(Sxx))
    out = {"coh_psd_weighted": w, "implied_linear_erle_db": float(-10*np.log10(1-w)),
           "bands": band_vals(f, coh)}
    log(f"  {name:28s} coh_w={w:.3f} impliedERLE={out['implied_linear_erle_db']:.1f}dB bands=" +
        " ".join(f"{lo//1000 if lo>=1000 else lo}{'k' if lo>=1000 else ''}:{out['bands'][f'{lo}-{hi}']:.2f}"
                 for lo,hi in BANDS))
    return out

# ---------- Wiener FIR (multi-basis, correlation/Gram method) ----------
def _corr(a, b, maxd):
    """c[d] = sum_t a[t+d] b[t] for d in [-maxd, maxd]."""
    n = 1 << int(np.ceil(np.log2(len(a)+len(b))))
    c = np.fft.irfft(np.fft.rfft(a,n)*np.conj(np.fft.rfft(b,n)), n)
    return np.concatenate([c[-maxd:], c[:maxd+1]])   # index d+maxd

def wiener_fit(bases_chunks, y_chunks, L, pre=64, reg=1e-4):
    """bases_chunks: list over chunks of list of aligned basis arrays.
    Model y[t] = sum_i sum_k h_i[k] * basis_i[t+pre-k]."""
    M = len(bases_chunks[0]); G = np.zeros((M*L, M*L)); rhs = np.zeros(M*L)
    for bases, y in zip(bases_chunks, y_chunks):
        bs = [shift(b, -pre) for b in bases]         # bs[t]=basis[t+pre]
        for i in range(M):
            cy = _corr(y, bs[i], L)                  # rhs_i[k]=c[k]
            rhs[i*L:(i+1)*L] += cy[L:L+L]
            for j in range(M):
                cij = _corr(bs[i], bs[j], L-1)       # G[k,l]=c[l-k]
                idx = np.arange(L)
                G[i*L:(i+1)*L, j*L:(j+1)*L] += cij[(idx[None,:]-idx[:,None])+(L-1)]
    G.flat[::M*L+1] += reg*np.trace(G)/(M*L)
    return np.linalg.solve(G, rhs).reshape(M, L)

def wiener_apply(h, bases, pre=64):
    est = np.zeros(len(bases[0]))
    for hi, b in zip(h, bases):
        est += fftconv(shift(b, -pre), hi)[:len(b)]
    return est

def erle_of(y, est, chunks_idx, L):
    """pooled ERLE over (start,end) chunks, skipping first L of each."""
    py = pe = 0.0
    for s, e in chunks_idx:
        yy = y[s+L:e]; rr = yy - est[s+L:e]
        py += np.sum(yy*yy); pe += np.sum(rr*rr)
    return float(10*np.log10(py/pe)), float(pdb(py)), float(pdb(pe))

def wiener_cv(mic, bases, chunks, L, pre=64, reg=1e-4):
    """2-fold CV: chunks split in half by list order (chunks are disjoint
    time ranges); returns pooled ERLE."""
    half = max(1, len(chunks)//2)
    folds = [(chunks[:half], chunks[half:]), (chunks[half:], chunks[:half])]
    py = pe = 0.0
    for tr, te in folds:
        h = wiener_fit([[b[s:e] for b in bases] for s,e in tr],
                       [mic[s:e] for s,e in tr], L, pre, reg)
        est = wiener_apply(h, bases, pre)
        for s,e in te:
            yy = mic[s+L:e]; rr = yy-est[s+L:e]
            py += np.sum(yy*yy); pe += np.sum(rr*rr)
    return float(10*np.log10(py/pe))

# ---------- STFT helpers ----------
def stft(x, N=1024, hop=256):
    win = np.hanning(N)
    frames = [np.fft.rfft(x[s:s+N]*win) for s in range(0, len(x)-N+1, hop)]
    return np.array(frames), win   # (T, F)

def istft(X, win, hop=256, length=None):
    N = (X.shape[1]-1)*2; y = np.zeros((X.shape[0]-1)*hop+N); wsum = np.zeros_like(y)
    for t in range(X.shape[0]):
        y[t*hop:t*hop+N] += np.fft.irfft(X[t], N)*win
        wsum[t*hop:t*hop+N] += win**2
    y[wsum > 1e-8] /= wsum[wsum > 1e-8]
    return y[:length] if length else y

def main():
    ap = sys.argv[1] if len(sys.argv) > 1 else "/tmp"
    dump170 = read_dump(f"{ap}/aec-dump-170.raw")
    dump120 = read_dump(f"{ap}/aec-dump-120.raw")
    mic4, _ = read_wav(f"{ap}/mic4.wav")
    ref48, _ = read_wav(f"{ap}/ref48.wav")

    # replicate xiaoya-frontend frontend on arecord data
    mics = np.stack([hp_iir(mic4[:,i]) for i in range(4)], 1)
    ref48_hp = np.stack([hp_iir(ref48[:,0]), hp_iir(ref48[:,1])], 1)
    ref_mono48 = ref48_hp.mean(1)
    ref16 = fftconv(ref_mono48, REF_FIR)[31:31+len(ref_mono48)][::3][:len(mics)]
    # note: xiaoya-frontend FIR is causal (group delay 31@48k); fftconv slice above
    # centres it. Keep a causal variant too for the decimation study.
    ref16_causal = fftconv(ref_mono48, REF_FIR)[:len(ref_mono48)][::3][:len(mics)]

    log("=== 1. levels / clipping / stationarity ===")
    R["levels"] = {}
    for name, x in [("dump170 raw",dump170[:,0]),("dump170 ref",dump170[:,1]),
                    ("dump170 clean",dump170[:,2]),("dump120 raw",dump120[:,0]),
                    ("dump120 ref",dump120[:,1])] + \
                   [(f"mic{i}",mics[:,i]) for i in range(4)] + \
                   [("mic avg",mics.mean(1)),("ref16",ref16),
                    ("ref48 L",ref48[:,0]),("ref48 R",ref48[:,1]),
                    ("ref48 (L-R)/2",(ref48[:,0]-ref48[:,1])/2)]:
        R["levels"][name] = {"rms_dbfs": float(db(x)),
            "peak_dbfs": float(20*np.log10(np.max(np.abs(x))+1e-12)),
            "clip_frac": float(np.mean(np.abs(x) > 0.999)),
            "kurtosis": float(np.mean(x**4)/np.mean(x*x)**2)}
        v = R["levels"][name]
        log(f"  {name:16s} rms={v['rms_dbfs']:6.1f} peak={v['peak_dbfs']:6.1f} "
            f"clip={v['clip_frac']:.1e} kurt={v['kurtosis']:.2f}")
    # active-frame medians (20 ms frames, ref > -40 dBFS)
    for vol, d in [(170,dump170),(120,dump120)]:
        fr = d[:len(d)//320*320].reshape(-1,320,3)
        frms = np.sqrt(np.mean(fr**2,axis=1)); act = frms[:,1] > 10**(-40/20)
        med = {n: float(np.median(20*np.log10(frms[act,i]+1e-12)))
               for i,n in enumerate(["raw","ref","clean"])}
        med_in = {n: float(np.median(20*np.log10(frms[~act,i]+1e-12)))
                  for i,n in enumerate(["raw","ref","clean"])}
        R[f"dump{vol}_frame_median"] = {"active":med,"inactive":med_in,
                                        "active_frames":int(act.sum())}
        log(f"  dump{vol} frameRMS median active={med} inactive={med_in}")
    # ref stationarity: 20ms frame RMS spread while active
    fr = ref16[:len(ref16)//320*320].reshape(-1,320)
    frms = 20*np.log10(np.sqrt(np.mean(fr**2,axis=1))+1e-12)
    act = frms > -40
    R["ref_stationarity"] = {"frame_rms_pct": np.percentile(frms[act],[5,50,95]).tolist(),
                             "frame_rms_std_db": float(np.std(frms[act]))}
    log(f"  ref16 active frame RMS pct5/50/95={np.percentile(frms[act],[5,50,95]).round(2)} "
        f"std={np.std(frms[act]):.2f}dB")
    Sxx,_,_,f = welch(ref16[48000:272000])
    R["ref_psd_bands_rel_db"] = {f"{lo}-{hi}": float(10*np.log10(
        np.sum(Sxx[(f>=lo)&(f<hi)])/np.sum(Sxx))) for lo,hi in BANDS}
    log("  ref PSD band rel dB:", {k:round(v,1) for k,v in R["ref_psd_bands_rel_db"].items()})

    log("=== 2. delay (lag: mic[t] ~= ref[t-lag]) ===")
    R["lag"] = {}
    seg = slice(48000, 272000)          # arecord active 3-17 s
    for i in range(4):
        R["lag"][f"arecord mic{i}"] = xcorr_peak(mics[seg,i], ref16[seg])
        log(f"  arecord mic{i} lag/corr={R['lag'][f'arecord mic{i}']}")
    R["lag"]["arecord avg"] = xcorr_peak(mics[seg].mean(1), ref16[seg])
    log(f"  arecord avg lag/corr={R['lag']['arecord avg']}")
    for s in range(2,18,2):
        sl = slice(s*FS,(s+2)*FS)
        log(f"  arecord avg sec{s}-{s+2} lag/corr={xcorr_peak(mics[sl].mean(1),ref16[sl])}")
    for vol,d in [(170,dump170),(120,dump120)]:
        R["lag"][f"dump{vol}"] = xcorr_peak(d[40000:200000,0], d[40000:200000,1])
        log(f"  dump{vol} raw/ref lag/corr={R['lag'][f'dump{vol}']}")
        for s in range(2,13,2):
            sl = slice(s*FS,(s+2)*FS)
            log(f"    dump{vol} sec{s}-{s+2} {xcorr_peak(d[sl,0],d[sl,1])}")
    lag_are = R["lag"]["arecord avg"][0]
    ref_al = shift(ref16, lag_are)      # ref_al[t] = ref16[t-lag]

    log("=== 3. dump ref integrity (exact repeats) ===")
    R["dump_integrity"] = {}
    for vol,d in [(170,dump170),(120,dump120)]:
        for i,n in enumerate(["raw","ref","clean"]):
            x = np.round(d[:,i]*32768).astype(int)
            eq = {lag: float(np.mean(x[40000+lag:200000]==x[40000:200000-lag]))
                  for lag in (1,64,128,256,320,512)}
            R["dump_integrity"][f"dump{vol} {n}"] = eq
            log(f"  dump{vol} {n:5s} exact-equal frac " +
                " ".join(f"lag{k}={v:.3f}" for k,v in eq.items()))
    x = np.round(ref48[144000:816000,0]*2147483648).astype(np.int64)
    log(f"  arecord ref48 exact-equal lag768={np.mean(x[768:]==x[:-768]):.3f} "
        f"lag192={np.mean(x[192:]==x[:-192]):.3f}")

    log("=== 4. coherence (delay-aligned, N=1024) ===")
    R["coherence"] = {}
    for i in range(4):
        R["coherence"][f"mic{i}"] = coherence_report(f"arecord mic{i}", mics[seg,i], ref_al[seg])
    R["coherence"]["avg"] = coherence_report("arecord avg(4mic)", mics[seg].mean(1), ref_al[seg])
    # delay-and-sum: integer-align mics to mic0 by inter-mic xcorr
    shifts = []
    for i in range(4):
        lg,_ = xcorr_peak(mics[seg,i], mics[seg,0], maxlag=16); shifts.append(lg)
    mics_al = np.stack([shift(mics[:,i], -shifts[i]) for i in range(4)],1)
    log(f"  inter-mic lags vs mic0: {shifts}")
    R["intermic_lags"] = shifts
    R["coherence"]["avg_aligned"] = coherence_report("arecord avg aligned",
                                                     mics_al[seg].mean(1), ref_al[seg])
    # unaligned coherence (what a naive Welch on paired streams gives)
    R["coherence"]["avg_unaligned"] = coherence_report("arecord avg UNaligned",
                                                       mics[seg].mean(1), ref16[seg])
    for vol,d,lag in [(170,dump170,752),(170,dump170,1008),(120,dump120,756)]:
        R["coherence"][f"dump{vol} lag{lag}"] = coherence_report(
            f"dump{vol} raw lag{lag}", d[40000:200000,0],
            shift(d[:,1],lag)[40000:200000])
    # inter-mic coherence + transfer vs mic0, mix cancellation per band
    R["intermic"] = {}; R["mix_cancellation_db"] = {}
    S_avg,_,_,f = welch(mics[seg].mean(1))
    S_mics = [welch(mics[seg,i])[0] for i in range(4)]
    for lo,hi in BANDS:
        m = (f>=lo)&(f<hi)
        # avg PSD vs mean single-mic PSD: 0dB = fully coherent sum,
        # -6dB = fully uncorrelated (avg of 4), <0 beyond = cancellation
        R["mix_cancellation_db"][f"{lo}-{hi}"] = float(10*np.log10(
            np.sum(S_avg[m])/np.mean([np.sum(s[m]) for s in S_mics])))
    log("  mix PSD vs mean mic PSD dB/band:",
        {k:round(v,1) for k,v in R["mix_cancellation_db"].items()})
    for i in range(1,4):
        Sxx,Syy,Sxy,f = welch(mics[seg,i], mics[seg,0])
        coh = np.abs(Sxy)**2/(Sxx*Syy+1e-30)
        gain = {}; phase = {}
        for lo,hi in BANDS:
            m = (f>=lo)&(f<hi); H = np.sum(Sxy[m])/np.sum(Syy[m])
            gain[f"{lo}-{hi}"] = float(20*np.log10(abs(H)))
            phase[f"{lo}-{hi}"] = float(np.degrees(np.angle(H)))
        R["intermic"][f"mic{i}_vs_mic0"] = {"coh_bands":band_vals(f,coh),
                                            "gain_db":gain,"phase_deg":phase}
        log(f"  mic{i} vs mic0 coh=" + " ".join(f"{v:.2f}" for v in band_vals(f,coh).values()) +
            " gain_dB=" + " ".join(f"{v:.1f}" for v in gain.values()) +
            " phase=" + " ".join(f"{v:.0f}" for v in phase.values()))

    log("=== 5. Wiener FIR ERLE (cross-validated) ===")
    # arecord chunks: exclude sec0-3 onset, 12.8-13.5 transient, >17 tail
    chunks = [(3*FS,6*FS),(6*FS,9*FS),(9*FS,12*FS),(13.5*FS,17*FS)]
    chunks = [(int(a),int(b)) for a,b in chunks]
    R["wiener"] = {}
    for name, mic in [(f"mic{i}",mics[:,i]) for i in range(4)] + \
                     [("avg",mics.mean(1)),("avg_aligned",mics_al.mean(1))]:
        for L in (128,512,1024,2048):
            e = wiener_cv(mic, [ref_al], chunks, L)
            R["wiener"][f"arecord {name} L{L}"] = e
            log(f"  arecord {name:12s} L={L:5d} ERLE_cv={e:.2f}dB")
    # dump170/120 Wiener (daemon pairing, lag as measured)
    dchunks = [(int(2.5*FS),int(5*FS)),(5*FS,int(7.5*FS)),
               (int(7.5*FS),10*FS),(10*FS,int(12.5*FS))]
    for vol,d in [(170,dump170),(120,dump120)]:
        for lag in ([752,1008] if vol==170 else [756]):
            ral = shift(d[:,1], lag)
            for L in (512,2048):
                e = wiener_cv(d[:,0], [ral], dchunks, L)
                R["wiener"][f"dump{vol} lag{lag} L{L}"] = e
                log(f"  dump{vol} lag{lag} L={L} ERLE_cv={e:.2f}dB")
    # Speex clean ERLE on dump active chunks
    for vol,d in [(170,dump170),(120,dump120)]:
        py = pe = 0.0
        for s,e in dchunks:
            py += np.sum(d[s:e,0]**2); pe += np.sum(d[s:e,2]**2)
        R["wiener"][f"dump{vol} speex_clean"] = float(10*np.log10(py/pe))
        log(f"  dump{vol} Speex clean ERLE(active chunks)={10*np.log10(py/pe):.2f}dB")

    log("=== 6. adaptive partitioned-block FDAF (causal, 16ms blocks) ===")
    R["fdaf"] = {}
    def fdaf(mic, ref_aligned, L=1024, mu=0.1, B=256, pre=64,
             span=(3*FS,17*FS), reg=0.1):
        P = L//B; N = 2*B; x = shift(ref_aligned, -pre)
        W = np.zeros((P,N//2+1),complex)
        Xhist = [np.zeros(N//2+1,complex) for _ in range(P)]
        power = np.ones(N//2+1)*1e-4; prev = np.zeros(B); errs=[]; ys=[]
        for s in range(span[0], span[1]-B, B):
            cur = x[s:s+B]
            X = np.fft.rfft(np.concatenate([prev,cur])); prev = cur
            Xhist = [X]+Xhist[:-1]
            y = np.fft.irfft(np.sum(W*np.stack(Xhist),0), N)[B:]
            d = mic[s:s+B]; e = d-y; errs.append(e); ys.append(d)
            power = 0.9*power + 0.1*np.abs(X)**2
            E = np.fft.rfft(np.concatenate([np.zeros(B),e]))
            denom = P*(power + reg*np.max(power))
            for p in range(P):
                g = np.fft.irfft(np.conj(Xhist[p])*E, N); g[B:] = 0
                W[p] += mu*np.fft.rfft(g)/denom
        e = np.concatenate(errs); y = np.concatenate(ys); h = len(y)//2
        return float(10*np.log10(np.sum(y[h:]**2)/np.sum(e[h:]**2))), \
               float(10*np.log10(np.sum(y**2)/np.sum(e**2)))
    for name, mic in [("mic0",mics[:,0]),("avg",mics.mean(1))]:
        for L in (512,1024,2048):
            for mu in (0.05,0.1,0.3):
                e2,eall = fdaf(mic, ref_al, L=L, mu=mu)
                R["fdaf"][f"{name} L{L} mu{mu}"] = {"erle_2ndhalf":e2,"erle_all":eall}
                log(f"  FDAF {name} L={L} mu={mu} ERLE 2ndhalf={e2:.2f} all={eall:.2f}")
    # unregularised per-bin normalisation diverges (near-zero ref PSD bins)
    e2,_ = fdaf(mics[:,0], ref_al, L=1024, mu=0.1, reg=0.0)
    R["fdaf"]["mic0 L1024 mu0.1 reg0"] = e2
    log(f"  FDAF mic0 L=1024 mu=0.1 reg=0 ERLE 2ndhalf={e2:.2f} (diverges)")

    log("=== 7. freq-domain Wiener (STFT 1024/256, multi-frame) ===")
    R["stft_wiener"] = {}
    def stft_wiener(mic, ref_aligned, K=1, span=(3*FS,17*FS)):
        s0,s1 = span
        Y,_ = stft(mic[s0:s1]); X,win = stft(ref_aligned[s0:s1])
        T,F = Y.shape; split = T//2
        def solve_apply(tr, te):
            # design: X[t-k] k=0..K-1 predicts Y[t]
            def design(idxs):
                return np.stack([X[np.maximum(idxs-k,0)] for k in range(K)],1) # T,K,F
            D = design(tr); A = np.einsum('tkf,tjf->fkj', D.conj(), D)
            b = np.einsum('tkf,tf->fk', D.conj(), Y[tr])
            A.flat[::F*K*K+K+1] += 1e-4*np.trace(A,axis1=1,axis2=2).mean()
            h = np.linalg.solve(A, b[:,:,None])[:,:,0]     # F,K
            Dte = design(te)
            return np.einsum('tkf,fk->tf', Dte, h)
        est = np.zeros_like(Y)
        est[split:] = solve_apply(np.arange(K,split), np.arange(split,T))
        est[:split] = solve_apply(np.arange(split+K,T), np.arange(0,split))
        resid = istft(Y-est, win, length=s1-s0); y = mic[s0:s1]
        m = slice(4096,-4096)
        return float(10*np.log10(np.sum(y[m]**2)/np.sum(resid[m]**2)))
    for name, mic in [("mic0",mics[:,0]),("avg",mics.mean(1))]:
        for K in (1,2,4,8):
            e = stft_wiener(mic, ref_al, K=K)
            R["stft_wiener"][f"{name} K{K}"] = e
            log(f"  STFT-Wiener {name} K={K} ERLE_cv={e:.2f}dB")

    log("=== 8. beamforming / mic selection (per-bin, train->test) ===")
    R["beam"] = {}
    def beam_eval():
        s0,s1 = 3*FS,17*FS
        Xs = [stft(mics_al[s0:s1,i])[0] for i in range(4)]
        _,win = stft(mics_al[s0:s1,0])
        X = np.stack(Xs,2)                    # T,F,4
        T,F,_ = X.shape; split = T//2
        avg_y = mics[s0:s1].mean(1)
        out = {}
        for tr,te,tag in [(slice(0,split),slice(split,T),'a'),
                          (slice(split,T),slice(0,split),'b')]:
            Rcov = np.einsum('tfi,tfj->fij', X[tr].conj(), X[tr])/ (split)
            Rcov += (1e-2*np.trace(Rcov,axis1=1,axis2=2)/4)[:,None,None]*np.eye(4)[None]
            one = np.ones(4)
            Ri1 = np.linalg.solve(Rcov, np.broadcast_to(one,(F,4))[:,:,None])[:,:,0]
            w = Ri1/np.sum(Ri1*one,axis=1,keepdims=True)   # MVDR w^H 1=1
            Yb = np.einsum('tfi,fi->tf', X[te], w.conj())
            yb = istft(Yb, win)
            ya = avg_y[te.start*256:te.start*256+len(yb)] if tag=='a' else avg_y[:len(yb)]
            m = slice(4096,-4096)
            out.setdefault('mvdr_echo_reduction_db',[]).append(
                float(10*np.log10(np.sum(ya[m]**2)/np.sum(yb[m]**2))))
            # per-bin best-mic selection by train coherence with ref
            Xr,_ = stft(ref_al[s0:s1])
            coh = []
            for i in range(4):
                Sxy = np.sum(X[tr,:,i]*np.conj(Xr[tr]),0)
                coh.append(np.abs(Sxy)**2/(np.sum(np.abs(X[tr,:,i])**2,0)*
                                           np.sum(np.abs(Xr[tr])**2,0)+1e-30))
            best = np.argmax(np.stack(coh,1),1)
            Ys = np.take_along_axis(X[te],best[None,:,None],2)[:,:,0]
            ys = istft(Ys, win)
            out.setdefault('bestmic_perbin_echo_reduction_db',[]).append(
                float(10*np.log10(np.sum(ya[m]**2)/np.sum(ys[m]**2))))
        return {k: float(np.mean(v)) for k,v in out.items()}
    R["beam"] = beam_eval()
    log(f"  MVDR(steer=1) echo reduction vs avg: {R['beam']['mvdr_echo_reduction_db']:.2f}dB; "
        f"per-bin best-mic: {R['beam']['bestmic_perbin_echo_reduction_db']:.2f}dB "
        f"(echo-only; near-end distortion not measurable)")

    log("=== 9. nonlinear basis (Hammerstein memory polynomial) ===")
    R["nonlinear"] = {}
    x = ref_al; xr = np.sqrt(np.mean(x[seg]**2))
    basesets = {
        "linear": [x],
        "x + x|x|": [x, x*np.abs(x)/xr],
        "x + x^3": [x, x**3/xr**2],
        "x + tanh(3x/xr)": [x, np.tanh(3*x/xr)*xr],
        "x + clip(2xr)": [x, np.clip(x,-2*xr,2*xr)],
        "poly x,x|x|,x^3": [x, x*np.abs(x)/xr, x**3/xr**2],
        "x + |x| (rect)": [x, np.abs(x)],
    }
    for name, mic in [("mic0",mics[:,0]),("avg",mics.mean(1))]:
        for bn, bases in basesets.items():
            e = wiener_cv(mic, bases, chunks, 512)
            R["nonlinear"][f"{name} {bn}"] = e
            log(f"  {name} {bn:22s} L512/basis ERLE_cv={e:.2f}dB")
    # residual after linear Wiener: envelope correlation / spectrum
    h = wiener_fit([[ref_al[s:e]] for s,e in chunks[:2]],
                   [mics[s:e,0] for s,e in chunks[:2]], 1024)
    est = wiener_apply(h, [ref_al]); resid = mics[:,0]-est
    te = slice(chunks[2][0]+1024, chunks[3][1])
    env = np.convolve(np.abs(ref_al), np.ones(320)/320, mode='same')
    renv = np.convolve(np.abs(resid), np.ones(320)/320, mode='same')
    R["residual"] = {"env_corr": float(np.corrcoef(env[te],renv[te])[0,1]),
                     "kurtosis": float(np.mean(resid[te]**4)/np.mean(resid[te]**2)**2),
                     "rms_dbfs": float(db(resid[te]))}
    log(f"  mic0 residual rms={db(resid[te]):.1f}dBFS env_corr={R['residual']['env_corr']:.3f} "
        f"kurt={R['residual']['kurtosis']:.2f}")
    Sxx,_,_,f = welch(mics[te,0]); Srr,_,_,_ = welch(resid[te])
    R["residual"]["band_erle_db"] = {f"{lo}-{hi}": float(10*np.log10(
        np.sum(Sxx[(f>=lo)&(f<hi)])/np.sum(Srr[(f>=lo)&(f<hi)]))) for lo,hi in BANDS}
    log("  mic0 Wiener band ERLE dB:",
        {k:round(v,1) for k,v in R["residual"]["band_erle_db"].items()})
    # amplitude dependence: 20ms frames, mic/ref band energy vs ref level
    fr_r = ref_al[seg][:len(ref_al[seg])//320*320].reshape(-1,320)
    fr_m = mics[seg,0][:len(mics[seg,0])//320*320].reshape(-1,320)
    lr = 20*np.log10(np.sqrt(np.mean(fr_r**2,1))+1e-12)
    lm = 20*np.log10(np.sqrt(np.mean(fr_m**2,1))+1e-12)
    keep = lr > -40; lr, lm = lr[keep], lm[keep]
    qs = np.percentile(lr,[0,25,50,75,100])
    R["level_dependence"] = {"ref_frame_rms_quartiles": qs.tolist(),
        "mic_minus_ref_by_quartile": [
            float(np.median((lm-lr)[(lr>=qs[i])&(lr<=qs[i+1])])) for i in range(4)]}
    log(f"  ref frame RMS quartiles={qs.round(2)} mic-ref median by quartile="
        f"{np.round(R['level_dependence']['mic_minus_ref_by_quartile'],2)}")

    log("=== 10. reference preprocessing ===")
    R["ref_preproc"] = {}
    def freq_filter(x, kind, fc):
        X = np.fft.rfft(x); f = np.fft.rfftfreq(len(x),1/FS)
        if kind=='hp': g = 1/np.sqrt(1+(fc/np.maximum(f,1))**4)
        else: g = 1/np.sqrt(1+(f/fc)**4)
        g[0] = 0 if kind=='hp' else g[0]
        return np.fft.irfft(X*g, len(x))
    variants = {
        "baseline": ref_al,
        "gain +12dB": ref_al*4, "gain -12dB": ref_al/4,
        "gain+24dB then s16 quant": np.round(np.clip(ref_al*16,-1,1)*32768)/32768/16,
        "s16 quant": np.round(ref_al*32768)/32768,
        "hard clip 0.15": np.clip(ref_al,-0.15,0.15),
        "hard clip 0.10": np.clip(ref_al,-0.10,0.10),
        "hard clip 0.05": np.clip(ref_al,-0.05,0.05),
        "tanh soft (k=8)": np.tanh(8*ref_al)/8,
        "HP100 ref-only": freq_filter(ref_al,'hp',100),
        "HP300 ref-only": freq_filter(ref_al,'hp',300),
        "HP1000 ref-only": freq_filter(ref_al,'hp',1000),
        "LP4000 ref-only": freq_filter(ref_al,'lp',4000),
        "LP2000 ref-only": freq_filter(ref_al,'lp',2000),
    }
    for vn, v in variants.items():
        e = wiener_cv(mics[:,0], [v], chunks, 1024)
        R["ref_preproc"][vn] = e
        log(f"  mic0 ref[{vn:26s}] Wiener L1024 ERLE_cv={e:.2f}dB")
    for fc in (100,300):
        e = wiener_cv(freq_filter(mics[:,0],'hp',fc),
                      [freq_filter(ref_al,'hp',fc)], chunks, 1024)
        R["ref_preproc"][f"HP{fc} both"] = e
        log(f"  mic0 HP{fc} both sides ERLE_cv={e:.2f}dB (ERLE vs HP'd mic)")

    log("=== 11. ref48k decimation variants / alignment ===")
    R["decimation"] = {}
    def decim_variant(kind, phase=0):
        if kind=='wake-fir-causal':
            y = fftconv(ref_mono48, REF_FIR)[:len(ref_mono48)]
        elif kind=='wake-fir-centred':
            y = fftconv(ref_mono48, REF_FIR)[31:31+len(ref_mono48)]
        elif kind=='naive':
            y = ref_mono48.copy()
        elif kind=='boxcar3':
            y = np.convolve(ref_mono48, np.ones(3)/3, mode='same')
        elif kind=='ideal-lp8k':
            X = np.fft.rfft(ref_mono48); f = np.fft.rfftfreq(len(ref_mono48),1/48000)
            X[f>7600] = 0; y = np.fft.irfft(X, len(ref_mono48))
        elif kind=='no-hp-wake-fir':
            y = fftconv(ref48.mean(1), REF_FIR)[31:31+len(ref_mono48)]
        elif kind=='L-only':
            y = fftconv(ref48_hp[:,0], REF_FIR)[31:31+len(ref_mono48)]
        elif kind=='R-only':
            y = fftconv(ref48_hp[:,1], REF_FIR)[31:31+len(ref_mono48)]
        return y[phase::3][:len(mics)]
    for kind in ('wake-fir-causal','wake-fir-centred','naive','boxcar3',
                 'ideal-lp8k','no-hp-wake-fir','L-only','R-only'):
        for phase in ((0,1,2) if kind in ('wake-fir-centred','naive') else (0,)):
            v = decim_variant(kind, phase)
            lg,corr = xcorr_peak(mics[seg,0], v[seg])
            e = wiener_cv(mics[:,0], [shift(v,lg)], chunks, 1024)
            R["decimation"][f"{kind} ph{phase}"] = {"lag":lg,"corr":corr,"erle":e}
            log(f"  {kind:18s} ph{phase} lag={lg} corr={corr:.3f} ERLE_cv={e:.2f}dB")

    log("=== 12. residual suppression (AEC3-like postfilter, echo-only) ===")
    R["postfilter"] = {}
    # echo PSD from train transfer H(f); gain on mic STFT (test half)
    s0,s1 = 3*FS,17*FS
    Y,_ = stft(mics[s0:s1,0]); X,win = stft(ref_al[s0:s1])
    T = Y.shape[0]; split = T//2
    H = np.sum(Y[:split]*np.conj(X[:split]),0)/(np.sum(np.abs(X[:split])**2,0)+1e-30)
    echo_psd = np.abs(H)**2*np.abs(X)**2
    # smooth echo/mic PSD over ~5 frames x 5 bins
    def smooth(A):
        A = np.apply_along_axis(lambda c: np.convolve(c,np.ones(5)/5,mode='same'),0,A)
        A = np.apply_along_axis(lambda c: np.convolve(c,np.ones(5)/5,mode='same'),1,A)
        return A
    ratio = smooth(echo_psd)/smooth(np.abs(Y)**2)
    y = mics[s0:s1,0]
    for alpha in (0.5,1.0,2.0):
        for gmin_db in (-12,-20,-30):
            g = np.clip(1-alpha*ratio, 10**(gmin_db/20), 1)
            out = istft(Y*g, win, length=s1-s0)
            te2 = slice((s1-s0)//2+4096, -4096)
            e = float(10*np.log10(np.sum(y[te2]**2)/np.sum(out[te2]**2)))
            R["postfilter"][f"alpha{alpha} gmin{gmin_db}"] = {
                "erle_echo_only": e,
                "median_gain_db_test": float(np.median(20*np.log10(g[split:]+1e-12)))}
            log(f"  alpha={alpha} gmin={gmin_db}dB ERLE(echo-only)={e:.2f}dB "
                f"median gain={R['postfilter'][f'alpha{alpha} gmin{gmin_db}']['median_gain_db_test']:.1f}dB")

    log("=== 13. time variability (per-2s lag / Wiener transfer drift) ===")
    R["drift"] = {}
    lags = []
    for s in range(3,17,2):
        sl = slice(s*FS,(s+2)*FS)
        lg,c = xcorr_peak(mics[sl,0], ref16[sl]); lags.append(lg)
        log(f"  mic0 sec{s}-{s+2} lag={lg} corr={c:.3f}")
    R["drift"]["mic0_lags_2s"] = lags
    # short-block Wiener (train+test within 2s, in-sample) vs global CV
    for s in (4,8,14):
        ch = [(s*FS,(s+1)*FS),((s+1)*FS,(s+2)*FS)]
        e = wiener_cv(mics[:,0], [ref_al], ch, 1024)
        log(f"  mic0 2s-block Wiener CV sec{s}-{s+2} ERLE={e:.2f}dB")

    log("=== 14. checks: chunked coherence / IR profile / beam+Wiener / postfilter-on-residual ===")
    R["checks"] = {}
    # coherence accumulated only over Wiener chunks (excl. transient)
    def chunked_coh(mic, ref_aligned, chunks, N=1024):
        win=np.hanning(N); Sxx=Syy=Sxy=0
        for a,b in chunks:
            for s in range(a,b-N,N//2):
                X=np.fft.rfft(mic[s:s+N]*win); Y=np.fft.rfft(ref_aligned[s:s+N]*win)
                Sxx=Sxx+np.abs(X)**2; Syy=Syy+np.abs(Y)**2; Sxy=Sxy+X*np.conj(Y)
        coh=np.abs(Sxy)**2/(Sxx*Syy+1e-30); f=np.fft.rfftfreq(N,1/FS)
        w=float(np.sum(coh*Sxx)/np.sum(Sxx))
        return w, float(-10*np.log10(1-w)), band_vals(f,coh)
    for name,mic in [("mic0",mics[:,0]),("mic2",mics[:,2]),("avg",mics.mean(1))]:
        w,imp,bands = chunked_coh(mic, ref_al, chunks)
        R["checks"][f"chunked_coh {name}"]={"coh_w":w,"implied_erle":imp,"bands":bands}
        log(f"  chunked coh {name}: coh_w={w:.3f} implied={imp:.1f}dB bands="+
            " ".join(f"{v:.2f}" for v in bands.values()))
    # per-chunk Wiener (train other chunks) + mic RMS per chunk
    for ci,(a,b) in enumerate(chunks):
        tr=[c for j,c in enumerate(chunks) if j!=ci]
        h=wiener_fit([[ref_al[s:e]] for s,e in tr],[mics[s:e,0] for s,e in tr],1024)
        est=wiener_apply(h,[ref_al]); e,_,_=erle_of(mics[:,0],est,[(a,b)],1024)
        log(f"  mic0 chunk{ci} {a/FS:.1f}-{b/FS:.1f}s micRMS={db(mics[a:b,0]):.1f} ERLE={e:.2f}dB")
        R["checks"][f"mic0 chunk{ci}"]={"mic_rms":float(db(mics[a:b,0])),"erle":e}
    # Wiener IR energy profile (tap index, pre=64)
    h=wiener_fit([[ref_al[s:e]] for s,e in chunks],[mics[s:e,0] for s,e in chunks],2048)
    prof={}
    for lo,hi in [(0,64),(64,128),(128,256),(256,512),(512,1024),(1024,2048)]:
        prof[f"tap{lo}-{hi}"]=float(np.sum(h[0,lo:hi]**2)/np.sum(h[0]**2))
    R["checks"]["ir_energy_profile"]=prof
    log("  mic0 Wiener IR energy frac by tap:",{k:round(v,3) for k,v in prof.items()},
        "peak tap",int(np.argmax(np.abs(h[0]))))
    # ref48 spectrum above 8k (aliasing relevance)
    x=ref48[144000:816000,0]; S=np.abs(np.fft.rfft(x*np.hanning(len(x))))**2
    fr=np.fft.rfftfreq(len(x),1/48000)
    R["checks"]["ref48_psd_above8k_rel_db"]=float(10*np.log10(np.sum(S[fr>8000])/np.sum(S)))
    log(f"  ref48 power >8k rel total: {R['checks']['ref48_psd_above8k_rel_db']:.1f}dB")
    # MVDR / best-mic cross-fit output -> coherence + Wiener ERLE
    def beam_output(kind):
        s0,s1=3*FS,17*FS
        Xs=[stft(mics_al[s0:s1,i])[0] for i in range(4)]; _,win=stft(mics_al[s0:s1,0])
        X=np.stack(Xs,2); Xr,_=stft(ref_al[s0:s1]); T,F,_=X.shape; split=T//2
        Y=np.zeros((T,F),complex)
        for tr,te in [(slice(0,split),slice(split,T)),(slice(split,T),slice(0,split))]:
            if kind=='mvdr':
                Rc=np.einsum('tfi,tfj->fij',X[tr].conj(),X[tr])/split
                Rc+=(1e-2*np.trace(Rc,axis1=1,axis2=2)/4)[:,None,None]*np.eye(4)[None]
                Ri1=np.linalg.solve(Rc,np.broadcast_to(np.ones(4),(F,4))[:,:,None])[:,:,0]
                w=Ri1/np.sum(Ri1,axis=1,keepdims=True)
                Y[te]=np.einsum('tfi,fi->tf',X[te],w.conj())
            else:
                coh=[]
                for i in range(4):
                    Sxy=np.sum(X[tr,:,i]*np.conj(Xr[tr]),0)
                    coh.append(np.abs(Sxy)**2/(np.sum(np.abs(X[tr,:,i])**2,0)*
                                               np.sum(np.abs(Xr[tr])**2,0)+1e-30))
                best=np.argmax(np.stack(coh,1),1)
                Y[te]=np.take_along_axis(X[te],best[None,:,None],2)[:,:,0]
        out=np.zeros(len(mics)); out[s0:s1]=istft(Y,win,length=s1-s0); out[s0:s0+4096]=0; out[s1-4096:s1]=0  # STFT edge
        return out
    for kind in ('mvdr','bestmic'):
        bo=beam_output(kind)
        w,imp,bands=chunked_coh(bo,ref_al,chunks)
        e=wiener_cv(bo,[ref_al],chunks,1024)
        R["checks"][f"beam {kind}"]={"coh_w":w,"wiener_erle":e,"rms_active":float(db(bo[seg]))}
        log(f"  beam {kind}: rms={db(bo[seg]):.1f} coh_w={w:.3f} WienerERLE={e:.2f}dB")
    # postfilter applied AFTER linear Wiener residual
    h=wiener_fit([[ref_al[s:e]] for s,e in chunks[:2]],
                 [mics[s:e,0] for s,e in chunks[:2]],1024)
    resid=mics[:,0]-wiener_apply(h,[ref_al])
    s0,s1=10*FS,17*FS
    Y,_=stft(resid[s0:s1]); X,win=stft(ref_al[s0:s1]); Ym,_=stft(mics[s0:s1,0])
    # residual echo PSD approx = (1-coh)*echo_psd from section 12 H
    echo_psd=np.abs(H)**2*np.abs(X)**2
    ratio_r=smooth(echo_psd*0.15)/smooth(np.abs(Y)**2)
    base=float(10*np.log10(np.sum(mics[s0+4096:s1-4096,0]**2)/
                           np.sum(resid[s0+4096:s1-4096]**2)))
    log(f"  linear-only ERLE test-half={base:.2f}dB")
    for alpha in (0.5,1.0,2.0):
        for gmin_db in (-12,-20):
            g=np.clip(1-alpha*ratio_r,10**(gmin_db/20),1)
            out=istft(Y*g,win,length=s1-s0)
            e=float(10*np.log10(np.sum(mics[s0+4096:s1-4096,0]**2)/
                                np.sum(out[4096:-4096]**2)))
            R["checks"][f"lin+post alpha{alpha} gmin{gmin_db}"]={
                "erle":e,"median_gain_db":float(np.median(20*np.log10(g+1e-12)))}
            log(f"  lin+post alpha={alpha} gmin={gmin_db} ERLE={e:.2f}dB "
                f"median gain={np.median(20*np.log10(g+1e-12)):.1f}dB")

    log("=== 15. single-channel summary + noise-loop character ===")
    R["single_channel"] = {}
    for i in range(4):
        Sxx,Syy,Sxy,f = welch(mics[seg,i], ref_al[seg])
        gain={}; phase={}
        for lo,hi in BANDS:
            m=(f>=lo)&(f<hi); H=np.sum(Sxy[m])/np.sum(Syy[m])
            gain[f"{lo}-{hi}"]=float(20*np.log10(abs(H)))
            phase[f"{lo}-{hi}"]=float(np.degrees(np.angle(H)))
        lg,corr = xcorr_peak(mics[seg,i], ref16[seg])
        R["single_channel"][f"mic{i}"]={
            "rms_active_dbfs":float(db(mics[seg,i])),"lag":lg,"corr_peak":corr,
            "transfer_gain_db":gain,"transfer_phase_deg":phase}
        log(f"  mic{i} rms={db(mics[seg,i]):.1f} lag={lg} corr={corr:.3f} "
            f"gain_dB="+" ".join(f"{v:.0f}" for v in gain.values())+
            " phase="+" ".join(f"{v:.0f}" for v in phase.values()))
    # noise character: autocorr, spectral flatness, crest
    x=ref16[seg]; x=x-x.mean()
    ac={lag:float(np.corrcoef(x[lag:],x[:-lag])[0,1]) for lag in (1,16,256,1024,16000)}
    Sxx,_,_,f=welch(ref16[seg]); m=(f>=100)&(f<8000)
    flat=float(np.exp(np.mean(np.log(Sxx[m]+1e-30)))/np.mean(Sxx[m]))
    R["noise"]={"ref_autocorr":ac,"spectral_flatness_100_8k":flat,
                "crest_db":float(20*np.log10(np.max(np.abs(ref16[seg]))/
                                              np.sqrt(np.mean(ref16[seg]**2))))}
    log(f"  ref autocorr={ {k:round(v,3) for k,v in ac.items()} } "
        f"flatness={flat:.3f} crest={R['noise']['crest_db']:.1f}dB")
    # dump ref repeat structure in 64-sample blocks
    d=dump170; xr=np.round(d[:,1]*32768).astype(int)
    eq=np.zeros(len(xr),bool); eq[256:]=xr[256:]==xr[:-256]
    blk=eq[40000:200000]; blk=blk[:len(blk)//64*64].reshape(-1,64).mean(1)
    R["dump_integrity"]["eq256_64block_full_frac"]=float(np.mean(blk>0.99))
    R["dump_integrity"]["eq256_64block_zero_frac"]=float(np.mean(blk<0.01))
    log(f"  dump170 ref eq256: 64-sample blocks fully-repeated="
        f"{np.mean(blk>0.99):.2f} clean={np.mean(blk<0.01):.2f}")

    outp = os.path.join(os.path.dirname(os.path.abspath(__file__)), "results.json")
    with open(outp,"w") as fh: json.dump(R, fh, indent=1, default=float)
    log(f"wrote {outp}")

if __name__ == "__main__":
    main()
