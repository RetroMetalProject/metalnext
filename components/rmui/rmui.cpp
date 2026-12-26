// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmui: drawing for on-screen UIs. See rmui.h.
#include "rmui.h"

#if defined (__aarch64__)
#include <arm_neon.h>
#endif

static int Length (const char *p)
{
	int n = 0;
	while (p[n] != '\0')
	{
		n++;
	}

	return n;
}

void RMFill (const TRMSurface &rSurface, int x, int y, int nWidth, int nHeight, uint32_t nColour)
{
	int x1 = x + nWidth, y1 = y + nHeight;
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	if (x1 > rSurface.nWidth) x1 = rSurface.nWidth;
	if (y1 > rSurface.nHeight) y1 = rSurface.nHeight;

	// RaspMetal: 16 bytes a store from each row's first 16-byte boundary on the Pi, where a frame is Device memory
	// (uncached, each store a bus transfer): a pixel a store made MetalNext's menu panel 23 ms a redraw at 1080p on the 3B+.
	// Through a 16-byte vector type, so the compiler knows the alignment (emu_screens' PutRow)
	for (int row = y; row < y1; row++)
	{
		uint32_t *p = rSurface.pPixels + (intptr_t) row * rSurface.nPitch;
		int col = x;
#if defined (__aarch64__)
		for (; col < x1 && ((uintptr_t) (p + col) & 15) != 0; col++)
		{
			p[col] = nColour;
		}
		const uint32x4_t v = vdupq_n_u32 (nColour);
		for (; col + 4 <= x1; col += 4)
		{
			*(uint32x4_t *) (p + col) = v;
		}
#endif
		for (; col < x1; col++)
		{
			p[col] = nColour;
		}
	}
}

int RMTextWidth (const char *pText, const TRMFont &rFont)
{
	return Length (pText) * rFont.nWidth;
}

int RMText (const TRMSurface &rSurface, int x, int y, const char *pText, const TRMFont &rFont,
	    uint32_t nForeground, uint32_t nBackground, int nMaxWidth)
{
	int nChars = Length (pText);
	if (nMaxWidth >= 0 && nChars * rFont.nWidth > nMaxWidth)
	{
		nChars = nMaxWidth / rFont.nWidth;
	}

	for (int row = 0; row < rFont.nHeight; row++)
	{
		const int py = y + row;
		if (py < 0 || py >= rSurface.nHeight)
		{
			continue;
		}
		uint32_t *p = rSurface.pPixels + (intptr_t) py * rSurface.nPitch;

		// RaspMetal: the row built in cached memory, then written out 16 bytes a store from its first 16-byte
		// boundary (a pixel a store into Device memory was most of MetalNext's menu panel); the visible part only
		alignas (16) static uint32_t s_Row[4096];
		const int nRowW = nChars * rFont.nWidth;
		const int c0 = x < 0 ? -x : 0, c1 = x + nRowW > rSurface.nWidth ? rSurface.nWidth - x : nRowW;
		if (c1 <= c0 || nRowW > 4096)
		{
			continue;
		}
		for (int i = 0; i < nChars; i++)
		{
			int ch = (unsigned char) pText[i];
			if (ch < rFont.nFirst || ch > rFont.nLast)
			{
				ch = '?';
			}
			const unsigned char *pRow = rFont.pBits
						    + ((ch - rFont.nFirst) * rFont.nHeight + row) * rFont.nRowBytes;
			uint32_t *pOut = s_Row + i * rFont.nWidth;
			for (int col = 0; col < rFont.nWidth; col++)
			{
				pOut[col] = (pRow[col >> 3] >> (7 - (col & 7))) & 1 ? nForeground : nBackground;
			}
		}
		uint32_t *pDst = p + x;
		int c = c0;
#if defined (__aarch64__)
		for (; c < c1 && ((uintptr_t) (pDst + c) & 15) != 0; c++)
		{
			pDst[c] = s_Row[c];
		}
		for (; c + 4 <= c1; c += 4)
		{
			*(uint32x4_t *) (pDst + c) = vld1q_u32 (s_Row + c);
		}
#endif
		for (; c < c1; c++)
		{
			pDst[c] = s_Row[c];
		}
	}

	return nChars * rFont.nWidth;
}

int RMTextRight (const TRMSurface &rSurface, int xRight, int y, const char *pText, const TRMFont &rFont,
		 uint32_t nForeground, uint32_t nBackground)
{
	const int nWidth = RMTextWidth (pText, rFont);

	return RMText (rSurface, xRight - nWidth, y, pText, rFont, nForeground, nBackground);
}

int RMTextScaled (const TRMSurface &rSurface, int x, int y, const char *pText, const TRMFont &rFont,
		  int nScale, uint32_t nForeground, uint32_t nBackground)
{
	const int nChars = Length (pText);
	for (int row = 0; row < rFont.nHeight * nScale; row++)
	{
		const int py = y + row;
		if (py < 0 || py >= rSurface.nHeight)
		{
			continue;
		}
		uint32_t *p = rSurface.pPixels + (intptr_t) py * rSurface.nPitch;
		const int fy = row / nScale;

		for (int i = 0; i < nChars; i++)
		{
			int ch = (unsigned char) pText[i];
			if (ch < rFont.nFirst || ch > rFont.nLast)
			{
				ch = '?';
			}
			const unsigned char *pRow = rFont.pBits
						    + ((ch - rFont.nFirst) * rFont.nHeight + fy) * rFont.nRowBytes;
			const int x0 = x + i * rFont.nWidth * nScale;
			for (int col = 0; col < rFont.nWidth * nScale; col++)
			{
				const int px = x0 + col;
				if (px < 0 || px >= rSurface.nWidth)
				{
					continue;
				}
				const int fx = col / nScale;
				const int bOn = (pRow[fx >> 3] >> (7 - (fx & 7))) & 1;
				p[px] = bOn ? nForeground : nBackground;
			}
		}
	}

	return nChars * rFont.nWidth * nScale;
}

TRMSurface RMSafeArea (const TRMSurface &rFull, int nMarginX, int nMarginY)
{
	return {rFull.pPixels + nMarginY * rFull.nPitch + nMarginX, rFull.nWidth - 2 * nMarginX,
		rFull.nHeight - 2 * nMarginY, rFull.nPitch};
}

void RMExtendMargins (const TRMSurface &rFull, int nMarginX, int nMarginY)
{
	if (nMarginX == 0 && nMarginY == 0)
	{
		return;
	}
	const int x1 = rFull.nWidth - nMarginX;		// the first column right of the safe area
	for (int y = nMarginY; y < rFull.nHeight - nMarginY; y++)
	{
		uint32_t *pRow = rFull.pPixels + y * rFull.nPitch;
		for (int x = 0; x < nMarginX; x++)
		{
			pRow[x] = pRow[nMarginX];
			pRow[x1 + x] = pRow[x1 - 1];
		}
	}
	// above and below: the bands' own colour (their right end), not a tab's or a key's
	const uint32_t Top = rFull.pPixels[nMarginY * rFull.nPitch + rFull.nWidth - 1];
	const uint32_t Bottom = rFull.pPixels[(rFull.nHeight - nMarginY - 1) * rFull.nPitch + rFull.nWidth - 1];
	for (int y = 0; y < nMarginY; y++)
	{
		uint32_t *pAbove = rFull.pPixels + y * rFull.nPitch;
		uint32_t *pBelow = rFull.pPixels + (rFull.nHeight - 1 - y) * rFull.nPitch;
		for (int x = 0; x < rFull.nWidth; x++)
		{
			pAbove[x] = Top;
			pBelow[x] = Bottom;
		}
	}
}

void RMPresent (const TRMSurface &L, const TRMSurface &F, int nRowsEach, int x, int y, int nWidth, int nHeight)
{
	if (nWidth < 0)
	{
		nWidth = L.nWidth;
	}
	if (nHeight < 0)
	{
		nHeight = L.nHeight;
	}
	// sample s shows logical pixel s x logical width / frame width: from 480, 2s / 3 (pixel 0 two samples,
	// pixel 1 one, pixel 2 two...); from 720, s
	const int s0 = x * F.nWidth / L.nWidth;
	const int s1 = (x + nWidth) * F.nWidth / L.nWidth < F.nWidth ? (x + nWidth) * F.nWidth / L.nWidth : F.nWidth;
	for (int r = y; r < y + nHeight && r < L.nHeight; r++)
	{
		const uint32_t *pSrc = L.pPixels + (intptr_t) r * L.nPitch;
		for (int k = 0; k < nRowsEach; k++)
		{
			const int nRow = r * nRowsEach + k;
			if (nRow >= F.nHeight)
			{
				break;
			}
			uint32_t *pDst = F.pPixels + (intptr_t) nRow * F.nPitch;
			for (int s = s0; s < s1; s++)
			{
				pDst[s] = pSrc[s * L.nWidth / F.nWidth];
			}
		}
	}
}

