# AEC full sweep 0-255 x3 notes
- 2026-12-11 user: longer delay, amp heating affects data.
- Convergence check vol212 raw (8s capture): ERLE 2-4s=13.47, 4-6s=27.88, 6-8s=32.35 dB; still rising at 8s, 16s marginal.
- Adopted: DUR=20s, play at 2s, analysis seg 10-19s.
- Cooling between points: vol<170:2s, 170-199:5s, 200-220:10s, >220:20s.
- Temp: thermal_zone0 reads -1000 (invalid sensor), recorded per point as temp_raw; rely on scheduled cooling.
- First 2 points of aborted 16s run discarded, fresh outdir.
- User final: 3 groups delay 2s/4s/8s, 255 points each. Range chosen 1-255 (255 saturation endpoint kept; 0 mute baseline from prior groups).
- Cooling constant per pass (delay comparison), replacing tiered cooling. DUR=20s retained.

## 2026-12-11 11:12 short-capture revision
- Removed desktop pw-record (desktop SPL already measured, not used in ERLE).
- Per point: 1s pre-roll + 5s play, ERLE seg = last 3s. Delays configurable --delays 2,4,8; --vols/--passes/--restore added.
- Verify 130/170/210 (out-verify3b-20261211-1112): ERLE 3.62/16.44/28.59 vs 214pt old 4.68/17.84/29.02, delta -1.06/-1.40/-0.43 dB (shorter convergence window).
- point_s ~10.6s + cool delay; full 765pt est ~3.3h. Raw wavs + validation + discrete SVG retained. Speaker restored vol170.
