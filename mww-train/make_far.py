import numpy as np, wave, glob, os, random
rng=np.random.default_rng(7); SR=16000
def save(p,x):
 x=np.clip(x,-1,1); w=wave.open(p,'wb'); w.setnchannels(1);w.setsampwidth(2);w.setframerate(SR)
 w.writeframes((x*32767).astype(np.int16).tobytes());w.close()
def load(p):
 w=wave.open(p);a=np.frombuffer(w.readframes(w.getnframes()),dtype=np.int16).astype(float)/32768;w.close();return a
# real far slices: bursts in capture mono, 1.6s windows, AGC-normalize rms to -26dB
mono=np.fromfile('data/far/capture-far3m.mono.s16',dtype=np.int16).astype(float)/32768
os.makedirs('data/far/slices',exist_ok=True)
centers=[1.35,3.75,6.45,10.55,15.35,17.7,20.5,29.35,31.75]
slices=[]
for i,c in enumerate(centers):
 s=int((c-0.5)*SR); seg=mono[s:s+int(1.6*SR)]
 if len(seg)<int(1.6*SR): seg=np.pad(seg,(0,int(1.6*SR)-len(seg)))
 rms=np.sqrt((seg**2).mean())+1e-12; seg=seg/rms*10**(-26/20)
 slices.append(seg); save(f'data/far/slices/far3m_{i}.wav',seg)
print('slices',len(slices))
# far-sim augmentation of existing positives
def colored(n,kind):
 w=rng.standard_normal(n);X=np.fft.rfft(w);f=np.fft.rfftfreq(n,1/SR);f[0]=f[1]
 if kind=='pink': X/=np.sqrt(f/1000)
 elif kind=='hf': X*= (f/4000)**0.5/(1+(f/7000)**2)  # high-freq dominant like capture
 elif kind=='fan': X/=1+(f/400)**2
 y=np.fft.irfft(X,n);return y/(np.sqrt((y**2).mean())+1e-12)
def reverb(x,wet,dur):
 n=int(dur*SR);ir=rng.standard_normal(n)*np.exp(-np.arange(n)/(rng.uniform(.05,.15)*SR))
 for _ in range(3): ir=np.convolve(ir,[.25,.5,.25],mode='same')
 ir[0]+=1;y=np.convolve(x,ir)[:len(x)]
 return (1-wet)*x+wet*y/(np.max(np.abs(y))+1e-12)*np.max(np.abs(x))
files=sorted(glob.glob('data/train/positive/*.wav'))
files=[f for f in files if '/far' not in f]
sel=rng.choice(files,size=3500,replace=False)
for i,p in enumerate(sel):
 x=load(p)
 if rng.random()<0.8: x=reverb(x,rng.uniform(.25,.6),rng.uniform(.15,.5))
 # bandlimit: lowpass-ish via fft
 X=np.fft.rfft(x);f=np.fft.rfftfreq(len(x),1/SR)
 lp=rng.uniform(3000,6000); X/=1+(f/lp)**4
 hp=rng.uniform(100,300); X*=1/(1+(hp/np.maximum(f,1))**4)
 x=np.fft.irfft(X,len(x))
 snr=rng.uniform(-2,10); sig=np.sqrt((x**2).mean())+1e-12
 x=x+colored(len(x),rng.choice(['pink','hf','fan','hf']))*sig*10**(-snr/20)
 rms=np.sqrt((x**2).mean())+1e-12; x=x/rms*10**(-26/20)
 save(f'data/train/positive/farsim_{i:04d}.wav',x)
# real slices repeated with noise/gain jitter
for i in range(600):
 seg=slices[i%len(slices)].copy()
 seg=seg*rng.uniform(.7,1.4)+colored(len(seg),'hf')*10**(-26/20)*10**(-rng.uniform(5,15)/20)
 save(f'data/train/positive/farreal_{i:04d}.wav',seg)
print('done')
