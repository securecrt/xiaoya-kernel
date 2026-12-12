#!/usr/bin/env python3
"""AEC full sweep: vol 0..255, 3 passes. Clean env, no wake-demo.
Incremental CSV + 3-color discrete scatter (no lines, no fitting).
Raw wavs retained. Does NOT restore services (separate step)."""
import argparse, csv, hashlib, json, os, sys, time
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sweep as S

ROOT = S.ROOT
DUR = 6  # 1s pre-roll + 5s play; ERLE seg = last 3s (capture 3-6s, play 2-5s)
COLORS = {1:"#2563eb", 2:"#ea580c", 3:"#16a34a"}

def analyze_one(name, vol, outdir, lib):
    mic4 = np.fromfile(os.path.join(outdir, f"mic-{name}.wav"), dtype='<i4', offset=44).reshape(-1,4).astype(float)/2**31
    ref2 = np.fromfile(os.path.join(outdir, f"ref-{name}.wav"), dtype='<i4', offset=44).reshape(-1,2).astype(float)/2**31
    mic = np.mean([S.hp(mic4[:,i]) for i in range(4)], axis=0)
    ref48 = np.mean([S.hp(ref2[:,i]) for i in range(2)], axis=0)
    ref = np.convolve(ref48, S.REF_FIR, mode='same')[::3]
    n = min(len(mic), len(ref)); mic, ref = mic[:n], ref[:n]
    lag, corr = S.xcorr_lag(mic[2*16000:], ref[2*16000:])
    shift = lag - 160
    ref_al = np.zeros_like(ref)
    if shift >= 0: ref_al[shift:] = ref[:n-shift]
    else: ref_al[:shift] = ref[-shift:]
    seg = slice(n-3*16000, n)  # last 3s steady
    clean = S.speex_run(lib, mic, np.clip(ref_al,-1,1), tail_ms=200, preprocess=True)
    return dict(vol=vol, run=name, mic_db=round(S.db(mic[seg]),1),
                ref_db=round(S.db(ref[seg]),1),
                lag=lag, corr=round(corr,3), variant="tail200+pre",
                clean_db=round(S.db(clean[seg]),1),
                erle_db=round(S.db(mic[seg])-S.db(clean[seg]),2))

def draw_svg(rows, path):
    W,H,L,R,T,B = 1200,620,80,40,50,70
    def px(v): return L+(W-L-R)*v/255
    def py(e): return T+(H-T-B)*(1-(e+5)/45)  # ERLE -5..40
    parts=[f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" style="background:white;font-family:sans-serif">',
           f'<text x="{W//2}" y="30" font-size="20" text-anchor="middle">AEC full sweep 0-255 x3 discrete points (tail200+pre)</text>']
    for e in range(0,41,10):
        parts.append(f'<line x1="{L}" y1="{py(e):.0f}" x2="{W-R}" y2="{py(e):.0f}" stroke="#e5e7eb"/><text x="{L-8}" y="{py(e)+4:.0f}" font-size="12" text-anchor="end">{e}</text>')
    for v in range(0,256,32):
        parts.append(f'<text x="{px(v):.0f}" y="{H-40}" font-size="12" text-anchor="middle">{v}</text>')
    for p in (1,2,3):
        parts.append(f'<circle cx="{760+p*110}" cy="26" r="6" fill="{COLORS[p]}"/><text x="{772+p*110}" y="30" font-size="13">pass{p}</text>')
    for r in rows:
        p=int(r["pass"]); parts.append(f'<circle cx="{px(int(r["vol"])):.1f}" cy="{py(float(r["erle_db"])):.1f}" r="3.2" fill="{COLORS[p]}" fill-opacity="0.75"/>')
    parts.append(f'<text x="{W//2}" y="{H-10}" text-anchor="middle">Master volume 0-255</text>')
    parts.append(f'<text x="22" y="{H//2}" transform="rotate(-90 22 {H//2})" text-anchor="middle">ERLE dB</text></svg>')
    open(path,"w").write("\n".join(parts))

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("outdir", nargs="?", default=None)
    ap.add_argument("--vols", default="1-255", help="e.g. 130,170,210 or 1-255")
    ap.add_argument("--delays", default="2,4,8", help="cooling delay per pass, seconds")
    ap.add_argument("--passes", type=int, default=3)
    ap.add_argument("--restore", action="store_true", help="restore vol170+services at end")
    args=ap.parse_args()
    if args.restore:
        import atexit; atexit.register(S.restore)
    delays=[float(x) for x in args.delays.split(",")]
    assert len(delays)>=args.passes, "need one delay per pass"
    if "-" in args.vols and "," not in args.vols:
        lo,hi=args.vols.split("-"); vols=list(range(int(lo),int(hi)+1))
    else:
        vols=[int(x) for x in args.vols.split(",")]
    outdir = args.outdir or os.path.join(ROOT,"tools/aec-sweep","out-full-"+time.strftime("%Y%m%d-%H%M%S"))
    os.makedirs(outdir, exist_ok=True)
    print("OUTDIR", outdir, flush=True)
    csvp = os.path.join(outdir,"progress.csv")
    rows=[]; done=set()
    if os.path.exists(csvp):
        rows=list(csv.DictReader(open(csvp)))
        done={(int(r["pass"]),int(r["vol"])) for r in rows}
        print(f"resume: {len(rows)} rows done", flush=True)
    material=os.path.join(ROOT,"tools/aec-sweep/material-broadband48.raw")
    data=open(material,'rb').read()
    a=np.frombuffer(data,dtype='<i2').astype(float)
    X=np.abs(np.fft.rfft(a*np.hanning(len(a))))**2; dom=X.max()/X.sum()
    print(f"material dominant-bin {dom:.4f}", flush=True); assert dom<0.05
    sha=hashlib.sha256(data).hexdigest()
    open(os.path.join(outdir,"material.sha256"),"w").write(f"{sha}  {material}\n")
    S.sh("mkdir -p /tmp/aecs"); S.sh("cat > /tmp/aecs/mat.raw", inp=data)
    assert S.sh("stat -c %s /tmp/aecs/mat.raw").stdout.decode().strip()==str(len(data))
    S.sh("ai-service stop; wake-service stop; mic-vad-service stop; sleep 1; audio-route")
    busy=S.sh("pidof wake-demo mic-vad xiaoya-ai").stdout.decode().strip()
    assert not busy, f"interference pids={busy}"
    if not os.path.exists(os.path.join(outdir,"mic-silence.wav")):
        base=S.one_capture("silence",170,4,outdir,play=False)
        print(f"SILENCE mic={base['mic']['rms_db']} ref={base['ref']['rms_db']}",flush=True)
        assert base["ref"]["rms_db"]<-70
    lib=S.load_speex()
    fields=["pass","vol","run","mic_db","ref_db","lag","corr","variant","clean_db","erle_db","temp_raw","cool_s","point_s","ts"]
    t0=time.time(); total=args.passes*len(vols); cnt=len(rows)
    for p in range(1,args.passes+1):
        for vol in vols:
            if (p,vol) in done: continue
            name=f"p{p}-{vol}"; tp=time.time()
            for attempt in (1,2):
                try:
                    S.one_capture(name,vol,DUR,outdir); break
                except AssertionError as e:
                    print(f"INVALID {name} attempt{attempt}: {e}",flush=True)
                    if attempt==2: raise
                    time.sleep(2)
            row=analyze_one(name,vol,outdir,lib)
            temp=S.sh("cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null").stdout.decode().strip()
            cool=delays[p-1]
            row={"pass":p,**row,"temp_raw":temp,"cool_s":cool,"point_s":round(time.time()-tp,1),"ts":time.strftime("%H:%M:%S")}
            rows.append(row); cnt+=1
            new=not os.path.exists(csvp)
            with open(csvp,"a",newline="") as f:
                w=csv.DictWriter(f,fieldnames=fields)
                if new: w.writeheader()
                w.writerow({k:row.get(k,"") for k in fields})
            draw_svg(rows, os.path.join(outdir,"live-full.svg"))
            el=time.time()-t0; eta=el/max(cnt-len(done),1)*(total-cnt)/60 if cnt>len(done) else 0
            print(f"[{cnt}/{total}] pass{p} vol={vol} erle={row['erle_db']} point_s={row['point_s']} eta_min={eta:.0f}",flush=True)
            time.sleep(cool)  # amp cooling delay (configurable per pass)
    print(f"elapsed_s={time.time()-t0:.0f} rows={cnt}/{total}", flush=True)
    print("FULL SWEEP DONE", outdir, flush=True)

if __name__=="__main__":
    main()
