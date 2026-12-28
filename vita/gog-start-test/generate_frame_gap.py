"""Block pages for the code of one picture between the regions (11.41, frame_gap.c).

The frame function of the game (swrMain2_GuiAdvance), the parts of swrMain_RunFrame outside the tick and the viewport and the message
loop of Window_Main ran on the emulator only. They become blocks of the dispatcher, with the same lifter as its other pages
(generate_race_tick.py), in a file of their own: the pages of the template keep their profile.

The calls in BLOCK_CALLS stay blocks although a whole-function translation of the target exists. Such a translation would wait for a
region (the tick inside swrMain_RunFrame) or for the end of the picture (Flip inside stdDisplay_Update), beyond the end of the gap.

    python3 generate_frame_gap.py SWEP1RCR.EXE SW_RACER_RE/src PCRECOMP OUTPUT_DIRECTORY
"""

import re
import sys
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from tempfile import TemporaryDirectory

import generate_race_tick as tick

# First and last address of each piece, without the menu prelude and the tick (regions of their own). The end of the message loop
# (0x49ce31, WM_QUIT) stays with the emulator.
# swrSound_LoadSound (0x422ac0): on_race_voice (gog_start.c) hooks a call in its middle. The translation of the function runs across that
# address, the blocks stop there. frame_gap.c makes the function a special address, so that translations leave to the loop at its call.
RANGES = ((0x422AC0, 0x422D06), (0x423580, 0x42358C), (0x4235A6, 0x42383B), (0x445980, 0x44598F), (0x445A05, 0x445A46), (0x489CD0, 0x489D13),
          (0x49CDDE, 0x49CE2F))
# Where frame_gap.c starts, besides return addresses and jump targets (block starts anyway).
STARTS = {0x4235A6, 0x423723, 0x445A05, 0x445A1F, 0x49CDDE}
# Hooks inside blocks: the menu timing of gog_start.c (menu_span_pc).
STARTS |= {0x4235AF, 0x4236FE}
# on_race_voice: the hook and the address it goes on at.
STARTS |= {0x422BDF, 0x422CC2}
# 11.44: the two calls around the face lists as well. In a menu the lists are a region, and the gap goes on behind them inside these functions.
BLOCK_CALLS = {0x445980, 0x489AB0, 0x48DCE0, 0x48DD80}

CASE = re.compile(r"^case 0x([0-9a-f]{8})u:$", re.MULTILINE)
LINKED = re.compile(r"if \((?:race_tick_chain_calls && )?links\) \{ --links; goto link_[0-9a-f]{8}; \} ")


def frame_blocks(exe, symbols, checkout):
    """{address: lines} of all blocks inside RANGES."""
    # compile_tick stops at the end of the tick and of the menu prelude, where the frame goes on.
    tick.END = tick.MENU_PRELUDE_END = 0
    roots = STARTS | {low for low, _ in RANGES}
    blocks = {}
    with TemporaryDirectory(prefix="racer-gap-lift-") as trial, redirect_stdout(StringIO()):
        tick.compile_tick(exe, symbols, Path(trial) / "no-profile", checkout, Path(trial), "--flow", roots, view_private=False)
        for page in {low >> 12 for low, _ in RANGES}:
            text = (Path(trial) / f"page_{page:x}.c").read_text()
            found = list(CASE.finditer(text))
            for this, following in zip(found, found[1:] + [None]):
                address = int(this[1], 16)
                if any(low <= address <= high for low, high in RANGES):
                    end = following.start() if following else text.index("default: return false;")
                    body = LINKED.sub("", text[this.end():end])
                    blocks[address] = [line for line in body.splitlines() if line.strip() and not line.startswith("link_")]
    return blocks


def main():
    game, symbols, checkout, out = map(Path, sys.argv[1:5])
    blocks = frame_blocks(game.read_bytes(), symbols, checkout)
    missing = {address for address in STARTS if address not in blocks}
    if missing:
        raise SystemExit("frame gap: no block at " + ", ".join(f"{address:08x}" for address in sorted(missing)))
    lines = ['#include "race_tick_cpu.h"', "", "void race_tick_gap_block_call(CPU *c, uint32_t target);", "",
             "bool race_tick_gap_page(CPU *c)", "{", "    switch (c->eip) {"]
    replaced = 0
    for address, body in sorted(blocks.items()):
        lines.append(f"    case 0x{address:08x}u:")
        for line in body:
            for target in BLOCK_CALLS:
                call = f"race_tick_call(c, 0x{target:08X}u)"
                if call in line:
                    line = line.replace(call, f"race_tick_gap_block_call(c, 0x{target:08X}u)")
                    replaced += 1
            if "goto " in line:
                raise SystemExit(f"frame gap: unexpected link in block {address:08x}")
            lines.append("    " + line)
    if replaced != 5:
        raise SystemExit(f"frame gap: {replaced} calls instead of 5 stay blocks")
    lines.extend(["    default: return false;", "    }", "}"])
    out.mkdir(parents=True, exist_ok=True)
    tick.update(out / "frame_gap_pages.c", "\n".join(lines) + "\n")
    print(f"Frame gap: {len(blocks)} blocks")


if __name__ == "__main__":
    main()
