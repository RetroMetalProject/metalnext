// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmpadmap: a pad's map. See rmpadmap.h.
#include "rmpadmap.h"

// No stdio or string.h: rminput is in plain Circle kernels too (the test pattern's)
static bool Eq (const char *a, const char *b)
{
	while (*a != '\0' && *a == *b) a++, b++;
	return *a == *b;
}

// Text written into a buffer, cut at its end, always ended
struct TOut
{
	char	*p;
	size_t	n, i;
	TOut (char *pText, size_t nSize) : p (pText), n (nSize), i (0)	{ if (n > 0) p[0] = '\0'; }
	TOut &S (const char *s)	{ while (*s != '\0' && i + 1 < n) p[i++] = *s++; if (n > 0) p[i] = '\0'; return *this; }
	TOut &D (int v)
	{
		char d[12];
		int k = 0;
		bool bNeg = v < 0;
		unsigned u = bNeg ? (unsigned) -v : (unsigned) v;
		do { d[k++] = (char) ('0' + u % 10); u /= 10; } while (u != 0);
		if (bNeg) d[k++] = '-';
		char r[13];
		int j = 0;
		while (k > 0) r[j++] = d[--k];
		r[j] = '\0';
		return S (r);
	}
	TOut &X4 (unsigned v)		// four hex digits
	{
		char h[5];
		for (int k = 3; k >= 0; k--, v >>= 4) h[k] = "0123456789abcdef"[v & 15];
		h[4] = '\0';
		return S (h);
	}
};

const uint32_t RMPadControlBits[RMInControls] = {
	RMPadBitUp, RMPadBitDown, RMPadBitLeft, RMPadBitRight, RMPadBitA, RMPadBitB, RMPadBitX, RMPadBitY, RMPadBitLB,
	RMPadBitRB, RMPadBitLT, RMPadBitRT, RMPadBitSelect, RMPadBitStart, RMPadBitGuide, RMPadBitL3, RMPadBitR3, 0, 0, 0, 0};

// The file's names of the controls, in their order
static const char *const Names[RMInControls] = {
	"up", "down", "left", "right", "a", "b", "x", "y", "lb", "rb", "lt", "rt", "select", "start", "home", "l3", "r3",
	"lx", "ly", "rx", "ry"};

static int BitIndex (uint32_t nBit)
{
	for (int i = 0; i < 32; i++) if (nBit == 1u << i) return i;
	return -1;
}

void RMPadMapIdentity (TRMPadMap *pMap)
{
	for (int c = 0; c < RMInControls; c++)
	{
		pMap->Src[c] = RMPadIsStickAxis (c) ? TRMPadSource {RMSrcAxis, (uint8_t) (c - RMInCtlLX)}
						    : TRMPadSource {RMSrcButton, (uint8_t) BitIndex (RMPadControlBits[c])};
	}
}

void RMPadMapDefault (TRMPadMap *pMap)
{
	static const int Buttons[][2] = {		// control, raw button (from 1)
		{RMInCtlA, 1}, {RMInCtlB, 2}, {RMInCtlX, 3}, {RMInCtlY, 4}, {RMInCtlLB, 5}, {RMInCtlRB, 6}, {RMInCtlLT, 7},
		{RMInCtlRT, 8}, {RMInCtlSelect, 9}, {RMInCtlStart, 10}, {RMInCtlL3, 11}, {RMInCtlR3, 12}};
	*pMap = TRMPadMap {};				// RMSrcNone: HOME has no default
	for (const auto &B : Buttons) pMap->Src[B[0]] = {RMSrcButton, (uint8_t) (B[1] - 1)};
	pMap->Src[RMInCtlUp] = {RMSrcHatUp, 0};
	pMap->Src[RMInCtlDown] = {RMSrcHatDown, 0};
	pMap->Src[RMInCtlLeft] = {RMSrcHatLeft, 0};
	pMap->Src[RMInCtlRight] = {RMSrcHatRight, 0};
	for (int a = 0; a < 4; a++) pMap->Src[RMInCtlLX + a] = {RMSrcAxis, (uint8_t) a};
}

bool RMPadMapBuiltIn (uint16_t nVendor, uint16_t nProduct, TRMPadMap *pMap)
{
	// The pads users sent, their files' text
	static const struct { uint16_t nVendor, nProduct; const char *pText; } Maps[] =
	{
		// ShanWan "Android Gamepad", a PS2 pad to USB adapter: Android's button numbers (3 and 6 unused)
		{0x2563, 0x0526, "a button 1\nb button 2\nx button 4\ny button 5\nlb button 7\nrb button 8\nlt button 9\nrt button 10\n"
				 "select button 11\nstart button 12\nhome button 13\nl3 button 14\nr3 button 15\n"},
	};
	for (const auto &P : Maps)
	{
		if (P.pText != 0 && P.nVendor == nVendor && P.nProduct == nProduct)
		{
			RMPadMapDefault (pMap);
			return RMPadMapParse (P.pText, pMap);
		}
	}
	return false;
}

int RMPadAxis (const TRMPadRaw &R, int nAxis)
{
	if (nAxis < 0 || nAxis >= R.nAxes || nAxis >= RMPAD_MAX_AXES) return 0;
	const int nMin = R.Axes[nAxis].nMin, nMax = R.Axes[nAxis].nMax;
	if (nMax <= nMin) return 0;
	int v = (int) ((long long) (R.Axes[nAxis].nValue - nMin) * 255 / (nMax - nMin)) - 128;
	return v < -128 ? -128 : v > 127 ? 127 : v;
}

static const int Half = 64;		// of 128: an axis "past half way"

static bool SourceOn (const TRMPadSource &S, const TRMPadRaw &R)
{
	const int i = S.nIndex;
	switch (S.nKind)
	{
	case RMSrcButton:	return i < 32 && ((R.nButtons >> i) & 1) != 0;
	case RMSrcHatUp:
	case RMSrcHatRight:
	case RMSrcHatDown:
	case RMSrcHatLeft:
	{
		if (i >= R.nHats || i >= RMPAD_MAX_HATS) return false;
		const int v = R.Hats[i];
		if (v < 0 || v > 7) return false;
		switch (S.nKind)
		{
		case RMSrcHatUp:	return v == 7 || v == 0 || v == 1;
		case RMSrcHatRight:	return v >= 1 && v <= 3;
		case RMSrcHatDown:	return v >= 3 && v <= 5;
		default:		return v >= 5 && v <= 7;
		}
	}
	case RMSrcAxisPlus:	return RMPadAxis (R, i) > Half;
	case RMSrcAxisMinus:	return RMPadAxis (R, i) < -Half;
	case RMSrcAxis:
	case RMSrcAxisInverted:
	{
		const int v = RMPadAxis (R, i);
		return v > Half || v < -Half;
	}
	default:		return false;
	}
}

static int StickValue (const TRMPadSource &S, const TRMPadRaw &R)
{
	if (S.nKind == RMSrcAxis) return RMPadAxis (R, S.nIndex);
	if (S.nKind == RMSrcAxisInverted)
	{
		const int v = -RMPadAxis (R, S.nIndex);
		return v > 127 ? 127 : v;
	}
	return 0;
}

void RMPadMapApply (const TRMPadMap &M, const TRMPadRaw &R, TRMPadOut *pOut)
{
	uint32_t b = 0;
	for (int c = 0; c < RMInCtlLX; c++) if (SourceOn (M.Src[c], R)) b |= RMPadControlBits[c];
	pOut->nButtons = b;
	pOut->nLX = StickValue (M.Src[RMInCtlLX], R);
	pOut->nLY = StickValue (M.Src[RMInCtlLY], R);
	pOut->nRX = StickValue (M.Src[RMInCtlRX], R);
	pOut->nRY = StickValue (M.Src[RMInCtlRY], R);
}

bool RMPadControlOn (const TRMPadMap &M, const TRMPadRaw &R, int nControl)
{
	return nControl >= 0 && nControl < RMInControls && SourceOn (M.Src[nControl], R);
}

static const int Moved = 96;		// of 255: an axis moved, for REMAP (three quarters of half its range)
static const int Still = 48;		// within this of rest, at rest

TRMPadSource RMPadDetect (const TRMPadRaw &Rest, const TRMPadRaw &Now, int nControl)
{
	const bool bStick = RMPadIsStickAxis (nControl);
	if (!bStick)
	{
		const uint32_t nNew = Now.nButtons & ~Rest.nButtons;
		for (int i = 0; i < 32; i++) if ((nNew >> i) & 1) return {RMSrcButton, (uint8_t) i};
		for (int h = 0; h < Now.nHats && h < RMPAD_MAX_HATS; h++)
		{
			const int v = Now.Hats[h];
			if (v == Rest.Hats[h] || v < 0 || v > 7 || (v & 1) != 0) continue;	// the four directions, not diagonals
			static const uint8_t Kinds[4] = {RMSrcHatUp, RMSrcHatRight, RMSrcHatDown, RMSrcHatLeft};
			return {Kinds[v / 2], (uint8_t) h};
		}
	}
	int nBest = -1, nBestD = 0;
	for (int a = 0; a < Now.nAxes && a < RMPAD_MAX_AXES; a++)
	{
		const int d = RMPadAxis (Now, a) - RMPadAxis (Rest, a);
		if ((d > 0 ? d : -d) > (nBestD > 0 ? nBestD : -nBestD)) { nBest = a; nBestD = d; }
	}
	if (nBest < 0 || (nBestD > 0 ? nBestD : -nBestD) <= Moved) return {RMSrcNone, 0};
	if (bStick) return {(uint8_t) (nBestD > 0 ? RMSrcAxis : RMSrcAxisInverted), (uint8_t) nBest};
	return {(uint8_t) (nBestD > 0 ? RMSrcAxisPlus : RMSrcAxisMinus), (uint8_t) nBest};
}

bool RMPadAtRest (const TRMPadRaw &Rest, const TRMPadRaw &Now)
{
	if ((Now.nButtons & ~Rest.nButtons) != 0) return false;
	for (int h = 0; h < Now.nHats && h < RMPAD_MAX_HATS; h++)
	{
		const int v = Now.Hats[h];
		if (v >= 0 && v <= 7 && v != Rest.Hats[h]) return false;
	}
	for (int a = 0; a < Now.nAxes && a < RMPAD_MAX_AXES; a++)
	{
		const int d = RMPadAxis (Now, a) - RMPadAxis (Rest, a);
		if (d > Still || d < -Still) return false;
	}
	return true;
}

bool RMPadSame (const TRMPadSource &a, const TRMPadSource &b)
{
	return a.nKind == b.nKind && (a.nKind == RMSrcNone || a.nIndex == b.nIndex);
}

void RMPadSourceText (const TRMPadSource &S, bool bKnown, char *pText, size_t nSize)
{
	static const char *const Hat[4] = {"up", "right", "down", "left"};
	const int n = S.nIndex + 1;
	TOut O (pText, nSize);
	switch (S.nKind)
	{
	case RMSrcButton:
		if (bKnown)			// a pad Circle knows: its button's name
		{
			static const char *const Labels[RMInCtlLX] = {"UP", "DOWN", "LEFT", "RIGHT", "A", "B", "X", "Y", "LB", "RB",
								      "LT", "RT", "SELECT", "START", "HOME", "L3", "R3"};
			for (int c = 0; c < RMInCtlLX; c++)
			{
				if (RMPadControlBits[c] == 1u << S.nIndex) { O.S (Labels[c]); return; }
			}
		}
		O.S ("button ").D (n);
		return;
	case RMSrcHatUp:
	case RMSrcHatRight:
	case RMSrcHatDown:
	case RMSrcHatLeft:	O.S ("hat ").D (n).S (" ").S (Hat[S.nKind - RMSrcHatUp]);	return;
	case RMSrcAxisPlus:	O.S ("axis ").D (n).S (" +");				return;
	case RMSrcAxisMinus:	O.S ("axis ").D (n).S (" -");				return;
	case RMSrcAxis:		O.S ("axis ").D (n);					return;
	case RMSrcAxisInverted:	O.S ("axis ").D (n).S (" inverted");			return;
	default:		O.S ("none");						return;
	}
}

size_t RMPadMapText (const TRMPadMap &M, uint16_t nVendor, uint16_t nProduct, const char *pName, char *pText,
		     size_t nSize)
{
	TOut O (pText, nSize);
	O.S ("# RetroMetal pad map: ").X4 (nVendor).S (":").X4 (nProduct).S (" ").S (pName != 0 ? pName : "").S ("\n");
	for (int c = 0; c < RMInControls; c++)
	{
		char Src[32];
		RMPadSourceText (M.Src[c], false, Src, sizeof Src);
		O.S (Names[c]).S (" ").S (Src).S ("\n");
	}
	return O.i;
}

// One word from *pp (spaces skipped), into w; false at the line's end
static bool Word (const char **pp, char *w, size_t n)
{
	const char *p = *pp;
	while (*p == ' ' || *p == '\t') p++;
	size_t i = 0;
	while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
	{
		if (i + 1 < n) w[i++] = *p;
		p++;
	}
	w[i] = '\0';
	*pp = p;
	return i > 0;
}

static bool Number (const char *w, int nMax, int *pN)
{
	int v = 0;
	if (*w == '\0') return false;
	for (; *w != '\0'; w++)
	{
		if (*w < '0' || *w > '9') return false;
		v = v * 10 + (*w - '0');
		if (v > nMax) return false;
	}
	*pN = v;
	return v >= 1;
}

bool RMPadMapParse (const char *pText, TRMPadMap *pMap)
{
	bool bAny = false;
	for (const char *pLine = pText; pLine != 0 && *pLine != '\0'; )
	{
		char Line[96];
		size_t n = 0;
		while (pLine[n] != '\0' && pLine[n] != '\n') n++;
		const char *pNext = pLine[n] == '\n' ? pLine + n + 1 : 0;
		n = n < sizeof Line - 1 ? n : sizeof Line - 1;
		for (size_t i = 0; i < n; i++) Line[i] = pLine[i];
		Line[n] = '\0';
		pLine = pNext;

		const char *p = Line;
		char Name[16], Kind[16], A[16], B[16];
		if (!Word (&p, Name, sizeof Name) || Name[0] == '#') continue;
		int c = -1;
		for (int i = 0; i < RMInControls; i++) if (Eq (Name, Names[i])) c = i;
		if (c < 0 || !Word (&p, Kind, sizeof Kind)) continue;
		const bool bA = Word (&p, A, sizeof A), bB = Word (&p, B, sizeof B);
		int k = 0;
		TRMPadSource S = {RMSrcNone, 0};
		if (Eq (Kind, "none")) {}
		else if (Eq (Kind, "button") && bA && Number (A, 32, &k)) S = {RMSrcButton, (uint8_t) (k - 1)};
		else if (Eq (Kind, "hat") && bA && bB && Number (A, RMPAD_MAX_HATS, &k))
		{
			static const char *const Dirs[4] = {"up", "right", "down", "left"};
			int d = -1;
			for (int i = 0; i < 4; i++) if (Eq (B, Dirs[i])) d = i;
			if (d < 0) continue;
			S = {(uint8_t) (RMSrcHatUp + d), (uint8_t) (k - 1)};
		}
		else if (Eq (Kind, "axis") && bA && Number (A, RMPAD_MAX_AXES, &k))
		{
			if (!bB) S = {RMSrcAxis, (uint8_t) (k - 1)};
			else if (Eq (B, "+")) S = {RMSrcAxisPlus, (uint8_t) (k - 1)};
			else if (Eq (B, "-")) S = {RMSrcAxisMinus, (uint8_t) (k - 1)};
			else if (Eq (B, "inverted")) S = {RMSrcAxisInverted, (uint8_t) (k - 1)};
			else continue;
		}
		else continue;
		// a stick's axis takes an axis only; a button any but a whole axis
		const bool bAxisKind = S.nKind == RMSrcAxis || S.nKind == RMSrcAxisInverted;
		if (S.nKind != RMSrcNone && RMPadIsStickAxis (c) != bAxisKind) continue;
		pMap->Src[c] = S;
		bAny = true;
	}
	return bAny;
}

void RMPadFileName (uint16_t nVendor, uint16_t nProduct, char *pName, size_t nSize)
{
	TOut (pName, nSize).S ("SD:/PADS/").X4 (nVendor).S ("-").X4 (nProduct).S (".txt");
}
