# AEC high-vol anomaly 2026-12-11
Cause: processing window bug, not capture/heating/material.
- Raw mic/ref levels identical across passes, no clipping, dup_ratio=0, spectrum same, lag constant per capture, material same segment offset by start jitter.
- Lag clusters ~760 / -830 / -2205 samples (arecord start offset). analyze shift=lag-160; lag=-2205 => ref zero-padded last 148ms.
- ERLE seg was last 3s incl capture end; final 0.25s ERLE collapses 29.8->6.6dB (p1-244), dragging 3s mean 27->16.8dB.
- Trim last 0.5s: p1-244 16.82->26.67, p2-236 20.04->28.52, p2-244 18.44->26.73, p1-252 18.93->22.51 (true saturation, matches p2/p3 22.6/22.7).
- Corrected 192pt in out-64pt-20261211/progress-corrected.csv. Delay 2/4/8s vol220-252 means 27.38/27.49/27.70dB: heating delay negligible.
Fix: seg exclude last 0.5s (or capture +1s), assert lag in expected range.
Silence check: ref pre-roll silence 0.76-0.97s. Silence>0.92s (n=16, vol>=120) mean lag -2214, mean ERLE deficit 3.73dB; silence 0.7-0.85 mean lag +278, deficit 0. Corr silence-lag -0.79. Longer silence = ref capture started earlier = lag cluster -2205 = 148ms zero-pad at analysis end. Silence does not itself weaken AEC steady-state; it is the timing-offset cause upstream of window bug.
