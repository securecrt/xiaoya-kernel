#!/bin/sh
# Far-field wake sample capture. Usage: capture_far.sh <1|3|5> [seconds]
# User shouts wake word 10x at that distance during the window.
# Pulls raw 4ch + beam/AEC mono from speaker to data/far/ (local only).
set -eu
D=$1; SEC=${2:-40}; LABEL="far${D}m"
mkdir -p "$(dirname "$0")/data/far"
ssh root@10.0.0.111 "echo $LABEL > /run/xiaoya-capture.label"
echo "capturing $LABEL for ${SEC}s - shout now"
sleep "$SEC"
ssh root@10.0.0.111 "rm -f /run/xiaoya-capture.label; sleep 1"
for ext in 4ch.s16 mono.s16 meta; do
  ssh root@10.0.0.111 "cat /tmp/capture-$LABEL.$ext" > "$(dirname "$0")/data/far/capture-$LABEL.$ext"
done
ls -lh "$(dirname "$0")/data/far/capture-$LABEL."*
