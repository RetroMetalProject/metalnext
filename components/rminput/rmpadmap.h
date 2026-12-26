// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmpadmap: a pad's map, portable (the PC's drafts test it): which of what the pad sends (a raw button, a
// hat's direction, an axis's direction, an axis) is each control of our standard pad (INPUT's TEST: the d-pad, A B X Y,
// LB RB LT RT, SELECT START HOME, L3 R3, two sticks). rminput applies it to every pad before the menus, the games, the
// exit gesture and the TEST read it; REMAP (rminputui) makes one and saves it as PADS/vvvv-pppp.txt in the card's root.
//
// The output is in Circle's TGamePadButton bits (RMPadBit..., checked against Circle's in rminput.cpp) and sticks of
// -128..127. A pad Circle knows starts from the identity (its bits as they are, axes 0-3 the sticks); one it doesn't
// (no GamePadPropertyIsKnown: raw HID buttons, button 1 as bit 0) from the default: buttons 1-4 A B X Y, 5-8 LB RB LT
// RT, 9 SELECT, 10 START, the first hat the d-pad, axes 0 and 1 the left stick, 2 and 3 the right one.
#ifndef RM_RMPADMAP_H
#define RM_RMPADMAP_H

#include <stdint.h>
#include <stddef.h>

// The controls, in REMAP's guided order: the d-pad, the face buttons, the shoulders, the middle three, the sticks'
// clicks, then each stick's axes (asked as "push it right", "push it down")
enum
{
	RMInCtlUp, RMInCtlDown, RMInCtlLeft, RMInCtlRight, RMInCtlA, RMInCtlB, RMInCtlX, RMInCtlY, RMInCtlLB, RMInCtlRB,
	RMInCtlLT, RMInCtlRT, RMInCtlSelect, RMInCtlStart, RMInCtlHome, RMInCtlL3, RMInCtlR3, RMInCtlLX, RMInCtlLY,
	RMInCtlRX, RMInCtlRY, RMInControls
};
inline bool RMPadIsStickAxis (int nControl)	{ return nControl >= RMInCtlLX; }

// Circle's TGamePadButton bits (usbgamepad.h), the controls' outputs
enum
{
	RMPadBitGuide = 1u << 0, RMPadBitLT = 1u << 3, RMPadBitRT = 1u << 4, RMPadBitLB = 1u << 5, RMPadBitRB = 1u << 6,
	RMPadBitY = 1u << 7, RMPadBitB = 1u << 8, RMPadBitA = 1u << 9, RMPadBitX = 1u << 10, RMPadBitSelect = 1u << 11,
	RMPadBitL3 = 1u << 12, RMPadBitR3 = 1u << 13, RMPadBitStart = 1u << 14, RMPadBitUp = 1u << 15,
	RMPadBitRight = 1u << 16, RMPadBitDown = 1u << 17, RMPadBitLeft = 1u << 18
};
extern const uint32_t RMPadControlBits[RMInControls];	// a button control's bit; 0 for the sticks' axes

// A source: what the pad sends for a control
enum TRMPadSourceKind : uint8_t
{
	RMSrcNone,
	RMSrcButton,		// nIndex: the bit (0-31; a raw HID button n is bit n-1)
	RMSrcHatUp, RMSrcHatRight, RMSrcHatDown, RMSrcHatLeft,	// nIndex: the hat
	RMSrcAxisPlus, RMSrcAxisMinus,	// nIndex: the axis, past half way that way (a button, a d-pad direction)
	RMSrcAxis, RMSrcAxisInverted	// nIndex: the axis as a stick's axis, as it is or inverted
};
struct TRMPadSource
{
	uint8_t		nKind;
	uint8_t		nIndex;
};
struct TRMPadMap
{
	TRMPadSource	Src[RMInControls];
};

#define RMPAD_MAX_AXES	16
#define RMPAD_MAX_HATS	6

// What the pad sent (Circle's TGamePadState, copied)
struct TRMPadRaw
{
	uint32_t	nButtons;
	int		nHats;
	int		Hats[RMPAD_MAX_HATS];	// 0 up, clockwise to 7; anything else centred
	int		nAxes;
	struct { int nValue, nMin, nMax; } Axes[RMPAD_MAX_AXES];
};

// The map applied: Circle's bits, the sticks (-128..127), the triggers' digital state as 0 or 255
struct TRMPadOut
{
	uint32_t	nButtons;
	int		nLX, nLY, nRX, nRY;
};

void RMPadMapIdentity (TRMPadMap *pMap);	// a pad Circle knows
void RMPadMapDefault (TRMPadMap *pMap);		// one it doesn't
// A pad's built-in map by its IDs (the pads users sent); false if none
bool RMPadMapBuiltIn (uint16_t nVendor, uint16_t nProduct, TRMPadMap *pMap);

int RMPadAxis (const TRMPadRaw &R, int nAxis);	// -128..127 (0 if the pad has no such axis)
void RMPadMapApply (const TRMPadMap &M, const TRMPadRaw &R, TRMPadOut *pOut);
// Whether control nControl is pressed (a stick's axis: pushed past half way) through the map
bool RMPadControlOn (const TRMPadMap &M, const TRMPadRaw &R, int nControl);

// REMAP: what changed from the pad at rest, for control nControl (a stick's axis wants an axis, pushed right or down);
// RMSrcNone if nothing has. Buttons first, then hats, then axes (moved past three quarters of half their range)
TRMPadSource RMPadDetect (const TRMPadRaw &Rest, const TRMPadRaw &Now, int nControl);
bool RMPadAtRest (const TRMPadRaw &Rest, const TRMPadRaw &Now);	// nothing pressed nor pushed beyond rest
bool RMPadSame (const TRMPadSource &a, const TRMPadSource &b);

// A source as the list shows it: "button 3", "hat 1 up", "axis 2 +", "axis 1 inverted"; a pad Circle knows gets its
// buttons' names ("A", "LB"); "none"
void RMPadSourceText (const TRMPadSource &S, bool bKnown, char *pText, size_t nSize);

// The card's file, PADS/vvvv-pppp.txt: "# ..." comments, then a line a control: "a button 3", "up axis 2 -",
// "lx axis 1", "ly axis 2 inverted", "home none". RMPadMapText writes it (pName in the comment); RMPadMapParse reads
// it over a map (the lines it lacks leave the map's own); false if no line was a control's
size_t RMPadMapText (const TRMPadMap &M, uint16_t nVendor, uint16_t nProduct, const char *pName, char *pText,
		     size_t nSize);
bool RMPadMapParse (const char *pText, TRMPadMap *pMap);
void RMPadFileName (uint16_t nVendor, uint16_t nProduct, char *pName, size_t nSize);	// "SD:/PADS/07b5-0213.txt"

#endif
