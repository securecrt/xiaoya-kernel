#!/usr/bin/env python3
"""Generate edge-tts positive/negative raw wavs (16k mono) for mww v2."""
import asyncio, itertools, os, random, subprocess, sys
import edge_tts

random.seed(20261211)
OUT = "data/raw_edge"
VOICES = [
    "zh-CN-XiaoxiaoNeural", "zh-CN-YunxiNeural", "zh-CN-YunjianNeural",
    "zh-CN-XiaoyiNeural", "zh-CN-YunyangNeural", "zh-CN-XiaochenNeural",
    "zh-CN-XiaohanNeural", "zh-CN-XiaomengNeural", "zh-CN-XiaomoNeural",
    "zh-CN-XiaoqiuNeural", "zh-CN-XiaoruiNeural", "zh-CN-XiaoshuangNeural",
    "zh-CN-XiaoxuanNeural", "zh-CN-XiaoyanNeural", "zh-CN-XiaoyouNeural",
    "zh-CN-XiaozhenNeural", "zh-CN-YunfengNeural", "zh-CN-YunhaoNeural",
    "zh-CN-YunjieNeural", "zh-CN-YunxiaNeural", "zh-CN-YunyeNeural",
    "zh-CN-YunzeNeural", "zh-CN-liaoning-XiaobeiNeural",
    "zh-CN-shaanxi-XiaoniNeural", "zh-HK-HiuGaaiNeural",
    "zh-HK-HiuMaanNeural", "zh-HK-WanLungNeural", "zh-TW-HsiaoChenNeural",
    "zh-TW-HsiaoYuNeural", "zh-TW-YunJheNeural",
]
POS_TEXTS = ["小雅小雅", "小雅，小雅", "小雅小雅！", "小雅小雅。"]
NEG_TEXTS = [
    "小度小度", "小爱小爱", "晓雅晓雅", "小杨小杨", "小亚小亚", "小雅",
    "你好小雅", "小雅同学", "小鸭小鸭", "小芽小芽", "小姚小姚", "小燕小燕",
    "小雅小度", "小度小雅", "雅雅", "小小雅", "小雅雅", "小艺小艺",
    "今天天气怎么样", "帮我放一首歌", "现在几点了", "打开客厅的灯",
    "明天会下雨吗", "我想听新闻", "把音量调大一点", "设置一个闹钟",
]
RATES = ["-25%", "-15%", "-8%", "+0%", "+8%", "+15%", "+25%", "+35%"]
PITCHES = ["-20Hz", "-10Hz", "+0Hz", "+10Hz", "+20Hz"]

async def synth(text, voice, rate, pitch, mp3):
    c = edge_tts.Communicate(text, voice, rate=rate, pitch=pitch)
    await c.save(mp3)

async def run_one(sem, idx, kind, text, voice, rate, pitch):
    async with sem:
        d = os.path.join(OUT, kind)
        os.makedirs(d, exist_ok=True)
        wav = os.path.join(d, f"{kind}_{idx:04d}.wav")
        if os.path.exists(wav):
            return True
        mp3 = wav + ".mp3"
        for attempt in range(3):
            try:
                await synth(text, voice, rate, pitch, mp3)
                break
            except Exception as e:
                if attempt == 2:
                    print("FAIL", kind, idx, voice, e, flush=True)
                    return False
                await asyncio.sleep(2)
        r = subprocess.run(
            ["ffmpeg", "-y", "-v", "error", "-i", mp3, "-ar", "16000",
             "-ac", "1", "-af",
             "silenceremove=start_periods=1:start_threshold=-45dB,"
             "areverse,silenceremove=start_periods=1:start_threshold=-45dB,"
             "areverse", wav],
            capture_output=True)
        os.remove(mp3)
        return r.returncode == 0 and os.path.getsize(wav) > 8000

async def main():
    jobs = []
    idx = 0
    # positives: every voice x rates subset x pitch subset x text variant
    for voice in VOICES:
        for rate in RATES:
            for pitch in random.sample(PITCHES, 2):
                text = random.choice(POS_TEXTS)
                jobs.append(("positive", idx, text, voice, rate, pitch)); idx += 1
    npos = idx
    idx = 0
    for voice in VOICES:
        for text in random.sample(NEG_TEXTS, 14):
            rate = random.choice(RATES); pitch = random.choice(PITCHES)
            jobs.append(("negative", idx, text, voice, rate, pitch)); idx += 1
    print(f"jobs pos={npos} neg={idx}", flush=True)
    sem = asyncio.Semaphore(12)
    results = await asyncio.gather(*[
        run_one(sem, i, k, t, v, r, p) for (k, i, t, v, r, p) in jobs])
    print("done ok", sum(results), "/", len(results), flush=True)

asyncio.run(main())
