#!/usr/bin/env python3
#
# FRANK universal test firmware
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
# https://github.com/rh1tech/frank-test
# SPDX-License-Identifier: GPL-3.0-or-later
#
# release_matrix.py — the images a release builds, one "<ID> <output> <mhz>"
# a line, from frank-sdk's board files.
#
#   tools/release_matrix.py [frank-sdk/boards]
#
# Every RP2350 board but the generic targets (GA, GB) and the link slaves;
# each video output it wires; hdmi and vga at 252, 378 and 504 MHz, the
# 8-pin composite at 504, the one-pin composite (cvbs) at 315 - and no
# clock above the one a board file's status note puts as its limit
# ("378 at most").

import glob
import os
import re
import sys

import yaml

CLOCKS = {"hdmi": [252, 378, 504], "vga": [252, 378, 504],
          "composite": [504], "cvbs": [315]}


def matrix(boards_dir):
    for f in sorted(glob.glob(os.path.join(boards_dir, "*.yaml"))):
        b = yaml.safe_load(open(f))
        if b.get("mcu") == "rp2040" or b.get("role") == "slave" or b["id"] in ("GA", "GB"):
            continue
        m = re.search(r"(\d+) at most", b.get("status_note") or "")
        top = int(m.group(1)) if m else 504
        for out in ("hdmi", "vga", "composite", "cvbs"):
            if out not in (b.get("video") or {}):
                continue
            for mhz in CLOCKS[out]:
                if out == "cvbs" or mhz <= top:
                    yield b["id"], out, mhz


if __name__ == "__main__":
    here = os.path.dirname(os.path.abspath(__file__))
    d = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "..", "frank-sdk", "boards")
    for row in matrix(d):
        print(*row)
