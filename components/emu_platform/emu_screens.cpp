// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// emu_platform's picture and screens. See emu_screens.h.
#include "emu_screens.h"

#include <stdio.h>
#include <string.h>
#include <algorithm>
#if defined (__aarch64__)
#include <arm_neon.h>
#endif

static const uint32_t Black	= RMUI_RGB (0x00, 0x00, 0x00);
static const uint32_t Band	= RMUI_RGB (0x10, 0x2C, 0x84);
static const uint32_t Panel	= RMUI_RGB (0x0C, 0x14, 0x30);
static const uint32_t BandText	= RMUI_RGB (0xD8, 0xDC, 0xE8);
static const uint32_t Tab	= RMUI_RGB (0xFF, 0xD2, 0x3C);
static const uint32_t Amber	= RMUI_RGB (0xFF, 0xA3, 0x1A);
static const uint32_t White	= RMUI_RGB (0xFF, 0xFF, 0xFF);
static const uint32_t Grey	= RMUI_RGB (0xA0, 0xA0, 0xA8);
static const uint32_t Yellow	= RMUI_RGB (0xFF, 0xE0, 0x66);
static const uint32_t Green	= RMUI_RGB (0x5A, 0xD2, 0x5A);
static const uint32_t Divider	= RMUI_RGB (0x38, 0x38, 0x40);

/* ---------------------------------------------------------------- the game's picture */

// A row into the frame. RaspMetal: the frame is Device memory (uncached, each store a bus
// transfer of its own), and a pixel a store took 5 ms a frame at 1080p (12 at most, late frames): 16 bytes
// a store where the row is aligned to them (every picture's left edge and width here are), a pixel at a
// time otherwise and on the PC
static inline void PutRow (uint32_t *pDst, const uint32_t *pSrc, int n)
{
	int x = 0;
#if defined (__aarch64__)
	if (((uintptr_t) pDst & 15) == 0)
	{
		// through a 16-byte vector type, so the compiler knows the alignment (with -mstrict-align,
		// vst1q_u32's 4-byte promise became 32-bit stores)
		uint32x4_t *pDst4 = (uint32x4_t *) pDst;
		for (; x + 4 <= n; x += 4)
		{
			pDst4[x / 4] = vld1q_u32 (pSrc + x);
		}
	}
#endif
	for (; x < n; x++)
	{
		pDst[x] = pSrc[x];
	}
}

// RaspMetal: EmuDrawGame's bDim for this call: rows dimmed in cached memory, then PutRow
static bool s_bDim;

static inline void PutRowOut (uint32_t *pDst, const uint32_t *pSrc, int n)
{
	if (!s_bDim)
	{
		PutRow (pDst, pSrc, n);
		return;
	}
	alignas (16) static uint32_t s_Dim[2048];
	n = n < 2048 ? n : 2048;
	for (int x = 0; x < n; x++)
	{
		const uint32_t c = pSrc[x];
		s_Dim[x] = 0xFF000000U | ((((c & 0xFF00FFU) * 90) >> 8) & 0xFF00FFU) | ((((c & 0x00FF00U) * 90) >> 8) & 0x00FF00U);
	}
	PutRow (pDst, s_Dim, n);
}

// a and b mixed, b's share w of 256 (0xFFRRGGBB): two channels a multiply
static inline uint32_t Blend (uint32_t a, uint32_t b, unsigned w)
{
	const unsigned v = 256 - w;
	const uint32_t rb = (((a & 0xFF00FFU) * v + (b & 0xFF00FFU) * w) >> 8) & 0xFF00FFU;
	const uint32_t g = (((a & 0x00FF00U) * v + (b & 0x00FF00U) * w) >> 8) & 0x00FF00U;

	return 0xFF000000U | rb | g;
}

// RaspMetal: two rows mixed, b's share w (1-255) of 256, as Blend: 4 pixels an instruction with NEON
static void BlendRows (uint32_t *pOut, const uint32_t *pA, const uint32_t *pB, int n, unsigned w)
{
	int x = 0;
#if defined (__aarch64__)
	const uint8x8_t vw = vdup_n_u8 ((uint8_t) w), vv = vdup_n_u8 ((uint8_t) (256 - w));
	const uint32x4_t alpha = vdupq_n_u32 (0xFF000000U);
	for (; x + 4 <= n; x += 4)
	{
		const uint8x16_t a = vreinterpretq_u8_u32 (vld1q_u32 (pA + x));
		const uint8x16_t b = vreinterpretq_u8_u32 (vld1q_u32 (pB + x));
		uint16x8_t lo = vmull_u8 (vget_low_u8 (a), vv);
		lo = vmlal_u8 (lo, vget_low_u8 (b), vw);
		uint16x8_t hi = vmull_u8 (vget_high_u8 (a), vv);
		hi = vmlal_u8 (hi, vget_high_u8 (b), vw);
		const uint8x16_t r = vcombine_u8 (vshrn_n_u16 (lo, 8), vshrn_n_u16 (hi, 8));
		vst1q_u32 (pOut + x, vorrq_u32 (vreinterpretq_u32_u8 (r), alpha));
	}
#endif
	for (; x < n; x++)
	{
		pOut[x] = Blend (pA[x], pB[x], w);
	}
}

// RaspMetal: the game's width in its own pixels, which sets the picture's size (the source is read at nWidth)
static inline int GameWidth (const TEmuGame &G)
{
	return G.bHalfPixels ? G.nWidth / 2 : G.nWidth;
}

// RaspMetal: FILTERED: every row filling the frame's height, square pixels (the width in the same
// ratio), each output pixel the area-weighted mix of the source pixels it covers: across, as EmuDrawGame's map;
// down, each output row the mix of the two source rows it covers (the output is taller than the source), each
// source row scaled across once. RaspMetal: the output's size given (nOutW x nOutH), each output row in
// nEach frame rows: composite's FIT, the TV's lines each in both rows of its pair
static int DrawFiltered (const TRMSurface &S, const TEmuGame &G, bool bBars, int nOutW, int nOutH, int nEach)
{
	const int nRows = G.nHeight > 0 ? G.nHeight : 1;
	nOutW = nOutW > S.nWidth ? S.nWidth : nOutW > 2048 ? 2048 : nOutW;
	const int x0 = ((S.nWidth - nOutW) / 2) & ~3;
	if (bBars)
	{
		RMFill (S, 0, 0, x0, S.nHeight, Black);
		RMFill (S, x0 + nOutW, 0, S.nWidth - x0 - nOutW, S.nHeight, Black);
	}
	static uint16_t s_Map[2048];
	static uint8_t s_Share[2048];
	static int s_nMapW = 0, s_nMapSrc = 0;
	if (s_nMapW != nOutW || s_nMapSrc != G.nWidth)
	{
		for (int x = 0; x < nOutW; x++)
		{
			const unsigned a = (unsigned) x * G.nWidth, b = a + G.nWidth;
			const unsigned i = a / nOutW, edge = (i + 1) * nOutW;
			s_Map[x] = (uint16_t) i;
			s_Share[x] = b > edge ? (uint8_t) ((b - edge) * 256 / G.nWidth) : 0;
		}
		s_nMapW = nOutW;
		s_nMapSrc = G.nWidth;
	}
	alignas (16) static uint32_t s_Rows[2][2048];	// source rows i and i + 1, scaled across
	alignas (16) static uint32_t s_Out[2048];
	int nHave[2] = {-1, -1};
	for (int y = 0; y < nOutH; y++)
	{
		// the output row covers [y, y + 1) * nRows / nOutH of the source, in 1 / nOutH of a row: [a, b)
		const unsigned a = (unsigned) y * nRows, b = a + nRows;
		const int i = (int) (a / nOutH);
		const unsigned edge = (unsigned) (i + 1) * nOutH;
		const unsigned w = b > edge && i + 1 < nRows ? (b - edge) * 256 / nRows : 0;
		for (int k = 0; k < (w != 0 ? 2 : 1); k++)
		{
			const int r = i + k;
			if (nHave[r & 1] == r)
			{
				continue;
			}
			uint32_t *pDst = s_Rows[r & 1];
			const uint8_t *pSrc = G.pPixels + (intptr_t) r * G.nPitch;
			if (G.bRGB)
			{
				const uint32_t *pRGB = (const uint32_t *) pSrc;
				for (int x = 0; x < nOutW; x++)
				{
					const unsigned j = s_Map[x], v = s_Share[x];
					pDst[x] = v == 0 ? pRGB[j] | 0xFF000000U : Blend (pRGB[j], pRGB[j + 1], v);
				}
			}
			else
			{
				for (int x = 0; x < nOutW; x++)
				{
					const unsigned j = s_Map[x], v = s_Share[x];
					const uint32_t c = G.pLut[pSrc[j]];
					pDst[x] = v == 0 ? c : Blend (c, G.pLut[pSrc[j + 1]], v);
				}
			}
			nHave[r & 1] = r;
		}
		const uint32_t *pRow = s_Rows[i & 1];
		if (w != 0)
		{
			BlendRows (s_Out, pRow, s_Rows[(i + 1) & 1], nOutW, w);
			pRow = s_Out;
		}
		for (int r = 0; r < nEach; r++)
		{
			PutRowOut (S.pPixels + (intptr_t) (y * nEach + r) * S.nPitch + x0, pRow, nOutW);
		}
	}

	return nOutW;
}

// RaspMetal: composite's picture of any size, as DrawFiltered's, but the rows mixed first, at the source's
// width, and the result widened once: 480 rows on 240 lines cost half as much (the 3B+: DrawFiltered 5.6 ms in Tekken 3)
static int DrawTVFull (const TRMSurface &S, const TEmuGame &G, bool bBars, int nOutW, int nOutH, int nEach)
{
	const int nRows = G.nHeight, w0 = G.nWidth, x0 = ((S.nWidth - nOutW) / 2) & ~3;
	if (bBars)
	{
		RMFill (S, 0, 0, x0, S.nHeight, Black);
		RMFill (S, x0 + nOutW, 0, S.nWidth - x0 - nOutW, S.nHeight, Black);
	}
	static uint16_t s_Map[720];
	static uint8_t s_Share[720];
	static int s_nMapSrc = 0, s_nMapW = 0;
	if (s_nMapSrc != w0 || s_nMapW != nOutW)
	{
		for (int x = 0; x < nOutW; x++)
		{
			const unsigned a = (unsigned) x * w0, b = a + w0, i = a / nOutW, edge = (i + 1) * nOutW;
			s_Map[x] = (uint16_t) i;
			s_Share[x] = b > edge ? (uint8_t) ((b - edge) * 256 / w0) : 0;
		}
		s_nMapSrc = w0;
		s_nMapW = nOutW;
	}
	alignas (16) static uint32_t s_Mixed[1024], s_Out[720];
	for (int y = 0; y < nOutH; y++)
	{
		const unsigned a = (unsigned) y * nRows, b = a + nRows, i = a / nOutH, edge = (i + 1) * nOutH;
		const uint32_t *pRow = (const uint32_t *) (G.pPixels + (intptr_t) i * G.nPitch);
		const unsigned w = b > edge && (int) i + 1 < nRows ? (b - edge) * 256 / nRows : 0;
		if (w != 0)
		{
			BlendRows (s_Mixed, pRow, (const uint32_t *) (G.pPixels + (intptr_t) (i + 1) * G.nPitch), w0, w);
			pRow = s_Mixed;
		}
		if (w0 == nOutW)
		{
			for (int x = 0; x < nOutW; x++) s_Out[x] = pRow[x] | 0xFF000000U;
		}
		else if (w0 * 2 == nOutW)
		{
			for (int x = 0; x < w0; x++) s_Out[2 * x] = s_Out[2 * x + 1] = pRow[x] | 0xFF000000U;
		}
		else
		{
			for (int x = 0; x < nOutW; x++)
			{
				const unsigned j = s_Map[x], v = s_Share[x];
				s_Out[x] = v == 0 ? pRow[j] | 0xFF000000U : Blend (pRow[j], pRow[j + 1], v);
			}
		}
		for (int r = 0; r < nEach; r++)
		{
			PutRowOut (S.pPixels + (intptr_t) (y * nEach + r) * S.nPitch + x0, s_Out, nOutW);
		}
	}
	return nOutW;
}

// NATIVE the TV's width, 640 samples, or a machine's pixel shape at 2.5 samples for an 8:7 pixel (35 / 16 for a square
// one); SHARP 2 samples a pixel; 2X NATIVE's width twice over
int EmuTVWidth (const TEmuGame &G, TEmuScale Scale)
{
	const int nNum = G.nShapeNum, nDen = G.nShapeDen > 0 ? G.nShapeDen : 1, nGameW = GameWidth (G);
	return   Scale == EmuScaleTVSharp ? nGameW * 2
	       : Scale == EmuScaleTV2 ? (4 * nGameW * (nNum > 0 ? nNum : 1) * 35 + 16 * nDen) / (32 * nDen)
	       : nNum > 0 ? (2 * nGameW * nNum * 35 + 16 * nDen) / (32 * nDen) : 640;
}

// RaspMetal
void EmuSetAspect (TEmuGame *pGame, TEmuAspect Aspect)
{
	const bool bShape = Aspect == EmuAspectTV && pGame->nShapeNum > 0;
	pGame->nAspectNum = bShape ? pGame->nShapeNum : Aspect == EmuAspect43 ? 4 * pGame->nHeight : 1;
	pGame->nAspectDen = bShape ? pGame->nShapeDen : Aspect == EmuAspect43 ? 3 * GameWidth (*pGame) : 1;
}

TEmuPlace EmuPlace (const TEmuGame &G, TEmuScale Scale, int nWidth, int nHeight)
{
	const int nGameW = GameWidth (G) > 0 ? GameWidth (G) : 1, nRows = G.nHeight > 0 ? G.nHeight : 1;
	const long long nNum = G.nAspectNum > 0 ? G.nAspectNum : 1, nDen = G.nAspectNum > 0 && G.nAspectDen > 0 ? G.nAspectDen : 1;
	TEmuPlace P = {0, 0, 0, nHeight};
	if (Scale == EmuScaleInteger)
	{
		const int nDown = nHeight / nRows > 1 ? nHeight / nRows : 1;
		int nAcross = (int) ((2 * nDown * nNum + nDen) / (2 * nDen));
		while (nAcross > 1 && nGameW * nAcross > nWidth)
		{
			nAcross--;
		}
		P.nWidth = nGameW * (nAcross > 1 ? nAcross : 1);
		P.nHeight = nRows * nDown;
	}
	else
	{
		P.nWidth = (int) ((2 * nGameW * nNum * nHeight + nRows * nDen) / (2 * nRows * nDen));
	}
	P.nWidth = P.nWidth > nWidth ? nWidth : P.nWidth;
	P.nX = ((nWidth - P.nWidth) / 2) & ~3;
	P.nY = P.nHeight < nHeight ? (nHeight - P.nHeight) / 2 : 0;
	return P;
}

int EmuDrawGame (const TRMSurface &S, const TEmuGame &G, TEmuScale Scale, bool bBars, bool bDim)
{
	s_bDim = bDim;
	if (Scale == EmuScaleHW2)				// RaspMetal: whole pixels into the frame
	{							// (the GPU scales it), or behind a menu at full size
		Scale = EmuScaleInteger;
	}
	// 4:3 the TV's width, 960 (256 pixels 3.75 wide, 320 pixels 3); composite's
	// NATIVE the TV's width too, 640 samples (2.5 for 256 pixels: the console's 5.37 MHz on the encoder's
	// 13.5; 2 for 320, its 6.71 MHz), SHARP 2 samples a pixel; each row 3 times, or twice on composite (both
	// rows of a TV line's pair). RaspMetal: on a 1080-line frame each row 4 times, 4:3 1280 (256 pixels 5
	// wide, 320 pixels 4)
	const bool bTV = Scale == EmuScaleTV || Scale == EmuScaleTVSharp || Scale == EmuScaleTV2;
	const bool b1080 = !bTV && S.nHeight >= 1080;
	if (Scale == EmuScaleFiltered)		// RaspMetal
	{
		return DrawFiltered (S, G, bBars, EmuPlace (G, Scale, S.nWidth, S.nHeight).nWidth, S.nHeight, 1);
	}
	if (Scale == EmuScaleFit)		// RaspMetal: composite, every row in the TV's lines
	{
		// a square pixel is 35 / 16 samples a TV line's height (NATIVE's 2.5 for an 8:7 pixel), in the shape's ratio
		const int nRows = G.nHeight > 0 ? G.nHeight : 1, nLines = S.nHeight / 2;
		const int nNum = G.nShapeNum > 0 ? G.nShapeNum : 1, nDen = G.nShapeDen > 0 ? G.nShapeDen : 1;
		const int nOutW = (2 * GameWidth (G) * nLines * 35 * nNum + 16 * nRows * nDen) / (32 * nRows * nDen);
		return DrawFiltered (S, G, bBars, nOutW, nLines, 2);
	}
	if (Scale == EmuScaleFull43)		// RaspMetal
	{
		return DrawFiltered (S, G, bBars, S.nHeight * 4 / 3, S.nHeight, 1);
	}
	if (Scale == EmuScaleTVFull || Scale == EmuScaleTVFullI)
	{
		const int nEach = Scale == EmuScaleTVFullI && G.nHeight > 288 ? 1 : 2, nLines = S.nHeight / nEach;
		int nOutH = nEach == 2 && G.nHeight > 288 ? G.nHeight / 2 : G.nHeight;
		nOutH = nOutH > nLines ? nLines : nOutH;
		const int y0 = (nLines - nOutH) / 2 * nEach;
		if (bBars && y0 > 0)
		{
			RMFill (S, 0, 0, S.nWidth, y0, Black);
			RMFill (S, 0, y0 + nOutH * nEach, S.nWidth, S.nHeight - y0 - nOutH * nEach, Black);
		}
		const TRMSurface Part = {S.pPixels + (intptr_t) y0 * S.nPitch, S.nWidth, nOutH * nEach, S.nPitch};
		return DrawTVFull (Part, G, bBars, 640, nOutH, nEach);
	}
	int nRep = Scale == EmuScaleTV2 ? 4 : bTV ? 2 : b1080 ? 4 : 3;	// RaspMetal: 2X two TV lines a row
	if (Scale == EmuScaleInteger)		// RaspMetal: every row, whole pixels
	{
		nRep = S.nHeight / (G.nHeight > 0 ? G.nHeight : 1);
		nRep = nRep < 1 ? 1 : nRep;
	}
	// RaspMetal: composite's NATIVE by the machine's pixel shape: 2.5 samples for an 8:7 pixel (35 / 16 for a
	// square one: 256 at 8:7 is 640, 352 at 6:7 660)
	const int nOutW =   Scale == EmuScaleInteger ? EmuPlace (G, Scale, S.nWidth, S.nHeight).nWidth
			  : bTV ? EmuTVWidth (G, Scale) : b1080 ? 1280 : 960;
	// RaspMetal: a game taller than the output has room for at this scale (the Next's 256 rows at
	// 720p, 768, or on NTSC's 480) shows its middle rows
	int nRows = G.nHeight, nSkip = 0;
	if (nRows * nRep > S.nHeight)
	{
		nRows = S.nHeight / nRep;
		nSkip = (G.nHeight - nRows) / 2;
	}
	const int nOutH = nRows * nRep;
	// RaspMetal: the left edge on 4 pixels (16 bytes, PutRow's stores) for widths that aren't
	// multiples of 8 (TV's 878, 905): at most 3 pixels left of the centre
	const int x0 = ((S.nWidth - nOutW) / 2) & ~3, y0 = (S.nHeight - nOutH) / 2;

	if (bBars)
	{
		RMFill (S, 0, 0, x0, S.nHeight, Black);
		RMFill (S, x0 + nOutW, 0, S.nWidth - x0 - nOutW, S.nHeight, Black);
		if (y0 > 0)
		{
			RMFill (S, x0, 0, nOutW, y0, Black);
			RMFill (S, x0, y0 + nOutH, nOutW, S.nHeight - y0 - nOutH, Black);
		}
	}

	// Each output pixel: its first source pixel, and the share (of 256) it takes of the next one (
	//area-weighted). The output pixel covers [x, x + 1) * nWidth / nOutW of the source, here in units of
	// 1 / nOutW of a source pixel: [a, b). Every output pixel is narrower than a source pixel (nOutW >=
	// nWidth), so it covers two at most; a whole multiple (X3, 320 at 960) has no shares. RaspMetal: half
	// pixels (the Next's 640) keep this in every scale it has (640 at 720p INTEGER and composite, wider elsewhere).
	static uint16_t s_Map[2048];
	static uint8_t s_Share[2048];
	static int s_nMapW = 0, s_nMapSrc = 0;
	if (s_nMapW != nOutW || s_nMapSrc != G.nWidth)
	{
		for (int x = 0; x < nOutW && x < 2048; x++)
		{
			const unsigned a = (unsigned) x * G.nWidth, b = a + G.nWidth;
			const unsigned i = a / nOutW, edge = (i + 1) * nOutW;
			s_Map[x] = (uint16_t) i;
			s_Share[x] = b > edge ? (uint8_t) ((b - edge) * 256 / G.nWidth) : 0;
		}
		s_nMapW = nOutW;
		s_nMapSrc = G.nWidth;
	}

	alignas (16) static uint32_t s_Row[2048];	// one output row in ordinary memory, then written 3 or 4 times
	for (int y = 0; y < nRows; y++)
	{
		const uint8_t *pSrc = G.pPixels + (intptr_t) (y + nSkip) * G.nPitch;
		if (G.bRGB)
		{
			const uint32_t *pRGB = (const uint32_t *) pSrc;
			for (int x = 0; x < nOutW; x++)
			{
				const unsigned i = s_Map[x], w = s_Share[x];
				s_Row[x] = w == 0 ? (pRGB[i] | 0xFF000000U) : Blend (pRGB[i], pRGB[i + 1], w);
			}
		}
		else
		{
			for (int x = 0; x < nOutW; x++)
			{
				const unsigned i = s_Map[x], w = s_Share[x];
				const uint32_t c = G.pLut[pSrc[i]];
				s_Row[x] = w == 0 ? c : Blend (c, G.pLut[pSrc[i + 1]], w);
			}
		}
		for (int r = 0; r < nRep; r++)
		{
			PutRowOut (S.pPixels + (intptr_t) (y0 + nRep * y + r) * S.nPitch + x0, s_Row, nOutW);
		}
	}

	return nOutW;
}

void EmuCopyGame (const TRMSurface &S, const TEmuGame &G, int nTimes)
{
	alignas (16) static uint32_t s_Row[2048];
	const int w = G.nWidth * nTimes < S.nWidth ? G.nWidth : S.nWidth / nTimes;
	const int h = G.nHeight * nTimes < S.nHeight ? G.nHeight : S.nHeight / nTimes;
	for (int y = 0; y < h; y++)
	{
		const uint8_t *pBytes = G.pPixels + (intptr_t) y * G.nPitch;
		const uint32_t *pSrc = (const uint32_t *) pBytes;
		if (nTimes == 2)
		{
			for (int x = 0; x < w; x++)
			{
				s_Row[2 * x] = s_Row[2 * x + 1] = G.bRGB ? pSrc[x] | 0xFF000000U : G.pLut[pBytes[x]];
			}
		}
		else if (G.bRGB)
		{
			for (int x = 0; x < w; x++)
			{
				s_Row[x] = pSrc[x] | 0xFF000000U;
			}
		}
		else
		{
			for (int x = 0; x < w; x++)
			{
				s_Row[x] = G.pLut[pBytes[x]];
			}
		}
		for (int k = 0; k < nTimes; k++)
		{
			PutRow (S.pPixels + (intptr_t) (y * nTimes + k) * S.nPitch, s_Row, w * nTimes);
		}
	}
}

/* ---------------------------------------------------------------- shared */

struct TLayout
{
	int nPadX, nPadY, nBand, nRowPad, nRow;
};

static TLayout Layout (const TRMFont &F)
{
	TLayout L;
	L.nPadX = F.nWidth;
	L.nPadY = F.nHeight / 4 > 2 ? F.nHeight / 4 : 2;
	L.nBand = F.nHeight + 2 * L.nPadY;
	L.nRowPad = F.nHeight <= 8 ? 0 : F.nHeight / 8 > 1 ? F.nHeight / 8 : 1;	// 8 x 8: 8-pixel rows
	L.nRow = F.nHeight + 2 * L.nRowPad;

	return L;
}

static void Size (char *pOut, size_t n, unsigned nBytes)
{
	if (nBytes >= 1024 * 1024)
	{
		snprintf (pOut, n, "%u.%u MB", nBytes / (1024 * 1024), nBytes % (1024 * 1024) * 10 / (1024 * 1024));
	}
	else
	{
		snprintf (pOut, n, "%u KB", (nBytes + 1023) / 1024);
	}
}

// A narrow frame (composite): under 80 columns
static bool Narrow (const TRMSurface &S, const TRMFont &F)
{
	return S.nWidth < 80 * F.nWidth;
}

static int Keys (const TRMSurface &S, const TRMFont &F, int x, int y, uint32_t Bg, const char *const *ppKeys)
{
	// pairs: key (yellow), then what it does (light); the pairs that fit
	for (int i = 0; ppKeys[i] != 0; i += 2)
	{
		if (x + (int) (RMTextWidth (ppKeys[i], F) + RMTextWidth (ppKeys[i + 1], F)) > S.nWidth - F.nWidth)
		{
			break;
		}
		x += RMText (S, x, y, ppKeys[i], F, Yellow, Bg);
		x += RMText (S, x, y, ppKeys[i + 1], F, BandText, Bg);
	}

	return x;
}

/* ---------------------------------------------------------------- the picker */

int EmuPickerRows (const TRMSurface &S, const TRMFont &F)
{
	const TLayout L = Layout (F);
	const int nInfo = 1 + L.nPadY + 2 * F.nHeight + L.nPadY;

	return (S.nHeight - 2 * L.nBand - nInfo - L.nRowPad) / L.nRow;
}

void EmuDrawPicker (const TRMSurface &S, const TRMFont &F, TEmuPickerModel &M)
{
	const TLayout L = Layout (F);
	const int nRows = EmuPickerRows (S, F);
	if (M.nSelected < M.nTop) M.nTop = M.nSelected;
	if (M.nSelected >= M.nTop + nRows) M.nTop = M.nSelected - nRows + 1;
	if (M.nTop < 0) M.nTop = 0;

	// the title band: the machine, black on yellow; the count; the folder and the board at the right
	RMFill (S, 0, 0, S.nWidth, L.nBand, Band);
	const int nTab = L.nPadX + RMTextWidth (M.pTitle, F) + L.nPadX;
	RMFill (S, 0, 0, nTab, L.nBand, Tab);
	RMText (S, L.nPadX, L.nPadY, M.pTitle, F, Black, Tab);
	char Line[160];
	snprintf (Line, sizeof Line, "%d", M.nEntries);
	RMText (S, nTab + L.nPadX, L.nPadY, Line, F, BandText, Band);
	const bool bNarrow = Narrow (S, F);
	snprintf (Line, sizeof Line, bNarrow ? "%s/" : "%s/  %s", M.pDir, M.pBoard);
	RMTextRight (S, S.nWidth - L.nPadX, L.nPadY, Line, F, BandText, Band);

	// the list
	const int nListTop = L.nBand + L.nRowPad;
	const int nInfoTop = nListTop + nRows * L.nRow + L.nRowPad;
	RMFill (S, 0, L.nBand, S.nWidth, nInfoTop - L.nBand, Black);
	const int xName = L.nPadX + 2 * F.nWidth;
	// a narrow frame leaves the size out (the line under the list has it)
	const int xSize = S.nWidth - 2 * F.nWidth;
	const int xStates = bNarrow ? xSize : xSize - 10 * F.nWidth;
	// RaspMetal: the release tag's column before the saves ("2 SAVES", 7 cells), its right edge
	// 9 cells before theirs
	const int xTag = xStates - 9 * F.nWidth;
	const int xNameEnd = M.bTags ? xTag - 7 * F.nWidth : xStates - 9 * F.nWidth;
	for (int r = 0; r < nRows && M.nTop + r < M.nEntries; r++)
	{
		const int i = M.nTop + r;
		const TEmuPickerEntry &E = M.pEntries[i];
		const bool bSel = i == M.nSelected;
		const uint32_t Bg = bSel ? Amber : Black;
		const int y = nListTop + r * L.nRow;
		RMFill (S, 0, y, S.nWidth, L.nRow, Bg);
		const int ty = y + L.nRowPad;
		if (M.pPlaying != 0 && strcmp (M.pPlaying, E.pName) == 0)
		{
			RMText (S, L.nPadX, ty, ">", F, bSel ? Black : Green, Bg);
		}
		RMText (S, xName, ty, E.pName, F, bSel ? Black : White, Bg, xNameEnd - xName);
		if (M.bTags && E.pTag != 0)
		{
			RMTextRight (S, xTag, ty, E.pTag, F, bSel ? Black : E.bTagMarked ? Yellow : Grey, Bg);
		}
		// the save states as "2 SAVES"; the battery save on the line under the list
		if (E.nStates > 0)
		{
			snprintf (Line, sizeof Line, "%u SAVE%s", E.nStates, E.nStates > 1 ? "S" : "");
			RMTextRight (S, xStates, ty, Line, F, bSel ? Black : Yellow, Bg);
		}
		if (!bNarrow)
		{
			Size (Line, sizeof Line, E.nBytes);
			RMTextRight (S, xSize, ty, Line, F, bSel ? Black : Grey, Bg);
		}
	}
	if (M.nTop > 0)
	{
		RMText (S, S.nWidth - F.nWidth, nListTop + L.nRowPad, "^", F, Yellow, M.nSelected == M.nTop ? Amber : Black);
	}
	if (M.nTop + nRows < M.nEntries)
	{
		RMText (S, S.nWidth - F.nWidth, nListTop + (nRows - 1) * L.nRow + L.nRowPad, "v", F, Yellow,
			M.nSelected == M.nTop + nRows - 1 ? Amber : Black);
	}

	// under the list: the selected game, and what is playing
	RMFill (S, 0, nInfoTop, S.nWidth, 1, Divider);
	RMFill (S, 0, nInfoTop + 1, S.nWidth, S.nHeight - L.nBand - nInfoTop - 1, Black);
	int y = nInfoTop + 1 + L.nPadY;
	if (M.nSelected >= 0 && M.nSelected < M.nEntries)
	{
		const TEmuPickerEntry &E = M.pEntries[M.nSelected];
		char Bytes[24];
		Size (Bytes, sizeof Bytes, E.nBytes);
		snprintf (Line, sizeof Line, "%s/%s  %s%s%s%s", M.pDir, E.pName, Bytes, E.bSave ? ", battery save" : "",
			  E.pTagInfo != 0 ? ", " : "", E.pTagInfo != 0 ? E.pTagInfo : "");
		RMText (S, L.nPadX, y, Line, F, White, Black, S.nWidth - 2 * L.nPadX);
	}
	y += F.nHeight;
	if (M.pPlaying != 0)
	{
		snprintf (Line, sizeof Line, "Playing: %s", M.pPlaying);
		RMText (S, L.nPadX, y, Line, F, Grey, Black, S.nWidth - 2 * L.nPadX);
	}

	// the footer
	const int yf = S.nHeight - L.nBand;
	RMFill (S, 0, yf, S.nWidth, L.nBand, Band);
	if (M.pMessage != 0)
	{
		RMText (S, L.nPadX, yf + L.nPadY, M.pMessage, F, Yellow, Band, S.nWidth - 2 * L.nPadX);
		return;
	}
	static const char *const PickerKeys[] = {"Enter", " play   ", "Esc", " back   ", "Up Down", " move   ",
		"PgUp PgDn", " page   ", "Home End", " first, last", 0};
	const int xKeys = Keys (S, F, L.nPadX, yf + L.nPadY, Band, PickerKeys);
	if (xKeys + (int) RMTextWidth (M.pBuild, F) < S.nWidth - L.nPadX)
	{
		RMTextRight (S, S.nWidth - L.nPadX, yf + L.nPadY, M.pBuild, F, BandText, Band);
	}
}

/* ---------------------------------------------------------------- the menu */

void EmuDrawMenu (const TRMSurface &S, const TRMFont &F, const TEmuMenuModel &M, int *pRect)
{
	const TLayout L = Layout (F);
	// the panel's width in characters: 46, or what a narrow frame (composite) has
	const int nCols = S.nWidth / F.nWidth - 4 < 46 ? S.nWidth / F.nWidth - 4 : 46;
	const int nW = nCols * F.nWidth + 2 * L.nPadX;
	const int nH = L.nBand + L.nRowPad + M.nRows * L.nRow + L.nRowPad + L.nRow + L.nBand;
	const int x0 = (S.nWidth - nW) / 2, y0 = (S.nHeight - nH) / 2;
	if (pRect != 0)
	{
		pRect[0] = x0;
		pRect[1] = y0;
		pRect[2] = nW;
		pRect[3] = nH;
	}

	// the title band: MENU black on yellow, then the game
	RMFill (S, x0, y0, nW, L.nBand, Band);
	const int nTab = L.nPadX + RMTextWidth ("MENU", F) + L.nPadX;
	RMFill (S, x0, y0, nTab, L.nBand, Tab);
	RMText (S, x0 + L.nPadX, y0 + L.nPadY, "MENU", F, Black, Tab);
	RMText (S, x0 + nTab + L.nPadX, y0 + L.nPadY, M.pGame, F, BandText, Band, nW - nTab - 2 * L.nPadX);

	// the rows: label at the left, < value > at the right
	int y = y0 + L.nBand;
	RMFill (S, x0, y, nW, L.nRowPad, Panel);
	y += L.nRowPad;
	char Value[64];
	for (int i = 0; i < M.nRows; i++)
	{
		const bool bSel = i == M.nSelected;
		const uint32_t Bg = bSel ? Amber : Panel;
		RMFill (S, x0, y, nW, L.nRow, Bg);
		RMText (S, x0 + L.nPadX, y + L.nRowPad, M.pRows[i].pLabel, F, bSel ? Black : White, Bg);
		if (M.pRows[i].pValue != 0)
		{
			snprintf (Value, sizeof Value, "<  %s  >", M.pRows[i].pValue);
			RMTextRight (S, x0 + nW - L.nPadX, y + L.nRowPad, Value, F, bSel ? Black : Yellow, Bg);
		}
		y += L.nRow;
	}
	RMFill (S, x0, y, nW, L.nRowPad, Panel);
	y += L.nRowPad;

	// the note, then the keys
	RMFill (S, x0, y, nW, L.nRow, Panel);
	if (M.pNote != 0)
	{
		RMText (S, x0 + L.nPadX, y + L.nRowPad, M.pNote, F, Green, Panel, nW - 2 * L.nPadX);
	}
	y += L.nRow;
	RMFill (S, x0, y, nW, L.nBand, Band);
	static const char *const MenuKeys[] = {"Enter", " choose   ", "Left Right", " change   ", "Esc", " back", 0};
	Keys (S, F, x0 + L.nPadX, y + L.nPadY, Band, MenuKeys);
}

/* ---------------------------------------------------------------- a long piece of work */

static void Centred (const TRMSurface &S, const TRMFont &F, int y, const char *p, int nScale, uint32_t Fg)
{
	if (p == 0) return;
	const int w = RMTextWidth (p, F) * nScale;
	const int x = w < S.nWidth ? (S.nWidth - w) / 2 : 0;
	if (nScale == 1) RMText (S, x, y, p, F, Fg, Black, S.nWidth - x);
	else RMTextScaled (S, x, y, p, F, nScale, Fg, Black);
}

void EmuDrawProgress (const TRMSurface &S, const TRMFont &F, const TEmuProgressModel &M)
{
	const TLayout L = Layout (F);
	RMFill (S, 0, 0, S.nWidth, S.nHeight, Black);

	// the title band, as the picker's
	RMFill (S, 0, 0, S.nWidth, L.nBand, Band);
	const int nTab = L.nPadX + RMTextWidth (M.pTitle, F) + L.nPadX;
	RMFill (S, 0, 0, nTab, L.nBand, Tab);
	RMText (S, L.nPadX, L.nPadY, M.pTitle, F, Black, Tab);
	if (M.pRight != 0) RMText (S, nTab + L.nPadX, L.nPadY, M.pRight, F, BandText, Band, S.nWidth - nTab - 2 * L.nPadX);

	// the block, centred between the bands, in rows of the font: the heading 4 times as big (less if it doesn't
	// fit), 1.5 rows, the line, 2.5, the bar 3 rows high, 2, the step twice as big, 1, the detail
	int nScale = 4;
	const int nHeadW = RMTextWidth (M.pHeading, F);
	while (nScale > 1 && nHeadW * nScale > S.nWidth - 4 * L.nPadX) nScale--;
	const int h = F.nHeight;
	const int nBlock = nScale * h + 3 * h / 2 + h + 5 * h / 2 + 3 * h + 2 * h + 2 * h + h + h;
	const int nBody = S.nHeight - 2 * L.nBand;
	int y = L.nBand + (nBody > nBlock ? (nBody - nBlock) / 2 : 0);
	Centred (S, F, y, M.pHeading, nScale, White);
	y += nScale * h + 3 * h / 2;
	Centred (S, F, y, M.pLine, 1, Grey);
	y += h + 5 * h / 2;
	const int x = 6 * L.nPadX < S.nWidth / 8 ? 6 * L.nPadX : S.nWidth / 8, w = S.nWidth - 2 * x;
	if (M.nPercent >= 0)		// RaspMetal: below 0, a notice without the bar
	{
		const int nPercent = M.nPercent > 100 ? 100 : M.nPercent;
		RMFill (S, x, y, w, 3 * h, Panel);
		RMFill (S, x, y, w * nPercent / 100, 3 * h, Amber);
		y += 3 * h + 2 * h;
	}
	Centred (S, F, y, M.pStep, 2, Yellow);
	y += 2 * h + h;
	Centred (S, F, y, M.pDetail, 1, Grey);

	// the footer band
	const int yf = S.nHeight - L.nBand;
	RMFill (S, 0, yf, S.nWidth, L.nBand, Band);
	const int nBuild = M.pBuild != 0 ? RMTextWidth (M.pBuild, F) : 0;
	if (M.pFooter != 0) RMText (S, L.nPadX, yf + L.nPadY, M.pFooter, F, BandText, Band, S.nWidth - 3 * L.nPadX - nBuild);
	if (M.pBuild != 0) RMTextRight (S, S.nWidth - L.nPadX, yf + L.nPadY, M.pBuild, F, BandText, Band);
}

// RaspMetal: the OSD. The labels' column the widest label and two spaces, then
// the widest value; half a character's padding at the sides, a quarter of a line above and below; opaque (composite presents only
// the box, with its own ground)
// bFlush's box: a pixel left of the text and one above, none after it; in the corner at the right, at the top or the bottom
static TRMSurface FlushBox (const TRMSurface &S, int nTextWidth, int nHeight, bool bTop, int *pRect)
{
	const int w = std::min (1 + nTextWidth, S.nWidth), h = std::min (1 + nHeight, S.nHeight), x = S.nWidth - w, y = bTop ? 0 : S.nHeight - h;
	RMFill (S, x, y, w, h, Panel);
	if (pRect != 0)
	{
		pRect[0] = x, pRect[1] = y, pRect[2] = w, pRect[3] = h;
	}
	return {S.pPixels + (intptr_t) (y + 1) * S.nPitch + x + 1, w - 1, h - 1, S.nPitch};
}

void EmuDrawOsd (const TRMSurface &S, const TRMFont &F, const TEmuOsdModel &M, int *pRect, bool bFlush)
{
	const int cw = F.nWidth, ch = F.nHeight, row = ch + (ch >= 16 ? ch / 8 : 1);
	const int px = std::max (2, cw / 2), py = std::max (1, ch / 4);
	int lw = 0, vw = 0;
	for (int i = 0; i < M.nLines; i++)
	{
		lw = std::max (lw, RMTextWidth (M.pLines[i].pLabel, F));
		vw = std::max (vw, RMTextWidth (M.pLines[i].pValue, F));
	}
	if (bFlush)
	{
		const int nGap = cw / 2 + 1;
		vw = std::max (vw, 6 * cw);		// ("1.4GHz": the box as wide whatever the figures)
		const TRMSurface B = FlushBox (S, lw + nGap + vw, M.nLines * (ch + 1), true, pRect);
		for (int i = 0; i < M.nLines; i++)
		{
			RMText (B, 0, i * (ch + 1), M.pLines[i].pLabel, F, Grey, Panel);
			RMText (B, lw + nGap, i * (ch + 1), M.pLines[i].pValue, F, White, Panel);
		}
		return;
	}
	const int w = px + lw + 2 * cw + vw + px, h = py + M.nLines * row + py;
	const int x = S.nWidth - 2 * cw - w, y = ch;
	RMFill (S, x - 1, y - 1, w + 2, h + 2, Divider);
	RMFill (S, x, y, w, h, Panel);
	for (int i = 0; i < M.nLines; i++)
	{
		const int ty = y + py + i * row + (row - ch) / 2;
		RMText (S, x + px, ty, M.pLines[i].pLabel, F, Grey, Panel);
		RMText (S, x + px + lw + 2 * cw, ty, M.pLines[i].pValue, F, White, Panel);
	}
	if (pRect != 0)
	{
		pRect[0] = x - 1, pRect[1] = y - 1, pRect[2] = w + 2, pRect[3] = h + 2;
	}
}

void EmuDrawToast (const TRMSurface &S, const TRMFont &F, const char *pTitle, const char *pValue, int *pRect, bool bFlush)
{
	const int cw = F.nWidth, ch = F.nHeight, row = ch + (ch >= 16 ? ch / 8 : 1);	// EmuDrawOsd's measures
	const int px = std::max (2, cw / 2), py = std::max (1, ch / 4);
	const int tw = std::max (RMTextWidth (pTitle, F), RMTextWidth (pValue, F));
	if (bFlush)
	{
		const TRMSurface B = FlushBox (S, tw, 2 * (ch + 1), false, pRect);
		RMText (B, 0, 0, pTitle, F, Grey, Panel);
		RMText (B, 0, ch + 1, pValue, F, White, Panel);
		return;
	}
	const int w = px + tw + px, h = py + 2 * row + py;
	const int x = S.nWidth - 2 * cw - w, y = S.nHeight - ch - h;
	RMFill (S, x - 1, y - 1, w + 2, h + 2, Divider);
	RMFill (S, x, y, w, h, Panel);
	RMText (S, x + px, y + py + (row - ch) / 2, pTitle, F, Grey, Panel);
	RMText (S, x + px, y + py + row + (row - ch) / 2, pValue, F, White, Panel);
	if (pRect != 0)
	{
		pRect[0] = x - 1, pRect[1] = y - 1, pRect[2] = w + 2, pRect[3] = h + 2;
	}
}

void EmuPutBox (const TRMSurface &S, int x, int y, const uint32_t *pSrc, int nSrcPitch, int w, int h)
{
	for (int r = 0; r < h; r++)
	{
		uint32_t *pDst = S.pPixels + (size_t) (y + r) * S.nPitch + x;
		const uint32_t *p = pSrc + (size_t) r * nSrcPitch;
		int i = 0;
		for (; i < w && ((uintptr_t) (pDst + i) & 15) != 0; i++)	// up to the first 16-byte boundary
		{
			pDst[i] = p[i];
		}
		PutRow (pDst + i, p + i, w - i);
	}
}
