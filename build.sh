#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Crespo Tascón
#
# Builds MetalNext's three kernels from this source, for the Raspberry Pi 3 family (kernel8.img), the Pi 4 family
# (kernel8-rpi4.img) and the Pi 5 family (kernel_2712.img), and the Pi 4's armstub (armstub8-rpi4.bin, Circle's
# boot/armstub), into out/:
#   1. the Circle files that patches/circle changes, copied and patched into build/circle-patched/;
#   2. for each model, circle-stdlib assembled from the submodules in third_party/ (circle-stdlib, with circle,
#      circle-newlib and Circle's hostap in their places) in a copy of its own, build/rpi<model>/circle-stdlib,
#      configured and built there (newlib's archives in a fixed order, mk/newlib-objs.awk);
#   3. for each model, MetalNext itself (apps/metalnext), with the build ID in BUILD_ID;
#   4. the armstub, in the Pi 4's copy.
# Needs the Arm GNU Toolchain 15.2.Rel1 for aarch64-none-elf (TOOLCHAIN, below), make, patch and python3, and the
# submodules (README.md, "Building"). The files don't depend on the folder they are built in: with the same toolchain
# they are byte-identical to the release's. Build a fresh tree: a tree built before keeps its objects.
#     ./build.sh                    # TOOLCHAIN=/path/to/arm-gnu-toolchain ./build.sh, JOBS=4 ./build.sh
set -e
ROOT=$(cd "$(dirname "$0")" && pwd)
TOOLCHAIN=${TOOLCHAIN:-$HOME/opt/arm-gnu-toolchain-15.2.rel1-x86_64-aarch64-none-elf}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
APP=$ROOT/apps/metalnext
TP=$ROOT/third_party
FETCH="git submodule update --init --depth 1 (README.md, 'Building')"
[ -x "$TOOLCHAIN/bin/aarch64-none-elf-gcc" ] || { echo "toolchain not found: $TOOLCHAIN (set TOOLCHAIN)"; exit 1; }
case $ROOT in *[[:space:]]*) echo "the folder's path has a space: $ROOT"; exit 1;; esac
[ -f "$TP/circle-stdlib/configure" ] || { echo "circle-stdlib not found in $TP/circle-stdlib ($FETCH)"; exit 1; }
[ -f "$TP/circle/Rules.mk" ] || { echo "Circle not found in $TP/circle ($FETCH)"; exit 1; }
[ -f "$TP/circle-newlib/newlib/configure" ] || { echo "newlib not found in $TP/circle-newlib ($FETCH)"; exit 1; }
[ -f "$TP/hostap/COPYING" ] || { echo "hostap not found in $TP/hostap ($FETCH)"; exit 1; }
for d in mbedtls; do
	[ -n "$(ls -A "$TP/$d" 2>/dev/null)" ] || { echo "$d not found in $TP/$d ($FETCH)"; exit 1; }
done
export PATH="$TOOLCHAIN/bin:$PATH"

# 1. Circle's files our patches change, patched in copies (Circle itself is left as it is)
OUT=$ROOT/build/circle-patched
rm -rf "$OUT"
mkdir -p "$OUT"
for p in "$ROOT"/patches/circle/*.patch; do
	for t in $(sed -n 's|^+++ b/\([^	 ]*\).*|\1|p' "$p"); do
		if [ ! -f "$OUT/$t" ] && [ -f "$TP/circle/$t" ]; then
			mkdir -p "$(dirname "$OUT/$t")"
			cp "$TP/circle/$t" "$OUT/$t"
		fi
	done
	patch -s -p1 -d "$OUT" < "$p"
done

# 2. and 3. for each model: circle-stdlib with an 8 MB kernel area, in a copy of its own (circle-stdlib builds in its
#    tree, for one model at a time), the copy's paths mapped to third_party/circle-stdlib/... so the kernel doesn't
#    depend on the folder; newlib's documentation, which needs makeinfo, skipped. The Pi 3 family's Circle with
#    USE_USB_FIQ: its USB controller served by the FIQ, so keyboards and pads aren't lost to late interrupts (Circle
#    issue #756); a tree configured otherwise is made again. Then MetalNext for that model (its objects cleaned first:
#    the other model's).
DIST=$ROOT/out
rm -rf "$DIST"
mkdir -p "$DIST"
for MODEL in 3 4 5; do
	TREE=$ROOT/build/rpi$MODEL/circle-stdlib
	case $MODEL in 3) FIQ=1; OPT="-o USE_USB_FIQ";; *) FIQ=0; OPT=;; esac
	if [ ! -f "$TREE/Config.mk" ] || [ "$(grep -c -- -DUSE_USB_FIQ "$TREE/libs/circle/Config.mk")" != $FIQ ]; then
		rm -rf "$TREE"
		mkdir -p "$ROOT/build/rpi$MODEL"
		cp -a "$TP/circle-stdlib" "$TREE"
		rm -rf "$TREE/libs/circle" "$TREE/libs/circle-newlib"
		cp -a "$TP/circle" "$TREE/libs/circle"
		cp -a "$TP/circle-newlib" "$TREE/libs/circle-newlib"
		rm -rf "$TREE/libs/circle/addon/wlan/hostap"
		cp -a "$TP/hostap" "$TREE/libs/circle/addon/wlan/hostap"
		(cd "$TREE" && ./configure -r $MODEL -p aarch64-none-elf- --kernel-max-size 16 $OPT)
	fi
	NLMAKE=$TREE/build/circle-newlib/Makefile
	NLCFLAGS=$(sed -n 's/^CFLAGS_FOR_TARGET = //p' "$NLMAKE")
	NLCXXFLAGS=$(sed -n 's/^CXXFLAGS_FOR_TARGET = //p' "$NLMAKE")
	[ -n "$NLCFLAGS" ] && [ -n "$NLCXXFLAGS" ] || { echo "newlib's flags not found in $NLMAKE"; exit 1; }
	MAP="-ffile-prefix-map=$TREE/=third_party/circle-stdlib/"
	make -C "$TREE" -j"$JOBS" MAKEINFO=true CFLAGS_FOR_TARGET="$NLCFLAGS $MAP" CXXFLAGS_FOR_TARGET="$NLCXXFLAGS $MAP"
	#    newlib lists libc.a's and libm.a's members in awk's hash order, which differs between awks, and the order
	#    moves the kernel's layout: both made again in newlib's own folder with mk/newlib-objs.awk, which keeps the
	#    list's order, and installed again (newlib's top-level Makefile clears MAKEOVERRIDES: it can't come from above)
	NL=$TREE/build/circle-newlib/aarch64-none-circle/newlib
	rm -f "$NL/libc.a" "$NL/libm.a" "$NL/libg.a"
	make -C "$NL" AWK_UNIQUE_OBJS="awk -f $ROOT/mk/newlib-objs.awk" libc.a libm.a libg.a
	make -C "$NL" install-toollibLIBRARIES
	NLLIB=$TREE/install/aarch64-none-circle/lib
	rm -f "$NLLIB/libg.a"
	ln "$NLLIB/libc.a" "$NLLIB/libg.a"

	MV="AARCH=64 RASPPI=$MODEL PREFIX64=aarch64-none-elf- CIRCLE_STDLIB=$TREE"
	make -C "$APP" $MV clean > /dev/null
	make -C "$APP" -j"$JOBS" $MV RM_BUILD="$(cat "$ROOT/BUILD_ID")"
	case $MODEL in 3) KERNEL=kernel8.img;; 4) KERNEL=kernel8-rpi4.img;; 5) KERNEL=kernel_2712.img;; esac
	cp "$APP/$KERNEL" "$DIST/"
	cp "$APP"/*.map "$ROOT/build/rpi$MODEL/" 2>/dev/null || true	# the link map, kept for a comparison
done

# 4. the Pi 4's armstub (config.txt's [pi4] names it), from Circle's boot/armstub
ARMSTUB=$ROOT/build/rpi4/circle-stdlib/libs/circle/boot/armstub
make -C "$ARMSTUB" PREFIX64=aarch64-none-elf- armstub8-rpi4.bin
cp "$ARMSTUB/armstub8-rpi4.bin" "$DIST/"
ls -l "$DIST"
