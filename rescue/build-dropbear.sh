#!/bin/sh
# Build the rescue dropbear: static aarch64, password auth
# compiled IN so that -B (allow blank password) works and
# ssh root@<ip> logs straight in with no key and no password
# (operator decision 2026-12-12; rescue is LAN-only and the
# serial console is passwordless root anyway).
# The main-system dropbear in dropbear-build/ stays pubkey-only;
# this build is separate and only used by build-rescue.sh.
#
# Password auth needs crypt(), which the cross toolchain's glibc
# does not provide (no libcrypt). rescue/crypt-sha512.c is a
# small $6$ SHA-512-crypt implementation, verified against the
# host libcrypt; it is archived as a private libcrypt.a together
# with libtomcrypt's SHA-512 so configure finds crypt in -lcrypt
# and the final link resolves either way the archive scan falls.
set -eu
XK="$HOME/workspace/xiaoya-kernel"
. "$XK/build-env.sh"
SRC="$XK/rescue/dropbear-build/dropbear-2024.86"
mkdir -p "$XK/rescue/dropbear-build" "$XK/rescue/bin"
if [ ! -d "$SRC" ]; then
    tar -xjf "$XK/dropbear-build/dropbear-2024.86.tar.bz2" \
        -C "$XK/rescue/dropbear-build"
fi
cat > "$SRC/localoptions.h" <<'EOF'
#define DROPBEAR_SVR_PASSWORD_AUTH 1
#define DROPBEAR_CLI_PASSWORD_AUTH 0
EOF

# Private libcrypt.a: our crypt() + the SHA-512 it calls.
OBJ="$XK/rescue/bin/.crypt-obj"
rm -rf "$OBJ"; mkdir -p "$OBJ"
aarch64-linux-gcc -Os -Wall -c "$XK/rescue/crypt-sha512.c" \
    -o "$OBJ/crypt-sha512.o"
# sha512.c includes dropbear options.h, which requires
# HAVE_CRYPT once password auth is on; we are that crypt().
aarch64-linux-gcc -Os -DHAVE_CRYPT=1 \
    -I"$SRC" -I"$SRC/src" -I"$SRC/libtomcrypt/src/headers" \
    -c "$SRC/libtomcrypt/src/hashes/sha2/sha512.c" \
    -o "$OBJ/sha512.o"
aarch64-linux-gcc -Os -DHAVE_CRYPT=1 \
    -I"$SRC" -I"$SRC/src" -I"$SRC/libtomcrypt/src/headers" \
    -c "$SRC/libtomcrypt/src/misc/crypt/crypt_argchk.c" \
    -o "$OBJ/crypt_argchk.o"
rm -f "$XK/rescue/bin/libcrypt.a"
aarch64-linux-ar rcs "$XK/rescue/bin/libcrypt.a" "$OBJ"/*.o
rm -rf "$OBJ"

cd "$SRC"
LDFLAGS="-L$XK/rescue/bin" ./configure --host=aarch64-linux \
    --disable-zlib --disable-syslog --enable-static \
    CC=aarch64-linux-gcc >/tmp/rescue-dropbear-configure.log 2>&1
grep -q "^#define HAVE_CRYPT 1" config.h || {
    echo "build-dropbear: configure did not find crypt()" >&2
    exit 1; }
make -j32 dropbear dropbearkey >/tmp/rescue-dropbear-make.log 2>&1
aarch64-linux-strip dropbear dropbearkey
cp dropbear dropbearkey "$XK/rescue/bin/"
ls -l "$XK/rescue/bin/"
echo "rescue dropbear built (blank-password capable, static)"
