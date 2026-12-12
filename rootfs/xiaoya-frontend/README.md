# xiaoya-frontend — microWakeWord wake daemon

Pure microWakeWord design (the goal from the start): a single
wake word, “小雅小雅”, judged solely by the resident
microWakeWord model (mel frontend + TFLite streaming model,
30 ms inference, sliding-window cutoff 0.85), no other wake
words. Stock topology (AUDIO-FRONTEND.md 8.1/12.3): in the
default eight-beam mode 8 parallel mww lanes (own mel
frontend + model state each) eat the 8 beam outputs and any
lane over cutoff triggers; the selector mono only supplies
BfOut/ASR/VAD/gain history, so noise-driven selection
switches cannot cut the wake word. Single/mean mode keeps
one lane on the mono. Optional sherpa confirmation (switch,
default on) judges the triggering lane's ring, not the
selector mono; its segment fallback still judges BfOut.

Chain (AUDIO-FRONTEND.md 8.7 steps 1-5): PDM 4-mic capture
(hw:0,3, 4.5x pre-gain + HP + notch) -> per-mic SpeexDSP
multi-channel AEC (echo_state_init_mc frame 256, tail 96 ms,
4 mic x 2 loopback references kept separate (stock
init_mc 4x2); 48 kHz loopback hw:0,4 per-channel
decimated + paired 40 ms early; silent-reference blocks
skip the canceller, preprocess NS-only (stock aecFlag=0);
per-mic residual spectrum via the SpeexDSP fork patch in
rootfs/aec/patches/) + per-mic preprocess
(residual -40/-15 dB, NS floor -5 dB, always on) ->
frequency-domain superdirective beam (256/128, sqrt-Kaiser
beta=1.5pi, diffuse-covariance weights, 72-direction
scoring azimuth from +x CCW (stock
InitDrPos), 8 outputs; diagonal beams narrow mask band,
cardinal beams wide) + post-filter mask +
stock MultiBfSelector (per-channel voice segments +
80 ms block ranking at the 8 ms hop, baseline ring 375,
score-EMA direction memory = weight.keep; no dwell/margin/
HOLD, no playback freeze; beam output x2 on the stock
scale, AUDIO-FRONTEND.md 11.6/13.3; selector output is
BfOut only, wake lanes eat the raw 8 beam outputs) -> gain (no continuous AGC: mww feed at fixed 0 dB +
tanh soft-knee limiter; BfOut/IPC/VAD at the one-shot wake
normalisation gain clamp(13107.2/history-peak, 1/300, 300),
frozen between wakes, initial 1.0 before the first wake
with a speech-gated manual-session one-shot; AEC s16
staging gain-ranges x1/4 before any block clips) ->
energy VAD (LED/debug, normalised scale)
+ 8-lane microWakeWord -> IPC socket to xiaoya-ai (WAKE
events + 40 ms cleaned audio frames + 1 Hz status incl.
gain_db, mww_lanes/mww_probs/mww_trigger_lane). STATS logs
per-lane prob/window-max/trigger counts + trigger lane.

Build/deploy: `./build-xiaoya-frontend.sh` on the desktop build host.
Bundle `/usr/local/lib/wake/`: toolchain glibc + libstdc++,
`libtensorflowlite_c.so`, `model/xiaoya_xiaoya.tflite`, plus
sherpa-onnx libs + zh-en-3M model retained (not linked or
loaded by the daemon) for the future local offline-command
ASR stage.

History: an earlier transition build used a second-stage
keyword spotter and an extra assistant-added wake word; both
were removed from the wake path 2026-12-11 per the user's
correction (the extra wake word was never user-requested,
and the two-stage design contradicted the slim mww goal);
sherpa files stay in rootfs for offline-command ASR later.
See TASKS.md.

Modules: capture / aec_mc / beam_freq / selector / vad /
gain / wake / ipc own their state, frontend.c orchestrates,
frontend_config.c holds the one config table (env override
+ argv), xiaoya-frontend.c is a slim main. Offline regression:
./run-golden.sh (host gcc; locks beam selection/hashes +
switch, gain, notch, multi-channel AEC ERLE + frame order,
VAD, IPC framing, mww frontend hash, config defaults).
