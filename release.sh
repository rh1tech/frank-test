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
# One image per board, video output and boot clock, named for the board as
# it is printed on it - the names and the boards released are in
# tools/release_matrix.py, the pins in frank-sdk's board files:
#
#   <board>_<output>_<mhz>_frank-test_<ver>.uf2
#
#   board    megafrank, frankpga_b, franknext_b_master, ...
#   output   each video output the board wires: hdmi, vga, composite (the
#            8-pin encoder) or cvbs (one pin)
#   mhz      252, 378 or 504 for hdmi and vga; composite runs at 504 and
#            cvbs at 315 only. A board marked unstable above a clock in its
#            board file is not built there.
#
# Each image is its board's: detection reports what it sees and the board
# the image was built for is the one it tests.
#
# The link peers, for the two-processor boards, in the same three clocks -
# the link is timed from clk_sys on both sides, so the slave's clock must
# be the master's. The Core 2's slave image is also FRANK Next rev A's, and
# is released under both names:
#
#   frankcore2_slave_<mhz>_frank-test_<ver>.uf2
#   franknext_a_slave_<mhz>_frank-test_<ver>.uf2
#   franknext_b_slave_<mhz>_frank-test_<ver>.uf2   (mirrored link, RM2)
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

# The matrix: "<ID> <name> <output> <mhz>" a line (tools/release_matrix.py).
MATRIX="$(python3 "$SCRIPT_DIR/tools/release_matrix.py" "$SCRIPT_DIR/frank-sdk/boards")"

while read -r id name out mhz; do
    [[ -z "$id" ]] && continue
    lid="$(echo "$id" | tr '[:upper:]' '[:lower:]')"
    build_one "${name}_${out}_${mhz}" app "app/build-rel/${lid}-${out}-${mhz}" "frank_${lid}" \
              frank-test "${name}_${out}_${mhz}_frank-test_${VERSION_DOT}.uf2" \
              -DFRANK_VIDEO_OUT="$out" -DFRANK_BOOT_MHZ="$mhz" -DFRANK_ALLOW_UNSTABLE=ON
done <<< "$MATRIX"

# The slaves: built once a clock, copied under each name that runs it.
SLAVES="$(python3 "$SCRIPT_DIR/tools/release_matrix.py" --slaves)"
while read -r sid first rest; do
    lid="$(echo "$sid" | tr '[:upper:]' '[:lower:]')"
    opts=(); [[ "$sid" == "SB" ]] && opts=(-DSLAVE_NEXT_B=ON)
    board=frank_core2u_slave; [[ "$sid" == "SB" ]] && board=frank_next_b_slave
    for mhz in 252 378 504; do
        out="${first}_${mhz}_frank-test_${VERSION_DOT}.uf2"
        build_one "${first}_${mhz}" slave "slave/build-rel/${lid}-${mhz}" "$board" \
                  frank-core2u-slave "$out" ${opts[@]+"${opts[@]}"} -DCPU_SPEED="$mhz"
        for n in $rest; do
            [[ -f "$RELEASE_DIR/$out" ]] || continue
            cp "$RELEASE_DIR/$out" "$RELEASE_DIR/${n}_${mhz}_frank-test_${VERSION_DOT}.uf2"
            SUCCEEDED+=("${n}_${mhz}_frank-test_${VERSION_DOT}.uf2")
        done
    done
done <<< "$SLAVES"

echo ""
echo "────────────────────────────────────────────────────────────"
for f in "${SUCCEEDED[@]:-}"; do [[ -n "$f" ]] && echo -e "  ${GREEN}✓${NC} $f"; done
for f in "${FAILED[@]:-}";    do [[ -n "$f" ]] && echo -e "  ${RED}✗${NC} $f"; done
[[ ${#FAILED[@]} -eq 0 ]] || exit 1

echo ""
echo -e "${GREEN}Release ${VERSION_DOT} in release/${NC}"
