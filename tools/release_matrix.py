#!/usr/bin/env python3
#
# FRANK universal test firmware
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
# https://github.com/rh1tech/frank-test
# SPDX-License-Identifier: GPL-3.0-or-later
#
# release_matrix.py — the images a release builds, one "<ID> <name> <output>
# <mhz>" a line, from frank-sdk's board files. <name> is what the release
# file starts with: the board's name as printed on it, so a user finds the
# file by reading the board, not by knowing its frank-sdk code.
#
#   tools/release_matrix.py [frank-sdk/boards]
#   tools/release_matrix.py --slaves      the link slaves, "<ID> <name>..."
#
# Every board in NAMES - the RP2350 boards released, a link slave under each
# master it serves;
# each video output it wires; hdmi and vga at 252, 378 and 504 MHz, the
# 8-pin composite at 504, the one-pin composite (cvbs) at 315 - and no
# clock above the one a board file's status note puts as its limit
# ("378 at most").

import glob
import os
import re
import sys

import yaml

NAMES = {
    "M2": "frankm2",
    "PA": "frankpga_a",
    "PB": "frankpga_b",
    "MF": "megafrank",
    "MN": "frankmini",
    "MC": "microfrank",
    "OS": "frankoldskool",
    "C2": "frankcore2_master",
    "NA": "franknext_a_master",
    "NB": "franknext_b_master",
    "ZX": "frankzx",
    "FN": "franknano",
    "FZ": "frankz0",
    "XT": "xt8086",
    "M1": "murmulator1",
    "Z0": "waveshare-rp2350-pizero",
    "OL": "olimex-rp2350pc",
    "OP": "olimex-pico-pc",
    "DV": "pimoroni-pico-dv",
    "AF": "adafruit-fruit-jam",
    "TW": "uktailwind",
}

# The link slaves: one image serves the Core 2 and FRANK Next rev A, so it
# is released under both names.
SLAVES = {
    "SL": ["frankcore2_slave", "franknext_a_slave"],
    "SB": ["franknext_b_slave"],
}

CLOCKS = {"hdmi": [252, 378, 504], "vga": [252, 378, 504],
          "composite": [504], "cvbs": [315]}


def matrix(boards_dir):
    for f in sorted(glob.glob(os.path.join(boards_dir, "*.yaml"))):
        b = yaml.safe_load(open(f))
        if b["id"] not in NAMES:
            continue
        m = re.search(r"(\d+) at most", b.get("status_note") or "")
        top = int(m.group(1)) if m else 504
        for out in ("hdmi", "vga", "composite", "cvbs"):
            if out not in (b.get("video") or {}):
                continue
            for mhz in CLOCKS[out]:
                if out == "cvbs" or mhz <= top:
                    yield b["id"], NAMES[b["id"]], out, mhz


if __name__ == "__main__":
    here = os.path.dirname(os.path.abspath(__file__))
    args = [a for a in sys.argv[1:] if a != "--slaves"]
    if "--slaves" in sys.argv:   # "<ID> <name>..." a line
        for sid, names in SLAVES.items():
            print(sid, *names)
        sys.exit(0)
    d = args[0] if args else os.path.join(here, "..", "frank-sdk", "boards")
    for row in matrix(d):
        print(*row)
