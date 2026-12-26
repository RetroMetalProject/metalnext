// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// File Commander's keys by name: see fmkeys.h.
#include "fmkeys.h"

#include <string.h>
#include <strings.h>

static const struct { const char *pName; int nUsage; } s_Keys[] =
{
	{"enter", 0x28}, {"esc", 0x29}, {"bksp", 0x2A}, {"tab", 0x2B}, {"space", 0x2C},
	{"f1", 0x3A}, {"f2", 0x3B}, {"f3", 0x3C}, {"f4", 0x3D}, {"f5", 0x3E}, {"f6", 0x3F},
	{"f7", 0x40}, {"f8", 0x41}, {"f9", 0x42}, {"f10", 0x43}, {"f11", 0x44}, {"f12", 0x45},
	{"ins", 0x49}, {"home", 0x4A}, {"pgup", 0x4B}, {"del", 0x4C}, {"end", 0x4D}, {"pgdn", 0x4E},
	{"right", 0x4F}, {"left", 0x50}, {"down", 0x51}, {"up", 0x52},
	{"kp*", 0x55}, {"kp-", 0x56}, {"kp+", 0x57}, {"kpenter", 0x58},
};

static const struct { const char *pName; int nPad; } s_Pads[] =
{
	{"up", PAD_UP}, {"down", PAD_DOWN}, {"left", PAD_LEFT}, {"right", PAD_RIGHT}, {"a", PAD_OK},
	{"b", PAD_BACK}, {"y", PAD_SCAN}, {"l1", PAD_PAGE_L}, {"r1", PAD_PAGE_R}, {"select", PAD_VIDEO},
	{"x", PAD_SORT}, {"home", PAD_HOME},
};

// A US keyboard's characters: the usage and whether Shift makes it
int FMKeyFromChar (char c, ui_input_t *pInput)
{
	static const char Lo[] = "-=[]\\#;'`,./", Hi[] = "_+{}|~:\"~<>?";
	int nUsage = -1;
	bool bShift = false;
	if (c >= 'a' && c <= 'z') nUsage = 0x04 + (c - 'a');
	else if (c >= 'A' && c <= 'Z') nUsage = 0x04 + (c - 'A'), bShift = true;
	else if (c >= '1' && c <= '9') nUsage = 0x1E + (c - '1');
	else if (c == '0') nUsage = 0x27;
	else if (c == ' ') nUsage = 0x2C;
	else
	{
		static const char Shifted[] = ")!@#$%^&*(";
		const char *p = strchr (Shifted, c);
		if (c != '\0' && p != 0)
		{
			nUsage = p == Shifted ? 0x27 : 0x1E + (int) (p - Shifted) - 1;
			bShift = true;
		}
		else if (c != '\0' && (p = strchr (Lo, c)) != 0 && c != '#')
		{
			nUsage = 0x2D + (int) (p - Lo);
		}
		else if (c != '\0' && (p = strchr (Hi, c)) != 0 && c != '~')
		{
			nUsage = 0x2D + (int) (p - Hi);
			bShift = true;
		}
	}
	if (nUsage < 0)
	{
		return 0;
	}
	*pInput = {UI_IN_KEY, nUsage, (uint8_t) (bShift ? 0x02 : 0), -1};
	return 1;
}

bool FMKeyFromName (const char *pName, ui_input_t *pInput)
{
	if (strncmp (pName, "pad:", 4) == 0)
	{
		for (const auto &P : s_Pads)
		{
			if (strcmp (pName + 4, P.pName) == 0)
			{
				*pInput = {UI_IN_KEY, 0, 0, P.nPad};
				return true;
			}
		}
		return false;
	}
	uint8_t nMods = 0;
	for (;;)
	{
		if (strncmp (pName, "ctrl+", 5) == 0) nMods |= 0x01, pName += 5;
		else if (strncmp (pName, "shift+", 6) == 0) nMods |= 0x02, pName += 6;
		else if (strncmp (pName, "alt+", 4) == 0) nMods |= 0x04, pName += 4;
		else break;
	}
	for (const auto &K : s_Keys)
	{
		if (strcasecmp (pName, K.pName) == 0)
		{
			*pInput = {UI_IN_KEY, K.nUsage, nMods, -1};
			return true;
		}
	}
	if (pName[0] != '\0' && pName[1] == '\0' && FMKeyFromChar (pName[0], pInput))
	{
		pInput->mods |= nMods;
		return true;
	}
	return false;
}

// ---- The keyboard's layout (fm_platform.h's fmp_key_chars): US, as the ESP32 version's fm.c hid_char(), or
// Spain's (the PC's XKB symbols/es over latin(type4)): AltGr is the right Alt; the dead keys ´ ` ^ ¨ and
// AltGr's ~ and ¸ compose with the next letter

enum { DEAD_GRAVE = 0x110000, DEAD_ACUTE, DEAD_CIRCUMFLEX, DEAD_DIAERESIS, DEAD_TILDE, DEAD_CEDILLA };

static int s_nLayout;				// 0 US, 1 Spanish
static int s_nDead;				// a dead key pending, 0 none

extern "C" int fmp_keyboard (void)		{ return s_nLayout; }
extern "C" void fmp_set_keyboard (int nLayout)	{ s_nLayout = nLayout == 1 ? 1 : 0; s_nDead = 0; }

// What both layouts share: the controls, space, the keypad
static int Common (int k)
{
	switch (k)
	{
	case 0x28: case 0x58: return '\r';
	case 0x29: return 27;
	case 0x2A: return 8;
	case 0x2B: return '\t';
	case 0x2C: return ' ';
	case 0x4C: return 127;
	case 0x54: return '/';
	case 0x55: return '*';
	case 0x56: return '-';
	case 0x57: return '+';
	case 0x63: return '.';
	}
	return k >= 0x59 && k <= 0x62 ? '0' + (k - 0x58) % 10 : -1;
}

static int US (int k, bool bShift)
{
	static const char Lo[] = "-=[]\\#;'`,./", Hi[] = "_+{}|~:\"~<>?";
	if (k >= 0x04 && k <= 0x1D) return (bShift ? 'A' : 'a') + k - 0x04;
	if (k >= 0x1E && k <= 0x27) return bShift ? ")!@#$%^&*("[(k - 0x1D) % 10] : '0' + (k - 0x1D) % 10;
	if (k >= 0x2D && k <= 0x38) return (bShift ? Hi : Lo)[k - 0x2D];
	return Common (k);
}

// Spain's: a key's four levels (base, Shift, AltGr, Shift+AltGr); 0 nothing
static int ES (int k, bool bShift, bool bAltGr)
{
	static const struct { uint8_t k; int l[4]; } Keys[] =
	{
		{0x35, {0xBA, 0xAA, '\\', '\\'}},	{0x1E, {'1', '!', '|', 0xA1}},	{0x1F, {'2', '"', '@', 0}},
		{0x20, {'3', 0xB7, '#', 0xA3}},		{0x21, {'4', '$', '~', '$'}},	{0x22, {'5', '%', 0xBD, 0}},
		{0x23, {'6', '&', 0xAC, 0}},		{0x24, {'7', '/', '{', 0}},	{0x25, {'8', '(', '[', 0}},
		{0x26, {'9', ')', ']', 0xB1}},		{0x27, {'0', '=', '}', 0xB0}},	{0x2D, {'\'', '?', '\\', 0xBF}},
		{0x2E, {0xA1, 0xBF, DEAD_CEDILLA, 0}},	{0x2F, {DEAD_GRAVE, DEAD_CIRCUMFLEX, '[', 0}},
		{0x30, {'+', '*', ']', 0}},		{0x33, {0xF1, 0xD1, DEAD_TILDE, 0}},
		{0x34, {DEAD_ACUTE, DEAD_DIAERESIS, '{', 0}},	{0x31, {0xE7, 0xC7, '}', 0}},	{0x32, {0xE7, 0xC7, '}', 0}},
		{0x36, {',', ';', 0, 0}},		{0x37, {'.', ':', 0xB7, 0}},	{0x38, {'-', '_', 0, 0}},
		{0x64, {'<', '>', '|', 0}},
	};
	const int nLevel = (bShift ? 1 : 0) + (bAltGr ? 2 : 0);
	if (k >= 0x04 && k <= 0x1D)
	{
		if (bAltGr) return k == 0x08 ? 0x20AC : 0;	// AltGr e: the euro sign
		return (bShift ? 'A' : 'a') + k - 0x04;
	}
	for (const auto &K : Keys)
	{
		if (K.k == k)
		{
			return K.l[nLevel];
		}
	}
	return Common (k);
}

// A dead key with a letter (Latin-1), or 0 if they don't combine
static int Compose (int nDead, int c)
{
	static const char Base[] = "aeiouyAEIOUYnNcC";
	static const unsigned char Table[6][16] =
	{
		//  a     e     i     o     u     y     A     E     I     O     U     Y     n     N     c     C
		{0xE0, 0xE8, 0xEC, 0xF2, 0xF9, 0,    0xC0, 0xC8, 0xCC, 0xD2, 0xD9, 0,    0,    0,    0,    0},	// `
		{0xE1, 0xE9, 0xED, 0xF3, 0xFA, 0xFD, 0xC1, 0xC9, 0xCD, 0xD3, 0xDA, 0xDD, 0,    0,    0,    0},	// ´
		{0xE2, 0xEA, 0xEE, 0xF4, 0xFB, 0,    0xC2, 0xCA, 0xCE, 0xD4, 0xDB, 0,    0,    0,    0,    0},	// ^
		{0xE4, 0xEB, 0xEF, 0xF6, 0xFC, 0xFF, 0xC4, 0xCB, 0xCF, 0xD6, 0xDC, 0,    0,    0,    0,    0},	// ¨
		{0xE3, 0,    0,    0xF5, 0,    0,    0xC3, 0,    0,    0xD5, 0,    0,    0xF1, 0xD1, 0,    0},	// ~
		{0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0xE7, 0xC7},	// ¸
	};
	const char *p = c > 0 && c < 0x80 ? strchr (Base, c) : 0;
	return p != 0 ? Table[nDead - DEAD_GRAVE][p - Base] : 0;
}

static int Spacing (int nDead)			// the accent on its own
{
	static const int Accent[6] = {'`', 0xB4, '^', 0xA8, '~', 0xB8};
	return Accent[nDead - DEAD_GRAVE];
}

extern "C" int fmp_key_chars (int nKey, uint8_t nMods, int *pOut)
{
	const bool bShift = (nMods & 0x22) != 0, bAltGr = (nMods & 0x40) != 0;
	int c = s_nLayout == 1 ? ES (nKey, bShift, bAltGr) : US (nKey, bShift);
	if (c == 0)
	{
		c = -1;
	}
	if (c >= DEAD_GRAVE)
	{
		if (s_nDead != 0)			// two dead keys: the first's accent, the second waits
		{
			pOut[0] = Spacing (s_nDead);
			s_nDead = c;
			return 1;
		}
		s_nDead = c;
		return 0;
	}
	if (s_nDead == 0)
	{
		if (c < 0) return 0;
		pOut[0] = c;
		return 1;
	}
	const int nDead = s_nDead;
	if (c < 0)
	{
		const bool bModifier = nKey >= 0xE0 && nKey <= 0xE7;
		if (!bModifier) s_nDead = 0;		// a key that types nothing drops it
		return 0;
	}
	s_nDead = 0;
	if (c == ' ')
	{
		pOut[0] = Spacing (nDead);
		return 1;
	}
	const int nComposed = Compose (nDead, c);
	if (nComposed != 0)
	{
		pOut[0] = nComposed;
		return 1;
	}
	pOut[0] = Spacing (nDead);			// they don't combine: the accent, then the letter
	pOut[1] = c;
	return 2;
}
