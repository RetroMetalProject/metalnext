#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Crespo Tascón
"""Convert a PNG with transparency into a C header of pixels at the sizes given, for an app's screens: each size
scaled from the original (Lanczos, on premultiplied alpha, so no dark fringe), stored as premultiplied 0xAARRGGBB
(drawn as out = pixel + out * (255 - alpha) / 255). Made at build time from the committed PNG: the header, several
MB of text, stays out of git (build/art/).
    tools/logo2c.py apps/metalnext/art/metalnext-logo.png nxlogo 640x160 960x240 > build/art/nxlogo.h
A size W x H may change the picture's shape: composite's pixels are narrow (720 x 240 shown 4:3), so a 4:1 logo is
288 x 32 there.
"""
import sys

from PIL import Image


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    src, name, sizes = sys.argv[1], sys.argv[2], sys.argv[3:]
    im = Image.open(src).convert('RGBA').convert('RGBa')
    out = [f'// Made by tools/logo2c.py from {src}: do not edit.', '#pragma once', '#include <stdint.h>', '']
    table = []
    for size in sizes:
        w, h = (int(v) for v in size.split('x'))
        px = im.resize((w, h), Image.LANCZOS).tobytes()
        sym = f'{name}_{w}x{h}'
        out.append(f'static const uint32_t {sym}[{w * h}] = {{')
        vals = [f'0x{px[i + 3]:02X}{px[i]:02X}{px[i + 1]:02X}{px[i + 2]:02X}' for i in range(0, len(px), 4)]
        for i in range(0, len(vals), 12):
            out.append('\t' + ','.join(vals[i:i + 12]) + ',')
        out.append('};')
        table.append(f'\t{{{w}, {h}, {sym}}},')
    out += ['', f'struct T{name} {{ int nWidth, nHeight; const uint32_t *pPixels; }};',
            f'static const T{name} {name}[] = {{', *table, '};', '']
    sys.stdout.write('\n'.join(out))


if __name__ == '__main__':
    main()
