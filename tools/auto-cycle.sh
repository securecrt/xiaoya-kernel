#!/bin/bash
# auto-cycle.sh - autonomous flash/boot/verify cycle for xiaoya mainline.
#
# Closed loop, no human at the serial console:
#   1. stage image (NFS export dir preferred, ssh fallback)
#   2. self-flash into recovery (mtd3) from the running mainline system
#   3. ssh reboot, spam Ctrl-C over tmux/minicom to stop in U-Boot
#   4. imgread dtb/kernel from recovery + bootm (bootcmd NOT modified)
#   5. wait for SSH, run verification checklist
#
# Usage:
#   tools/auto-cycle.sh [image]           # default /tmp/boot-mainline.img
#   AMP_TEST=1 tools/auto-cycle.sh        # also run low-volume amp-test
#   TMUX_SESSION=0 SPEAKER_IP=10.0.0.111 tools/auto-cycle.sh
#
# Every step has a timeout. On failure the script stops where it is
# (speaker left in its current state) and prints the tmux pane tail.
# Stock boot partition is never touched: power-cycle returns to stock.
set -u

IMG="${1:-/tmp/boot-mainline.img}"
SPEAKER_IP="${SPEAKER_IP:-10.0.0.111}"
TMUX_SESSION="${TMUX_SESSION:-0}"
NFS_DIR="${NFS_DIR:-$HOME/xiaoya-rootfs}"
AMP_TEST="${AMP_TEST:-0}"
SSH_OPTS="-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o ConnectTimeout=5 -o LogLevel=ERROR"
REMOTE_PATH="/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*"; }
pane_tail() {
    echo "----- tmux pane tail (session $TMUX_SESSION) -----"
    tmux capture-pane -t "$TMUX_SESSION" -p -S -60 2>/dev/null | tail -40
    echo "----- end pane -----"
}
die() { log "FAIL: $*"; pane_tail; exit 1; }
speaker() { timeout 60 ssh $SSH_OPTS "root@$SPEAKER_IP" "export PATH=$REMOTE_PATH; $1"; }

# --- 0. preflight ---------------------------------------------------
[ -f "$IMG" ] || die "image not found: $IMG"
SIZE=$(stat -c %s "$IMG")
[ "$SIZE" -le 16777216 ] || die "image $SIZE bytes > 16MiB recovery slot"
SHA=$(sha256sum "$IMG" | awk '{print $1}')
log "image=$IMG size=$SIZE sha256=$SHA"
tmux has-session -t "$TMUX_SESSION" 2>/dev/null \
    || die "tmux session '$TMUX_SESSION' not found (minicom must be running there)"
speaker "echo SPEAKER_OK" | grep -q SPEAKER_OK \
    || die "speaker mainline SSH not reachable at $SPEAKER_IP"

# --- 1. stage image: NFS preferred, ssh fallback --------------------
REMOTE_IMG=""
if [ -d "$NFS_DIR" ]; then
    cp "$IMG" "$NFS_DIR/boot-mainline.img" && chmod 644 "$NFS_DIR/boot-mainline.img"
    if speaker "mount | grep -q 'on /mnt/nfs' && sha256sum /mnt/nfs/boot-mainline.img" \
            | grep -q "^$SHA"; then
        REMOTE_IMG="/mnt/nfs/boot-mainline.img"
        log "staged via NFS: $REMOTE_IMG (hash verified on speaker)"
    elif speaker "mount | grep -qE 'on / type nfs' && sha256sum /boot-mainline.img" \
            | grep -q "^$SHA"; then
        # Running from the NFS rootfs itself: the export is /.
        REMOTE_IMG="/boot-mainline.img"
        log "staged via NFS root: $REMOTE_IMG (hash verified on speaker)"
    else
        log "NFS staging not usable (not mounted or hash mismatch), falling back to ssh"
    fi
fi
if [ -z "$REMOTE_IMG" ]; then
    timeout 120 ssh $SSH_OPTS "root@$SPEAKER_IP" 'cat > /tmp/boot-mainline.img' < "$IMG" \
        || die "ssh transfer failed"
    speaker "sha256sum /tmp/boot-mainline.img" | grep -q "^$SHA" \
        || die "transferred image hash mismatch on speaker"
    REMOTE_IMG="/tmp/boot-mainline.img"
    log "staged via ssh: $REMOTE_IMG (hash verified on speaker)"
fi

# --- 2. self-flash (verifies readback, never reboots on failure) ----
log "self-flash $REMOTE_IMG ..."
speaker "self-flash $REMOTE_IMG $SHA" || die "self-flash failed - NOT rebooting"
log "self-flash OK"

# --- 3. reboot + Ctrl-C into U-Boot ---------------------------------
log "rebooting speaker, interrupting U-Boot via tmux Ctrl-C ..."
timeout 15 ssh $SSH_OPTS "root@$SPEAKER_IP" \
    "export PATH=$REMOTE_PATH; reboot" >/dev/null 2>&1 &
REBOOT_PID=$!
FOUND=0
for i in $(seq 1 150); do            # up to ~45s of Ctrl-C spam
    tmux send-keys -t "$TMUX_SESSION" C-c 2>/dev/null
    sleep 0.3
    if tmux capture-pane -t "$TMUX_SESSION" -p 2>/dev/null | grep -q 'axg_s420_v1#'; then
        FOUND=1; break
    fi
done
wait $REBOOT_PID 2>/dev/null
[ "$FOUND" = 1 ] || die "U-Boot prompt axg_s420_v1# not seen after reboot"
sleep 1   # let any queued Ctrl-C drain
tmux send-keys -t "$TMUX_SESSION" Enter
sleep 1
log "in U-Boot"

# --- 4. boot recovery slot ------------------------------------------
send_uboot() {
    log "uboot: $1"
    tmux send-keys -t "$TMUX_SESSION" "$1" Enter
    sleep "${2:-2}"
}
send_uboot "imgread dtb recovery 0x1000000" 2
send_uboot "imgread kernel recovery 0x1080000" 3
send_uboot "bootm 0x1080000" 5

# --- 5. wait for SSH -------------------------------------------------
log "waiting for SSH at $SPEAKER_IP (up to 120s) ..."
UP=0
for i in $(seq 1 24); do
    sleep 5
    if speaker "echo SSH_OK" 2>/dev/null | grep -q SSH_OK; then UP=1; break; fi
done
[ "$UP" = 1 ] || die "SSH did not come up within 120s"
log "SSH up"

# --- 6. verification checklist ---------------------------------------
FAIL=0
check() {  # check <name> <remote-cmd>
    if out=$(speaker "$2" 2>&1); then
        log "PASS $1: $(echo "$out" | head -1)"
    else
        log "FAIL $1: $(echo "$out" | head -3 | tr '\n' ' ')"
        FAIL=1
    fi
}
check "kernel"      "uname -a"
check "nfs-mounted" "mount | grep -E 'on (/|/mnt/nfs) type nfs'"
check "nfs-ls"      "ls /mnt/nfs 2>/dev/null || ls -la /sbin/init"
check "ecc-failures" "test \"\$(cat /sys/class/mtd/mtd3/ecc_failures)\" = 0 && echo ecc_failures=0"
check "recovery-hash" "test \"\$(nanddump -l $SIZE /dev/mtd3 2>/dev/null | sha256sum | awk '{print \$1}')\" = $SHA && echo recovery sha256 matches"
if [ "$AMP_TEST" = 1 ]; then
    check "amp-test" "amp-test"
else
    log "SKIP amp-test (set AMP_TEST=1 to run, low volume)"
fi

pane_tail
if [ "$FAIL" = 0 ]; then
    log "AUTO-CYCLE OK - image $SHA running and verified"
    exit 0
else
    die "verification failures above (speaker left running mainline)"
fi
