# microWakeWord 训练（小雅小雅）

总手册见 ../BUILD.md §7。数据细节见 data/README.md，集成方案见 ../MWW-INTEGRATION.md。

```sh
.venv/bin/python generate.py      # 生成数据（seed 固定，可复现）
.venv/bin/python make_features.py # 提特征
./train.sh                        # CPU 训练 mixednet，steps [15000,5000]
.venv/bin/python eval_offline.py  # 离线评估
```

环境：uv + Python 3.11 venv（.venv/）+ TF 2.22 CPU + piper-tts[zh] 三音色。
产物：trained_models/xiaoya_xiaoya/tflite_stream_state_internal_quant/stream_state_internal_quant.tflite
（int8 约 61KB）。声学验证 13/13、误报 0/10；常驻集成未部署。
