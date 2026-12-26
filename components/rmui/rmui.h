// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmui: drawing for on-screen UIs: filled rectangles and text in bitmap fonts made at build
// time (tools/psf2c.py), into a 32-bit surface (0xAARRGGBB, as Circle's framebuffer). Portable: the
// same code builds for the Pi and for the PC, where the drafts and tests render to PNG.
//
// Text writes every pixel of its cells once, foreground or background, so redrawing a line never
// shows a cleared state (the ESP32 version's launcher). Writes are 32-bit and aligned: safe on
// Circle's Device-memory framebuffer.
#ifndef RM_RMUI_H
#define RM_RMUI_H

#include <stdint.h>

struct TRMFont
{
	int			nWidth;		// pixels
	int			nHeight;
	int			nRowBytes;	// (nWidth + 7) / 8, MSB first
	int			nFirst;		// first character (Latin-1)
	int			nLast;
	const unsigned char	*pBits;
};

struct TRMSurface
{
	uint32_t	*pPixels;
	int		nWidth;
	int		nHeight;
	int		nPitch;		// pixels from one row to the next
};

// U+2194, a swap ("1" RMUI_SWAP "2"), in slot 0x7F of every rmui font (tools/psf2c.py --glyph).
// A literal of its own, so a hex digit after it is not read into the escape
#define RMUI_SWAP		"\x7f"

#define RMUI_RGB(r, g, b)	(0xFF000000U | (uint32_t) (r) << 16 | (uint32_t) (g) << 8 | (uint32_t) (b))

void RMFill (const TRMSurface &rSurface, int x, int y, int nWidth, int nHeight, uint32_t nColour);

// Draws pText from (x, y), its cells' top left, at most nMaxWidth pixels wide (cut by whole
// characters; -1: no limit). Returns the width drawn.
int RMText (const TRMSurface &rSurface, int x, int y, const char *pText, const TRMFont &rFont,
	    uint32_t nForeground, uint32_t nBackground, int nMaxWidth = -1);

int RMTextWidth (const char *pText, const TRMFont &rFont);

// Like RMText, each font pixel drawn nScale x nScale (an address or a clock to read from across the
// room). Returns the width drawn.
int RMTextScaled (const TRMSurface &rSurface, int x, int y, const char *pText, const TRMFont &rFont,
		  int nScale, uint32_t nForeground, uint32_t nBackground);

// Like RMText, right-aligned so that the text ends at xRight
int RMTextRight (const TRMSurface &rSurface, int xRight, int y, const char *pText, const TRMFont &rFont,
		 uint32_t nForeground, uint32_t nBackground);

// Composite: a screen is drawn into its safe area, a window of the frame; then each row's
// edge colours are carried into the margins (the bands' colour above and below), so bands and
// selection bars run to the picture's edges while the text stays where a TV shows it
TRMSurface RMSafeArea (const TRMSurface &rFull, int nMarginX, int nMarginY);
void RMExtendMargins (const TRMSurface &rFull, int nMarginX, int nMarginY);

// Composite: the firmware's composite display is 720 x 480 (576 in PAL) in every mode,
// and progressive output shows every other row of it. So the frame is that size, the GPU scales nothing,
// and a screen drawn in a logical surface is put into it here: across by the widths' ratio (480: each
// logical pixel 1.5 samples, pairs in 2 and 1, so a 2-pixel stroke is always 3; 720: one sample), each
// logical row nRowsEach rows (2: a TV line in both rows of its pair). The rectangle is in logical pixels
void RMPresent (const TRMSurface &rLogical, const TRMSurface &rFrame, int nRowsEach,
		int x = 0, int y = 0, int nWidth = -1, int nHeight = -1);

#endif
