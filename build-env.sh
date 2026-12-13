# source me
export XK=$HOME/workspace/xiaoya-kernel
export PATH=$XK/host-tools/root/usr/bin:$XK/toolchain/current/bin:$PATH
export BISON_PKGDATADIR=$XK/host-tools/root/usr/share/bison
export M4=$XK/host-tools/root/usr/bin/m4
export ARCH=arm64
export CROSS_COMPILE=aarch64-linux-
export KBUILD_BUILD_USER=xiaoya
export KBUILD_BUILD_HOST=m1
MAKE="make -C $XK/src/linux-7.3.8 O=$XK/build ARCH=arm64 CROSS_COMPILE=aarch64-linux- KCFLAGS=-mtune=cortex-a53"
