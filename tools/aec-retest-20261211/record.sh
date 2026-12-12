#!/bin/bash
# AEC loud retest capture v2. Speaker has no scp/sftp: transfer via ssh cat,
# verify sizes + ref RMS after every capture, abort on interference.
# Restore commands (trap): volume 170; wake-service start; ai-service start
set -u
SP=root@10.0.0.111
BASE=$HOME/workspace/xiaoya-kernel/tools/aec-retest-20261211
OUT=$BASE/raw
mkdir -p "$OUT"
exec > >(tee -a "$BASE/record.log") 2>&1
echo "=== record v2 start $(date) ==="

restore() {
  echo "=== RESTORE $(date) ==="
  ssh $SP 'export PATH=/usr/local/bin:$PATH; killall aplay arecord 2>/dev/null; volume 170; wake-service start; sleep 3; ai-service start; sleep 3; volume get; wake-service status | head -2; ai-service status | head -2' 2>/dev/null
  echo "=== restore done $(date) ==="
}
trap restore EXIT INT TERM

ssh $SP 'mkdir -p /tmp/aecr' 2>/dev/null
for f in music-loop48.raw speech48.raw; do
  ssh $SP "cat > /tmp/aecr/$f" < /tmp/$f 2>/dev/null
  local_sz=$(stat -c %s /tmp/$f)
  remote_sz=$(ssh $SP "ls -l /tmp/aecr/$f" 2>/dev/null | awk '{print $5}')
  echo "material $f local=$local_sz remote=$remote_sz"
  [ "$local_sz" = "$remote_sz" ] || { echo "ABORT material transfer mismatch"; exit 1; }
done

echo "--- stop ai/wake/mic-vad ---"
ssh $SP 'export PATH=/usr/local/bin:$PATH; ai-service stop; wake-service stop; mic-vad-service stop; sleep 1; audio-route; volume get' 2>/dev/null

capture() {
  name=$1; vol=$2; file=$3; dur=$4
  # interference guard: nobody else may own capture
  busy=$(ssh $SP 'pidof wake-demo mic-vad xiaoya-ai' 2>/dev/null)
  if [ -n "$busy" ]; then echo "ABORT interference: wake/mic-vad/ai running pids=$busy"; exit 1; fi
  echo "--- capture $name Master=$vol file=$file dur=${dur}s $(date +%T) ---"
  ssh $SP "export PATH=/usr/local/bin:\$PATH; volume $vol; cd /tmp/aecr; \
    arecord -q -D hw:0,3 -r 16000 -c 4 -f S32_LE --period-size=2000 --buffer-size=8000 -d $dur mic-$name.wav 2>mic-$name.err & MP=\$!; \
    arecord -q -D hw:0,4 -r 48000 -c 2 -f S32_LE --period-size=6000 --buffer-size=24000 -d $dur ref-$name.wav 2>ref-$name.err & RP=\$!; \
    sleep 2; \
    if [ $file != none ]; then aplay -D hw:0,2 -f S16_LE -r 48000 -c 2 -t raw $file >aplay-$name.log 2>&1 & AP=\$!; fi; \
    wait \$MP; mrc=\$?; wait \$RP; rrc=\$?; \
    if [ $file != none ]; then kill \$AP 2>/dev/null; wait \$AP 2>/dev/null; fi; \
    echo mic_rc=\$mrc ref_rc=\$rrc; ls -l mic-$name.wav ref-$name.wav; cat mic-$name.err ref-$name.err aplay-$name.log 2>/dev/null" 2>/dev/null
  exp_mic=$((dur*16000*16+44)); exp_ref=$((dur*48000*8+44))
  for pair in "mic-$name.wav $exp_mic" "ref-$name.wav $exp_ref"; do
    set -- $pair
    ssh $SP "cat /tmp/aecr/$1" > "$OUT/$1" 2>/dev/null
    sz=$(stat -c %s "$OUT/$1")
    echo "fetched $1 size=$sz expected=$2"
    [ "$sz" = "$2" ] || { echo "ABORT size mismatch $1 (speaker copy kept)"; exit 1; }
  done
  if [ "$file" != none ]; then
    python3 - "$OUT/ref-$name.wav" <<'PY' || { echo "ABORT ref silent - playback failed"; exit 1; }
import sys, numpy as np
d=np.fromfile(sys.argv[1],dtype='<i4',offset=44).astype(np.float64)/2**31
rms=20*np.log10(np.sqrt((d**2).mean())+1e-12)
print(f"ref RMS {rms:.1f} dBFS peak {20*np.log10(np.abs(d).max()+1e-12):.1f}")
sys.exit(0 if rms>-60 else 1)
PY
  fi
  ssh $SP "rm -f /tmp/aecr/mic-$name.wav /tmp/aecr/ref-$name.wav" 2>/dev/null
  sleep 2
}

capture silence170 170 none 12
for vol in 200 210 220; do
  capture music$vol $vol music-loop48.raw 20
  capture speech$vol $vol speech48.raw 20
done
echo "=== captures done $(date) ==="
ls -l "$OUT"
