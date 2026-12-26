// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmnetui: the NETWORK section, the launcher's page (after the ESP32 version's NETWORK, its)
// moved here unchanged: the connection, Wi-Fi's state and the networks saved, the clock and its zone,
// the file server; JOIN's list and fields, FORGET's list. Its helpers came from the launcher's ui.cpp.
#include "rmnetui.h"

#include "qrcodegen.h"

#include <string.h>

static const uint32_t NetDim = RMUI_RGB (0x50, 0x56, 0x60);	// the launcher's UiDim

static bool Narrow (const TRMNetLayout &L)	{ return L.S.nWidth < 80 * L.pFont->nWidth; }	// composite

static int Equal (const char *a, const char *b)
{
	return a != 0 && b != 0 && strcmp (a, b) == 0;
}

// A line of at most nChars from pText, broken at a space where it can be; returns where the rest starts
static const char *WrapLine (const char *pText, int nChars, char *pLine)
{
	while (*pText == ' ')
	{
		pText++;
	}
	int nLength = 0, nBreak = -1;
	while (pText[nLength] != '\0' && nLength < nChars)
	{
		if (pText[nLength] == ' ')
		{
			nBreak = nLength;
		}
		nLength++;
	}
	if (pText[nLength] != '\0' && pText[nLength] != ' ' && nBreak > 0)
	{
		nLength = nBreak;
	}
	for (int i = 0; i < nLength; i++)
	{
		pLine[i] = pText[i];
	}
	pLine[nLength] = '\0';

	return pText + nLength;
}

// Text wrapped at words to end before xEnd, at most nMaxLines lines of nLineHeight; returns the lines
static int TextWrapped (const TRMSurface &S, const TRMFont &F, int x, int y, int xEnd, const char *pText,
			uint32_t Fg, uint32_t Bg, int nMaxLines, int nLineHeight)
{
	const int nChars = (xEnd - x) / F.nWidth;
	if (pText == 0 || nChars <= 0)
	{
		return 0;
	}
	char Line[256];
	int nLines = 0;
	while (*pText != '\0' && nLines < nMaxLines)
	{
		pText = WrapLine (pText, nChars < (int) sizeof Line ? nChars : (int) sizeof Line - 1, Line);
		if (Line[0] == '\0')
		{
			break;
		}
		RMText (S, x, y + nLines * nLineHeight, Line, F, Fg, Bg, xEnd - x);
		nLines++;
		while (*pText == ' ')
		{
			pText++;
		}
	}

	return nLines;
}

// A row of actions (" SYNC CLOCK   ZONE "), the chosen one on the selection's colour; returns the width. With xEnd, a
// row that doesn't fit starts later, so that the chosen one shows ("<" and ">" where some are hidden)
static int DrawActions (const TRMSurface &S, const TRMFont &F, int x, int y, const char *const *pActions,
			int nActions, int nChosen, uint32_t Bg, int xEnd = 0)
{
	const int x0 = x;
	auto Width = [&] (int i) { return (2 + (int) RMTextWidth (pActions[i], F) / F.nWidth) * F.nWidth; };
	int nFirst = 0, nLast = nActions - 1;
	if (xEnd > 0)
	{
		// the window of actions that fits, holding the chosen one; a cell each side for the marks
		const int nRoom = xEnd - x - 2 * F.nWidth;
		while (true)
		{
			int w = 0;
			for (int i = nFirst; i <= nLast; i++)
			{
				w += Width (i) + (i < nLast ? 2 * F.nWidth : 0);
			}
			if (w <= nRoom || nFirst == nLast)
			{
				break;
			}
			if (nLast > nChosen)
			{
				nLast--;
			}
			else
			{
				nFirst++;
			}
		}
		RMText (S, x, y, nFirst > 0 ? "<" : " ", F, RMLookFolder, Bg);
		x += F.nWidth;
	}
	for (int i = nFirst; i <= nLast; i++)
	{
		const int w = Width (i);
		const uint32_t Back = i == nChosen ? RMLookCyan : Bg;
		RMFill (S, x, y, w, F.nHeight, Back);
		RMText (S, x + F.nWidth, y, pActions[i], F, i == nChosen ? RMLookBack : RMLookText, Back);
		x += w + 2 * F.nWidth;
	}
	if (xEnd > 0 && nLast < nActions - 1)
	{
		RMText (S, x - F.nWidth, y, ">", F, RMLookFolder, Bg);
	}

	return x - x0;
}

static void Heading (const TRMNetLayout &L, int y, const char *p, uint32_t Colour = RMLookFolder)
{
	const TRMSurface &S = L.S;
	const TRMFont &F = *L.pFont, &Strong = F;
	(void) S, (void) F, (void) Strong;
	const int w = RMText (S, L.nPadX, y + L.nRowPad, p, Strong, Colour, RMLookBack);
	RMFill (S, L.nPadX + w + Strong.nWidth, y + L.nRow / 2, S.nWidth - 3 * L.nPadX - w, 1, RMLookEdge);
}

// LABEL   value (bold white); in a narrow frame (composite) a long value wraps onto a second row.
// Returns the rows used
static int Field (const TRMNetLayout &L, int y,
		  const char *pLabel, const char *pValue, uint32_t Colour = RMLookText)
{
	const TRMSurface &S = L.S;
	const TRMFont &F = *L.pFont, &Strong = F;
	(void) S, (void) F, (void) Strong;
	RMText (S, 3 * F.nWidth, y + L.nRowPad, pLabel, F, RMLookDim, RMLookBack);
	if (Narrow (L))
	{
		const int n = TextWrapped (S, Strong, 11 * F.nWidth, y + L.nRowPad, S.nWidth - F.nWidth,
					     pValue != 0 ? pValue : "-", Colour, RMLookBack, 2, L.nRow);
		return n > 0 ? n : 1;
	}
	RMText (S, 14 * F.nWidth, y + L.nRowPad, pValue != 0 ? pValue : "-", Strong, Colour, RMLookBack,
		S.nWidth - 15 * F.nWidth);

	return 1;
}

static void DrawMain (const TRMNetLayout &L,
		      const TRMNetModel &M, int nLowerTop)
{
	const TRMSurface &S = L.S;
	const TRMFont &F = *L.pFont, &Strong = F;
	(void) S, (void) F, (void) Strong;
	const bool bNarrow = Narrow (L);
	int y = L.nTop + L.nRowPad;
	Heading (L, y, "CONNECTION");
	y += L.nRow;
	y += Field (L, y, "VIA", M.pVia) * L.nRow;
	y += Field (L, y, "LINK", M.pEthernet) * L.nRow;
	y += Field (L, y, "ADDRESS", M.pAddress) * L.nRow;
	// the gateway and DNS: after the address, or on a row of their own in a narrow frame
	int x = 14 * F.nWidth + RMTextWidth (M.pAddress != 0 ? M.pAddress : "-", F) + 4 * F.nWidth;
	int yg = y - L.nRow;
	if (bNarrow)
	{
		x = 11 * F.nWidth;
		yg = y;
		y += L.nRow;
	}
	x += RMText (S, x, yg + L.nRowPad, bNarrow ? "gw " : "gateway ", F, RMLookDim, RMLookBack);
	x += RMText (S, x, yg + L.nRowPad, M.pGateway != 0 ? M.pGateway : "-", F, RMLookText, RMLookBack)
	     + (bNarrow ? 2 : 4) * F.nWidth;
	x += RMText (S, x, yg + L.nRowPad, "DNS ", F, RMLookDim, RMLookBack);
	RMText (S, x, yg + L.nRowPad, M.pDns != 0 ? M.pDns : "-", F, RMLookText, RMLookBack);
	y += L.nRow / 2;

	if (M.bWiFiGroup)			// the launcher's and MetalNext's: the emulators' NETWORK has none
	{
		Heading (L, y, "WI-FI");
		y += L.nRow;
		y += Field (L, y, "STATE", M.pWifi) * L.nRow;
		y += Field (L, y, "SAVED", M.pKnown != 0 ? M.pKnown : "none",
			    M.pKnown != 0 ? RMLookText : RMLookDim) * L.nRow;
		y += L.nRow / 2;
	}

	// the time three times the size (twice in a narrow frame), the date beside it
	Heading (L, y, "CLOCK");
	y += L.nRow + L.nPadY;
	const int nScale = bNarrow ? 2 : 3;
	if (M.pTime != 0)
	{
		const int w = RMTextScaled (S, 3 * F.nWidth, y, M.pTime, Strong, nScale, RMLookText, RMLookBack);
		RMText (S, 3 * F.nWidth + w + (bNarrow ? 2 : 4) * F.nWidth, y + (nScale - 1) * F.nHeight / 2 + F.nHeight / 2,
			M.pDate, Strong, RMLookText, RMLookBack, S.nWidth - 6 * F.nWidth - w);
	}
	else
	{
		const int w = RMTextScaled (S, 3 * F.nWidth, y, "--:--:--", Strong, nScale, NetDim, RMLookBack);
		TextWrapped (S, F, 3 * F.nWidth + w + 2 * F.nWidth, y, S.nWidth - F.nWidth,
			       "not known yet", RMLookDim, RMLookBack, nScale, F.nHeight);
	}
	y += nScale * F.nHeight + L.nPadY;
	y += Field (L, y, "ZONE", M.pZone) * L.nRow;
	y += Field (L, y, "SYNCED", M.pSynced, RMLookDim) * L.nRow;
	y += L.nRow / 2;

	if (y + 2 * L.nRow <= nLowerTop)
	{
		Heading (L, y, "FILE SERVER");	// NETWORK's once FILES
		y += L.nRow;
		Field (L, y, "SERVER", M.pFiles, RMLookDim);
	}
}

static void DrawLower (const TRMNetLayout &L,
		       const TRMNetModel &M, int nLowerTop)
{
	const TRMSurface &S = L.S;
	const TRMFont &F = *L.pFont, &Strong = F;
	(void) S, (void) F, (void) Strong;
	RMFill (S, 0, nLowerTop, S.nWidth, 1, RMLookEdge);
	int y = nLowerTop + 1 + L.nPadY;
	RMText (S, L.nPadX, y, "ACTION", F, RMLookDim, RMLookBack);
	static const char *const Actions[] = {"SYNC CLOCK", "ZONE", "FILE SERVER"};
	static const char *const Help[] =
	{
		"Set the clock from the internet now.",
		"Choose your time zone.",
		"Manage the card from a browser.",
	};
	const char *const *pActions = M.pActions != 0 ? M.pActions : Actions;
	const char *const *pHelps = M.pHelps != 0 ? M.pHelps : Help;
	const bool bNarrow = Narrow (L);
	DrawActions (S, Strong, (bNarrow ? 7 : 10) * F.nWidth, y, pActions, M.nActions, M.nAction, RMLookBack,
		       bNarrow ? S.nWidth - L.nPadX : 0);
	y += F.nHeight + L.nPadY;
	TextWrapped (S, F, L.nPadX, y, S.nWidth - L.nPadX, pHelps[M.nAction], RMLookText, RMLookBack, bNarrow ? 2 : 1,
		       F.nHeight);
}

static void DrawZones (const TRMNetLayout &L,
		       const TRMNetModel &M)
{
	const TRMSurface &S = L.S;
	const TRMFont &F = *L.pFont, &Strong = F;
	(void) S, (void) F, (void) Strong;
	// a panel at the right, over the page (across it in a narrow frame)
	const bool bNarrow = Narrow (L);
	const int w = bNarrow ? S.nWidth - 2 * L.nPadX : 60 * F.nWidth;
	const int x = bNarrow ? L.nPadX : S.nWidth - w - 2 * L.nPadX;
	const int h = (M.nZones + 2) * L.nRow + 2 * L.nPadY, y0 = L.nTop + (bNarrow ? 1 : 2) * L.nRow;
	RMFill (S, x - 2, y0 - 2, w + 4, h + 4, RMLookCyan);
	RMFill (S, x, y0, w, h, RMLookPanel);
	RMText (S, x + F.nWidth, y0 + L.nPadY, "ZONE", Strong, RMLookFolder, RMLookPanel);
	int y = y0 + L.nPadY + L.nRow + L.nRow / 2;
	for (int i = 0; i < M.nZones; i++, y += L.nRow)
	{
		const bool bSelected = i == M.nZoneSelected;
		const uint32_t Bg = bSelected ? RMLookCyan : RMLookPanel;
		RMFill (S, x, y, w, L.nRow, Bg);
		if (Equal (M.pZones[i], M.pZoneCurrent))
		{
			RMText (S, x + F.nWidth, y + L.nRowPad, "*", Strong, bSelected ? RMLookBack : RMLookFolder, Bg);
		}
		RMText (S, x + 3 * F.nWidth, y + L.nRowPad, M.pZones[i], Strong, bSelected ? RMLookBack : RMLookText, Bg,
			w - 4 * F.nWidth);
	}
}

// JOIN's networks in range, or FORGET's networks saved: a panel at the right, over the page
static void DrawList (const TRMNetLayout &L,
		      const TRMNetModel &M, const char *pTitle)
{
	const TRMSurface &S = L.S;
	const TRMFont &F = *L.pFont, &Strong = F;
	(void) S, (void) F, (void) Strong;
	// across the page in a narrow frame (composite), as many rows as fit
	const bool bNarrow = Narrow (L);
	const int nRows = M.nList + (M.bOther ? 1 : 0);
	const int y0 = L.nTop + (bNarrow ? L.nRow / 2 : L.nRow);
	int nMax = (L.nBottom - y0 - 2 * L.nPadY - 4) / L.nRow - 2;
	nMax = nMax < 18 ? nMax : 18;
	const int nShown = nRows < nMax ? nRows : nMax;
	const int w = bNarrow ? S.nWidth - 2 * L.nPadX : 64 * F.nWidth;
	const int x = bNarrow ? L.nPadX : S.nWidth - w - 2 * L.nPadX;
	const int h = ((nShown > 0 ? nShown : 1) + 2) * L.nRow + 2 * L.nPadY;
	RMFill (S, x - 2, y0 - 2, w + 4, h + 4, RMLookCyan);
	RMFill (S, x, y0, w, h, RMLookPanel);
	int xt = x + F.nWidth;
	xt += RMText (S, xt, y0 + L.nPadY, pTitle, Strong, RMLookFolder, RMLookPanel);
	if (M.bScanning)
	{
		RMText (S, xt + 2 * F.nWidth, y0 + L.nPadY, "looking for networks...", F, RMLookDim, RMLookPanel);
	}
	int y = y0 + L.nPadY + L.nRow + L.nRow / 2;
	if (nRows == 0)
	{
		RMText (S, x + 3 * F.nWidth, y + L.nRowPad, M.bScanning ? "" : "none", F, RMLookDim, RMLookPanel);
	}
	const int nFirst = M.nListSelected >= nShown ? M.nListSelected - nShown + 1 : 0;
	for (int i = nFirst; i < nFirst + nShown; i++, y += L.nRow)
	{
		const bool bSelected = i == M.nListSelected;
		const uint32_t Bg = bSelected ? RMLookCyan : RMLookPanel;
		const uint32_t Fg = bSelected ? RMLookBack : RMLookText, Detail = bSelected ? RMLookBack : RMLookDim;
		RMFill (S, x, y, w, L.nRow, Bg);
		const int ty = y + L.nRowPad;
		if (i == M.nList)
		{
			RMText (S, x + 3 * F.nWidth, ty, "Other network: type its name", Strong, Fg, Bg);
			continue;
		}
		const TRMNetWiFi &N = M.pList[i];
		// narrow: the name, the bars and secured or open, without the dBm
		const int xb = bNarrow ? x + w - 13 * F.nWidth : x + 41 * F.nWidth;
		RMText (S, x + 3 * F.nWidth, ty, N.pName, Strong, Fg, Bg, bNarrow ? xb - x - 4 * F.nWidth : 36 * F.nWidth);
		if (N.nRSSI != 0)
		{
			// four bars by signal: above -55, -65, -75, -85 dBm
			const int nBars = N.nRSSI > -55 ? 4 : N.nRSSI > -65 ? 3 : N.nRSSI > -75 ? 2 : N.nRSSI > -85 ? 1 : 0;
			for (int b = 0; b < 4; b++)
			{
				const int bh = bNarrow ? (b + 1) * F.nHeight / 4 : 4 + b * 4;
				RMFill (S, xb + b * 6, ty + F.nHeight - bh, 4, bh, b < nBars ? (bSelected ? RMLookBack : RMLookState) : RMLookEdge);
			}
			char dBm[16];
			int v = N.nRSSI < 0 ? -N.nRSSI : N.nRSSI, n = 0;
			char Digits[8];
			do { Digits[n++] = '0' + v % 10; v /= 10; } while (v != 0);
			int k = 0;
			if (N.nRSSI < 0) dBm[k++] = '-';
			while (n > 0) dBm[k++] = Digits[--n];
			const char *pUnit = " dBm";
			while (*pUnit != '\0') dBm[k++] = *pUnit++;
			dBm[k] = '\0';
			if (!bNarrow)
			{
				RMText (S, xb + 4 * F.nWidth, ty, dBm, F, Detail, Bg);
			}
		}
		RMTextRight (S, x + w - F.nWidth, ty, N.bSecured ? "secured" : "open", F, Detail, Bg);
	}
}

// A network's name or password, typed
static void DrawText (const TRMNetLayout &L,
		      const TRMNetModel &M)
{
	const TRMSurface &S = L.S;
	const TRMFont &F = *L.pFont, &Strong = F;
	(void) S, (void) F, (void) Strong;
	const bool bNarrow = Narrow (L);
	const int w = bNarrow ? S.nWidth - 2 * L.nPadX : 72 * F.nWidth, x = (S.nWidth - w) / 2;
	const int h = (bNarrow ? 8 : 7) * L.nRow, y0 = L.nTop + (bNarrow ? 2 : 6) * L.nRow;
	RMFill (S, x - 2, y0 - 2, w + 4, h + 4, RMLookCyan);
	RMFill (S, x, y0, w, h, RMLookPanel);
	RMText (S, x + F.nWidth, y0 + L.nPadY, M.pFieldTitle != 0 ? M.pFieldTitle : "", Strong, RMLookFolder, RMLookPanel,
		w - 2 * F.nWidth);

	// the field: the text (stars when hidden), and the cursor
	const int fx = x + 2 * F.nWidth, fy = y0 + 2 * L.nRow, fw = w - 4 * F.nWidth, fh = 2 * F.nHeight;
	RMFill (S, fx - 2, fy - 2, fw + 4, fh + 4, RMLookText);
	RMFill (S, fx, fy, fw, fh, RMLookBack);
	char Shown[72];
	const char *pText = M.pField != 0 ? M.pField : "";
	int n = 0;
	for (; pText[n] != '\0' && n < (int) sizeof Shown - 1; n++)
	{
		Shown[n] = M.bHidden ? '*' : pText[n];
	}
	Shown[n] = '\0';
	const int nFit = fw / F.nWidth - 2;
	const char *pShown = n > nFit ? Shown + n - nFit : Shown;	// the end, when it is long
	const int tw = RMText (S, fx + F.nWidth, fy + F.nHeight / 2, pShown, Strong, RMLookText, RMLookBack);
	RMFill (S, fx + F.nWidth + tw, fy + F.nHeight / 2, F.nWidth, F.nHeight, RMLookCyan);

	const int yh = fy + fh + L.nRow;
	const char *pTitle = M.pFieldTitle != 0 ? M.pFieldTitle : "";
	const char *pHelp = M.bHidden ? "F2: show" : "F2: hide";
	if (pTitle[0] == 'N' && pTitle[1] == 'E' && pTitle[2] == 'T')		// "NETWORK NAME"
	{
		pHelp = "Typed as on a US keyboard.";
	}
	TextWrapped (S, F, fx, yh, fx + fw - 15 * F.nWidth, pHelp, RMLookDim, RMLookPanel, 2, F.nHeight);
	char Count[24] = "";
	int c = n, k = 0;
	char Digits[8];
	int d = 0;
	do { Digits[d++] = '0' + c % 10; c /= 10; } while (c != 0);
	while (d > 0) Count[k++] = Digits[--d];
	const char *pTail = " characters";
	while (*pTail != '\0') Count[k++] = *pTail++;
	Count[k] = '\0';
	RMTextRight (S, fx + fw, yh, Count, F, RMLookDim, RMLookPanel);
}

static void DrawFiles (const TRMNetLayout &L,
		       const TRMNetModel &M)
{
	const TRMSurface &S = L.S;
	const TRMFont &F = *L.pFont, &Strong = F;
	(void) S, (void) F, (void) Strong;
	RMFill (S, 0, L.nTop, S.nWidth, L.nBottom - L.nTop, RMLookBack);
	const bool bNarrow = Narrow (L);
	const int nScale = bNarrow ? 2 : 3, xEnd = S.nWidth - F.nWidth;
	int y = L.nTop + L.nRowPad;
	Heading (L, y, "FILE SERVER IS ON", RMLookState);
	y += L.nRow + L.nPadY;
	// the QR code at the right (5g): the address, with the PIN when one is asked; dark modules on a light
	// square with a quiet border, as phones read them best
	int xText = xEnd, yQrEnd = 0;
	static uint8_t Qr[qrcodegen_BUFFER_LEN_FOR_VERSION (6)], Temp[qrcodegen_BUFFER_LEN_FOR_VERSION (6)];
	if (M.pQrText != 0 && qrcodegen_encodeText (M.pQrText, Temp, Qr, qrcodegen_Ecc_MEDIUM, 1, 6, qrcodegen_Mask_AUTO, true))
	{
		const int n = qrcodegen_getSize (Qr), nQuiet = 3;
		// a module's pixels: square on the screen, so on composite's 240 or 288 lines (each shown twice as tall)
		// half as high as wide
		const bool bHalfLines = S.nHeight <= 300;
		const int mw = bHalfLines ? 4 : F.nHeight / 4 > 3 ? F.nHeight / 4 : 3, mh = bHalfLines ? mw / 2 : mw;
		const int w = (n + 2 * nQuiet) * mw, h = (n + 2 * nQuiet) * mh, xq = S.nWidth - L.nPadX - w, yq = y;
		RMFill (S, xq, yq, w, h, RMUI_RGB (0xF0, 0xF2, 0xF4));
		for (int my = 0; my < n; my++)
		{
			for (int mx = 0; mx < n; mx++)
			{
				if (qrcodegen_getModule (Qr, mx, my))
				{
					RMFill (S, xq + (nQuiet + mx) * mw, yq + (nQuiet + my) * mh, mw, mh, RMLookBack);
				}
			}
		}
		xText = xq - 2 * F.nWidth;
		yQrEnd = yq + h + L.nPadY;
	}
	y += TextWrapped (S, F, 3 * F.nWidth, y, xText, M.pQrText != 0 ? "Open in a browser, or scan the code:" : "Open in a browser:",
			  RMLookText, RMLookBack, 2, F.nHeight) * F.nHeight + 2 * L.nPadY;
	RMTextScaled (S, 3 * F.nWidth, y, M.pUrl != 0 ? M.pUrl : "-", Strong, nScale, RMLookFolder, RMLookBack);
	y += nScale * F.nHeight + 2 * L.nPadY;
	// the PIN (optional: ENTER), as big as the address when one is asked
	if (M.pPin != 0)
	{
		const int nLabel = RMText (S, 3 * F.nWidth, y + (nScale - 1) * F.nHeight / 2, "PIN ", F, RMLookDim, RMLookBack);
		RMTextScaled (S, 3 * F.nWidth + nLabel, y, M.pPin, Strong, nScale, RMLookCyan, RMLookBack);
		y += nScale * F.nHeight + 2 * L.nPadY;
	}
	else
	{
		RMText (S, 3 * F.nWidth, y, "PIN off: ENTER to turn it on.", F, RMLookDim, RMLookBack);
		y += F.nHeight + 2 * L.nPadY;
	}
	y += TextWrapped (S, F, 3 * F.nWidth, y, xText, M.pPin != 0 ? "The browser asks for the PIN once."
			  : "Anyone on this network can change the card.", RMLookDim, RMLookBack, 2, F.nHeight) * F.nHeight;
	y = (y > yQrEnd ? y : yQrEnd) + L.nRow;		// TRANSFERS under the code too

	Heading (L, y, "TRANSFERS");
	y += L.nRow;
	y += Field (L, y, "NOW", M.pFilesNow != 0 ? M.pFilesNow : "nothing",
		    M.pFilesNow != 0 ? RMLookText : RMLookDim) * L.nRow;
	y += Field (L, y, "SO FAR", M.pFilesCounts, RMLookDim) * L.nRow;
	// the last jobs, newest first, as many as fit
	for (int i = 0; i < M.nFilesRecent && y + L.nRow <= L.nBottom; i++, y += L.nRow)
	{
		if (i == 0)
		{
			RMText (S, 3 * F.nWidth, y + L.nRowPad, "RECENT", F, RMLookDim, RMLookBack);
		}
		const int xRecent = (bNarrow ? 11 : 14) * F.nWidth;
		RMText (S, xRecent, y + L.nRowPad, M.pFilesRecent[i], F, i == 0 ? RMLookText : RMLookDim, RMLookBack,
			S.nWidth - xRecent - F.nWidth);
	}
}

TRMNetLayout RMNetLayout (const TRMLook &L)
{
	const TRMFont &F = *L.pText;
	TRMNetLayout N;
	N.S = L.S;
	N.pFont = &F;
	N.nPadX = F.nWidth;			// the launcher's UiLayout at the same font
	N.nPadY = F.nHeight / 4 > 2 ? F.nHeight / 4 : 2;
	N.nRowPad = F.nHeight <= 8 ? 0 : F.nHeight / 8 > 1 ? F.nHeight / 8 : 1;
	N.nRow = F.nHeight + 2 * N.nRowPad;
	N.nTop = L.nHead + RMLookC (L, 1, 2);
	N.nBottom = L.S.nHeight - L.nFoot;
	return N;
}

void RMNetDraw (const TRMNetLayout &L, const TRMNetModel &M)
{
	const TRMSurface &S = L.S;
	const TRMFont &F = *L.pFont;
	if (M.View == RMNetFiles)
	{
		DrawFiles (L, M);
		return;
	}
	RMFill (S, 0, L.nTop, S.nWidth, L.nBottom - L.nTop, RMLookBack);
	// the lower panel: the actions and a line of help (two, wrapped, in a narrow frame)
	const int nLowerTop = L.nBottom - (1 + L.nPadY + (Narrow (L) ? 3 : 2) * F.nHeight + 2 * L.nPadY);
	DrawMain (L, M, nLowerTop);
	DrawLower (L, M, nLowerTop);
	switch (M.View)
	{
	case RMNetZone:		DrawZones (L, M);			break;
	case RMNetJoin:		DrawList (L, M, "JOIN");		break;
	case RMNetForget:	DrawList (L, M, "FORGET");		break;
	case RMNetText:		DrawText (L, M);			break;
	default:							break;
	}
}

const char *const *RMNetFooter (const TRMNetModel &M, bool bLaunched)
{
	static const char *const Files[] = {"ESC", "stop the file server", "ENTER", "PIN on or off", 0};
	static const char *const Zone[] = {"UP DOWN", "choose", "ENTER", "set", "ESC", "back", 0};
	static const char *const Join[] = {"UP DOWN", "choose", "ENTER", "this one", "R", "look again", "ESC", "back", 0};
	static const char *const Forget[] = {"UP DOWN", "choose", "ENTER", "forget it", "ESC", "back", 0};
	static const char *const Text[] = {"ENTER", "done", "BKSP", "delete", "F2", "show or hide", "ESC", "back", 0};
	static const char *const Main[] = {"< >", "action", "ENTER", "do it", "CTRL < >", "section", "ESC", "launcher", 0};
	static const char *const MainAlone[] = {"< >", "action", "ENTER", "do it", "CTRL < >", "section", 0};
	switch (M.View)
	{
	case RMNetFiles:	return Files;
	case RMNetZone:		return Zone;
	case RMNetJoin:		return Join;
	case RMNetForget:	return Forget;
	case RMNetText:		return Text;
	default:		return bLaunched ? Main : MainAlone;
	}
}
