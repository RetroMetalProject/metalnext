#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Crespo Tascón
"""One of rmui's Terminus bitmap fonts (tools/psf2c.py's headers in components/rmui/fonts/) as a WOFF2 web font for
the file server's page: every pixel a square, a row's runs merged into rectangles and equal runs in
consecutive rows merged downwards, so the browser draws the device's own letters, crisp at whole multiples of the
cell. Needs fontTools (and brotli for WOFF2); only to make the fonts again: they are kept in components/rmnetui/web/.

    tools/bitmap2woff.py FONT.h WIDTH HEIGHT BASELINE FAMILY OUT.woff2

BASELINE: the row under the capitals (Terminus 16: 12; 24: 19; 32: 26), or `auto`: the row under the digit 0. FONT.h:
components/rmui/fonts/' headers, or tools/psf2c.py's output for another of console-setup's Terminus sizes.
"""
import re
import sys

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen


def main():
    if len(sys.argv) != 7:
        sys.exit(__doc__)
    src, W, H, family, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[5], sys.argv[6]
    data = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', open(src).read().split('[] = {', 1)[1])]
    bpr = (W + 7) // 8
    per = bpr * H
    if sys.argv[4] == 'auto':                 # the row under the digit 0
        zero = ord('0') - 0x20
        BASE = 1 + max(r for r in range(H) if any(data[zero * per + r * bpr + b] for b in range(bpr)))
    else:
        BASE = int(sys.argv[4])
    count = len(data) // per                  # U+0020 onwards (Latin-1)
    px = 1024 // H                            # units a pixel: the em is the cell's height
    ascent, descent = BASE * px, -(H - BASE) * px

    order, cmap, outlines = ['.notdef'], {}, {'.notdef': TTGlyphPen(None).glyph()}
    for g in range(count):
        rows = []
        for r in range(H):
            bits = 0
            for b in range(bpr):
                bits = bits << 8 | data[g * per + r * bpr + b]
            runs, x = [], 0
            while x < W:
                if bits >> (bpr * 8 - 1 - x) & 1:
                    x0 = x
                    while x < W and bits >> (bpr * 8 - 1 - x) & 1:
                        x += 1
                    runs.append((x0, x))
                else:
                    x += 1
            rows.append(runs)
        rects, open_ = [], {}
        for r, runs in enumerate(rows + [[]]):
            still = {run: open_.pop(run, r) for run in runs}
            rects += [(run[0], top, run[1], r) for run, top in open_.items()]
            open_ = still
        pen = TTGlyphPen(None)
        for x0, r0, x1, r1 in rects:          # clockwise, as TrueType's outer contours
            yt, yb = ascent - r0 * px, ascent - r1 * px
            pen.moveTo((x0 * px, yt))
            pen.lineTo((x1 * px, yt))
            pen.lineTo((x1 * px, yb))
            pen.lineTo((x0 * px, yb))
            pen.closePath()
        name = f'uni{0x20 + g:04X}'
        order.append(name)
        cmap[0x20 + g] = name
        outlines[name] = pen.glyph()

    fb = FontBuilder(H * px, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap(cmap)
    fb.setupGlyf(outlines)
    glyf = fb.font['glyf']
    fb.setupHorizontalMetrics({n: (W * px, getattr(glyf[n], 'xMin', 0)) for n in order})
    fb.setupHorizontalHeader(ascent=ascent, descent=descent)
    fb.setupNameTable({'familyName': family, 'styleName': 'Regular'})
    fb.setupOS2(sTypoAscender=ascent, sTypoDescender=descent, sTypoLineGap=0, usWinAscent=ascent,
                usWinDescent=-descent, xAvgCharWidth=W * px, fsType=0)
    fb.setupPost(isFixedPitch=1)
    fb.font.flavor = 'woff2'
    fb.save(out)
    print(f'{out}: {count} glyphs, {W} x {H}')


if __name__ == '__main__':
    main()
