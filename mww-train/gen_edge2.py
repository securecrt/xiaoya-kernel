#!/usr/bin/env python3
import asyncio, os, random, subprocess
import edge_tts
random.seed(7)
OUT="data/raw_edge"
VOICES=["zh-CN-XiaoxiaoNeural","zh-CN-YunxiNeural","zh-CN-YunjianNeural",
"zh-CN-XiaoyiNeural","zh-CN-YunyangNeural","zh-CN-XiaoxuanNeural",
"zh-CN-YunxiaNeural","zh-HK-HiuGaaiNeural","zh-TW-HsiaoChenNeural"]
POS=["小雅小雅","小雅，小雅","小雅小雅！","小雅小雅。","小雅 小雅"]
NEG=["小度小度","小爱小爱","晓雅晓雅","小杨小杨","小亚小亚","小雅","你好小雅",
"小雅同学","小鸭小鸭","小芽小芽","小姚小姚","小燕小燕","小雅小度","小度小雅",
"雅雅","小小雅","小雅雅","小艺小艺","今天天气怎么样","帮我放一首歌",
"现在几点了","打开客厅的灯","明天会下雨吗","我想听新闻","把音量调大一点",
"设置一个闹钟","小雅在吗","小雅你好","小呀小呀","小夏小夏"]
RATES=["-35%","-28%","-20%","-14%","-8%","-4%","+0%","+4%","+8%","+14%","+20%","+28%","+38%"]
PITCHES=["-30Hz","-20Hz","-12Hz","-6Hz","+0Hz","+6Hz","+12Hz","+20Hz","+30Hz"]
VOLS=["-20%","-10%","+0%","+10%"]
async def one(sem,kind,idx,text,voice,rate,pitch,vol):
 async with sem:
  d=os.path.join(OUT,kind); os.makedirs(d,exist_ok=True)
  wav=os.path.join(d,f"{kind}_{idx:04d}.wav")
  if os.path.exists(wav): return True
  mp3=wav+".mp3"
  for a in range(3):
   try:
    await edge_tts.Communicate(text,voice,rate=rate,pitch=pitch,volume=vol).save(mp3); break
   except Exception as e:
    if a==2: print("FAIL",kind,idx,voice,flush=True); return False
    await asyncio.sleep(3)
  r=subprocess.run(["ffmpeg","-y","-v","error","-i",mp3,"-ar","16000","-ac","1",
   "-af","silenceremove=start_periods=1:start_threshold=-45dB,areverse,"
   "silenceremove=start_periods=1:start_threshold=-45dB,areverse",wav],
   capture_output=True)
  if os.path.exists(mp3): os.remove(mp3)
  return r.returncode==0 and os.path.exists(wav) and os.path.getsize(wav)>8000
async def main():
 jobs=[]; idx=1000
 for v in VOICES:
  for rate in RATES:
   for pitch in PITCHES:
    jobs.append(("positive",idx,random.choice(POS),v,rate,pitch,random.choice(VOLS))); idx+=1
 npos=idx-1000; idx=1000
 for v in VOICES:
  for text in NEG:
   for _ in range(3):
    jobs.append(("negative",idx,text,v,random.choice(RATES),random.choice(PITCHES),random.choice(VOLS))); idx+=1
 print("jobs pos",npos,"neg",idx-1000,flush=True)
 sem=asyncio.Semaphore(8)
 res=await asyncio.gather(*[one(sem,*j) for j in jobs])
 print("done ok",sum(res),"/",len(res),flush=True)
asyncio.run(main())
