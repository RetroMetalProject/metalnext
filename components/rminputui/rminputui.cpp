// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rminputui: the INPUT section. See rminputui.h. The TESTs' drawing (the pad, the PC keyboard) moved here from
// the launcher's CONTROLLERS (apps/launcher/controllers.cpp), the rest new.
#include "rminputui.h"

#include <stdio.h>
#include <string.h>
#include "rmkeys.h"

static int C (const TRMLook &L, int nComposite, int nHDMI)	{ return RMLookC (L, nComposite, nHDMI); }

// The colours, rmlook's (as the launcher's ui.h named them for these drawings)
static const uint32_t UiBlack		= RMLookBack;
static const uint32_t UiAmber		= RMLookCyan;		// the selection, a key or button held
static const uint32_t UiWhite		= RMLookText;
static const uint32_t UiGrey		= RMLookDim;
static const uint32_t UiRed		= RMUI_RGB (0xE8, 0x50, 0x50);
static const uint32_t UiCyan		= RMLookCyan;
static const uint32_t UiDivider		= RMLookEdge;
static const uint32_t UiPanel		= RMLookPanel;
static const uint32_t UiPlayer[4] =	// the players' colours (blue, red, green, pink), the launcher's
{
	RMUI_RGB (0x3C, 0x78, 0xFF), RMUI_RGB (0xE8, 0x40, 0x40), RMUI_RGB (0x40, 0xC8, 0x50), RMUI_RGB (0xF0, 0x70, 0xC8)
};

// The TESTs' layout (the launcher's TUiLayout, from the look): the body from nTop to nBottom
struct TInLayout
{
	int nPadX, nPadY;
	int nRow, nRowPad;
	int nTop, nBottom;
};

static TInLayout InLayout (const TRMLook &L, int y)
{
	const TRMFont &F = *L.pText;
	TInLayout I;
	I.nPadX = F.nWidth;
	I.nPadY = F.nHeight / 4 > 2 ? F.nHeight / 4 : 2;
	I.nRowPad = F.nHeight <= 8 ? 0 : F.nHeight / 8 > 1 ? F.nHeight / 8 : 1;
	I.nRow = F.nHeight + 2 * I.nRowPad;
	I.nTop = y;
	I.nBottom = L.S.nHeight - L.nFoot;
	return I;
}

static bool Narrow (const TRMSurface &S, const TRMFont &F)	{ return S.nWidth < 80 * (int) F.nWidth; }

// ---- REMAP: the controls in the guided sequence's order, and each one's part of the TEST's drawing
const TRMInputControl RMInputControls[RMInControls] = {
	{"UP", "PRESS UP"}, {"DOWN", "PRESS DOWN"}, {"LEFT", "PRESS LEFT"}, {"RIGHT", "PRESS RIGHT"},
	{"A", "PRESS A"}, {"B", "PRESS B"}, {"X", "PRESS X"}, {"Y", "PRESS Y"},
	{"LB", "PRESS LB"}, {"RB", "PRESS RB"}, {"LT", "PRESS LT"}, {"RT", "PRESS RT"},
	{"SELECT", "PRESS SELECT"}, {"START", "PRESS START"}, {"HOME", "PRESS HOME"},
	{"L3", "CLICK THE LEFT STICK"}, {"R3", "CLICK THE RIGHT STICK"},
	{"LEFT STICK X", "PUSH THE LEFT STICK RIGHT"}, {"LEFT STICK Y", "PUSH THE LEFT STICK DOWN"},
	{"RIGHT STICK X", "PUSH THE RIGHT STICK RIGHT"}, {"RIGHT STICK Y", "PUSH THE RIGHT STICK DOWN"}};

static const unsigned CtlBits[RMInControls] = {
	RMInPadUp, RMInPadDown, RMInPadLeft, RMInPadRight, RMInPadA, RMInPadB, RMInPadX, RMInPadY, RMInPadLB, RMInPadRB,
	0, 0, RMInPadSelect, RMInPadStart, RMInPadGuide, RMInPadL3, RMInPadR3, 0, 0, 0, 0};

// The TEST's drawing with the asked control lit: a button lit, a trigger full, a stick pushed (-1: nothing lit)
static TRMInputPadTest AskedPad (int nAsk)
{
	TRMInputPadTest T = {};
	if (nAsk < 0 || nAsk >= RMInControls) return T;
	T.nButtons = CtlBits[nAsk];
	if (nAsk == RMInCtlLT) T.nLT = 255;
	if (nAsk == RMInCtlRT) T.nRT = 255;
	if (nAsk == RMInCtlLX) T.nLX = 127;
	if (nAsk == RMInCtlLY) T.nLY = 127;
	if (nAsk == RMInCtlRX) T.nRX = 127;
	if (nAsk == RMInCtlRY) T.nRY = 127;
	return T;
}

// The sequence's step, "4 of 21" (the "let go" second: none)
static void StepText (int nAsk, char *p, size_t n)
{
	if (nAsk < 0) { p[0] = '\0'; return; }
	snprintf (p, n, "%d of %d", nAsk + 1, (int) RMInControls);
}

static void Box (const TRMSurface &S, int x, int y, int w, int h, uint32_t Fill, uint32_t Border)
{
	RMFill (S, x, y, w, h, Border);
	RMFill (S, x + 2, y + 2, w - 4, h - 4, Fill);
}

static void Centred (const TRMSurface &S, const TRMFont &F, int cx, int y, const char *p, uint32_t Fg, uint32_t Bg)
{
	RMText (S, cx - RMTextWidth (p, F) / 2, y, p, F, Fg, Bg);
}

// A button: lit black on amber, else grey on the pad's panel
static void Button (const TRMSurface &S, const TRMFont &F, int x, int y, int w, int h, const char *pLabel,
		    bool bLit)
{
	const uint32_t Fill = bLit ? UiAmber : UiBlack;
	Box (S, x, y, w, h, Fill, bLit ? UiAmber : UiGrey);
	Centred (S, F, x + w / 2, y + (h - F.nHeight) / 2, pLabel, bLit ? UiBlack : UiGrey, Fill);
}

// A trigger: a bar filled from its inner side, 0 ... 255
static void Trigger (const TRMSurface &S, const TRMFont &F, int x, int y, int w, int h, int nValue,
		     bool bFromRight, const char *pLabel)
{
	Box (S, x, y, w, h, UiBlack, UiGrey);
	const int n = (w - 4) * (nValue < 0 ? 0 : nValue > 255 ? 255 : nValue) / 255;
	RMFill (S, bFromRight ? x + w - 2 - n : x + 2, y + 2, n, h - 4, UiAmber);
	RMText (S, bFromRight ? x + w + F.nWidth : x - 3 * F.nWidth, y + (h - F.nHeight) / 2, pLabel, F, UiGrey,
		UiBlack);
}

static void Stick (const TRMSurface &S, const TRMFont &F, int x, int y, int nSize, int nX, int nY, bool bPress,
		   const char *pLabel)
{
	Box (S, x, y, nSize, nSize, UiBlack, bPress ? UiWhite : UiGrey);
	RMFill (S, x + nSize / 2, y + 4, 1, nSize - 8, UiDivider);
	RMFill (S, x + 4, y + nSize / 2, nSize - 8, 1, UiDivider);
	const int nDot = 16, nRange = nSize / 2 - nDot / 2 - 4;
	const int dx = x + nSize / 2 + nX * nRange / 128 - nDot / 2;
	const int dy = y + nSize / 2 + nY * nRange / 128 - nDot / 2;
	RMFill (S, dx, dy, nDot, nDot, bPress ? UiWhite : UiAmber);

	char Value[32];
	int i = 0;
	const int Values[2] = {nX, nY};
	for (int k = 0; k < 2; k++)
	{
		Value[i++] = k == 0 ? 'x' : 'y';
		Value[i++] = ' ';
		int v = Values[k];
		if (v < 0)
		{
			Value[i++] = '-';
			v = -v;
		}
		char Digits[4];
		int n = 0;
		do { Digits[n++] = '0' + v % 10; v /= 10; } while (v != 0);
		while (n > 0) Value[i++] = Digits[--n];
		if (k == 0)
		{
			Value[i++] = ' ';
			Value[i++] = ' ';
		}
	}
	Value[i] = '\0';
	Centred (S, F, x + nSize / 2, y + nSize + 6, pLabel, bPress ? UiWhite : UiGrey, UiPanel);
	Centred (S, F, x + nSize / 2, y + nSize + 6 + F.nHeight, Value, UiGrey, UiPanel);
}

// ---- The keyboard TEST's PC keyboard: a full-size one (function row, main block, the six keys and
// the arrows, the keypad), 22.5 keys wide, in quarter keys. Spain's ISO (the card's keyboard es: the
// tall Enter, the key beside the left Shift, Spain's legends) or the US's ANSI. The fonts are Latin-1

enum TKeyShape : uint8_t
{
	KeyBoth,		// both layouts
	KeyANSI,		// the US's only
	KeyISO,			// Spain's only
	KeyISOEnter		// the tall Enter: a key and a quarter wide over two rows, a key and a half on top
};

struct TKey
{
	uint8_t		nUsage;		// HID usage (0xE0-0xE7 the modifiers)
	uint8_t		qx, qw;		// left edge and width, in quarter keys
	uint8_t		nRow, nRows;	// 0 the function row; 1 or 2 rows tall
	TKeyShape	Shape;
	const char	*pLabel;	// the US legend; 0: drawn (an arrow), "" none
	const char	*pShort;	// where pLabel doesn't fit (composite's 3 letters a key), or 0
};

static const TKey PcKeys[] =
{
	// the function row, with a key's gap after Esc and half a key between the groups of four
	{0x29, 0, 4, 0, 1, KeyBoth, "Esc", 0},
	{0x3A, 8, 4, 0, 1, KeyBoth, "F1", 0}, {0x3B, 12, 4, 0, 1, KeyBoth, "F2", 0},
	{0x3C, 16, 4, 0, 1, KeyBoth, "F3", 0}, {0x3D, 20, 4, 0, 1, KeyBoth, "F4", 0},
	{0x3E, 26, 4, 0, 1, KeyBoth, "F5", 0}, {0x3F, 30, 4, 0, 1, KeyBoth, "F6", 0},
	{0x40, 34, 4, 0, 1, KeyBoth, "F7", 0}, {0x41, 38, 4, 0, 1, KeyBoth, "F8", 0},
	{0x42, 44, 4, 0, 1, KeyBoth, "F9", 0}, {0x43, 48, 4, 0, 1, KeyBoth, "F10", 0},
	{0x44, 52, 4, 0, 1, KeyBoth, "F11", 0}, {0x45, 56, 4, 0, 1, KeyBoth, "F12", 0},
	{0x46, 61, 4, 0, 1, KeyBoth, "PrtSc", "Prt"}, {0x47, 65, 4, 0, 1, KeyBoth, "ScrLk", "Scr"},
	{0x48, 69, 4, 0, 1, KeyBoth, "Pause", "Pau"},
	// the digits' row
	{0x35, 0, 4, 1, 1, KeyBoth, "`", 0},
	{0x1E, 4, 4, 1, 1, KeyBoth, "1", 0}, {0x1F, 8, 4, 1, 1, KeyBoth, "2", 0},
	{0x20, 12, 4, 1, 1, KeyBoth, "3", 0}, {0x21, 16, 4, 1, 1, KeyBoth, "4", 0},
	{0x22, 20, 4, 1, 1, KeyBoth, "5", 0}, {0x23, 24, 4, 1, 1, KeyBoth, "6", 0},
	{0x24, 28, 4, 1, 1, KeyBoth, "7", 0}, {0x25, 32, 4, 1, 1, KeyBoth, "8", 0},
	{0x26, 36, 4, 1, 1, KeyBoth, "9", 0}, {0x27, 40, 4, 1, 1, KeyBoth, "0", 0},
	{0x2D, 44, 4, 1, 1, KeyBoth, "-", 0}, {0x2E, 48, 4, 1, 1, KeyBoth, "=", 0},
	{0x2A, 52, 8, 1, 1, KeyBoth, "Backspace", "Back"},
	// Q's row
	{0x2B, 0, 6, 2, 1, KeyBoth, "Tab", 0},
	{0x14, 6, 4, 2, 1, KeyBoth, "Q", 0}, {0x1A, 10, 4, 2, 1, KeyBoth, "W", 0},
	{0x08, 14, 4, 2, 1, KeyBoth, "E", 0}, {0x15, 18, 4, 2, 1, KeyBoth, "R", 0},
	{0x17, 22, 4, 2, 1, KeyBoth, "T", 0}, {0x1C, 26, 4, 2, 1, KeyBoth, "Y", 0},
	{0x18, 30, 4, 2, 1, KeyBoth, "U", 0}, {0x0C, 34, 4, 2, 1, KeyBoth, "I", 0},
	{0x12, 38, 4, 2, 1, KeyBoth, "O", 0}, {0x13, 42, 4, 2, 1, KeyBoth, "P", 0},
	{0x2F, 46, 4, 2, 1, KeyBoth, "[", 0}, {0x30, 50, 4, 2, 1, KeyBoth, "]", 0},
	{0x31, 54, 6, 2, 1, KeyANSI, "\\", 0},
	{0x28, 54, 6, 2, 2, KeyISOEnter, "Enter", "Ent"},
	// A's row
	{0x39, 0, 7, 3, 1, KeyBoth, "Caps Lock", "Caps"},
	{0x04, 7, 4, 3, 1, KeyBoth, "A", 0}, {0x16, 11, 4, 3, 1, KeyBoth, "S", 0},
	{0x07, 15, 4, 3, 1, KeyBoth, "D", 0}, {0x09, 19, 4, 3, 1, KeyBoth, "F", 0},
	{0x0A, 23, 4, 3, 1, KeyBoth, "G", 0}, {0x0B, 27, 4, 3, 1, KeyBoth, "H", 0},
	{0x0D, 31, 4, 3, 1, KeyBoth, "J", 0}, {0x0E, 35, 4, 3, 1, KeyBoth, "K", 0},
	{0x0F, 39, 4, 3, 1, KeyBoth, "L", 0}, {0x33, 43, 4, 3, 1, KeyBoth, ";", 0},
	{0x34, 47, 4, 3, 1, KeyBoth, "'", 0},
	{0x28, 51, 9, 3, 1, KeyANSI, "Enter", "Ent"},
	{0x32, 51, 4, 3, 1, KeyISO, "#", 0},
	// Z's row
	{0xE1, 0, 9, 4, 1, KeyANSI, "Shift", 0},
	{0xE1, 0, 5, 4, 1, KeyISO, "Shift", "Shf"},
	{0x64, 5, 4, 4, 1, KeyISO, "<", 0},
	{0x1D, 9, 4, 4, 1, KeyBoth, "Z", 0}, {0x1B, 13, 4, 4, 1, KeyBoth, "X", 0},
	{0x06, 17, 4, 4, 1, KeyBoth, "C", 0}, {0x19, 21, 4, 4, 1, KeyBoth, "V", 0},
	{0x05, 25, 4, 4, 1, KeyBoth, "B", 0}, {0x11, 29, 4, 4, 1, KeyBoth, "N", 0},
	{0x10, 33, 4, 4, 1, KeyBoth, "M", 0}, {0x36, 37, 4, 4, 1, KeyBoth, ",", 0},
	{0x37, 41, 4, 4, 1, KeyBoth, ".", 0}, {0x38, 45, 4, 4, 1, KeyBoth, "/", 0},
	{0xE5, 49, 11, 4, 1, KeyBoth, "Shift", 0},
	// the space bar's row
	{0xE0, 0, 5, 5, 1, KeyBoth, "Ctrl", 0}, {0xE3, 5, 5, 5, 1, KeyBoth, "Win", 0},
	{0xE2, 10, 5, 5, 1, KeyBoth, "Alt", 0}, {0x2C, 15, 25, 5, 1, KeyBoth, "", 0},
	{0xE6, 40, 5, 5, 1, KeyBoth, "Alt", 0}, {0xE7, 45, 5, 5, 1, KeyBoth, "Win", 0},
	{0x65, 50, 5, 5, 1, KeyBoth, "Menu", "Mnu"}, {0xE4, 55, 5, 5, 1, KeyBoth, "Ctrl", 0},
	// the six keys and the arrows
	{0x49, 61, 4, 1, 1, KeyBoth, "Ins", 0}, {0x4A, 65, 4, 1, 1, KeyBoth, "Home", "Hom"},
	{0x4B, 69, 4, 1, 1, KeyBoth, "PgUp", "PgU"},
	{0x4C, 61, 4, 2, 1, KeyBoth, "Del", 0}, {0x4D, 65, 4, 2, 1, KeyBoth, "End", 0},
	{0x4E, 69, 4, 2, 1, KeyBoth, "PgDn", "PgD"},
	{0x52, 65, 4, 4, 1, KeyBoth, 0, 0},
	{0x50, 61, 4, 5, 1, KeyBoth, 0, 0}, {0x51, 65, 4, 5, 1, KeyBoth, 0, 0},
	{0x4F, 69, 4, 5, 1, KeyBoth, 0, 0},
	// the keypad
	{0x53, 74, 4, 1, 1, KeyBoth, "Num", 0}, {0x54, 78, 4, 1, 1, KeyBoth, "/", 0},
	{0x55, 82, 4, 1, 1, KeyBoth, "*", 0}, {0x56, 86, 4, 1, 1, KeyBoth, "-", 0},
	{0x5F, 74, 4, 2, 1, KeyBoth, "7", 0}, {0x60, 78, 4, 2, 1, KeyBoth, "8", 0},
	{0x61, 82, 4, 2, 1, KeyBoth, "9", 0}, {0x57, 86, 4, 2, 2, KeyBoth, "+", 0},
	{0x5C, 74, 4, 3, 1, KeyBoth, "4", 0}, {0x5D, 78, 4, 3, 1, KeyBoth, "5", 0},
	{0x5E, 82, 4, 3, 1, KeyBoth, "6", 0},
	{0x59, 74, 4, 4, 1, KeyBoth, "1", 0}, {0x5A, 78, 4, 4, 1, KeyBoth, "2", 0},
	{0x5B, 82, 4, 4, 1, KeyBoth, "3", 0}, {0x58, 86, 4, 4, 2, KeyBoth, "Enter", "Ent"},
	{0x62, 74, 8, 5, 1, KeyBoth, "0", 0}, {0x63, 82, 4, 5, 1, KeyBoth, ".", 0},
};

// Spain's legends where they differ from the US's (º ¡ Ñ ´ Ç in Latin-1)
static const struct { uint8_t nUsage; const char *pLabel; } SpanishLabels[] =
{
	{0x35, "\xBA"}, {0x2D, "'"}, {0x2E, "\xA1"}, {0x2F, "`"}, {0x30, "+"}, {0x33, "\xD1"}, {0x34, "\xB4"},
	{0x32, "\xC7"}, {0x38, "-"}, {0xE6, "AltGr"},
};

static const char *KeyLabel (const TKey &K, bool bSpanish)
{
	for (const auto &S : SpanishLabels)
	{
		if (bSpanish && S.nUsage == K.nUsage)
		{
			return S.pLabel;
		}
	}
	return K.pLabel;
}

static bool UsageBit (const uint8_t *pBits, unsigned nUsage)
{
	return (pBits[nUsage / 8] >> (nUsage % 8)) & 1;
}

// The usages held in the test's report (the modifiers as 0xE0-0xE7)
static void HeldBits (const TRMInputKeyTest &T, uint8_t Held[32])
{
	for (int i = 0; i < 32; i++)
	{
		Held[i] = 0;
	}
	for (int i = 0; i < 6; i++)
	{
		if (T.Keys[i] >= 0x04)
		{
			Held[T.Keys[i] / 8] |= 1 << (T.Keys[i] % 8);
		}
	}
	Held[0xE0 / 8] |= T.nMods;
}

// A held key's name for the HELD line: the modifiers with their side, the rest by their legend
static const char *HeldName (unsigned nUsage, bool bSpanish, char *pBuffer)
{
	static const char *const Mods[8] = {"LCtrl", "LShift", "LAlt", "LWin", "RCtrl", "RShift", "AltGr", "RWin"};
	if (nUsage >= 0xE0 && nUsage <= 0xE7)
	{
		return nUsage == 0xE6 && !bSpanish ? "RAlt" : Mods[nUsage - 0xE0];
	}
	static const char *const Arrows[4] = {"Right", "Left", "Down", "Up"};
	if (nUsage >= 0x4F && nUsage <= 0x52)
	{
		return Arrows[nUsage - 0x4F];
	}
	if (nUsage == 0x2C)
	{
		return "Space";
	}
	for (const TKey &K : PcKeys)
	{
		const bool bKeypad = nUsage >= 0x54 && nUsage <= 0x63;
		if (K.nUsage == nUsage && K.pLabel != 0 && (K.Shape != (bSpanish ? KeyANSI : KeyISO)))
		{
			if (!bKeypad)
			{
				return KeyLabel (K, bSpanish);
			}
			int n = 0;
			pBuffer[n++] = 'K';
			pBuffer[n++] = 'P';
			for (const char *p = K.pLabel; *p != '\0' && n < 15; )
			{
				pBuffer[n++] = *p++;
			}
			pBuffer[n] = '\0';
			return pBuffer;
		}
	}
	static const char Hex[] = "0123456789ABCDEF";
	pBuffer[0] = '0';
	pBuffer[1] = 'x';
	pBuffer[2] = Hex[nUsage >> 4];
	pBuffer[3] = Hex[nUsage & 15];
	pBuffer[4] = '\0';
	return pBuffer;
}

// The keys held, by name: "I L LShift", or "nothing"; how many in *pCount
static void HeldLine (const TRMInputKeyTest &T, char *pLine, int nSize, int *pCount)
{
	uint8_t Held[32];
	HeldBits (T, Held);
	int n = 0, nCount = 0;
	for (unsigned u = 0x04; u <= 0xE7; u++)
	{
		if (!UsageBit (Held, u))
		{
			continue;
		}
		char Buffer[16];
		const char *p = HeldName (u, T.bSpanish, Buffer);
		if (n != 0 && n < nSize - 1)
		{
			pLine[n++] = ' ';
		}
		while (*p != '\0' && n < nSize - 1)
		{
			pLine[n++] = *p++;
		}
		nCount++;
	}
	pLine[n] = '\0';
	*pCount = nCount;
}

// A filled triangle pointing right (0), left (1), down (2) or up (3), nSize rows from its point
static void Arrow (const TRMSurface &S, int cx, int cy, int nSize, int nDir, uint32_t Colour)
{
	for (int i = 0; i < nSize; i++)
	{
		if (nDir >= 2)
		{
			const int y = nDir == 2 ? cy + nSize / 2 - i : cy - nSize / 2 + i;
			RMFill (S, cx - i, y, 2 * i + 1, 1, Colour);
		}
		else
		{
			const int x = nDir == 0 ? cx + nSize / 2 - i : cx - nSize / 2 + i;
			RMFill (S, x, cy - i, 1, 2 * i + 1, Colour);
		}
	}
}

static const uint32_t KeyIdle = RMUI_RGB (0x30, 0x30, 0x3A);
static const uint32_t KeyTried = RMUI_RGB (0x1C, 0x64, 0x28);

// The keyboard at (x0, y0), nWidth wide and at most nMaxHeight tall: each key lit amber while held,
// green once tried in this test. Returns its height. On HDMI the keys are square; on composite up to
// half as tall again as square on the TV (a line is 2.25 pixels' width in 240p), filling the height
// there is, with room for the 8 x 8 letters
static int DrawKeyboard (const TRMSurface &S, const TRMFont &F, int x0, int y0, int nWidth, int nMaxHeight,
			 const TRMInputKeyTest &T)
{
	const bool bNarrow = Narrow (S, F);
	const int nUnit = nWidth * 4 / 90;			// a key's width
	const int nGap = nUnit / 16 > 1 ? nUnit / 16 : 1;
	const int nGapY = bNarrow ? F.nHeight / 8 : nGap;
	const int nFit = (nMaxHeight * 3 + nGapY * 3) / 19 - nGapY;	// six rows and a third's gap
	int nKeyH = bNarrow ? nUnit * F.nHeight * 3 / 36 : nUnit - nGap;
	nKeyH = nKeyH < nFit ? nKeyH : nFit;
	const int nMinH = F.nHeight + (bNarrow ? 3 * F.nHeight / 4 : F.nHeight / 2);
	nKeyH = nKeyH < nMinH ? nMinH : nKeyH;
	const int nPitch = nKeyH + nGapY;
	const int nFnGap = nPitch / 3;				// between the function row and the rest
	uint8_t Held[32];
	HeldBits (T, Held);

	for (const TKey &K : PcKeys)
	{
		if (K.Shape == (T.bSpanish ? KeyANSI : KeyISO) || (K.Shape == KeyISOEnter && !T.bSpanish))
		{
			continue;
		}
		// an ISO keyboard's key beside Enter may send the US's backslash (0x31) instead of 0x32
		const bool bDown =    UsageBit (Held, K.nUsage)
				   || (T.bSpanish && K.nUsage == 0x32 && UsageBit (Held, 0x31));
		const bool bTried =    UsageBit (T.Tried, K.nUsage)
				    || (T.bSpanish && K.nUsage == 0x32 && UsageBit (T.Tried, 0x31));
		const uint32_t Fill = bDown ? UiAmber : bTried ? KeyTried : KeyIdle;
		const uint32_t Ink = bDown ? UiBlack : bTried ? UiWhite : UiGrey;
		const int x = x0 + K.qx * nWidth / 90, xEnd = x0 + (K.qx + K.qw) * nWidth / 90 - nGap;
		const int y = y0 + (K.nRow == 0 ? 0 : nFnGap + K.nRow * nPitch);
		const int h = K.nRows * nPitch - nGapY;
		int lx = x, lw = xEnd - x;			// where the legend goes
		if (K.Shape == KeyISOEnter)
		{
			// a key and a half on Q's row, a key and a quarter down through A's row
			const int xNarrow = x0 + (K.qx + 1) * nWidth / 90;
			RMFill (S, x, y, xEnd - x, nKeyH, Fill);
			RMFill (S, xNarrow, y, xEnd - xNarrow, h, Fill);
			lx = xNarrow;
			lw = xEnd - xNarrow;
		}
		else
		{
			RMFill (S, x, y, xEnd - x, h, Fill);
		}
		if (K.pLabel == 0)
		{
			static const int Dirs[4] = {0, 1, 2, 3};	// 0x4F right, 0x50 left, 0x51 down, 0x52 up
			Arrow (S, lx + lw / 2, y + h / 2, F.nHeight / 2 > 3 ? F.nHeight / 2 : 3, Dirs[K.nUsage - 0x4F], Ink);
			continue;
		}
		const char *pLabel = KeyLabel (K, T.bSpanish);
		if (K.nUsage == 0xE1 && T.bSpanish && K.pShort != 0 && (int) RMTextWidth (pLabel, F) > lw - 2)
		{
			pLabel = K.pShort;
		}
		else if ((int) RMTextWidth (pLabel, F) > lw - 2 && K.pShort != 0)
		{
			pLabel = K.pShort;
		}
		if (K.nUsage == 0xE6 && T.bSpanish && (int) RMTextWidth (pLabel, F) > lw - 2)
		{
			pLabel = "AGr";
		}
		const int tw = (int) RMTextWidth (pLabel, F);
		const int tx = tw <= lw ? lx + (lw - tw) / 2 : lx;
		RMText (S, tx, y + (h - (int) F.nHeight) / 2, pLabel, F, Ink, Fill, lw);
	}

	return nFnGap + 6 * nPitch - nGapY;
}

// TEST in a narrow frame (composite): the same parts, measured in the font's cells (8 across;
// 8 or 16 down), so the interlaced frame's taller letters make it taller
static void DrawTestNarrow (const TRMSurface &S, const TRMFont &F, const TRMFont &Strong, const TInLayout &L,
			    const TRMInputModel &M, int nPlayer, const TRMInputPadTest &T, bool bRemap, const TRMInputState &St)
{
	const TRMInputDevice &D = M.Players[nPlayer];
	const int w = F.nWidth, h = F.nHeight;
	RMFill (S, 0, L.nTop, S.nWidth, L.nBottom - L.nTop, UiBlack);

	// the player, the pad, its reports a second at the right
	int y = L.nTop + L.nPadY;
	char Reports[32];
	unsigned n = T.nReports;
	char Digits[8];
	int i = 0, j = 0;
	do { Digits[i++] = '0' + n % 10; n /= 10; } while (n != 0);
	while (i > 0) Reports[j++] = Digits[--i];
	Reports[j++] = '/';
	Reports[j++] = 's';
	Reports[j] = '\0';
	if (bRemap) StepText (M.nAsk, Reports, sizeof Reports);
	else if (St.bAskRevert) snprintf (Reports, sizeof Reports, "D again: defaults");
	const int xReports = S.nWidth - L.nPadX - (int) RMTextWidth (Reports, F);
	RMText (S, xReports, y, Reports, F, !bRemap && St.bAskRevert ? RMLookFolder : UiGrey, UiBlack);
	int x = L.nPadX;
	RMFill (S, x, y + 1, 2 * w, h - 2, UiPlayer[nPlayer]);
	x += 3 * w;
	if (bRemap)				// the sequence: what to press, twice the size, in place of the player and the pad
	{
		RMTextScaled (S, x, y, M.nAsk >= 0 ? RMInputControls[M.nAsk].pPrompt : "LET GO OF EVERYTHING", Strong, 2, UiCyan,
			      UiBlack);
	}
	else
	{
		char Player[16] = "PLAYER 1";
		Player[7] = (char) ('1' + nPlayer);
		x += RMText (S, x, y, Player, Strong, UiWhite, UiBlack) + 2 * w;
		x += RMText (S, x, y, D.pName != 0 ? D.pName : "no pad", Strong, UiWhite, UiBlack, xReports - w - x) + w;
		if (M.bCustom) RMText (S, x, y, "custom", F, RMLookState, UiBlack, xReports - w - x);
	}

	// triggers and shoulders (a line lower under the sequence's prompt)
	const uint32_t b = T.nButtons;
	const int yT = y + h + h / 2 + (bRemap ? h : 0), ySh = yT + h + h / 2, nSide = 10 * w;
	Trigger (S, F, 4 * w, yT, nSide, h, T.nLT, false, "LT");
	Trigger (S, F, S.nWidth - 4 * w - nSide, yT, nSide, h, T.nRT, true, "RT");
	Button (S, F, 4 * w, ySh, nSide, h + h / 2, "LB", b & RMInPadLB);
	Button (S, F, S.nWidth - 4 * w - nSide, ySh, nSide, h + h / 2, "RB", b & RMInPadRB);

	// the panel
	const int px = w, py = ySh + 2 * h + h / 2, pw = S.nWidth - 2 * w, ph = L.nBottom - h / 2 - py;
	Box (S, px, py, pw, ph, UiPanel, UiDivider);
	const int cx = S.nWidth / 2, c = 2 * h > 2 * w ? 2 * w + h / 2 : 2 * w;	// a d-pad or face cell

	// Select, Home, Start along the top
	const int yS = py + h / 2 + 2, hS = h + h / 2;
	Button (S, F, cx - 12 * w, yS, 8 * w, hS, "SELECT", b & RMInPadSelect);
	Button (S, F, cx - 3 * w, yS, 6 * w, hS, "HOME", b & RMInPadGuide);
	Button (S, F, cx + 5 * w, yS, 7 * w, hS, "START", b & RMInPadStart);

	// the d-pad at the left, the face buttons at the right
	const int yPad = yS + hS + h;
	const int dx = px + 2 * w + c;
	Button (S, F, dx, yPad, c, c, "", b & RMInPadUp);
	Button (S, F, dx, yPad + 2 * c, c, c, "", b & RMInPadDown);
	Button (S, F, dx - c, yPad + c, c, c, "", b & RMInPadLeft);
	Button (S, F, dx + c, yPad + c, c, c, "", b & RMInPadRight);
	RMFill (S, dx + 2, yPad + c, c - 4, c, UiBlack);
	const int fx = px + pw - 2 * w - 2 * c;
	Button (S, F, fx, yPad, c, c, "Y", b & RMInPadY);
	Button (S, F, fx, yPad + 2 * c, c, c, "A", b & RMInPadA);
	Button (S, F, fx - c, yPad + c, c, c, "X", b & RMInPadX);
	Button (S, F, fx + c, yPad + c, c, c, "B", b & RMInPadB);

	// the sticks in the middle, their labels and values under them
	int nStick = ph - (yPad - py) - 2 * h - h / 2;
	if (nStick > 6 * w)
	{
		nStick = 6 * w;
	}
	// 4 cells apart: their values ("x -128  y -128") are wider than they are
	const bool bLAsk = bRemap && (M.nAsk == RMInCtlLX || M.nAsk == RMInCtlLY);
	const bool bRAsk = bRemap && (M.nAsk == RMInCtlRX || M.nAsk == RMInCtlRY);
	Stick (S, F, cx - nStick - 4 * w, yPad, nStick, T.nLX, T.nLY, (b & RMInPadL3) || bLAsk, "L3");
	Stick (S, F, cx + 4 * w, yPad, nStick, T.nRX, T.nRY, (b & RMInPadR3) || bRAsk, "R3");
}

static void DrawTest (const TRMLook &Lk, const TRMFont &F, const TRMFont &Strong, const TInLayout &L,
		      const TRMInputModel &M, int nPlayer, const TRMInputPadTest &T, bool bRemap, const TRMInputState &St)
{
	const TRMSurface &S = Lk.S;
	if (Narrow (S, F))
	{
		DrawTestNarrow (S, F, Strong, L, M, nPlayer, T, bRemap, St);
		return;
	}
	const TRMInputDevice &D = M.Players[nPlayer];
	RMFill (S, 0, L.nTop, S.nWidth, L.nBottom - L.nTop, UiBlack);

	// the player, the pad, its reports; in REMAP's sequence what to press in big letters and the step
	int y = L.nTop + L.nPadY;
	int x = L.nPadX;
	const int k = RMLookBig (Lk), nPromptH = bRemap ? (int) Lk.pTitle->nHeight * k : 0;
	RMFill (S, x, y + 2 + nPromptH / 2 - (bRemap ? (int) F.nHeight / 2 : 0), 3 * F.nWidth, F.nHeight - 4,
		UiPlayer[nPlayer]);
	x += 4 * F.nWidth;
	char Reports[40];
	if (bRemap)
	{
		RMTextScaled (S, x, y, M.nAsk >= 0 ? RMInputControls[M.nAsk].pPrompt : "LET GO OF EVERYTHING", *Lk.pTitle, k,
			      UiCyan, UiBlack);
		StepText (M.nAsk, Reports, sizeof Reports);
		RMTextRight (S, S.nWidth - L.nPadX, y + (nPromptH - F.nHeight) / 2, Reports, Strong, UiWhite, UiBlack);
	}
	else
	{
		char Player[16] = "PLAYER 1";
		Player[7] = (char) ('1' + nPlayer);
		x += RMText (S, x, y, Player, Strong, UiWhite, UiBlack) + 3 * F.nWidth;
		x += RMText (S, x, y, D.pName != 0 ? D.pName : "no pad", Strong, UiWhite, UiBlack) + 3 * F.nWidth;
		if (D.pKind != 0)
		{
			x += RMText (S, x, y, D.pKind, F, UiGrey, UiBlack) + 3 * F.nWidth;
		}
		if (M.bCustom)			// a map of its own
		{
			x += RMText (S, x, y, "custom buttons", F, RMLookState, UiBlack) + 3 * F.nWidth;
		}
		if (St.bAskRevert)
		{
			RMTextRight (S, S.nWidth - L.nPadX, y, "D again: revert to defaults", F, RMLookFolder, UiBlack);
		}
		else
		{
			unsigned n = T.nReports;
			char Digits[8];
			int i = 0, j = 0;
			do { Digits[i++] = '0' + n % 10; n /= 10; } while (n != 0);
			while (i > 0) Reports[j++] = Digits[--i];
			const char *pTail = " reports a second";
			while (*pTail != '\0') Reports[j++] = *pTail++;
			Reports[j] = '\0';
			RMTextRight (S, S.nWidth - L.nPadX, y, Reports, F, UiGrey, UiBlack);
		}
	}

	// the pad: a panel with its parts where they sit on an XInput pad (720p's sizes, scaled to the frame: 1080p in the apps;
	// smaller where the sequence's prompt leaves less height)
	const int top = L.nTop + (bRemap ? L.nPadY + nPromptH + F.nHeight : 3 * (int) F.nHeight);
	int num = S.nWidth, den = 1280;
	const int nNeed = 88 + 430 + 8;		// the triggers to the panel's foot, in 720p's units
	if ((L.nBottom - top) * den < nNeed * num) { num = L.nBottom - top; den = nNeed; }
	auto P = [num, den] (int v) { return v * num / den; };
	const int cx = S.nWidth / 2;
	const uint32_t b = T.nButtons;
	Trigger (S, F, cx - P (400), top, P (220), P (24), T.nLT, false, "LT");
	Trigger (S, F, cx + P (180), top, P (220), P (24), T.nRT, true, "RT");
	Button (S, F, cx - P (400), top + P (36), P (220), P (36), "LB", b & RMInPadLB);
	Button (S, F, cx + P (180), top + P (36), P (220), P (36), "RB", b & RMInPadRB);

	const int py = top + P (88), ph = P (430);
	Box (S, cx - P (470), py, P (940), ph, UiPanel, UiDivider);

	// the d-pad
	const int dx = cx - P (330), dy = py + P (70), c = P (52);
	Button (S, F, dx, dy, c, c, "", b & RMInPadUp);
	Button (S, F, dx, dy + 2 * c, c, c, "", b & RMInPadDown);
	Button (S, F, dx - c, dy + c, c, c, "", b & RMInPadLeft);
	Button (S, F, dx + c, dy + c, c, c, "", b & RMInPadRight);
	RMFill (S, dx + 2, dy + c, c - 4, c, UiBlack);

	// the face buttons, as the letters on the pad
	const int fx = cx + P (278), fy = py + P (70);
	Button (S, F, fx, fy, c, c, "Y", b & RMInPadY);
	Button (S, F, fx, fy + 2 * c, c, c, "A", b & RMInPadA);
	Button (S, F, fx - c - P (6), fy + c, c, c, "X", b & RMInPadX);
	Button (S, F, fx + c + P (6), fy + c, c, c, "B", b & RMInPadB);

	// Select, Home, Start
	Button (S, F, cx - P (170), py + P (40), P (100), P (34), "SELECT", b & RMInPadSelect);
	Button (S, F, cx - P (45), py + P (40), P (90), P (34), "HOME", b & RMInPadGuide);
	Button (S, F, cx + P (70), py + P (40), P (100), P (34), "START", b & RMInPadStart);

	// the sticks
	const bool bLAsk = bRemap && (M.nAsk == RMInCtlLX || M.nAsk == RMInCtlLY);
	const bool bRAsk = bRemap && (M.nAsk == RMInCtlRX || M.nAsk == RMInCtlRY);
	Stick (S, F, cx - P (210), py + P (150), P (150), T.nLX, T.nLY, (b & RMInPadL3) || bLAsk, "LEFT  L3");
	Stick (S, F, cx + P (60), py + P (150), P (150), T.nRX, T.nRY, (b & RMInPadR3) || bRAsk, "RIGHT  R3");
}

static int Decimal (unsigned n, char *p)
{
	char Digits[12];
	int d = 0, i = 0;
	do { Digits[d++] = (char) ('0' + n % 10); n /= 10; } while (n != 0);
	while (d > 0) p[i++] = Digits[--d];
	p[i] = '\0';
	return i;
}

// A line of the TEST's report: twice the size on HDMI (read from across the room), cut to xEnd
static int InfoText (const TRMSurface &S, const TRMFont &F, int x, int y, const char *p, int nScale,
		     uint32_t Fg, int xEnd)
{
	if (nScale == 1)
	{
		return RMText (S, x, y, p, F, Fg, UiBlack, xEnd - x);
	}
	char Cut[96];
	const int nMax = (xEnd - x) / (F.nWidth * nScale);
	int n = 0;
	while (p[n] != '\0' && n < nMax && n < (int) sizeof Cut - 1)
	{
		Cut[n] = p[n];
		n++;
	}
	Cut[n] = '\0';
	return RMTextScaled (S, x, y, Cut, F, nScale, Fg, UiBlack);
}

// The keyboard TEST: the chosen keyboard drawn live, with its report under it: the modifier byte and
// the six key codes as sent, the keys held, how many tried. A keyboard that can't send a combination
// shows it here: a key that doesn't light, or "too many keys" (its rollover error)
static void DrawKeyTest (const TRMSurface &S, const TRMFont &F, const TRMFont &Strong, const TInLayout &L,
			 const TRMInputModel &M, int nKeyboard)
{
	const bool bNarrow = Narrow (S, F);
	const TRMInputKeyTest &T = M.Key;
	const int w = F.nWidth;
	RMFill (S, 0, L.nTop, S.nWidth, L.nBottom - L.nTop, UiBlack);

	// the keyboard, its layout, its reports at the right
	int y = L.nTop + L.nPadY;
	char Reports[32];
	int n = Decimal (T.nReports, Reports);
	for (const char *p = bNarrow ? " rep." : " reports"; *p != '\0'; ) Reports[n++] = *p++;
	Reports[n] = '\0';
	const int xReports = S.nWidth - L.nPadX - (int) RMTextWidth (Reports, F);
	RMText (S, xReports, y, Reports, F, UiGrey, UiBlack);
	char Title[16] = "KEYBOARD 1";
	Title[9] = (char) ('1' + nKeyboard);
	int x = L.nPadX;
	x += RMText (S, x, y, Title, Strong, UiWhite, UiBlack) + 2 * w;
	const char *pLayout = T.bSpanish ? (bNarrow ? "ES" : "Spain's layout") : (bNarrow ? "US" : "US layout");
	const int xLayout = xReports - 2 * w - (int) RMTextWidth (pLayout, F);
	RMText (S, xLayout, y, pLayout, F, UiCyan, UiBlack);
	if (nKeyboard < M.nKeyboards)
	{
		const TRMInputDevice &K = M.pKeyboards[nKeyboard];
		x += RMText (S, x, y, K.pName, Strong, UiWhite, UiBlack, xLayout - 2 * w - x) + 2 * w;
		if (!bNarrow && K.pKind != 0 && x < xLayout - 2 * w)
		{
			RMText (S, x, y, K.pKind, F, UiGrey, UiBlack, xLayout - 2 * w - x);
		}
	}
	y += F.nHeight + (bNarrow ? F.nHeight / 2 : F.nHeight);

	// the report's three lines at the foot: twice the size on HDMI, spaced out on composite
	const int nScale = bNarrow ? 1 : 2;
	const int nInfoRow = bNarrow ? L.nRow + F.nHeight / 2 : 2 * L.nRow;
	const int nGapUnder = bNarrow ? F.nHeight / 2 : F.nHeight;

	// the keyboard, the frame's width less half a cell each side, the height left over
	const int nWidth = S.nWidth - w;
	y += DrawKeyboard (S, F, (S.nWidth - nWidth) / 2, y, nWidth, L.nBottom - y - 3 * nInfoRow - 2 * nGapUnder, T)
	     + nGapUnder;

	// what it sends: "00  0C 0F 00 00 00 00", the modifier byte and the six slots
	const int xValue = 8 * w * nScale;
	const int xEnd = S.nWidth - L.nPadX;
	const int ty = (nInfoRow - nScale * (int) F.nHeight) / 2;	// the text in its row
	static const char Hex[] = "0123456789ABCDEF";
	char Line[160];
	n = 0;
	Line[n++] = Hex[T.nMods >> 4];
	Line[n++] = Hex[T.nMods & 15];
	Line[n++] = ' ';
	for (int i = 0; i < 6; i++)
	{
		const unsigned u = T.bRollOver ? 0x01 : T.Keys[i];
		Line[n++] = ' ';
		Line[n++] = Hex[u >> 4];
		Line[n++] = Hex[u & 15];
	}
	Line[n] = '\0';
	InfoText (S, F, L.nPadX, y + ty, "SENDS", nScale, UiGrey, xValue);
	x = xValue + InfoText (S, F, xValue, y + ty, Line, nScale, T.bRollOver ? UiRed : UiWhite, xEnd);
	if (T.bRollOver)
	{
		InfoText (S, F, x + 2 * w * nScale, y + ty, "too many keys", nScale, UiRed, xEnd);
	}
	y += nInfoRow;

	int nHeld;
	HeldLine (T, Line, sizeof Line, &nHeld);
	InfoText (S, F, L.nPadX, y + ty, "HELD", nScale, UiGrey, xValue);
	InfoText (S, F, xValue, y + ty, nHeld != 0 ? Line : "nothing", nScale, nHeld != 0 ? UiAmber : UiGrey, xEnd);
	y += nInfoRow;

	// "23 keys, at most 3 at once; too many keys 2 times"
	unsigned nTried = 0;
	for (int i = 0; i < 32; i++)
	{
		for (unsigned b = T.Tried[i]; b != 0; b >>= 1) nTried += b & 1;
	}
	n = Decimal (nTried, Line);
	for (const char *p = nTried == 1 ? " key, at most " : " keys, at most "; *p != '\0'; ) Line[n++] = *p++;
	n += Decimal ((unsigned) T.nMostHeld, Line + n);
	for (const char *p = " at once"; *p != '\0'; ) Line[n++] = *p++;
	if (T.nRollOvers != 0)
	{
		for (const char *p = "; too many keys "; *p != '\0'; ) Line[n++] = *p++;
		n += Decimal (T.nRollOvers, Line + n);
		for (const char *p = T.nRollOvers == 1 ? " time" : " times"; *p != '\0'; ) Line[n++] = *p++;
	}
	Line[n] = '\0';
	InfoText (S, F, L.nPadX, y + ty, "TRIED", nScale, UiGrey, xValue);
	InfoText (S, F, xValue, y + ty, Line, nScale, UiWhite, xEnd);
}

// ---- the main view's rows (new)

int RMInputRows (const TRMInputModel &M, TRMInputRowKind *pKinds, int *pIndexes, int nMax)
{
	int n = 0;
	auto Add = [&] (TRMInputRowKind Kind, int nIndex) { if (n < nMax) { pKinds[n] = Kind; pIndexes[n] = nIndex; } n++; };
	for (int p = 0; p < 4; p++) Add (RMInputRowPlayer, p);
	Add (RMInputRowAssign, 0);
	for (int k = 0; k < M.nKeyboards; k++) Add (RMInputRowKeyboard, k);
	Add (RMInputRowLayout, 0);
	for (int m = 0; m < M.nMice; m++) Add (RMInputRowMouse, m);
	for (int a = 0; a < M.nAppRows; a++) Add (RMInputRowApp, a);
	return n;
}

static const int RowsMax = 64;

TRMInputAction RMInputKey (const TRMInputModel &M, TRMInputState *pSt, unsigned nKey)
{
	TRMInputAction A = {RMInputActNone, 0, 0};
	switch (pSt->View)
	{
	case RMInputAssign:			// the pads answer through the caller; Esc ends it
		if (nKey == RMKeyEscape) { pSt->View = RMInputMain; A.Kind = RMInputActAssignEnd; }
		return A;
	case RMInputKeyTest:			// every key is the test's: the caller's exit gesture closes it
		return A;
	case RMInputPadTest:			// REMAP from here: R, D twice on a pad with a map of its own
	{
		const bool bAsked = pSt->bAskRevert;
		pSt->bAskRevert = false;
		if (bAsked) A.Kind = RMInputActRedraw;	// the question goes
		const int nPlayer = pSt->nSel >= 0 && pSt->nSel < 4 ? pSt->nSel : 0;
		if (nKey == RMKeyEscape) { pSt->View = RMInputMain; A.Kind = RMInputActTestEnd; }
		else if (nKey == 'r' || nKey == 'R')
		{
			pSt->View = RMInputRemapChoose;	// the dialog: G or L
			pSt->nMethod = 0;
			A.Kind = RMInputActRedraw;
		}
		else if ((nKey == 'd' || nKey == 'D') && M.bCustom)
		{
			if (bAsked) A = {RMInputActRevert, nPlayer, 0};
			else { pSt->bAskRevert = true; A.Kind = RMInputActRedraw; }
		}
		return A;
	}
	case RMInputRemapChoose:		// the dialog: G, L, or a line chosen by Up, Down and Enter (a pad's A)
	{
		const int nPlayer = pSt->nSel >= 0 && pSt->nSel < 4 ? pSt->nSel : 0;
		int nPick = -1;
		if (nKey == 'g' || nKey == 'G') nPick = 0;
		else if (nKey == 'l' || nKey == 'L') nPick = 1;
		else if (nKey == RMKeyEnter) nPick = pSt->nMethod;
		else if (nKey == RMKeyUp || nKey == RMKeyDown) { pSt->nMethod ^= 1; A.Kind = RMInputActRedraw; }
		else if (nKey == RMKeyEscape) { pSt->View = RMInputPadTest; A.Kind = RMInputActRedraw; }
		if (nPick >= 0)
		{
			pSt->View = nPick == 0 ? RMInputRemap : RMInputRemapList;
			pSt->nRemapSel = 0;
			A = {RMInputActRemap, nPlayer, nPick};
		}
		return A;
	}
	case RMInputRemap:			// the sequence: the pad answers through the caller
	{
		const int nPlayer = pSt->nSel >= 0 && pSt->nSel < 4 ? pSt->nSel : 0;
		if (nKey == RMKeyEscape) { pSt->View = RMInputPadTest; A = {RMInputActRemapCancel, nPlayer, 0}; }
		else if (nKey == ' ') A = {RMInputActRemapSkip, nPlayer, 0};
		else if (nKey == RMKeyBackspace) A = {RMInputActRemapBack, nPlayer, 0};
		return A;
	}
	case RMInputRemapList:			// two columns: the d-pad to RT, then SELECT to the sticks and SAVE
	{
		const int nPlayer = pSt->nSel >= 0 && pSt->nSel < 4 ? pSt->nSel : 0;
		const bool bAsked = pSt->bAskDiscard;
		pSt->bAskDiscard = false;
		if (M.nWaiting >= 0)		// a control waiting for its new source: the pad answers, Esc keeps it
		{
			if (nKey == RMKeyEscape) A = {RMInputActRemapChange, -1, 0};
			return A;
		}
		const int nLeft = RMInCtlSelect, nRow = pSt->nRemapSel;	// the left column's rows: 0 .. nLeft-1
		const bool bRight = nRow >= nLeft;
		A.Kind = RMInputActRedraw;	// a row moved or a question: the caller redraws (the actions below say more)
		switch (nKey)
		{
		case RMKeyUp:	if (nRow > 0 && nRow != nLeft) pSt->nRemapSel--;			break;
		case RMKeyDown:	if (nRow < RMInControls && nRow != nLeft - 1) pSt->nRemapSel++;	break;
		case RMKeyLeft:
		case RMKeyPageUp:
			if (bRight) { const int r = nRow - nLeft; pSt->nRemapSel = r < nLeft ? r : nLeft - 1; }	break;
		case RMKeyRight:
		case RMKeyPageDown:
			if (!bRight) { const int r = nLeft + nRow; pSt->nRemapSel = r <= RMInControls ? r : RMInControls; }	break;
		case RMKeyEnter:
			if (nRow == RMInControls) { pSt->View = RMInputPadTest; A = {RMInputActRemapSave, nPlayer, 0}; }
			else A = {RMInputActRemapChange, nRow, 0};
			break;
		case RMKeyDelete:
			if (nRow < RMInControls) A = {RMInputActRemapClear, nRow, 0};
			break;
		case RMKeyEscape:
			if (bAsked) { pSt->View = RMInputPadTest; A = {RMInputActRemapCancel, nPlayer, 0}; }
			else pSt->bAskDiscard = true;
			break;
		default:
			if (!bAsked) A.Kind = RMInputActNone;
			break;
		}
		return A;
	}
	case RMInputMouseTest:
		if (nKey == RMKeyEscape) { pSt->View = RMInputMain; A.Kind = RMInputActTestEnd; }
		return A;
	default:
		break;
	}
	if (   nKey == RMKeyEscape || nKey == RMKeyTab || nKey == RMKeyBackTab || nKey == RMKeyCtrlLeft
	    || nKey == RMKeyCtrlRight)
	{
		A.Kind = RMInputActUnhandled;	// the main view's Esc and the sections: the caller's
		return A;
	}
	TRMInputRowKind Kinds[RowsMax];
	int Indexes[RowsMax];
	int n = RMInputRows (M, Kinds, Indexes, RowsMax);
	n = n < RowsMax ? n : RowsMax;
	if (pSt->nSel < 0 || pSt->nSel >= n) pSt->nSel = 0;
	const TRMInputRowKind Kind = Kinds[pSt->nSel];
	const int nIndex = Indexes[pSt->nSel];
	const bool bPad = Kind == RMInputRowPlayer && M.Players[nIndex].pName != 0;
	switch (nKey)
	{
	case RMKeyUp:	pSt->nSel = pSt->nSel > 0 ? pSt->nSel - 1 : 0;		break;
	case RMKeyDown:	pSt->nSel = pSt->nSel + 1 < n ? pSt->nSel + 1 : pSt->nSel;	break;
	case RMKeyHome:	pSt->nSel = 0;						break;
	case RMKeyEnd:	pSt->nSel = n - 1;					break;
	case RMKeyLeft:
	case RMKeyRight:
	case RMKeyPageUp:				// a pad's left and right
	case RMKeyPageDown:
	{
		const int nDelta = nKey == RMKeyLeft || nKey == RMKeyPageUp ? -1 : 1;
		if (bPad && nIndex + nDelta >= 0 && nIndex + nDelta < 4)
		{
			A = {RMInputActMovePad, nIndex, nDelta};
			pSt->nSel += nDelta;		// the selection with the pad (the players' rows come first)
		}
		else if (Kind == RMInputRowLayout)
		{
			A.Kind = RMInputActLayout;
		}
		else if (Kind == RMInputRowApp && M.pAppRows[nIndex].bChange)
		{
			A = {RMInputActApp, nIndex, nDelta};
		}
		break;
	}
	case RMKeyEnter:
		switch (Kind)
		{
		case RMInputRowPlayer:
			if (bPad) { pSt->View = RMInputPadTest; A = {RMInputActTest, nIndex, 0}; }
			break;
		case RMInputRowAssign:	pSt->View = RMInputAssign; A.Kind = RMInputActAssign;		break;
		case RMInputRowKeyboard:	pSt->View = RMInputKeyTest; A = {RMInputActTest, nIndex, 0};	break;
		case RMInputRowMouse:	pSt->View = RMInputMouseTest; A = {RMInputActTest, nIndex, 0};	break;
		case RMInputRowLayout:	A.Kind = RMInputActLayout;					break;
		case RMInputRowApp:	A = {RMInputActApp, nIndex, 0};					break;
		}
		break;
	default:
		break;
	}
	return A;
}

// ---- the main view's lines: headings, rows (selectable), information (the dongles, "none")

enum TLineKind { LineHeading, LineRow, LineInfo };
struct TLine
{
	TLineKind	Kind;
	int		nRow;		// LineRow: its selectable row
	const char	*pLabel;	// the heading, the row's label
	const TRMInputDevice *pDevice;	// a device's row or line
	int		nPlayer;	// a player's row (its chip), else -1
	const char	*pValue;	// a row's value when no device's ("< US >")
	bool		bChange;	// the value shown < value >
	const char	*pNote;
	uint32_t	nInk;
};

static int Lines (const TRMInputModel &M, TLine *pLines, int nMax)
{
	static const char *const Players[4] = {"1", "2", "3", "4"};
	int n = 0, nRow = 0;
	auto Add = [&] (const TLine &rLine) { if (n < nMax) pLines[n] = rLine; n++; };
	Add ({LineHeading, -1, "PLAYERS", 0, -1, 0, false, 0, 0});
	for (int p = 0; p < 4; p++)
	{
		const TRMInputDevice &D = M.Players[p];
		Add ({LineRow, nRow++, Players[p], D.pName != 0 ? &D : 0, p, D.pName != 0 ? 0 : "no pad", D.pName != 0, 0, 0});
	}
	Add ({LineRow, nRow++, "ASSIGN", 0, -1, "press A on each pad, player 1 first", false, 0, 0});
	Add ({LineHeading, -1, "KEYBOARDS", 0, -1, 0, false, 0, 0});
	for (int k = 0; k < M.nKeyboards; k++) Add ({LineRow, nRow++, 0, &M.pKeyboards[k], -1, 0, false, 0, 0});
	if (M.nKeyboards == 0) Add ({LineInfo, -1, 0, 0, -1, "none", false, 0, RMLookDim});
	Add ({LineRow, nRow++, "LAYOUT", 0, -1, M.pLayout, true, "the card's: File Commander, the keyboard TEST", 0});
	Add ({LineHeading, -1, "MICE", 0, -1, 0, false, 0, 0});
	for (int m = 0; m < M.nMice; m++) Add ({LineRow, nRow++, 0, &M.pMice[m], -1, 0, false, 0, 0});
	if (M.nMice == 0) Add ({LineInfo, -1, 0, 0, -1, "none", false, 0, RMLookDim});
	if (M.nDongles > 0)
	{
		Add ({LineHeading, -1, "DONGLES WITHOUT A PAD", 0, -1, 0, false, 0, 0});
		for (int d = 0; d < M.nDongles; d++) Add ({LineInfo, -1, 0, &M.pDongles[d], -1, 0, false, 0, RMLookFolder});
	}
	if (M.nAppRows > 0)
	{
		Add ({LineHeading, -1, M.pAppHeading != 0 ? M.pAppHeading : "THIS APP", 0, -1, 0, false, 0, 0});
		for (int a = 0; a < M.nAppRows; a++)
		{
			const TRMLookSetting &R = M.pAppRows[a];
			Add ({LineRow, nRow++, R.pLabel, 0, -1, R.pValue, R.bChange, R.pNote, 0});
		}
	}
	return n;
}

static void DeviceText (const TRMInputDevice &D, char *p, size_t n)
{
	snprintf (p, n, "%s%s%s%s%s%s%s", D.pName != 0 ? D.pName : "", D.pKind != 0 && *D.pKind != '\0' ? ", " : "",
		  D.pKind != 0 ? D.pKind : "", D.pUsb != 0 ? ", USB " : "", D.pUsb != 0 ? D.pUsb : "",
		  D.pPort != 0 ? ", " : "", D.pPort != 0 ? D.pPort : "");
}

static void DrawMain (const TRMLook &L, int y0, const TRMInputModel &M, TRMInputState *pSt)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &Sm = *L.pSmall;
	const int x0 = L.nPad, x1 = S.nWidth - L.nPad, row = L.nRow + C (L, 0, 6);
	const bool bNarrow = L.bComposite;
	// the names' column after the longest label (ASSIGN, LAYOUT, the app's rows')
	int nLabel = RMTextWidth ("ASSIGN", T);
	for (int a = 0; a < M.nAppRows; a++)
	{
		const int w = RMTextWidth (M.pAppRows[a].pLabel, T);
		nLabel = w > nLabel ? w : nLabel;
	}
	const int xName = x0 + C (L, 2, 4) + nLabel + C (L, 2, 4) + 2 * T.nWidth, xKind = S.nWidth * 58 / 100;
	static TLine Ls[RowsMax];
	const int n0 = Lines (M, Ls, RowsMax), n = n0 < RowsMax ? n0 : RowsMax;
	// a long list scrolls: the selected row and its heading shown
	const int yEnd = S.nHeight - L.nFoot - RMLookStatusH (L);
	auto Height = [&] (int i) { return Ls[i].Kind == LineHeading ? row + (i > 0 ? C (L, 2, 8) : 0) : row; };
	int nSelLine = 0;
	for (int i = 0; i < n; i++) if (Ls[i].Kind == LineRow && Ls[i].nRow == pSt->nSel) nSelLine = i;
	if (nSelLine > 0 && Ls[nSelLine - 1].Kind == LineHeading && pSt->nTop > nSelLine - 1) pSt->nTop = nSelLine - 1;
	if (pSt->nTop > nSelLine) pSt->nTop = nSelLine;
	for (;;)
	{
		int h = 0;
		for (int i = pSt->nTop; i <= nSelLine; i++) h += Height (i);
		if (y0 + h <= yEnd || pSt->nTop >= nSelLine) break;
		pSt->nTop++;
	}
	if (pSt->nTop < 0) pSt->nTop = 0;
	const char *pLeft = "", *pRight = "";
	static char Left[160];
	int y = y0;
	for (int i = pSt->nTop; i < n && y + row <= yEnd; i++)
	{
		const TLine &Ln = Ls[i];
		if (Ln.Kind == LineHeading)
		{
			if (i > pSt->nTop) y += C (L, 2, 8);
			const int ty = y + (row - T.nHeight) / 2;
			const int w = RMText (S, x0, ty, Ln.pLabel, T, RMLookFolder, RMLookBack);
			RMFill (S, x0 + w + T.nWidth, y + row / 2, x1 - x0 - w - T.nWidth, 1, RMLookEdge);
			y += row;
			continue;
		}
		const bool sel = Ln.Kind == LineRow && Ln.nRow == pSt->nSel;
		const uint32_t Paper = sel ? RMLookCyan : RMLookBack;
		const uint32_t Ink = sel ? RMLookSelText : RMLookText, Dim = sel ? RMLookSelText : RMLookDim;
		RMFill (S, x0 - C (L, 2, 8), y, x1 - x0 + C (L, 4, 16), row, Paper);
		const int ty = y + (row - T.nHeight) / 2, my = y + (row - Sm.nHeight) / 2;
		int x = x0 + C (L, 2, 4);
		if (Ln.nPlayer >= 0)			// a player: the mark, the colour, the number
		{
			const int cw = 2 * T.nWidth;
			RMFill (S, x, y + row / 4, cw, row / 2, UiPlayer[Ln.nPlayer]);
			RMText (S, x + cw + T.nWidth / 2, ty, Ln.pLabel, T, Ink, Paper);
			if (M.nMark == Ln.nPlayer) RMText (S, x + cw + 2 * T.nWidth, ty, "*", T, sel ? Ink : RMLookFolder, Paper);
		}
		else if (Ln.pLabel != 0)
		{
			RMText (S, x, ty, Ln.pLabel, T, Ink, Paper, xName - x);
		}
		if (Ln.pDevice != 0)			// a device: its name, its kind, where it is
		{
			const TRMInputDevice &D = *Ln.pDevice;
			char Name[96];
			snprintf (Name, sizeof Name, sel && Ln.bChange ? "< %s >" : "%s", D.pName != 0 ? D.pName : "");
			const uint32_t NameInk = Ln.Kind == LineInfo ? (sel ? Ink : Ln.nInk) : Ink;
			RMText (S, xName, ty, Name, T, NameInk, Paper, (bNarrow ? x1 - T.nWidth * 10 : xKind - T.nWidth) - xName);
			if (!bNarrow && D.pKind != 0) RMText (S, xKind, my, D.pKind, Sm, Dim, Paper, x1 - xKind);
			char Where[48];
			snprintf (Where, sizeof Where, "%s%s%s", bNarrow || D.pUsb == 0 ? "" : D.pUsb, bNarrow || D.pUsb == 0 ? "" : "  ",
				  D.pPort != 0 ? D.pPort : "");
			if (Where[0] != '\0' && (bNarrow || D.pKind == 0 || RMTextWidth (D.pKind, Sm) + RMTextWidth (Where, Sm)
						     < x1 - xKind - 2 * Sm.nWidth))
			{
				RMTextRight (S, x1 - C (L, 2, 4), my, Where, Sm, Dim, Paper);
			}
		}
		else if (Ln.pValue != 0)
		{
			char V[96];
			snprintf (V, sizeof V, Ln.bChange ? "< %s >" : "%s", Ln.pValue);
			const uint32_t VInk = Ln.Kind == LineInfo ? Ln.nInk : sel ? Ink : Ln.bChange ? RMLookCyan
					    : Ln.nPlayer >= 0 ? RMLookDim : RMLookText;
			const int vEnd = xName + RMText (S, xName, ty, V, T, VInk, Paper, x1 - xName);
			if (Ln.pNote != 0 && vEnd + 2 * Sm.nWidth <= x1 - C (L, 2, 4) - RMTextWidth (Ln.pNote, Sm))
			{
				RMTextRight (S, x1 - C (L, 2, 4), my, Ln.pNote, Sm, Dim, Paper);
			}
		}
		if (sel)				// the status line: the row in full, what the keys do on it
		{
			if (Ln.pDevice != 0)
			{
				char D[128];
				if (bNarrow)		// composite: the name and the port, the hint beside them
				{
					snprintf (D, sizeof D, "%s%s%s", Ln.pDevice->pName != 0 ? Ln.pDevice->pName : "",
						  Ln.pDevice->pPort != 0 ? ", " : "", Ln.pDevice->pPort != 0 ? Ln.pDevice->pPort : "");
				}
				else
				{
					DeviceText (*Ln.pDevice, D, sizeof D);
				}
				snprintf (Left, sizeof Left, Ln.nPlayer >= 0 ? "PLAYER %s: %s" : "%s%s", Ln.nPlayer >= 0 ? Ln.pLabel : "", D);
			}
			else
			{
				snprintf (Left, sizeof Left, Ln.nPlayer >= 0 ? "PLAYER %s: %s" : "%s: %s", Ln.pLabel != 0 ? Ln.pLabel : "",
					  Ln.pValue != 0 ? Ln.pValue : "");
			}
			pLeft = Left;
			TRMInputRowKind Kinds[RowsMax];
			int Indexes[RowsMax];
			RMInputRows (M, Kinds, Indexes, RowsMax);
			switch (Kinds[pSt->nSel])
			{
			case RMInputRowPlayer:	pRight = Ln.pDevice != 0 ? "< > move, ENTER test" : "no pad here";	break;
			case RMInputRowAssign:	pRight = "ENTER: assign the pads";				break;
			case RMInputRowKeyboard:	pRight = "ENTER: test it";					break;
			case RMInputRowMouse:	pRight = "ENTER: test it";					break;
			case RMInputRowLayout:	pRight = "< > change";						break;
			case RMInputRowApp:	pRight = Ln.bChange ? "< > change" : "";			break;
			}
		}
		y += row;
	}
	RMLookStatusLine (L, pLeft, pRight);
}

// ASSIGN: the players with SET beside each pad done, then "PRESS A ON PLAYER n'S PAD" in the player's colour
static void DrawAssign (const TRMLook &L, int y0, const TRMInputModel &M)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText;
	const int x0 = L.nPad, x1 = S.nWidth - L.nPad, row = L.nRow + C (L, 0, 6);
	const int xName = x0 + RMTextWidth ("ASSIGN", T) + C (L, 3, 16) * 2;
	int y = y0;
	const int w = RMText (S, x0, y + (row - T.nHeight) / 2, "PLAYERS", T, RMLookFolder, RMLookBack);
	RMFill (S, x0 + w + T.nWidth, y + row / 2, x1 - x0 - w - T.nWidth, 1, RMLookEdge);
	y += row;
	static const char *const Numbers[4] = {"1", "2", "3", "4"};
	for (int p = 0; p < 4; p++, y += row)
	{
		const int ty = y + (row - T.nHeight) / 2, x = x0 + C (L, 2, 4), cw = 2 * T.nWidth;
		RMFill (S, x, y + row / 4, cw, row / 2, UiPlayer[p]);
		RMText (S, x + cw + T.nWidth / 2, ty, Numbers[p], T, RMLookText, RMLookBack);
		const TRMInputDevice &D = M.Players[p];
		RMText (S, xName, ty, D.pName != 0 ? D.pName : "no pad", T, D.pName != 0 ? RMLookText : RMLookDim, RMLookBack,
			x1 - xName - 6 * T.nWidth);
		if (p < M.nAssigning) RMTextRight (S, x1 - C (L, 2, 4), ty, "SET", T, RMLookState, RMLookBack);
	}
	y += row;
	const int k = RMLookBig (L);
	char Prompt[40];
	snprintf (Prompt, sizeof Prompt, L.bComposite ? "PLAYER %d: PRESS A" : "PRESS A ON PLAYER %d'S PAD", M.nAssigning + 1);
	RMTextScaled (S, x0, y, Prompt, *L.pTitle, k, UiPlayer[M.nAssigning & 3], RMLookBack);
	y += L.pTitle->nHeight * k + C (L, 4, 16);
	RMText (S, x0, y, "Each pad takes the next player. Esc to finish.", T, RMLookText, RMLookBack, x1 - x0);
	RMLookStatusLine (L, "ASSIGN", "the players saved at the end");
}

// A mouse's TEST: its name and reports, the pointer moving in a box, its three buttons, the wheel's steps
static void DrawMouseTest (const TRMLook &L, int y0, const TRMInputModel &M, int nMouse)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText;
	const int x0 = L.nPad, x1 = S.nWidth - L.nPad;
	const TRMInputMouseTest &Mt = M.Mouse;
	int y = y0 + C (L, 2, 8);
	char Reports[32];
	snprintf (Reports, sizeof Reports, L.bComposite ? "%u rep." : "%u reports", Mt.nReports);
	const int xReports = x1 - RMTextWidth (Reports, T);
	RMText (S, xReports, y, Reports, T, RMLookDim, RMLookBack);
	char Title[24];
	snprintf (Title, sizeof Title, "MOUSE %d", nMouse + 1);
	int x = x0 + RMText (S, x0, y, Title, T, RMLookText, RMLookBack) + 2 * T.nWidth;
	if (nMouse < M.nMice && M.pMice[nMouse].pName != 0)
	{
		RMText (S, x, y, M.pMice[nMouse].pName, T, RMLookText, RMLookBack, xReports - 2 * T.nWidth - x);
	}
	y += T.nHeight + C (L, 4, 16);
	// the buttons and the wheel at the right, the box at the left
	const int yEnd = S.nHeight - L.nFoot - RMLookStatusH (L) - C (L, 2, 8);
	const int bw = C (L, 9, 14) * T.nWidth, bh = T.nHeight + C (L, 4, 16), gap = C (L, 2, 10);
	const int bx = x1 - bw, boxW = bx - gap * 2 - x0, boxH = yEnd - y;
	Box (S, x0, y, boxW, boxH, UiPanel, UiDivider);
	// the pointer: the movement since the test started from the box's centre, a count a pixel at 720p, at its edge past it
	const int cx = x0 + boxW / 2, cy = y + boxH / 2, r = C (L, 3, 8);
	int px = cx + Mt.nX * S.nWidth / 1280, py = cy + Mt.nY * S.nWidth / 1280;
	px = px < x0 + r + 2 ? x0 + r + 2 : px > x0 + boxW - r - 3 ? x0 + boxW - r - 3 : px;
	py = py < y + r + 2 ? y + r + 2 : py > y + boxH - r - 3 ? y + boxH - r - 3 : py;
	RMFill (S, px - r, py, 2 * r + 1, 1, RMLookCyan);
	RMFill (S, px, py - r, 1, 2 * r + 1, RMLookCyan);
	static const char *const Names[3] = {"LEFT", "MIDDLE", "RIGHT"};
	static const unsigned Bits[3] = {1, 4, 2};
	int by = y;
	for (int i = 0; i < 3; i++, by += bh + gap)
	{
		Button (S, T, bx, by, bw, bh, Names[i], (Mt.nButtons & Bits[i]) != 0);
	}
	char Wheel[24];
	snprintf (Wheel, sizeof Wheel, "WHEEL %+d", Mt.nWheel);
	RMText (S, bx, by + gap, Wheel, T, RMLookText, RMLookBack, bw);
	char Move[48];
	snprintf (Move, sizeof Move, "moved %+d, %+d", Mt.nX, Mt.nY);
	RMLookStatusLine (L, Title, Move);
}

// REMAP's dialog: which way, over the TEST; a line chosen by its key or by Up, Down, Enter
static void DrawRemapChoose (const TRMLook &L, const TRMInputState &St)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText;
	static const char *const pTitle = "CHOOSE CONTROLLER REMAPPING METHOD";
	static const char *const Lines[2] = {"Press G for guided sequence", "Press L for choosing controls from a list"};
	static const char *const Keys[] = {"ENTER", "choose", "ESC", "cancel", 0};
	const int b = C (L, 1, 3), th = L.nRow + C (L, 4, 16), m = C (L, 10, 32), row = L.nRow + C (L, 4, 12);
	const int gap = C (L, 16, 40);
	int kw = -gap;
	for (int i = 0; Keys[i] != 0; i += 2) kw += RMTextWidth (Keys[i], T) + T.nWidth + RMTextWidth (Keys[i + 1], T) + gap;
	int w = RMTextWidth (pTitle, T) + C (L, 6, 16) + 3 * th;
	for (const char *p : Lines) w = w > RMTextWidth (p, T) + 4 * m ? w : RMTextWidth (p, T) + 4 * m;
	w = w > S.nWidth * 6 / 10 ? w : S.nWidth * 6 / 10;	// big, filling the screen
	w = w < S.nWidth - 2 * b ? w : S.nWidth - 2 * b;
	const int h = th + C (L, 1, 2) + m + 2 * row + m + T.nHeight + m;
	const int x = (S.nWidth - w) / 2, y = (S.nHeight - h) / 2;
	RMLookBox (L, x, y, w, h, th, pTitle, RMLookCyan);
	int ry = y + th + C (L, 1, 2) + m;
	for (int i = 0; i < 2; i++, ry += row)
	{
		const bool sel = St.nMethod == i;
		const uint32_t Paper = sel ? RMLookCyan : RMLookPanel;
		RMFill (S, x + m, ry, w - 2 * m, row, Paper);
		RMText (S, x + 2 * m, ry + (row - T.nHeight) / 2, Lines[i], T, sel ? RMLookSelText : RMLookText, Paper,
			w - 4 * m);
	}
	ry += m;
	int kx = (S.nWidth - kw) / 2;
	for (int i = 0; Keys[i] != 0; i += 2)
	{
		kx += RMText (S, kx, ry, Keys[i], T, RMLookCyan, RMLookPanel) + T.nWidth;
		kx += RMText (S, kx, ry, Keys[i + 1], T, RMLookText, RMLookPanel) + gap;
	}
}

// REMAP's list: the player and the pad, then two columns of the controls and what each is on the pad (lit
// while pressed, through the new map), SAVE under the right one; the status line says what the keys do
static void DrawRemapList (const TRMLook &L, int y0, const TRMInputModel &M, const TRMInputState &St, int nPlayer)
{
	const TRMSurface &S = L.S;
	const TRMFont &T = *L.pText, &Sm = *L.pSmall;
	const int x0 = L.nPad, x1 = S.nWidth - L.nPad, row = L.nRow + C (L, 0, 6), gap = C (L, 2, 8);
	const TRMInputDevice &D = M.Players[nPlayer];
	int y = y0;
	{					// the player and the pad, as the TEST's line
		int x = x0;
		RMFill (S, x, y + row / 4, 2 * T.nWidth, row / 2, UiPlayer[nPlayer]);
		x += 3 * T.nWidth;
		char Player[16] = "PLAYER 1";
		Player[7] = (char) ('1' + nPlayer);
		const int ty = y + (row - T.nHeight) / 2;
		x += RMText (S, x, ty, Player, T, RMLookText, RMLookBack) + 2 * T.nWidth;
		x += RMText (S, x, ty, D.pName != 0 ? D.pName : "no pad", T, RMLookText, RMLookBack, x1 - x) + 2 * T.nWidth;
		RMText (S, x, y + (row - Sm.nHeight) / 2, "BUTTONS", Sm, RMLookFolder, RMLookBack, x1 - x);
		y += row + gap;
	}
	const int nLeft = RMInCtlSelect;
	const int colW = (x1 - x0 - C (L, 4, 24)) / 2;
	int nLabel = 0;
	for (int c = 0; c < RMInControls; c++)
	{
		const int w = RMTextWidth (RMInputControls[c].pName, T);
		nLabel = w > nLabel ? w : nLabel;
	}
	const int yEnd = S.nHeight - L.nFoot - RMLookStatusH (L);
	for (int r = 0; r <= RMInControls; r++)
	{
		const bool bRight = r >= nLeft;
		const int xc = bRight ? x1 - colW : x0, yr = y + (bRight ? r - nLeft : r) * row + (r == RMInControls ? gap : 0);
		if (yr + row > yEnd) continue;
		const bool sel = St.nRemapSel == r;
		const uint32_t Paper = sel ? RMLookCyan : (bRight ? r - nLeft : r) % 2 ? RMLookBand : RMLookBack;
		const uint32_t Ink = sel ? RMLookSelText : RMLookText;
		RMFill (S, xc - C (L, 1, 6), yr, colW + C (L, 2, 12), row, Paper);
		const int ty = yr + (row - T.nHeight) / 2;
		if (r == RMInControls)		// SAVE: the list's end
		{
			RMText (S, xc + C (L, 1, 4), ty, "SAVE", T, sel ? Ink : UiCyan, Paper);
			continue;
		}
		const bool bLive = (M.nLive >> r) & 1, bWait = M.nWaiting == r;
		RMText (S, xc + C (L, 1, 4), ty, RMInputControls[r].pName, T, bLive && !sel ? RMLookState : Ink, Paper);
		const int xv = xc + C (L, 1, 4) + nLabel + 2 * T.nWidth;
		const char *pV = bWait ? "press it now" : M.pSources[r] != 0 ? M.pSources[r] : "none";
		const uint32_t VInk = sel ? Ink : bWait ? RMLookFolder : bLive ? RMLookState : M.pSources[r] != 0 ? RMLookText
				    : RMLookDim;
		RMText (S, xv, ty, pV, T, VInk, Paper, xc + colW - xv);
		if (bLive)			// pressed now: a mark at the row's end
		{
			const int m = T.nHeight / 2;
			RMFill (S, xc + colW - m - C (L, 1, 4), yr + (row - m) / 2, m, m, sel ? Ink : RMLookState);
		}
	}
	char Left[128];
	char Dev[96];
	DeviceText (D, Dev, sizeof Dev);
	if (L.bComposite) snprintf (Left, sizeof Left, "PLAYER %d: %s", nPlayer + 1, D.pName != 0 ? D.pName : "no pad");
	else snprintf (Left, sizeof Left, "PLAYER %d: %s", nPlayer + 1, Dev);
	if (St.bAskDiscard) RMLookStatusLine (L, Left, "ESC again: discard the changes", RMLookFolder);
	else if (M.nWaiting >= 0) RMLookStatusLine (L, Left, "press the pad's control for it", RMLookFolder);
	else if (St.nRemapSel == RMInControls) RMLookStatusLine (L, Left, "ENTER: save for this pad");
	else RMLookStatusLine (L, Left, "ENTER change, DEL none");
}

void RMInputDraw (const TRMLook &L, int y, const TRMInputModel &M, TRMInputState *pSt)
{
	pSt->nDraws++;
	TRMInputRowKind Kinds[RowsMax];
	int Indexes[RowsMax];
	const int n = RMInputRows (M, Kinds, Indexes, RowsMax);
	if (pSt->nSel < 0 || pSt->nSel >= n) pSt->nSel = 0;
	const int nIndex = Indexes[pSt->nSel];
	const TInLayout I = InLayout (L, y);
	const TRMFont &F = *L.pText;
	switch (pSt->View)
	{
	case RMInputAssign:	DrawAssign (L, y, M);					break;
	case RMInputPadTest:	DrawTest (L, F, F, I, M, nIndex, M.Pad, false, *pSt);	break;
	case RMInputRemapChoose:	DrawTest (L, F, F, I, M, nIndex, M.Pad, false, *pSt); DrawRemapChoose (L, *pSt);	break;
	case RMInputRemap:	DrawTest (L, F, F, I, M, nIndex, AskedPad (M.nAsk), true, *pSt);	break;
	case RMInputRemapList:	DrawRemapList (L, y, M, *pSt, nIndex);			break;
	case RMInputKeyTest:	DrawKeyTest (L.S, F, F, I, M, nIndex);			break;
	case RMInputMouseTest:	DrawMouseTest (L, y, M, nIndex);			break;
	default:		DrawMain (L, y, M, pSt);				break;
	}
}

const char *const *RMInputFooter (const TRMInputModel &M, const TRMInputState &St, bool bLaunched)
{
	static const char *const Main[] = {"ENTER", "test", "< >", "change", "CTRL < >", "section", "ESC", "launcher", 0};
	static const char *const MainAlone[] = {"ENTER", "test", "< >", "change", "CTRL < >", "section", 0};
	static const char *const Assign[] = {"A", "on the pad asked for", "ESC", "end", 0};
	static const char *const PadTest[] = {"ESC", "back", "R", "remap", "SELECT + START HELD", "back", 0};
	static const char *const PadTestCustom[] = {"ESC", "back", "R", "remap", "D", "defaults", "SELECT + START HELD", "back", 0};
	static const char *const RemapChoose[] = {"G", "guided", "L", "list", "ESC", "cancel", 0};
	static const char *const Remap[] = {"SPACE", "skip", "BKSP", "back", "ESC", "cancel", 0};
	static const char *const RemapList[] = {"ENTER", "change", "DEL", "none", "ESC", "cancel", 0};
	static const char *const RemapWait[] = {"ESC", "as it was", 0};
	static const char *KeyTest[] = {"ESC HELD 2 S", "back", 0};
	KeyTest[0] = M.pHeld != 0 ? M.pHeld : "ESC HELD 2 S";
	static const char *const MouseTest[] = {"ESC", "back", 0};
	switch (St.View)
	{
	case RMInputAssign:	return Assign;
	case RMInputPadTest:	return M.bCustom ? PadTestCustom : PadTest;
	case RMInputRemapChoose:	return RemapChoose;
	case RMInputRemap:	return Remap;
	case RMInputRemapList:	return M.nWaiting >= 0 ? RemapWait : RemapList;
	case RMInputKeyTest:	return KeyTest;
	case RMInputMouseTest:	return MouseTest;
	default:		return bLaunched ? Main : MainAlone;
	}
}
