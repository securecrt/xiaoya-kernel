import csv, glob, importlib.util, os, time
ROOT=os.path.expanduser('~/workspace/xiaoya-kernel/tools/aec-sweep')
spec=importlib.util.spec_from_file_location('sweep',ROOT+'/sweep.py'); sw=importlib.util.module_from_spec(spec); spec.loader.exec_module(sw)
lib=sw.load_speex(); cache={}
GROUPS={'out-20261211-093749':1,'out-20261211-095539':2}
COLORS={1:'#2563eb',2:'#ea580c',3:'#16a34a'}
def group_of(d):
    b=os.path.basename(d)
    if b in GROUPS: return GROUPS[b]
    return 3 if b>'out-20261211-095539' else None
def points():
    pts={}
    for d in sorted(glob.glob(ROOT+'/out-*')):
        g=group_of(d)
        if not g: continue
        f=d+'/curve.csv'
        if os.path.exists(f):
            for r in csv.DictReader(open(f)):
                if r['variant']=='tail200+pre': pts[(g,int(r['vol']))]=(float(r['erle_db']),float(r['desktop_db']))
        for mic in glob.glob(d+'/mic-*r1.wav'):
            name=os.path.basename(mic)[4:-4]; vol=int(name[:-2])
            if (g,vol) in pts: continue
            if mic in cache: pts[(g,vol)]=cache[mic]; continue
            ref=d+f'/ref-{name}.wav'; desk=d+f'/desktop-{name}.wav'
            if not (os.path.exists(ref) and os.path.exists(desk)): continue
            if os.path.getsize(mic)<8*16000*16 or os.path.getsize(ref)<8*48000*8: continue
            try:
                rows=sw.analyze(name,vol,d,lib)
                r=[x for x in rows if x['variant']=='tail200+pre'][0]
                cache[mic]=(float(r['erle_db']),float(r['desktop_db'])); pts[(g,vol)]=cache[mic]
            except Exception as e: print('skip',mic,e,flush=True)
    return pts
def render(pts):
    W,H,P=1100,560,70
    def X(v): return P+v/255*(W-2*P)
    def Y(e): return H-P-max(0,min(40,e))/40*(H-2*P)
    dots=''.join(f'<circle cx="{X(v):.1f}" cy="{Y(e):.1f}" r="4" fill="{COLORS[g]}" fill-opacity="0.75"><title>group{g} vol {v} ERLE {e}dB desktop {db}dBFS</title></circle>' for (g,v),(e,db) in sorted(pts.items()))
    grid=''.join(f'<line x1="{X(v)}" y1="{P}" x2="{X(v)}" y2="{H-P}" stroke="#e5e7eb"/><text x="{X(v)}" y="{H-P+20}" font-size="12" text-anchor="middle">{v}</text>' for v in range(0,256,32))
    grid+=''.join(f'<line x1="{P}" y1="{Y(e)}" x2="{W-P}" y2="{Y(e)}" stroke="#e5e7eb"/><text x="{P-8}" y="{Y(e)+4}" font-size="12" text-anchor="end">{e}</text>' for e in range(0,41,10))
    legend=''.join(f'<circle cx="{W-260+i*85}" cy="35" r="5" fill="{COLORS[g]}"/><text x="{W-250+i*85}" y="40" font-size="13">group{g}</text>' for i,g in enumerate([1,2,3]))
    svg=f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" font-family="sans-serif"><rect width="100%" height="100%" fill="white"/><text x="{W/2}" y="35" font-size="20" text-anchor="middle">AEC volume-ERLE live ({len(pts)} points)</text>{legend}{grid}{dots}<text x="{W/2}" y="{H-15}" text-anchor="middle">Master volume 0-255</text><text x="20" y="{H/2}" transform="rotate(-90 20 {H/2})" text-anchor="middle">ERLE dB</text></svg>'
    open(ROOT+'/live-curve.svg','w').write(svg)
    open(ROOT+'/live-curve.html','w').write('<meta http-equiv="refresh" content="10"><title>AEC live curve</title>'+svg+f'<p>updated {time.strftime(chr(37)+"H:"+chr(37)+"M:"+chr(37)+"S")} points {len(pts)}</p>')
    print(time.strftime('%H:%M:%S'),'points',len(pts),flush=True)
while True:
    render(points()); time.sleep(15)
