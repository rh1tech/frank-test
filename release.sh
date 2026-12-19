#!/usr/bin/env bash
#
# FRANK universal test firmware
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
# https://github.com/rh1tech/frank-test
# SPDX-License-Identifier: GPL-3.0-or-later
#
# release.sh — build the release UF2s and stamp the version.
#
# Eight images come out of this:
#
#   rp2350a_hdmi, rp2350a_vga
#            the test firmware for the 30-GPIO package
#   rp2350b_hdmi, rp2350b_vga
#            the test firmware for the 48-GPIO package
#   xt8086   the same program again, for a board with no console UART
#            and its microSD where the rest of the fleet's is not
#   next     the same program again, for the FRANK Next master and for
#            FRANK ZX, whose consoles moved because their microSD took
#            GP0/GP1
#   z0       the same program again, for FRANK Z0: console on the Pi
#            header's UART, and the USB HID host on its PIO-USB port
#   slave    the link peer. The inter-processor link cannot be tested from
#            one end: "Processor link" and "Slave reset" report no answer
#            unless the other chip is running this. One image serves the
#            Core 2, Core 2U and FRANK Next slaves alike.
#
# The first seven are the same program. Which one a board takes depends
# on the silicon in it, on where its console is and on which video
# socket is in use, and the README has the table.
#
# Video is not detected. An image opens the output it was built for and
# the Video menu switches it, so rp2350a and rp2350b - the packages with
# boards that wire both - come as an _hdmi and a _vga image each. The
# others serve boards with one output and are built for it: next and z0
# for HDMI, xt8086 for VGA.
#
# Usage: ./release.sh [VERSION]
#   VERSION   e.g. "1.00". Prompted with the next minor if omitted.
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

# Locates the SDK, and rejects a stale PICO_SDK_PATH rather than trusting
# it — an exported path to a moved checkout is the usual cause of a
# CMake failure that looks like a broken build script.
# shellcheck source=sdk_env.sh
source ./sdk_env.sh

GREEN='\033[0;32m'; RED='\033[0;31m'; CYAN='\033[0;36m'; NC='\033[0m'

VERSION_FILE="version.txt"

# ---- work out the version -------------------------------------------
LAST_MAJOR=1; LAST_MINOR=0
if [[ -f "$VERSION_FILE" ]]; then
    read -r LAST_MAJOR LAST_MINOR < "$VERSION_FILE"
fi
NEXT_MAJOR=$((10#$LAST_MAJOR))
NEXT_MINOR=$((10#$LAST_MINOR + 1))
if [[ $NEXT_MINOR -ge 100 ]]; then NEXT_MAJOR=$((NEXT_MAJOR + 1)); NEXT_MINOR=0; fi
DEFAULT_VERSION="${NEXT_MAJOR}.$(printf '%02d' $NEXT_MINOR)"

if [[ $# -ge 1 ]]; then
    INPUT_VERSION="$1"
else
    read -r -p "Version [default: $DEFAULT_VERSION]: " INPUT_VERSION
    INPUT_VERSION="${INPUT_VERSION:-$DEFAULT_VERSION}"
fi

MAJOR="${INPUT_VERSION%%.*}"
MINOR="${INPUT_VERSION##*.}"
MAJOR=$((10#$MAJOR)); MINOR=$((10#$MINOR))
if [[ $MAJOR -lt 0 || $MINOR -lt 0 || $MINOR -ge 100 ]]; then
    echo -e "${RED}Version must be MAJOR.MM with MM in 00-99${NC}" >&2
    exit 1
fi

VERSION_DOT="${MAJOR}.$(printf '%02d' $MINOR)"
VERSION_US="${MAJOR}_$(printf '%02d' $MINOR)"

echo -e "${GREEN}Building release ${VERSION_DOT}${NC}"

# Written before the build, not after: the firmware reads this file at
# configure time to stamp its own banner, so the binary and the filename
# can never disagree about what they are.
echo "$MAJOR $MINOR" > "$VERSION_FILE"

RELEASE_DIR="$SCRIPT_DIR/release"
mkdir -p "$RELEASE_DIR"

JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"

SUCCEEDED=(); FAILED=()

build_one() {
    local label="$1" src="$2" builddir="$3" board="$4" target="$5" out="$6"
    shift 6   # the rest: extra cmake options

    echo ""
    echo "────────────────────────────────────────────────────────────"
    echo -e "${CYAN}Building: $out${NC}"

    rm -rf "$builddir"
    if cmake -S "$src" -B "$builddir" -DPICO_BOARD="$board" "$@" >/dev/null 2>&1 \
       && cmake --build "$builddir" -j"$JOBS" >/dev/null 2>&1 \
       && [[ -f "$builddir/${target}.uf2" ]]; then
        cp "$builddir/${target}.uf2" "$RELEASE_DIR/$out"
        echo -e "  ${GREEN}ok${NC} → release/$out"
        SUCCEEDED+=("$out")
    else
        echo -e "  ${RED}failed${NC}: $label"
        FAILED+=("$label")
    fi
}

# Eight images, and the split is by silicon and video socket rather than
# by board — with three exceptions: xt8086, next and z0.
#
# The test firmware is one program: it works out which board it is on at
# run time, so what a build has to get right is the package and the
# output to open. Every RP2350A target takes an rp2350a image and every
# RP2350B target an rp2350b one, _hdmi or _vga by the socket in use. Flashing the wrong one does not misbehave subtly
# — it hard-faults on the first access to a GPIO the package does not
# have — so the names say the package, not a board.
#
# xt8086 and frank_next are the exceptions, and neither because it does
# anything differently at run time: everything peculiar about those
# boards is in their descriptors, as it should be. What a board header
# decides, and detection cannot, is where the console UART goes — and
# frank_b's answer is GP0/GP1, which on xt8086 are the 8086's AD0 and
# AD1 and on frank_next are the microSD's CMD and CLK. An rp2350b image
# would put every printf on a live CPU's address bus in the first case
# and on a card's command line in the second, so each gets an image
# whose console is where its own header says: nowhere for xt8086, whose
# current revision took its old console TX for the right audio channel,
# and GP46/GP45 for frank_next. frank_zx wires J2 the same way and takes
# the next image rather than a sixth, and so does FRANK Next rev B (J10):
# detection tells the two revisions apart.
#
# FRANK Z0 does get one, and not for the console alone. GP0/GP1 are bare
# header pins there, so rp2350b runs on it harmlessly; but the board's
# native USB is device-only, so the keyboard has to be on its PIO-USB
# port, and in TinyUSB that replaces the native host at compile time.
# Its image puts the host there, the CDC console on the native port and
# the UART console on the Pi header's GP8/GP9.
#
# The slave image is a different program: the link peer that the Core 2,
# the Core 2U and now the FRANK Next masters talk to. It is RP2350A, but
# it is listed separately because you flash it for a different reason.
# One image covers all three — the slave halves of those boards are
# pin-identical, which is why the program can name its pins in a header
# rather than detect them.
for out in hdmi vga; do
    build_one "rp2350a_${out}" app app/build-rel-a-${out} frank_ga \
              frank-test       "frank-test_${VERSION_US}_rp2350a_${out}.uf2" \
              -DFRANK_VIDEO_OUT=${out}
    build_one "rp2350b_${out}" app app/build-rel-b-${out} frank_gb \
              frank-test       "frank-test_${VERSION_US}_rp2350b_${out}.uf2" \
              -DFRANK_VIDEO_OUT=${out}
done
build_one "xt8086"  app   app/build-rel-xt  frank_xt \
          frank-test           "frank-test_${VERSION_US}_xt8086.uf2" \
          -DFRANK_VIDEO_OUT=vga
build_one "next"    app   app/build-rel-next frank_na \
          frank-test           "frank-test_${VERSION_US}_next.uf2" \
          -DFRANK_VIDEO_OUT=hdmi
build_one "z0"      app   app/build-rel-z0  frank_fz \
          frank-test           "frank-test_${VERSION_US}_z0.uf2" \
          -DFRANK_VIDEO_OUT=hdmi
# FRANK Nano: the rp2350a image would run it, but its keyboard port is
# PIO-USB on GP20/21, which only an image built for it has.
build_one "nano"    app   app/build-rel-nano frank_fn \
          frank-test           "frank-test_${VERSION_US}_nano.uf2" \
          -DFRANK_VIDEO_OUT=hdmi
# Waveshare RP2350-PiZero: the rp2350b image runs it; this one has the
# keyboard host on its PIO-USB socket (and no PS/2).
build_one "z0pa"    app   app/build-rel-z0pa frank_z0 \
          frank-test           "frank-test_${VERSION_US}_z0pa.uf2" \
          -DFRANK_VIDEO_OUT=hdmi
build_one "slave"   slave slave/build-release frank_core2u_slave \
          frank-core2u-slave   "frank-test_${VERSION_US}_slave.uf2"
# FRANK Next rev B's slave: its mirrored link wiring (common/frank_next_b_slave.h)
# and the RM2 on GP26-29 (boards/frank_next_b_slave.h).
build_one "slave_b" slave slave/build-release-b frank_next_b_slave \
          frank-core2u-slave   "frank-test_${VERSION_US}_slave_b.uf2" -DSLAVE_NEXT_B=ON

echo ""
echo "────────────────────────────────────────────────────────────"
for f in "${SUCCEEDED[@]:-}"; do [[ -n "$f" ]] && echo -e "  ${GREEN}✓${NC} $f"; done
for f in "${FAILED[@]:-}";    do [[ -n "$f" ]] && echo -e "  ${RED}✗${NC} $f"; done
[[ ${#FAILED[@]} -eq 0 ]] || exit 1

echo ""
echo -e "${GREEN}Release ${VERSION_DOT} in release/${NC}"
