#!/bin/sh
# Offline golden tests on the desktop build host (host gcc +
# the forked SpeexDSP host build from ../aec/build-aec.sh,
# per-mic residual patch included). Locks the baseline measured
# from beam.h/agc.h + original AEC params; see golden_test.c.
set -eu
cd "$(dirname "$0")"
OUT="$(mktemp -d)/golden_test"
[ -f ../aec/build-host/libspeexdsp.a ] || {
    echo "missing ../aec/build-host/libspeexdsp.a; run ../aec/build-aec.sh" >&2
    exit 1; }
gcc -O2 -Wall -Wextra -I../aec/include -o "$OUT" \
    golden_test.c fe_common.c capture.c aec_mc.c beam_freq.c \
    selector.c vad.c gain.c ipc.c frontend_config.c \
    mww_frontend.c ../aec/build-host/libspeexdsp.a -lm -lpthread
"$OUT"
