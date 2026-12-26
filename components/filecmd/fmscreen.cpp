// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// File Commander's screen: see fmscreen.h. The cells' drawing follows the ESP32 version's fm.c glyph():
// the font's letters, line drawing drawn as lines, shades as stripes (composite: no fine vertical
// detail, which it turns into colour). Here at any cell size: on HDMI double lines are two strokes
// with a stroke between them and join as mc's; on composite the double verticals are one 2-pixel
// stroke, as on the ESP32.
#include "fmscreen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fm_platform.h"
#include "fonts/vga8x8.h"
#include "fonts/terminusbold16x8.h"
#include "fonts/terminusbold20x10.h"
#include "fonts/terminusbold24x12.h"
#include "fonts/terminusbold32x16.h"

const uint16_t fmp_cp850[128] =
{
	0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
	0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00F8, 0x00A3, 0x00D8, 0x00D7, 0x0192,
	0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x00AE, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
	0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x00C1, 0x00C2, 0x00C0, 0x00A9, 0x2563, 0x2551, 0x2557, 0x255D, 0x00A2, 0x00A5, 0x2510,
	0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x00E3, 0x00C3, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x00A4,
	0x00F0, 0x00D0, 0x00CA, 0x00CB, 0x00C8, 0x0131, 0x00CD, 0x00CE, 0x00CF, 0x2518, 0x250C, 0x2588, 0x2584, 0x00A6, 0x00CC, 0x2580,
	0x00D3, 0x00DF, 0x00D4, 0x00D2, 0x00F5, 0x00D5, 0x00B5, 0x00FE, 0x00DE, 0x00DA, 0x00DB, 0x00D9, 0x00FD, 0x00DD, 0x00AF, 0x00B4,
	0x00AD, 0x00B1, 0x2017, 0x00BE, 0x00B6, 0x00A7, 0x00F7, 0x00B8, 0x00B0, 0x00A8, 0x00B7, 0x00B9, 0x00B3, 0x00B2, 0x25A0, 0x00A0,
};

// ---- The modes

struct TMode
{
	const TRMFont	*pFont;
	int		nScale;		// each font pixel nScale x nScale
	int		nLogicalW;	// composite: the canvas's width (720 or 480); 0: the frame's
	int		nCols;		// composite: the columns; 0: as many as fit
	bool		bMono;
	const char	*pName;
};

static const TMode s_Modes720[] =
{
	{&terminusbold20x10, 1, 0, 0, false, "Normal"},	// 128 x 36, Terminus Bold 10 x 20
	{&terminusbold16x8, 1, 0, 0, false, "Small"},	// 160 x 45, Terminus Bold 8 x 16
	{&terminusbold32x16, 1, 0, 0, false, "Large"},	// 80 x 22, Terminus Bold 16 x 32
};
static const TMode s_Modes1080[] =
{
	{&terminusbold32x16, 1, 0, 0, false, "Normal"},	// 120 x 33, Terminus Bold 16 x 32
	{&terminusbold24x12, 1, 0, 0, false, "Small"},	// 160 x 45, Terminus Bold 12 x 24
	{&terminusbold24x12, 2, 0, 0, false, "Large"},	// 80 x 22, Terminus Bold 12 x 24 at 2x
};
// the ESP32's four (its k_mode_names); the font is chosen by the scan below
static const TMode s_ModesComposite[] =
{
	{&vga8x8, 1, 720, 72, false, "72 columns, colour"},
	{&vga8x8, 1, 720, 72, true, "72 columns, grey"},
	{&vga8x8, 1, 480, 48, false, "48 columns, colour"},
	{&vga8x8, 1, 480, 48, true, "48 columns, grey"},
};
// RaspMetal: the same on HDMI 480p and 576p, with a flat panel's margins (3.5 % a side): 24
// samples (16 at 480 wide) from the sides, 16 or 20 lines from the edges, the rows that fit
static const TMode s_ModesTVHDMI[] =
{
	{&vga8x8, 1, 720, 84, false, "84 columns, colour"},
	{&vga8x8, 1, 720, 84, true, "84 columns, grey"},
	{&vga8x8, 1, 480, 56, false, "56 columns, colour"},
	{&vga8x8, 1, 480, 56, true, "56 columns, grey"},
};

// The colours: the ESP32 version's cvbs_ui.c (colour(), s_grey[]), as RGB
static const uint32_t s_Colour[FMP_C_COUNT] =
{
	RMUI_RGB (0, 0, 0), RMUI_RGB (102, 102, 102), RMUI_RGB (153, 153, 153), RMUI_RGB (204, 204, 204),
	RMUI_RGB (255, 255, 255), RMUI_RGB (38, 64, 166),
	RMUI_RGB (51, 89, 255), RMUI_RGB (255, 51, 38), RMUI_RGB (38, 217, 64), RMUI_RGB (255, 102, 191),
	RMUI_RGB (230, 230, 230),
	RMUI_RGB (255, 178, 38), RMUI_RGB (255, 230, 77), RMUI_RGB (89, 230, 89), RMUI_RGB (89, 217, 255),
	RMUI_RGB (255, 89, 77),
};
// RaspMetal (MetalNext's FILES): the
// same roles on MetalNext's graphite, its cyan and amber
static const uint32_t s_Metal[FMP_C_COUNT] =
{
	RMUI_RGB (0x0C, 0x0E, 0x10), RMUI_RGB (0x5A, 0x62, 0x6C), RMUI_RGB (0x8A, 0x92, 0x9C), RMUI_RGB (0xC8, 0xCD, 0xD4),
	RMUI_RGB (0xEE, 0xF1, 0xF4), RMUI_RGB (0x16, 0x19, 0x1D),
	RMUI_RGB (51, 89, 255), RMUI_RGB (255, 51, 38), RMUI_RGB (38, 217, 64), RMUI_RGB (255, 102, 191),
	RMUI_RGB (230, 230, 230),
	RMUI_RGB (0xF0, 0xB0, 0x30), RMUI_RGB (0xF0, 0xC0, 0x40), RMUI_RGB (0x9C, 0xC8, 0x8C), RMUI_RGB (0x1F, 0xB8, 0xE8),
	RMUI_RGB (0xE8, 0x60, 0x4C),
};
static const uint32_t *s_pColour = s_Colour;

void FMScreenSetLook (int nLook)
{
	s_pColour = nLook == 1 ? s_Metal : s_Colour;
}

static const float s_Grey[FMP_C_COUNT] =
{
	0.00f, 0.45f, 0.60f, 0.78f, 1.00f, 0.00f, 0.60f, 0.60f, 0.60f, 0.60f, 0.60f, 0.78f, 1.00f, 0.78f, 1.00f, 0.30f,
};

static TFMScreenSetup s_Setup;
static const TMode *s_pModes = s_Modes720;
static int s_nModes = 3;
static int s_nMode;
static fmp_layout_t s_Layout;
static uint32_t s_Palette[FMP_C_COUNT];
static const TRMFont *s_pFont;
static int s_nScale;
static TRMSurface s_Canvas;
static int s_nFrameW, s_nFrameH;
#define MAX_LINES	1080
static uint8_t s_RowDirty[MAX_LINES];	// the canvas rows changed since the last present

static void Dirty (int y0, int y1)
{
	if (y0 < 0) y0 = 0;
	if (y1 > MAX_LINES) y1 = MAX_LINES;
	if (y0 < y1) memset (s_RowDirty + y0, 1, (size_t) (y1 - y0));
}

static void Layout (void)
{
	const TMode &M = s_pModes[s_nMode];
	const bool bComposite = s_Setup.Output == FMOutputComposite;
	s_pFont = M.pFont;
	s_nScale = M.nScale;
	if (bComposite && s_Setup.bInterlaced)
	{
		s_pFont = &terminusbold16x8;		// 480 or 576 lines: 8 x 16, the same grid
	}
	const int nLineH = bComposite ? (s_Setup.bPAL ? 288 : 240) * (s_Setup.bInterlaced ? 2 : 1) : s_nFrameH;
	const int nW = bComposite ? M.nLogicalW : s_nFrameW;
	fmp_layout_t &L = s_Layout;
	L.cw = s_pFont->nWidth * s_nScale;
	L.ch = s_pFont->nHeight * s_nScale;
	L.width = nW;
	L.height = nLineH;
	L.mono = M.bMono;
	L.name = M.pName;
	if (bComposite)
	{
		L.cols = M.nCols;
		L.rows = s_Setup.bHDMI ? (nLineH - 2 * (s_Setup.bPAL ? 20 : 16) / (s_Setup.bInterlaced ? 1 : 2)) / L.ch
				       : s_Setup.bPAL ? 30 : 26;
		// the TV's centre: cvbs_x in steps of 2 samples (a sample a pixel at 720, 1.5 at 480), cvbs_y
		// in lines
		const int nDX = s_Setup.nPosX * 2 * nW / 720, nDY = s_Setup.nPosY * (s_Setup.bInterlaced ? 2 : 1);
		const int nSpareX = nW - L.cols * L.cw, nSpareY = nLineH - L.rows * L.ch;
		L.x0 = nSpareX / 2 + nDX;
		L.y0 = nSpareY / 2 + nDY;
		L.x0 = L.x0 < 0 ? 0 : L.x0 > nSpareX ? nSpareX : L.x0;
		L.y0 = L.y0 < 0 ? 0 : L.y0 > nSpareY ? nSpareY : L.y0;
	}
	else
	{
		L.cols = nW / L.cw;
		L.rows = nLineH / L.ch;
		L.x0 = (nW - L.cols * L.cw) / 2;
		L.y0 = (nLineH - L.rows * L.ch) / 2;
	}
	for (int i = 0; i < FMP_C_COUNT; i++)
	{
		const int g = (int) (s_Grey[i] * 255.0f + 0.5f);
		s_Palette[i] = M.bMono ? RMUI_RGB (g, g, g) : s_pColour[i];
	}

	// the canvas: the frame itself on HDMI (copied into it), the logical frame on composite
	if (s_Canvas.pPixels == 0 || s_Canvas.nWidth * s_Canvas.nHeight < nW * nLineH)
	{
		delete [] s_Canvas.pPixels;
		s_Canvas.pPixels = new uint32_t[(size_t) nW * nLineH];
	}
	s_Canvas.nWidth = nW;
	s_Canvas.nHeight = nLineH;
	s_Canvas.nPitch = nW;
	RMFill (s_Canvas, 0, 0, nW, nLineH, s_Palette[FMP_C_BLACK]);
	Dirty (0, nLineH);
}

void FMScreenSetup (const TFMScreenSetup &rSetup, int nMode)
{
	s_Setup = rSetup;
	switch (rSetup.Output)
	{
	case FMOutput720:
		s_pModes = s_Modes720;
		s_nModes = 3;
		s_nFrameW = 1280;
		s_nFrameH = 720;
		break;
	case FMOutput1080:
		s_pModes = s_Modes1080;
		s_nModes = 3;
		s_nFrameW = 1920;
		s_nFrameH = 1080;
		break;
	case FMOutputComposite:
		s_pModes = rSetup.bHDMI ? s_ModesTVHDMI : s_ModesComposite;
		s_nModes = 4;
		s_nFrameW = 720;
		s_nFrameH = rSetup.bPAL ? 576 : 480;
		break;
	}
	s_nMode = nMode >= 0 && nMode < s_nModes ? nMode : 0;
	Layout ();
}

void FMScreenFrameSize (int *pWidth, int *pHeight)
{
	*pWidth = s_nFrameW;
	*pHeight = s_nFrameH;
}

const char *FMScreenModeKey (void)
{
	return s_Setup.Output == FMOutput720 ? "mode_720" : s_Setup.Output == FMOutput1080 ? "mode_1080" : "mode_cvbs";
}

// Only the rows that changed, in runs: a cursor's move is its two rows and the status line, not the
// rows between them (the framebuffer is uncached memory, only written; the Pi 5's is cached: the host
// has it written back when this says rows were written)
bool FMScreenPresent (const TRMSurface &rFrame, bool bAll)
{
	const int nH = s_Canvas.nHeight < MAX_LINES ? s_Canvas.nHeight : MAX_LINES;
	if (bAll)
	{
		Dirty (0, nH);
	}
	if (rFrame.pPixels == 0)
	{
		return false;
	}
	const int nW = s_Canvas.nWidth < rFrame.nWidth ? s_Canvas.nWidth : rFrame.nWidth;
	bool bWritten = false;
	for (int y0 = 0; y0 < nH; )
	{
		if (!s_RowDirty[y0])
		{
			y0++;
			continue;
		}
		int y1 = y0;
		while (y1 < nH && s_RowDirty[y1]) s_RowDirty[y1++] = 0;
		bWritten = true;
		if (s_Setup.Output == FMOutputComposite)
		{
			RMPresent (s_Canvas, rFrame, s_Setup.bInterlaced ? 1 : 2, 0, y0, s_Canvas.nWidth, y1 - y0);
		}
		else
		{
			for (int y = y0; y < y1 && y < rFrame.nHeight; y++)
			{
				memcpy (rFrame.pPixels + (size_t) y * rFrame.nPitch,
					s_Canvas.pPixels + (size_t) y * s_Canvas.nPitch, (size_t) nW * 4);
			}
		}
		y0 = y1;
	}
	return bWritten;
}

void FMScreenPrompt (const TRMSurface &rFrame, const char *pText)
{
	const uint32_t Bg = RMUI_RGB (0x10, 0x20, 0x60), Fg = RMUI_RGB (0xFF, 0xE0, 0x66);
	if (s_Setup.Output != FMOutputComposite)
	{
		const int nBand = 32 * rFrame.nHeight / 720;
		RMFill (rFrame, 0, rFrame.nHeight - nBand, rFrame.nWidth, nBand, Bg);
		RMText (rFrame, 24, rFrame.nHeight - nBand + (nBand - 20) / 2, pText, terminusbold20x10, Fg, Bg,
			rFrame.nWidth - 48);
		return;
	}
	static uint32_t s_Line[720 * 8];
	const TRMSurface L = {s_Line, rFrame.nWidth < 720 ? rFrame.nWidth : 720, 8, 720};
	RMFill (L, 0, 0, L.nWidth, L.nHeight, Bg);
	RMText (L, 72, 0, pText, vga8x8, Fg, Bg, L.nWidth - 144);
	const int y0 = rFrame.nHeight - 2 * 8 - 2 * 16;		// above the bottom 16 TV lines (the safe area)
	RMFill (rFrame, 0, y0 - 4, rFrame.nWidth, 2 * 8 + 8, Bg);
	for (int y = 0; y < 8; y++)
	{
		for (int k = 0; k < 2; k++)
		{
			memcpy (rFrame.pPixels + (size_t) (y0 + 2 * y + k) * rFrame.nPitch, s_Line + (size_t) y * L.nPitch,
				(size_t) L.nWidth * 4);
		}
	}
}

bool FMScreenIsMono (void)
{
	return s_pModes[s_nMode].bMono;
}

const TRMFont &FMScreenSmallFont (void)
{
	return vga8x8;
}

// ---- fm_platform.h's screen

extern "C" int fmp_modes (void)
{
	return s_nModes;
}

extern "C" int fmp_mode (void)
{
	return s_nMode;
}

extern "C" void fmp_set_mode (int nMode)
{
	s_nMode = nMode >= 0 && nMode < s_nModes ? nMode : 0;
	Layout ();
	fmp_save_u8 (FMScreenModeKey (), (uint8_t) s_nMode);
}

extern "C" void fmp_get_layout (fmp_layout_t *pLayout)
{
	*pLayout = s_Layout;
}

extern "C" void fmp_fill (int px, int py, int w, int h, int nColour)
{
	if (px < 0) w += px, px = 0;
	if (py < 0) h += py, py = 0;
	if (px + w > s_Canvas.nWidth) w = s_Canvas.nWidth - px;
	if (py + h > s_Canvas.nHeight) h = s_Canvas.nHeight - py;
	if (w <= 0 || h <= 0 || nColour < 0 || nColour >= FMP_C_COUNT)
	{
		return;
	}
	RMFill (s_Canvas, px, py, w, h, s_Palette[nColour]);
	Dirty (py, py + h);
}

// A cell's pixels as a mask, set where the foreground goes
#define MASK_W	32
#define MASK_H	64
static uint8_t s_Mask[MASK_H][MASK_W];

static void Rect (int x0, int y0, int x1, int y1)
{
	for (int y = y0 < 0 ? 0 : y0; y < y1 && y < MASK_H; y++)
	{
		for (int x = x0 < 0 ? 0 : x0; x < x1 && x < MASK_W; x++)
		{
			s_Mask[y][x] = 1;
		}
	}
}

// Line drawing: each arm 0 (none), 1 (single) or 2 (double)
static const struct { uint16_t u; uint8_t up, down, left, right; } s_Box[] =
{
	{0x2500, 0, 0, 1, 1}, {0x2502, 1, 1, 0, 0}, {0x250C, 0, 1, 0, 1}, {0x2510, 0, 1, 1, 0},
	{0x2514, 1, 0, 0, 1}, {0x2518, 1, 0, 1, 0}, {0x251C, 1, 1, 0, 1}, {0x2524, 1, 1, 1, 0},
	{0x252C, 0, 1, 1, 1}, {0x2534, 1, 0, 1, 1}, {0x253C, 1, 1, 1, 1}, {0x2550, 0, 0, 2, 2},
	{0x2551, 2, 2, 0, 0}, {0x2554, 0, 2, 0, 2}, {0x2557, 0, 2, 2, 0}, {0x255A, 2, 0, 0, 2},
	{0x255D, 2, 0, 2, 0}, {0x2560, 2, 2, 0, 2}, {0x2563, 2, 2, 2, 0}, {0x2566, 0, 2, 2, 2},
	{0x2569, 2, 0, 2, 2}, {0x256C, 2, 2, 2, 2}, {0x255F, 2, 2, 0, 1}, {0x2562, 2, 2, 1, 0},
	{0x2564, 0, 1, 2, 2}, {0x2567, 1, 0, 2, 2}, {0x2552, 0, 1, 0, 2}, {0x2555, 0, 1, 2, 0},
	{0x2558, 1, 0, 0, 2}, {0x255B, 1, 0, 2, 0}, {0x2553, 0, 2, 0, 1}, {0x2556, 0, 2, 1, 0},
	{0x2559, 2, 0, 0, 1}, {0x255C, 2, 0, 1, 0}, {0x255E, 1, 1, 0, 2}, {0x2561, 1, 1, 2, 0},
	{0x2565, 0, 2, 1, 1}, {0x2568, 2, 0, 1, 1}, {0x256A, 1, 1, 2, 2}, {0x256B, 2, 2, 1, 1},
};

static bool BoxMask (unsigned u, int w, int h)
{
	unsigned i = 0;
	while (i < sizeof s_Box / sizeof s_Box[0] && s_Box[i].u != u) i++;
	if (i == sizeof s_Box / sizeof s_Box[0])
	{
		return false;
	}
	const int up = s_Box[i].up, down = s_Box[i].down, left = s_Box[i].left, right = s_Box[i].right;

	// the strokes: composite's as the ESP32's (verticals 2 wide, horizontals 1 high progressive, 2
	// interlaced; a double vertical one stroke), HDMI's by the cell (2 to 4)
	const bool bComposite = s_Setup.Output == FMOutputComposite;
	const int t = (w + 4) / 6;
	const int tv = bComposite ? 2 : t, th = bComposite ? (h >= 16 ? 2 : 1) : t;
	const int vx = (w - tv) / 2, hy = (h - th) / 2;
	const int Lx = bComposite ? vx : (w - 3 * tv) / 2, Rx = bComposite ? vx : Lx + 2 * tv;
	const int Ty = (h - 3 * th) / 2, By = Ty + 2 * th;
	const bool bVd = up == 2 || down == 2, bHd = left == 2 || right == 2;

	if (up == 1) Rect (vx, 0, vx + tv, bHd ? Ty + th : hy + th);
	if (down == 1) Rect (vx, bHd ? By : hy, vx + tv, h);
	if (left == 1) Rect (0, hy, bVd ? Lx + tv : vx + tv, hy + th);
	if (right == 1) Rect (bVd ? Rx : vx, hy, w, hy + th);
	if (up == 2)
	{
		const int nL = left == 2 ? Ty + th : right == 2 ? By + th : down == 2 ? h : hy + th;
		const int nR = right == 2 ? Ty + th : left == 2 ? By + th : down == 2 ? h : hy + th;
		Rect (Lx, 0, Lx + tv, nL);
		Rect (Rx, 0, Rx + tv, nR);
	}
	if (down == 2)
	{
		const int nL = left == 2 ? By : right == 2 ? Ty : up == 2 ? 0 : hy;
		const int nR = right == 2 ? By : left == 2 ? Ty : up == 2 ? 0 : hy;
		Rect (Lx, nL, Lx + tv, h);
		Rect (Rx, nR, Rx + tv, h);
	}
	if (left == 2)
	{
		const int nT = up == 2 ? Lx + tv : down == 2 ? Rx + tv : right == 2 ? w : vx + tv;
		const int nB = down == 2 ? Lx + tv : up == 2 ? Rx + tv : right == 2 ? w : vx + tv;
		Rect (0, Ty, nT, Ty + th);
		Rect (0, By, nB, By + th);
	}
	if (right == 2)
	{
		const int nT = up == 2 ? Rx : down == 2 ? Lx : left == 2 ? 0 : vx;
		const int nB = down == 2 ? Rx : up == 2 ? Lx : left == 2 ? 0 : vx;
		Rect (nT, Ty, w, Ty + th);
		Rect (nB, By, w, By + th);
	}
	return true;
}

static void GlyphMask (uint8_t c, int w, int h)
{
	memset (s_Mask, 0, sizeof s_Mask);
	unsigned u = c < 0x80 ? c : fmp_cp850[c - 0x80];
	if (c < 0x20)
	{
		u = c == FMP_CH_TEE_RIGHT ? 0x255F : c == FMP_CH_TEE_LEFT ? 0x2562 : c == 0x18 ? '^' : c == 0x19 ? 'v'
		  : c == 0x1A ? '>' : c == 0x1B ? '<' : c == 0x07 ? '*' : ' ';
	}
	if (u >= 0x2500 && u < 0x2580)
	{
		if (BoxMask (u, w, h))
		{
			return;
		}
		u = '+';
	}
	const bool bStripes = s_Setup.Output == FMOutputComposite && !s_Setup.bHDMI;	// HDMI's dots on 480p, 576p
	switch (u)
	{
	case 0x2588: Rect (0, 0, w, h); return;			// full block
	case 0x2584: Rect (0, h / 2, w, h); return;		// lower half
	case 0x2580: Rect (0, 0, w, h / 2); return;		// upper half
	case 0x25A0: Rect (w / 4, h / 4, w - w / 4, h - h / 4); return;	// a square
	case 0x2591: case 0x2592: case 0x2593:			// shades: composite stripes, HDMI dots
		for (int y = 0; y < h && y < MASK_H; y++)
		{
			for (int x = 0; x < w && x < MASK_W; x++)
			{
				const int k = bStripes ? y : x + 2 * y;
				s_Mask[y][x] = u == 0x2591 ? (bStripes ? k % 4 == 1 : (x % 2 == 0 && y % 2 == 0))
					     : u == 0x2592 ? (bStripes ? k % 2 == 1 : (x + y) % 2 == 0)
					     : (bStripes ? k % 4 != 0 : !(x % 2 == 0 && y % 2 == 0));
			}
		}
		return;
	}
	const TRMFont &F = *s_pFont;
	if (!((u >= 0x20 && u < 0x7F) || (u >= 0xA0 && u <= 0xFF)) || (int) u < F.nFirst || (int) u > F.nLast)
	{
		u = '?';
	}
	const unsigned char *pBits = F.pBits + (size_t) (u - F.nFirst) * F.nHeight * F.nRowBytes;
	for (int y = 0; y < h && y < MASK_H; y++)
	{
		const unsigned char *pRow = pBits + (y / s_nScale) * F.nRowBytes;
		for (int x = 0; x < w && x < MASK_W; x++)
		{
			const int fx = x / s_nScale;
			s_Mask[y][x] = (pRow[fx / 8] & (0x80 >> (fx % 8))) != 0;
		}
	}
}

extern "C" void fmp_cell (int px, int py, uint8_t c, int fg, int bg)
{
	const int w = s_Layout.cw, h = s_Layout.ch;
	if (px < 0 || py < 0 || px + w > s_Canvas.nWidth || py + h > s_Canvas.nHeight)
	{
		return;
	}
	GlyphMask (c, w, h);
	const uint32_t F = s_Palette[fg & 15], B = s_Palette[bg & 15];
	for (int y = 0; y < h; y++)
	{
		uint32_t *p = s_Canvas.pPixels + (size_t) (py + y) * s_Canvas.nPitch + px;
		for (int x = 0; x < w; x++)
		{
			p[x] = s_Mask[y][x] ? F : B;
		}
	}
	Dirty (py, py + h);
}
