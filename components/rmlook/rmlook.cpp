// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmlook: see rmlook.h. Moved from apps/metalnext/nxui.cpp: MetalNext's screens draw the same pixels
// through it (its PC drafts compared before and after).
#include "rmlook.h"

#if defined (__aarch64__)
#include <arm_neon.h>
#endif

#include <algorithm>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "fonts/terminusbold32x16.h"
#include "fonts/terminusbold24x12.h"
#include "fonts/terminusbold20x10.h"
#include "fonts/terminusbold16x8.h"
#include "fonts/vga8x8.h"

static int C (const TRMLook &L, int nComposite, int nHDMI)	{ return RMLookC (L, nComposite, nHDMI); }

TRMLook RMLookLayout (const TRMSurface &rFull, bool bComposite, bool b50, bool bOverscan, const char *pName,
		      const rmlook_deco_t *pDeco)
{
	TRMLook L;
	if (!bComposite && rFull.nWidth >= 1920)
	{
		L = {rFull, rFull, false, b50, &terminusbold32x16, &terminusbold32x16, &terminusbold24x12, 2, 40, 84, 56, 30, 840,
		     pName, pDeco};
	}
	else if (!bComposite)
	{
		L = {rFull, rFull, false, b50, &terminusbold32x16, &terminusbold24x12, &terminusbold20x10, 1, 28, 56, 40, 20, 560,
		     pName, pDeco};
	}
	else
	{
		const bool bTall = rFull.nHeight >= 480;		// interlaced: twice the lines
		// a CRT's margins on composite; on HDMI 480p and 576p a flat panel's, the text 24 samples from the sides (20 and
		// the 4 of nPad) and 16 or 20 lines from the edges
		const int nY = bOverscan ? (b50 ? 20 : 16) * (bTall ? 2 : 1) : (b50 ? 20 : 16) / (bTall ? 1 : 2);
		L.S = RMSafeArea (rFull, bOverscan ? 64 : 20, nY);
		L.Full = rFull;
		L.bComposite = true;
		L.b50 = b50;
		L.pTitle = bTall ? &terminusbold16x8 : &vga8x8;
		L.pText = L.pSmall = bTall ? &terminusbold16x8 : &vga8x8;
		L.nTitleScale = 2;
		L.nRow = bTall ? 20 : 10;
		L.nHead = bTall ? 40 : 20;
		L.nFoot = bTall ? 24 : 12;
		L.nPad = 4;
		L.nMenuW = 300;
		L.pName = pName;
		L.pDeco = pDeco;
	}
	return L;
}

void RMLookPicture (const TRMSurface &S, int x, int y, const rmlook_icon_t &P)
{
	for (int r = 0; r < P.height; r++)
	{
		if (y + r < 0 || y + r >= S.nHeight) continue;
		uint32_t *d = S.pPixels + (size_t) (y + r) * S.nPitch;
		const uint32_t *s = P.pixels + (size_t) r * P.width;
		for (int c = 0; c < P.width; c++)
		{
			const uint32_t p = s[c], k = 255 - (p >> 24);
			if (k == 255 || x + c < 0 || x + c >= S.nWidth) continue;
			const uint32_t q = k != 0 ? d[x + c] : 0;
			uint32_t o = 0xFF;
			for (int n = 16; n >= 0; n -= 8)
			{
				o = o << 8 | std::min (((p >> n) & 0xFF) + (((q >> n) & 0xFF) * k + 127) / 255, 255U);
			}
			d[x + c] = o;
		}
	}
}

// The icon for a band h rows high: the highest that leaves a ninth above and below; 0: none
static const rmlook_icon_t *Icon (const rmlook_deco_t *pDeco, int h)
{
	const int nMost = h - 2 * (h / 9 > 1 ? h / 9 : 1);
	const rmlook_icon_t *pBest = 0;
	for (int i = 0; pDeco->icon != 0 && i < pDeco->count; i++)
	{
		const rmlook_icon_t &I = pDeco->icon[i];
		if (I.height <= nMost && (pBest == 0 || I.height > pBest->height)) pBest = &I;
	}
	return pBest;
}

void RMLookDecorate (const TRMSurface &S, const rmlook_deco_t *pDeco, int xRight, int y, int h, uint32_t nPaper)
{
	if (pDeco == 0 || pDeco->count <= 0)
	{
		return;
	}
	const int n = pDeco->count < 8 ? pDeco->count : 8;
	switch (pDeco->style)
	{
	case RMLOOK_DECO_SLANTED: {		// MetalNext's stripes (nxui's Stripes, unchanged for four)
		const int w = h * 2 / 5 > 4 ? h * 2 / 5 : 4;
		for (int r = 0; r < h; r++)
		{
			const int x0 = xRight - n * w - h + r;
			for (int k = 0; k < n; k++) RMFill (S, x0 + k * w, y + h - 1 - r, w, 1, pDeco->colour[k]);
			RMFill (S, x0 + n * w, y + h - 1 - r, xRight - (x0 + n * w), 1, nPaper);
		}
		} break;

	case RMLOOK_DECO_CHIPS: {
		const int s = h / 2 > 4 ? h / 2 : 4, gap = s / 4 > 1 ? s / 4 : 1;
		const int x0 = xRight - s / 2 - (n * s + (n - 1) * gap), y0 = y + (h - s) / 2;
		for (int k = 0; k < n; k++) RMFill (S, x0 + k * (s + gap), y0, s, s, pDeco->colour[k]);
		} break;

	case RMLOOK_DECO_VERTICAL: {		// as the slanted stripes, upright
		const int w = h * 2 / 5 > 4 ? h * 2 / 5 : 4;
		for (int k = 0; k < n; k++) RMFill (S, xRight - (n - k) * w, y, w, h, pDeco->colour[k]);
		} break;

	case RMLOOK_DECO_ICON:
		if (const rmlook_icon_t *pIcon = Icon (pDeco, h))
		{
			RMLookPicture (S, xRight - pIcon->width, y + (h - pIcon->height) / 2, *pIcon);
		}
		break;

	default:
		break;
	}
}

int RMLookDecoWidth (const rmlook_deco_t *pDeco, int h)
{
	if (pDeco == 0 || pDeco->count <= 0)
	{
		return 0;
	}
	const int n = pDeco->count < 8 ? pDeco->count : 8;
	switch (pDeco->style)
	{
	case RMLOOK_DECO_SLANTED:	return n * (h * 2 / 5 > 4 ? h * 2 / 5 : 4) + h;
	case RMLOOK_DECO_CHIPS:		{ const int s = h / 2 > 4 ? h / 2 : 4, gap = s / 4 > 1 ? s / 4 : 1;
					  return s / 2 + n * s + (n - 1) * gap; }
	case RMLOOK_DECO_VERTICAL:	return n * (h * 2 / 5 > 4 ? h * 2 / 5 : 4);
	case RMLOOK_DECO_ICON:		{ const rmlook_icon_t *pIcon = Icon (pDeco, h); return pIcon != 0 ? pIcon->width : 0; }
	default:			return 0;
	}
}

static void Decoration (const TRMLook &L, int xRight, int y, int h)
{
	RMLookDecorate (L.S, L.pDeco, xRight, y, h, RMLookHead);
}

int RMLookHeader (const TRMLook &L, const char *const *pSections, int nSections, int nActive)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText;
	const int h = L.nHead, gap = C (L, 4, 12);
	RMFill (S, 0, 0, S.nWidth, h, RMLookHead);
	const int th = L.pTitle->nHeight * L.nTitleScale;
	int x = L.nPad;
	const int nAfterName = C (L, 16, 40);
	x += RMTextScaled (S, x, (h - th) / 2, L.pName != 0 ? L.pName : "", *L.pTitle, L.nTitleScale, RMLookHeadText, RMLookHead)
	     + nAfterName;
	// Sections that don't fit before the decoration show as a run of whole
	// ones holding the active one, a filled triangle at a side where some are hidden; all of them when they fit
	// the left triangle twice as far from the name as a section would be
	const int sp = C (L, 2, 6), tw = T.nHeight / 2 + 1, tri = tw + 2 * sp, triLeft = tri + nAfterName + sp;
	const int xEnd = S.nWidth - C (L, 2, 16) - RMLookDecoWidth (L.pDeco, h) - C (L, 4, 12);
	auto Width = [&] (int a, int b)
	{
		int w = 0;
		for (int i = a; i <= b; i++) w += RMTextWidth (pSections[i], T) + 2 * gap + (i < b ? sp : 0);
		return w;
	};
	int nFirst = 0, nLast = nSections - 1;
	while (nActive >= 0 && nFirst < nLast
	       && Width (nFirst, nLast) > xEnd - x - (nFirst > 0 ? triLeft : 0) - (nLast < nSections - 1 ? tri : 0))
	{
		if (nLast > nActive && (nLast - nActive >= nActive - nFirst || nFirst >= nActive)) nLast--;	// the farther side
		else nFirst++;
	}
	auto Triangle = [&] (int x0, bool bRight)	// tw wide, T.nHeight high, on the text's line
	{
		const int y0 = (h - T.nHeight) / 2;
		for (int r = 0; r < T.nHeight; r++)
		{
			const int d = r < T.nHeight - 1 - r ? r : T.nHeight - 1 - r, w = d + 1 < tw ? d + 1 : tw;
			RMFill (S, bRight ? x0 : x0 + tw - w, y0 + r, w, 1, RMLookCyan);
		}
	};
	if (nActive >= 0 && nFirst > 0)
	{
		Triangle (x + nAfterName + 2 * sp, false);
		x += triLeft;
	}
	for (int i = nFirst; i <= nLast && nActive >= 0; i++)
	{
		const int w = RMTextWidth (pSections[i], T) + 2 * gap;
		RMText (S, x + gap, (h - T.nHeight) / 2, pSections[i], T, i == nActive ? RMLookHeadText : RMLookTabText, RMLookHead);
		if (i == nActive) RMFill (S, x, h - C (L, 2, 5), w, C (L, 2, 5), RMLookCyan);
		x += w + sp;
	}
	if (nActive >= 0 && nLast < nSections - 1)
	{
		Triangle (x, true);
	}
	Decoration (L, S.nWidth - C (L, 2, 16), 0, h);
	RMFill (S, 0, h, S.nWidth, C (L, 1, 2), RMLookCyan);
	return h + C (L, 1, 2);
}

void RMLookFooter (const TRMLook &L, const char *const *pKeys, const char *pRight)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pSmall;
	const int h = L.nFoot, y = S.nHeight - h, ty = y + (h - T.nHeight) / 2;
	RMFill (S, 0, y, S.nWidth, h, RMLookFoot);
	if (!L.bComposite) RMFill (S, 0, y, S.nWidth, 1, RMLookEdge);
	int x = L.nPad;
	for (int i = 0; pKeys[i] != 0; i += 2)
	{
		x += RMText (S, x, ty, pKeys[i], T, RMLookCyan, RMLookFoot) + T.nWidth;
		x += RMText (S, x, ty, pKeys[i + 1], T, RMLookTabText, RMLookFoot) + C (L, 16, 28);
	}
	RMTextRight (S, S.nWidth - L.nPad, ty, pRight != 0 ? pRight : "", T, RMLookTabText, RMLookFoot);
}

int RMLookStatusH (const TRMLook &L)	{ return L.nRow + C (L, 2, 6); }

void RMLookStatusLine (const TRMLook &L, const char *pLeft, const char *pRight, uint32_t nRightInk)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText;
	const int h = RMLookStatusH (L), y = S.nHeight - L.nFoot - h, ty = y + (h - T.nHeight) / 2;
	RMFill (S, 0, y, S.nWidth, h, RMLookBand);
	const int wr = RMTextWidth (pRight, T);
	RMText (S, L.nPad, ty, pLeft, T, RMLookText, RMLookBand, S.nWidth - 3 * L.nPad - wr);
	RMTextRight (S, S.nWidth - L.nPad, ty, pRight, T, nRightInk, RMLookBand);
}

void RMLookBox (const TRMLook &L, int x, int y, int w, int h, int th, const char *pTitle, uint32_t nTitleInk,
		const char *pSecond, uint32_t nSecondInk)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText;
	const int b = C (L, 1, 3);
	RMFill (S, x - b, y - b, w + 2 * b, h + 2 * b, RMLookCyan);
	RMFill (S, x, y, w, h, RMLookPanel);
	RMFill (S, x, y, w, th, RMLookHead);
	const int tx = x + C (L, 6, 16), ty = y + (th - T.nHeight) / 2;
	const int tw = RMText (S, tx, ty, pTitle, T, nTitleInk, RMLookHead);
	if (pSecond != 0)
	{
		RMText (S, tx + tw + T.nWidth * 2, ty, pSecond, T, nSecondInk, RMLookHead, w - (tx - x) - tw - T.nWidth * 2 - th * 2);
	}
	// stripes end at the box's edge; an icon a little before it
	Decoration (L, x + w - (L.pDeco != 0 && L.pDeco->style == RMLOOK_DECO_ICON ? C (L, 3, 10) : 0), y, th);
	RMFill (S, x, y + th, w, C (L, 1, 2), RMLookCyan);
}

void RMLookKeep (const TRMLook &L, const char *pMode, const char *pOld, int nSeconds, int nTotal, int *pRect)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText;
	const int b = C (L, 1, 3), th = L.nRow + C (L, 4, 16), m = C (L, 10, 32), lh = T.nHeight + C (L, 3, 10);
	const int gap = C (L, 16, 40), barh = C (L, 3, 10);
	char Revert[96];
	snprintf (Revert, sizeof Revert, "Reverting to %s in %d s", pOld, nSeconds);
	static const char *const Keys[] = {"ENTER", "keep", "ESC", "revert", 0};
	int kw = -gap;
	for (int i = 0; Keys[i] != 0; i += 2) kw += RMTextWidth (Keys[i], T) + T.nWidth + RMTextWidth (Keys[i + 1], T) + gap;
	const int k = RMLookBig (L), bigh = L.pTitle->nHeight * k, bigw = RMTextWidth (pMode, *L.pTitle) * k;
	int w = std::max (std::max (bigw, RMTextWidth (Revert, T)), kw) + 2 * m;
	w = std::max (w, S.nWidth * 6 / 10);		// big, filling the screen
	w = std::min (w, S.nWidth - 2 * b);
	const int h = th + C (L, 1, 2) + m + bigh + m + barh + m + lh + C (L, 4, 14) + T.nHeight + m;
	const int x = (S.nWidth - w) / 2, y = (S.nHeight - h) / 2;
	RMLookBox (L, x, y, w, h, th, "KEEP THIS VIDEO MODE?", RMLookCyan);
	int ry = y + th + C (L, 1, 2) + m;
	RMTextScaled (S, (S.nWidth - bigw) / 2, ry, pMode, *L.pTitle, k, RMLookHeadText, RMLookPanel);
	ry += bigh + m;
	const int bw = w - 2 * m, full = nTotal > 0 ? bw * std::min (nSeconds, nTotal) / nTotal : 0;
	RMFill (S, x + m, ry, full, barh, RMLookFolder);
	RMFill (S, x + m + full, ry, bw - full, barh, RMLookEdge);
	ry += barh + m;
	RMText (S, (S.nWidth - RMTextWidth (Revert, T)) / 2, ry, Revert, T, RMLookFolder, RMLookPanel);
	ry += lh + C (L, 4, 14);
	int kx = (S.nWidth - kw) / 2;
	for (int i = 0; Keys[i] != 0; i += 2)
	{
		kx += RMText (S, kx, ry, Keys[i], T, RMLookCyan, RMLookPanel) + T.nWidth;
		kx += RMText (S, kx, ry, Keys[i + 1], T, RMLookText, RMLookPanel) + gap;
	}
	if (pRect != 0)
	{
		pRect[0] = x - b, pRect[1] = y - b, pRect[2] = w + 2 * b, pRect[3] = h + 2 * b;
	}
}

#define RGB	RMLOOK_RGB
#define WORK	{RMLOOK_DECO_VERTICAL, 3, {RGB (0xFB, 0xA8, 0x01), RGB (0xF9, 0x48, 0x00), RGB (0x61, 0x22, 0x01)}}
#define BEANS	{RMLOOK_DECO_VERTICAL, 3, {RGB (0xF6, 0x00, 0x00), RGB (0xFA, 0xB5, 0xB2), RGB (0x42, 0xC7, 0xF2)}}
static const TRMLookApp s_Apps[] = {
	{"metalzx", "METALZX", {RMLOOK_DECO_VERTICAL, 4, {RGB (0xD7, 0x00, 0x00), RGB (0xD7, 0xD7, 0x00), RGB (0x00, 0xD7, 0x00),
								  RGB (0x00, 0xD7, 0xD7)}}, "the Spectrum's stripes, upright"},
	{"celeste", "CELESTE", {RMLOOK_DECO_VERTICAL, 3, {RGB (0xFF, 0x77, 0xA8), RGB (0x29, 0xAD, 0xFF), RGB (0xFF, 0xF1, 0xE8)}},
	 "its pink, blue and snow"},
	{"nick", "NICK", {RMLOOK_DECO_VERTICAL, 3, {RGB (0x68, 0xAF, 0x51), RGB (0x94, 0x1E, 0x1C), RGB (0xD7, 0x91, 0x6D)}},
	 "from its title screen"},
	{"oldsite", "OLD SITE", {RMLOOK_DECO_VERTICAL, 3, {RGB (0x2F, 0x59, 0x6D), RGB (0x7E, 0xB5, 0xCF), RGB (0xFF, 0xF1, 0xE8)}},
	 "from its title screen"},
	{"beanbros", "BEAN BROTHERS", BEANS, "from its title screen"},
	{"beanbros2p", "BEAN BROTHERS 2P", BEANS, "Bean Brothers' colours"},
	{"trainyard", "TRAINYARD", {RMLOOK_DECO_VERTICAL, 3, {RGB (0x16, 0x4C, 0x47), RGB (0x76, 0xBE, 0x6C), RGB (0xF2, 0xE3, 0xB3)}},
	 "from its title screen"},
	{"daprgames", "DAPR GAMES", {RMLOOK_DECO_CHIPS, 6, {RGB (0x76, 0xBE, 0x6C), RGB (0xFF, 0x77, 0xA8), RGB (0x7E, 0xB5, 0xCF),
				  RGB (0x94, 0x1E, 0x1C), RGB (0xF6, 0x00, 0x00), RGB (0xFB, 0xA8, 0x01)}},
	 "a chip a game: Trainyard, Celeste, Old Site, Nick, Bean Brothers, WORK"},
	{"workproto", "WORK PROTOTYPES", WORK, "the Work games' amber"},
	{"work23a", "WORK 2023A", WORK, "the Work games' amber"},
	{"work23b", "WORK 2023B", WORK, "the Work games' amber"},
	{"work24a", "WORK 2024A", WORK, "the Work games' amber"},
	{"work25a", "WORK 2025A", WORK, "the Work games' amber"},
	{"work26a", "WORK 2026A", WORK, "the Work games' amber"},
	{"petrobots", "PETROBOTS", {RMLOOK_DECO_VERTICAL, 3, {RGB (0x1F, 0x20, 0x82), RGB (0x65, 0x76, 0xC7), RGB (0x81, 0x25, 0x4D)}},
	 "from its title screen"},
	{"vvvvvv", "VVVVVV", {RMLOOK_DECO_CHIPS, 6, {RGB (0x7C, 0xF6, 0xF6), RGB (0xF6, 0x8B, 0xEF), RGB (0xF6, 0xF0, 0x7C),
						RGB (0x7C, 0xF6, 0x8B), RGB (0x7C, 0x9C, 0xF6), RGB (0xF6, 0x7C, 0x7C)}},
	 "the six crew's colours"},
	{"cannonball", "CANNONBALL", {RMLOOK_DECO_VERTICAL, 3, {RGB (0x00, 0xC7, 0xC6), RGB (0x6E, 0xCB, 0xC6), RGB (0xAE, 0x00, 0x00)}},
	 "its colours"},
	{"supaplex", "SUPAPLEX", {RMLOOK_DECO_VERTICAL, 3, {RGB (0x36, 0x47, 0x71), RGB (0x89, 0x16, 0x15), RGB (0xC9, 0xC9, 0xC9)}},
	 "from its title screen"},
	{"240p", "240P TEST SUITE", {RMLOOK_DECO_CHIPS, 7, {RGB (0xC0, 0xC0, 0xC0), RGB (0xC0, 0xC0, 0x00), RGB (0x00, 0xC0, 0xC0),
							RGB (0x00, 0xC0, 0x00), RGB (0xC0, 0x00, 0xC0), RGB (0xC0, 0x00, 0x00),
							RGB (0x00, 0x00, 0xC0)}},
	 "colour bars"},
	{"pixphant01", "PIXPHANT01", {RMLOOK_DECO_VERTICAL, 3, {RGB (0xFB, 0xCB, 0x69), RGB (0xE0, 0x7A, 0x5F), RGB (0x3A, 0x3F, 0x8F)}},
	 "its editor's amber"},
	{"filecmd", "FILE COMMANDER", {RMLOOK_DECO_VERTICAL, 3, {RGB (0x22, 0x3E, 0xA0), RGB (0x58, 0xD5, 0xF8), RGB (0x82, 0xAD, 0xCF)}},
	 "its panels' blue"},
};
#undef WORK
#undef BEANS

const TRMLookApp *RMLookApp (const char *pId)
{
	for (const TRMLookApp &A : s_Apps)
	{
		if (pId != 0 && strcmp (A.pId, pId) == 0) return &A;
	}
	return 0;
}

const TRMLookApp *RMLookApps (int *pnApps)
{
	*pnApps = (int) (sizeof s_Apps / sizeof s_Apps[0]);
	return s_Apps;
}

// The screens over an app's picture are drawn into ordinary (cached) memory and their rectangle copied into the frame:
// drawn straight into the frame, Device memory (uncached), the KEEP dialog's big letters, a pixel a store, made a frame
// of Celeste's at 1080p60 longer than the refresh and starved the link; CONTROLS took 38 ms there
static std::vector<uint32_t> s_Logical;		// the frame's logical rows (up to 1920 x 1080)
static bool s_bKeepValid;			// s_Logical holds RMLookKeepOver's last dialog, at s_KeepRect
static int s_KeepRect[4];
static char s_KeepKey[160];

static TRMLook OverBegin (const TRMSurface &F, int nRowsEach, bool bOverscan, const char *pName, const rmlook_deco_t *pDeco)
{
	const int nRows = nRowsEach <= 0 ? 1 : nRowsEach;
	const int w = F.nWidth, h = F.nHeight / nRows;
	if ((int) s_Logical.size () < w * h) s_Logical.resize ((size_t) (w * h));
	const TRMSurface Logical = {s_Logical.data (), w, h, w};
	if (nRowsEach <= 0)
	{
		return RMLookLayout (Logical, false, false, false, pName, pDeco);	// HDMI's letters, on the copy
	}
	return RMLookLayout (Logical, true, h == 288 || h == 576, bOverscan, pName, pDeco);
}

TRMLook RMLookOverBegin (const TRMSurface &F, int nRowsEach, bool bOverscan, const char *pName, const rmlook_deco_t *pDeco)
{
	s_bKeepValid = false;				// the copy is drawn over: the dialog drawn again next time
	return OverBegin (F, nRowsEach, bOverscan, pName, pDeco);
}

// A row into the frame: 4 bytes a store until the destination is on a 16-byte boundary, then 16 a store. newlib's memcpy
// copies a byte at a time when a pointer isn't on an 8-byte boundary: into Device memory, where each store is a bus
// transfer, the KEEP dialog's box (1158 x 386 at 1080p, from x = 381) took 40.6 ms a frame on the 4B
static void CopyRow (uint32_t *pDst, const uint32_t *pSrc, int n)
{
	int i = 0;
#if defined (__aarch64__)
	for (; i < n && ((uintptr_t) (pDst + i) & 15) != 0; i++)
	{
		pDst[i] = pSrc[i];
	}
	if ((((uintptr_t) (pDst + i) ^ (uintptr_t) (pSrc + i)) & 15) == 0)
	{
		memcpy (pDst + i, pSrc + i, (size_t) (n - i) * 4);	// both on a boundary now: memcpy's fast path (about
		return;							// 700 MB/s into the 4B's frame; this loop's 310)
	}
	for (; i + 4 <= n; i += 4)
	{
		*(uint32x4_t *) (pDst + i) = vld1q_u32 (pSrc + i);
	}
#endif
	for (; i < n; i++)
	{
		pDst[i] = pSrc[i];
	}
}

void RMLookOverEnd (const TRMSurface &F, int nRowsEach, const TRMLook &L, const int *pRect)
{
	const int nRows = nRowsEach <= 0 ? 1 : nRowsEach;
	const TRMSurface &Logical = L.Full;
	const int w = Logical.nWidth, h = Logical.nHeight;
	int x0 = 0, x1 = w, y0 = 0, y1 = h;
	if (pRect != 0)
	{
		const int ox = (int) ((L.S.pPixels - Logical.pPixels) % Logical.nPitch);
		const int oy = (int) ((L.S.pPixels - Logical.pPixels) / Logical.nPitch);
		x0 = std::max (ox + pRect[0], 0), x1 = std::min (ox + pRect[0] + pRect[2], w);
		y0 = std::max (oy + pRect[1], 0), y1 = std::min (oy + pRect[1] + pRect[3], h);
	}
	for (int y = y0; y < y1 && x1 > x0; y++)
	{
		for (int k = 0; k < nRows; k++)
		{
			CopyRow (F.pPixels + (size_t) (y * nRows + k) * F.nPitch + x0, Logical.pPixels + (size_t) y * Logical.nPitch + x0,
				 x1 - x0);
		}
	}
}

void RMLookKeepOver (const TRMSurface &F, int nRowsEach, bool bOverscan, const char *pName, const rmlook_deco_t *pDeco,
		     const char *pMode, const char *pOld, int nSeconds, int nTotal)
{
	// drawn when what it shows changes (its seconds), else its last drawing copied in again (the game draws every frame)
	char Key[sizeof s_KeepKey];
	snprintf (Key, sizeof Key, "%dx%d/%d/%d|%s|%s|%s|%d/%d", F.nWidth, F.nHeight, nRowsEach, bOverscan ? 1 : 0,
		  pName != 0 ? pName : "", pMode != 0 ? pMode : "", pOld != 0 ? pOld : "", nSeconds, nTotal);
	const TRMLook L = OverBegin (F, nRowsEach, bOverscan, pName, pDeco);
	if (!s_bKeepValid || strcmp (Key, s_KeepKey) != 0)
	{
		RMLookKeep (L, pMode, pOld, nSeconds, nTotal, s_KeepRect);
		snprintf (s_KeepKey, sizeof s_KeepKey, "%s", Key);
		s_bKeepValid = true;
	}
	RMLookOverEnd (F, nRowsEach, L, s_KeepRect);
}

void RMLookMenu (const TRMLook &L, const char *pSecond, const TRMLookMenuRow *pRows, int nRows, int nSel, const char *pNote,
		 const char *const *pKeys, int *pRect)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &Sm = *L.pSmall;
	const int row = L.nRow + C (L, 0, 4), b = C (L, 1, 3), th = L.nRow + C (L, 4, 16);
	const int noteh = pNote != 0 ? row : 0, keyh = Sm.nHeight + C (L, 4, 16);
	const int w = L.nMenuW + (L.bComposite && L.Full.nHeight >= 480 ? 160 : 0);
	const int h = th + C (L, 1, 2) + C (L, 3, 8) + nRows * row + C (L, 3, 8) + noteh + keyh;
	const int x = (S.nWidth - w) / 2, y0 = (S.nHeight - h) / 2;
	RMLookBox (L, x, y0, w, h, th, L.pName != 0 ? L.pName : "", RMLookCyan, pSecond != 0 ? pSecond : "", RMLookDim);
	int y = y0 + th + C (L, 1, 2) + C (L, 3, 8);
	for (int i = 0; i < nRows; i++, y += row)
	{
		const bool sel = i == nSel;
		const uint32_t Paper = sel ? RMLookCyan : RMLookPanel;
		RMFill (S, x + C (L, 3, 8), y, w - C (L, 6, 16), row, Paper);
		const int ry = y + (row - T.nHeight) / 2;
		RMText (S, x + C (L, 8, 20), ry, pRows[i].pLabel, T, sel ? RMLookSelText : RMLookText, Paper);
		if (pRows[i].pValue != 0)
		{
			char V[48];
			snprintf (V, sizeof V, "< %s >", pRows[i].pValue);
			RMTextRight (S, x + w - C (L, 8, 20), ry, V, T, sel ? RMLookSelText : RMLookCyan, Paper);
		}
	}
	y += C (L, 3, 8);
	if (pNote != 0)
	{
		RMText (S, x + C (L, 8, 20), y + (row - T.nHeight) / 2, pNote, T, RMLookFolder, RMLookPanel, w - C (L, 16, 40));
		y += row;
	}
	int kx = x + C (L, 8, 16);
	for (int i = 0; pKeys != 0 && pKeys[i] != 0; i += 2)
	{
		kx += RMText (S, kx, y + C (L, 1, 4), pKeys[i], Sm, RMLookCyan, RMLookPanel) + Sm.nWidth;
		kx += RMText (S, kx, y + C (L, 1, 4), pKeys[i + 1], Sm, RMLookTabText, RMLookPanel) + C (L, 16, 24);
	}
	if (pRect != 0)
	{
		pRect[0] = x - b, pRect[1] = y0 - b, pRect[2] = w + 2 * b, pRect[3] = h + 2 * b;
	}
}

static int KeyWidth (const TRMLookControl *p, const TRMFont &T)	// the widest key of a page
{
	int w = 0;
	for (; p->pKey != 0; p++) w = std::max (w, RMTextWidth (p->pKey, T));
	return w;
}

void RMLookControls (const TRMLook &L, const TRMLookControlPage *pPages, int nPages, int nPage, const char *const *pKeys)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &Sm = *L.pSmall;
	nPage = nPage < 0 ? 0 : nPage >= nPages ? nPages - 1 : nPage;
	RMFill (L.Full, 0, 0, L.Full.nWidth, L.Full.nHeight, RMLookBack);
	const int b = C (L, 1, 3), th = L.nRow + C (L, 4, 16);
	const int x = b, y0 = b, w = S.nWidth - 2 * b, h = S.nHeight - 2 * b;
	RMLookBox (L, x, y0, w, h, th, L.pName != 0 ? L.pName : "", RMLookCyan, "CONTROLS", RMLookHeadText);
	int y = y0 + th + C (L, 1, 2) + C (L, 2, 8);
	int px = x + C (L, 6, 16);
	const int tabh = T.nHeight + C (L, 4, 12);
	for (int i = 0; i < nPages; i++)
	{
		const bool sel = i == nPage;
		const int pw = RMText (S, px, y + (tabh - T.nHeight) / 2, pPages[i].pName, T, sel ? RMLookHeadText : RMLookTabText,
				       RMLookPanel);
		if (sel) RMFill (S, px - C (L, 2, 6), y + tabh - C (L, 1, 3), pw + C (L, 4, 12), C (L, 1, 3), RMLookCyan);
		px += pw + T.nWidth * 3;
	}
	y += tabh + C (L, 3, 12);
	const bool b1080 = !L.bComposite && S.nWidth >= 1920;
	const TRMFont &B = L.bComposite ? T : b1080 ? terminusbold24x12 : terminusbold32x16;
	const int k = b1080 ? 2 : 1, row = B.nHeight * k + C (L, 2, 10);
	const TRMLookControl *pRows = pPages[nPage].pRows;
	const int xl = x + C (L, 8, 36), xd = xl + KeyWidth (pRows, B) * k + B.nWidth * k * 3;
	for (int i = 0; pRows[i].pKey != 0; i++, y += row)
	{
		const int ry = y + (row - B.nHeight * k) / 2;
		RMTextScaled (S, xl, ry, pRows[i].pKey, B, k, RMLookCyan, RMLookPanel);
		RMTextScaled (S, xd, ry, pRows[i].pDoes, B, k, RMLookText, RMLookPanel);
	}
	int kx = x + C (L, 8, 16);
	const int ky = y0 + h - (Sm.nHeight + C (L, 4, 16)) + C (L, 1, 4);
	for (int i = 0; pKeys[i] != 0; i += 2)
	{
		kx += RMText (S, kx, ky, pKeys[i], Sm, RMLookCyan, RMLookPanel) + Sm.nWidth;
		kx += RMText (S, kx, ky, pKeys[i + 1], Sm, RMLookTabText, RMLookPanel) + C (L, 16, 24);
	}
}

// A text broken at spaces into lines no wider than w at scale k (greedy)
static std::vector<std::string> Lines (const char *pText, int w, const TRMFont &Font, int k)
{
	std::vector<std::string> Out;
	std::string Line;
	const char *p = pText;
	while (true)
	{
		const char *pEnd = strchr (p, ' ');
		const std::string Word = pEnd != 0 ? std::string (p, pEnd - p) : std::string (p);
		const std::string Try = Line.empty () ? Word : Line + " " + Word;
		if (!Line.empty () && RMTextWidth (Try.c_str (), Font) * k > w)
		{
			Out.push_back (Line);
			Line = Word;
		}
		else
		{
			Line = Try;
		}
		if (pEnd == 0) break;
		p = pEnd + 1;
	}
	if (!Line.empty ()) Out.push_back (Line);
	return Out;
}

// A text centred in balanced lines (the narrowest width that needs no more lines than the full one, so no word is left
// alone on the last); returns the y under it
static int Wrapped (const TRMSurface &S, int y, int w, const char *pText, const TRMFont &Font, int k, uint32_t Color)
{
	std::vector<std::string> Best = Lines (pText, w, Font, k);
	for (int t = w - Font.nWidth * k; t > 0; t -= Font.nWidth * k)
	{
		std::vector<std::string> Try = Lines (pText, t, Font, k);
		if (Try.size () > Best.size ()) break;
		Best = Try;
	}
	for (const std::string &Line : Best)
	{
		RMTextScaled (S, (S.nWidth - RMTextWidth (Line.c_str (), Font) * k) / 2, y, Line.c_str (), Font, k, Color, RMLookBack);
		y += Font.nHeight * k;
	}
	return y;
}

int RMLookNoticeBody (const TRMLook &L, int y, const char *pHeading, const char *pLine, const char *pStep, const char *pDetail)
{
	const TRMSurface &S = L.S;
	const int k = RMLookBig (L), w = S.nWidth - 2 * L.nPad;
	if (pHeading == 0) pHeading = "";
	RMTextScaled (S, (S.nWidth - RMTextWidth (pHeading, *L.pTitle) * k) / 2, y, pHeading, *L.pTitle, k, RMLookHeadText, RMLookBack);
	y += L.pTitle->nHeight * k + C (L, 8, 36);
	const struct { const char *pText; uint32_t Color; } Parts[] = {{pLine, RMLookHeadText}, {pStep, RMLookFolder},
								     {pDetail, RMLookHeadText}};
	for (const auto &Part : Parts)
	{
		if (Part.pText == 0 || Part.pText[0] == '\0') continue;
		y = Wrapped (S, y, w, Part.pText, *L.pText, 2, Part.Color) + C (L, 4, 24);
	}
	return y;
}

void RMLookNotice (const TRMLook &L, const char *pHeading, const char *pLine, const char *pStep, const char *pDetail,
		   const char *pFooter, const char *pBuild, const char *pVideo)
{
	RMFill (L.Full, 0, 0, L.Full.nWidth, L.Full.nHeight, RMLookBack);
	RMLookNoticeBody (L, RMLookHeader (L, 0, 0, -1) + C (L, 8, 40), pHeading, pLine, pStep, pDetail);
	RMLookStatusLine (L, pFooter != 0 ? pFooter : "", pBuild != 0 ? pBuild : "");
	static const char *const Keys[] = {0};
	RMLookFooter (L, Keys, pVideo);
}

void RMLookProgress (const TRMLook &L, const char *pHeading, const char *pLine, int nPercent, const char *pStep,
		     const char *pDetail, const char *pFooter, const char *pBuild, const char *pVideo)
{
	RMFill (L.Full, 0, 0, L.Full.nWidth, L.Full.nHeight, RMLookBack);
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &Sm = *L.pSmall;
	int y = RMLookHeader (L, 0, 0, -1) + C (L, 10, 60);
	const int k = RMLookBig (L);
	if (pHeading == 0) pHeading = "";
	RMTextScaled (S, (S.nWidth - RMTextWidth (pHeading, *L.pTitle) * k) / 2, y, pHeading, *L.pTitle, k, RMLookHeadText, RMLookBack);
	y += L.pTitle->nHeight * k + C (L, 8, 30);
	if (pLine != 0) RMText (S, (S.nWidth - RMTextWidth (pLine, T)) / 2, y, pLine, T, RMLookDim, RMLookBack);
	y += T.nHeight + C (L, 8, 30);
	if (nPercent >= 0)
	{
		const int bw = S.nWidth * 8 / 10, bx = (S.nWidth - bw) / 2, bh = C (L, 8, 40);
		RMFill (S, bx, y, bw, bh, RMLookPanel);
		RMFill (S, bx, y, bw * std::min (nPercent, 100) / 100, bh, RMLookCyan);
		y += bh + C (L, 8, 30);
	}
	if (pStep != 0) RMText (S, (S.nWidth - RMTextWidth (pStep, T)) / 2, y, pStep, T, RMLookFolder, RMLookBack);
	y += T.nHeight + C (L, 4, 12);
	if (pDetail != 0) RMText (S, (S.nWidth - RMTextWidth (pDetail, Sm)) / 2, y, pDetail, Sm, RMLookDim, RMLookBack);
	RMLookStatusLine (L, pFooter != 0 ? pFooter : "", pBuild != 0 ? pBuild : "");
	static const char *const Keys[] = {0};
	RMLookFooter (L, Keys, pVideo);
	if (L.bComposite)
	{
		const int ox = (int) ((S.pPixels - L.Full.pPixels) % L.Full.nPitch), oy = (int) ((S.pPixels - L.Full.pPixels) / L.Full.nPitch);
		RMExtendMargins (L.Full, ox, oy);
	}
}

int RMLookListRows (const TRMLook &L, int yTop)
{
	const int yEnd = L.S.nHeight - L.nFoot - RMLookStatusH (L) - C (L, 2, 8);
	return (yEnd - yTop) / L.nRow;
}

void RMLookListBody (const TRMLook &L, int y, const char *pWhere, const TRMLookRow *pRows, int nRows, int nSel, int *pTop,
		     const char *pEmpty)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &M = *L.pSmall;
	const int x0 = L.nPad, x1 = S.nWidth - L.nPad, row = L.nRow;
	char Count[32];
	snprintf (Count, sizeof Count, "%d of %d", nRows == 0 ? 0 : nSel + 1, nRows);
	RMText (S, x0, y, pWhere != 0 ? pWhere : "", T, RMLookDim, RMLookBack, S.nWidth / 2);
	RMTextRight (S, x1, y, Count, T, RMLookDim, RMLookBack);
	y += T.nHeight + C (L, 3, 10);
	const int nShown = RMLookListRows (L, y);
	if (nSel < *pTop) *pTop = nSel;
	if (nSel >= *pTop + nShown) *pTop = nSel - nShown + 1;
	const int xKind = S.nWidth * 59 / 100, xNote = S.nWidth * 68 / 100;
	for (int i = *pTop; i < nRows && i < *pTop + nShown; i++, y += row)
	{
		const TRMLookRow &R = pRows[i];
		const bool sel = i == nSel;
		const uint32_t Paper = sel ? RMLookCyan : ((i - *pTop) & 1) ? RMLookBand : RMLookBack;
		RMFill (S, x0 - C (L, 2, 8), y, x1 - x0 + C (L, 4, 16), row, Paper);
		const int ty = y + (row - T.nHeight) / 2, my = y + (row - M.nHeight) / 2;
		RMText (S, x0 + C (L, 2, 4), ty, R.pName != 0 ? R.pName : "", T, sel ? RMLookSelText : R.nInk, Paper,
			xKind - x0 - C (L, 6, 16));
		RMText (S, xKind, my, R.pKind != 0 ? R.pKind : "", M, sel ? RMLookSelText : R.nKindInk != 0 ? R.nKindInk : RMLookDim, Paper);
		if (R.pNote != 0)
		{
			RMText (S, xNote, my, R.pNote, M, sel ? RMLookSelText : R.nNoteInk, Paper);
		}
		if (R.pRight != 0)
		{
			RMTextRight (S, x1 - C (L, 2, 4), ty, R.pRight, T, sel ? RMLookSelText : RMLookText, Paper);
		}
	}
	if (nRows == 0 || (nRows == 1 && pRows[0].pName != 0 && strcmp (pRows[0].pName, "..") == 0))
	{
		RMText (S, x0, y + row / 2, pEmpty != 0 ? pEmpty : "", T, RMLookDim, RMLookBack);
	}
}

void RMLookSettingsBody (const TRMLook &L, int y, const TRMLookSetting *pRows, int nRows, int nSel)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &M = *L.pSmall;
	const int x0 = L.nPad, x1 = S.nWidth - L.nPad, row = L.nRow + C (L, 0, 6), xValue = S.nWidth * 30 / 100;
	for (int i = 0; i < nRows; i++)
	{
		const TRMLookSetting &R = pRows[i];
		if (R.bGap) y += C (L, 4, 12);
		const bool sel = i == nSel;
		const uint32_t Paper = sel ? RMLookCyan : RMLookBack;
		RMFill (S, x0 - C (L, 2, 8), y, x1 - x0 + C (L, 4, 16), row, Paper);
		const int ty = y + (row - T.nHeight) / 2, my = y + (row - M.nHeight) / 2;
		RMText (S, x0 + C (L, 2, 4), ty, R.pLabel, T, sel ? RMLookSelText : RMLookText, Paper, xValue - x0 - 8);
		char V[96];
		snprintf (V, sizeof V, R.bChange ? "< %s >" : "%s", R.pValue != 0 ? R.pValue : "");
		const int vEnd = xValue + RMText (S, xValue, ty, V, T, sel ? RMLookSelText : RMLookCyan, Paper, x1 - xValue);
		if (R.pNote != 0 && vEnd + M.nWidth * 2 <= x1 - C (L, 2, 4) - RMTextWidth (R.pNote, M))	// the note where it fits
		{
			RMTextRight (S, x1 - C (L, 2, 4), my, R.pNote, M, sel ? RMLookSelText : RMLookDim, Paper);
		}
		y += row;
	}
}

int RMLookParagraph (const TRMLook &L, int y, int w, const char *pText, const TRMFont &F, uint32_t nInk)
{
	const TRMSurface &S = L.S;
	std::string Line, Word;
	auto Flush = [&] ()
	{
		if (Line.empty ()) return;
		RMText (S, (S.nWidth - RMTextWidth (Line.c_str (), F)) / 2, y, Line.c_str (), F, nInk, RMLookBack);
		y += F.nHeight + C (L, 1, 6);
		Line.clear ();
	};
	for (const char *p = pText; ; p++)
	{
		if (*p == ' ' || *p == '\0')
		{
			const std::string Try = Line.empty () ? Word : Line + " " + Word;
			if (RMTextWidth (Try.c_str (), F) > w) { Flush (); Line = Word; }
			else Line = Try;
			Word.clear ();
			if (*p == '\0') break;
		}
		else Word += *p;
	}
	Flush ();
	return y;
}
