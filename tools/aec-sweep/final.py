import csv, numpy as np, os
ROOT=os.path.expanduser('~/workspace/xiaoya-kernel/tools/aec-sweep')
rows=list(csv.DictReader(open(ROOT+'/final-curve.csv')))
for r in rows:
    for k in ('group','vol','lag'): r[k]=int(r[k])
    for k in ('mic_db','desktop_db','corr','clean_db','erle_db'): r[k]=float(r[k])
W,H,P=1200,620,75; colors={1:'#2563eb',2:'#ea580c',3:'#16a34a'}
def X(v): return P+v/255*(W-2*P)
def Y(e): return H-P-max(0,min(40,e))/40*(H-2*P)
def Yd(d): return H-P-(max(-80,min(0,d))+80)/80*(H-2*P)
grid=''.join(f'<line x1="{X(v):.0f}" y1="{P}" x2="{X(v):.0f}" y2="{H-P}" stroke="#e5e7eb"/><text x="{X(v):.0f}" y="{H-P+20}" font-size="12" text-anchor="middle">{v}</text>' for v in range(0,256,32))
grid+=''.join(f'<line x1="{P}" y1="{Y(e):.0f}" x2="{W-P}" y2="{Y(e):.0f}" stroke="#e5e7eb"/><text x="{P-8}" y="{Y(e)+4:.0f}" font-size="12" text-anchor="end">{e}</text>' for e in range(0,41,10))
desk=' '.join(f"{X(r['vol']):.1f},{Yd(r['desktop_db']):.1f}" for r in rows)
dots=''.join(f'<circle cx="{X(r["vol"]):.1f}" cy="{Y(r["erle_db"]):.1f}" r="4" fill="{colors[r["group"]]}" fill-opacity="0.75"><title>g{r["group"]} vol {r["vol"]} ERLE {r["erle_db"]} desktop {r["desktop_db"]}</title></circle>' for r in rows)
legend=''.join(f'<circle cx="{W-430+i*110}" cy="35" r="5" fill="{colors[g]}"/><text x="{W-420+i*110}" y="40" font-size="13">group{g}</text>' for i,g in enumerate([1,2,3]))
svg=f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" font-family="sans-serif"><rect width="100%" height="100%" fill="white"/><text x="{W/2}" y="35" font-size="20" text-anchor="middle">AEC volume-ERLE 214 points (tail200+pre, broadband)</text>{legend}{grid}<polyline points="{desk}" fill="none" stroke="#9ca3af" stroke-width="1.5" stroke-dasharray="5 4"/>{dots}<text x="{W-P}" y="{P-12}" font-size="12" text-anchor="end" fill="#6b7280">dashed: desktop mic dBFS (-80..0)</text><text x="{W/2}" y="{H-15}" text-anchor="middle">Master volume 0-255</text><text x="20" y="{H/2}" transform="rotate(-90 20 {H/2})" text-anchor="middle">ERLE dB</text></svg>'
open(ROOT+'/final-curve.svg','w').write(svg)
open(ROOT+'/final-curve.html','w').write('<title>AEC final curve</title>'+svg)
print('ok',len(rows))
