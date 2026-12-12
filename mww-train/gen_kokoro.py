#!/usr/bin/env python3
"""Kokoro local TTS positives/negatives, zh voices, GPU."""
import os, random, subprocess
import numpy as np
import soundfile as sf
from kokoro import KPipeline

random.seed(11)
VOICES = ["zf_xiaobei", "zf_xiaoni", "zf_xiaoxiao", "zf_xiaoyi",
          "zm_yunjian", "zm_yunxi", "zm_yunxia", "zm_yunyang"]
POS = ["小雅小雅", "小雅，小雅", "小雅小雅！", "小雅小雅。", "小雅 小雅"]
NEG = ["小度小度", "小爱小爱", "晓雅晓雅", "小杨小杨", "小亚小亚", "小雅",
       "你好小雅", "小雅同学", "小鸭小鸭", "小芽小芽", "小姚小姚", "小燕小燕",
       "小雅小度", "小度小雅", "雅雅", "小小雅", "小雅雅", "小艺小艺",
       "今天天气怎么样", "帮我放一首歌", "现在几点了", "打开客厅的灯",
       "明天会下雨吗", "我想听新闻", "把音量调大一点", "设置一个闹钟",
       "小雅在吗", "小雅你好", "小呀小呀", "小夏小夏"]
pipe = KPipeline(lang_code="z", device="cuda")

def synth(text, voice, speed):
    chunks = []
    for _, _, audio in pipe(text, voice=voice, speed=speed):
        chunks.append(audio.numpy() if hasattr(audio, "numpy") else np.asarray(audio))
    return np.concatenate(chunks) if chunks else np.zeros(0)

def save(x, path, pitch):
    # trim silence
    idx = np.where(np.abs(x) > 0.02 * (np.abs(x).max() + 1e-9))[0]
    if len(idx):
        x = x[max(0, idx[0] - 400):idx[-1] + 400]
    tmp = path + ".tmp.wav"
    sf.write(tmp, x, 24000)
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", tmp,
                    "-af", f"asetrate=24000*{pitch:.3f},aresample=16000",
                    "-ar", "16000", "-ac", "1", path], check=True)
    os.remove(tmp)

def main():
    os.makedirs("data/raw_kokoro/positive", exist_ok=True)
    os.makedirs("data/raw_kokoro/negative", exist_ok=True)
    idx = 0
    for v in VOICES:
        for i in range(130):
            speed = random.uniform(0.78, 1.3)
            pitch = random.uniform(0.9, 1.1)
            x = synth(random.choice(POS), v, speed)
            if len(x) > 4000:
                save(x, f"data/raw_kokoro/positive/kokoro_{idx:04d}.wav", pitch)
            idx += 1
        print("pos voice done", v, idx, flush=True)
    idx = 0
    for v in VOICES:
        for text in NEG:
            for _ in range(2):
                speed = random.uniform(0.85, 1.2)
                pitch = random.uniform(0.92, 1.08)
                x = synth(text, v, speed)
                if len(x) > 4000:
                    save(x, f"data/raw_kokoro/negative/kokoro_{idx:04d}.wav", pitch)
                idx += 1
        print("neg voice done", v, idx, flush=True)
    print("KOKORO_DONE", flush=True)

main()
