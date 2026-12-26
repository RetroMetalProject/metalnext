// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rminputui: the INPUT section, one for the launcher and every app. Portable (the PC's drafts draw it):
// the devices come in a model the caller fills (rminputui_pi.cpp from rminput on the Pi), the keys come in as rminput's
// codes and go out as actions the caller carries out, and everything is drawn in rmlook's look.
//
// The main view, under group headings: PLAYERS (1 to 4 with their colours; Left and Right move a player's pad to the
// player before or after; an ASSIGN row: "press A on each pad"), KEYBOARDS (a row each) and LAYOUT (the card's keyboard
// layout, US or SPANISH), MICE (a row each: a Logitech Unifying receiver shows twice, its keyboard and its mouse), the
// dongles waiting for a pad (while there is one), then the app's own rows (the emulators' BUTTONS). Enter opens a TEST:
// a player's pad drawn live, a keyboard on a PC keyboard (moved from the launcher's CONTROLLERS), a mouse's pointer,
// buttons and wheel. ASSIGN and the TESTs fill the section's body; Esc comes back (the caller's exit gesture too).
//
// REMAP: from a pad's TEST, R (or Y held 1 s on the pad, the caller's) opens a dialog: G a guided sequence
// over the TEST's drawing, one control at a time (the pad's presses come through the caller, as ASSIGN's), then the list
// of the controls; L the list straight away, for touch-ups; its SAVE row saves. D in the TEST, twice, forgets the pad's
// own map.
#ifndef RM_RMINPUTUI_H
#define RM_RMINPUTUI_H

#include <stdint.h>
#include "rmlook.h"
#include "rmpadmap.h"		// components/rminput: the controls

struct TRMInputDevice
{
	const char	*pName;		// "8BitDo Ultimate 2C"; 0: none
	const char	*pKind;		// "2.4 GHz dongle", "receiver (K400...)"
	const char	*pUsb;		// "2dc8:310a", or 0
	const char	*pPort;		// "port 1.2", or 0
};

// A pad's state for its TEST, in our own terms (rminput's from Circle's)
enum
{
	RMInPadUp = 1 << 0, RMInPadDown = 1 << 1, RMInPadLeft = 1 << 2, RMInPadRight = 1 << 3,
	RMInPadA = 1 << 4, RMInPadB = 1 << 5, RMInPadX = 1 << 6, RMInPadY = 1 << 7,
	RMInPadLB = 1 << 8, RMInPadRB = 1 << 9, RMInPadL3 = 1 << 10, RMInPadR3 = 1 << 11,
	RMInPadSelect = 1 << 12, RMInPadStart = 1 << 13, RMInPadGuide = 1 << 14
};

// REMAP's controls (rmpadmap's RMInCtl..., in the guided sequence's order): their names and prompts
struct TRMInputControl
{
	const char	*pName;		// the list's label: "A", "LEFT STICK X"
	const char	*pPrompt;	// the sequence's: "PRESS A", "PUSH THE LEFT STICK RIGHT"
};
extern const TRMInputControl RMInputControls[RMInControls];

struct TRMInputPadTest
{
	unsigned	nButtons;	// RMInPad...
	int		nLX, nLY, nRX, nRY;	// -128 ... 127
	int		nLT, nRT;	// 0 ... 255
	unsigned	nReports;	// a second
};

// A keyboard's TEST: its report on a PC keyboard
struct TRMInputKeyTest
{
	uint8_t		Keys[6];	// the last report's key codes (HID usages)
	uint8_t		nMods;		// its modifier bits (0xE0 + n held: bit n)
	bool		bRollOver;	// the last report said too many keys
	unsigned	nRollOvers;	// such reports since the test started
	unsigned	nReports;	// reports since the test started
	uint8_t		Tried[32];	// usages held at some time in this test (0xE0-0xE7 the modifiers)
	int		nMostHeld;	// the most keys held at once in this test
	bool		bSpanish;	// the card's keyboard es: Spain's ISO layout, else the US's ANSI
};

// A mouse's TEST: the pointer in a box (the movement since the test started), its buttons, the wheel's steps
struct TRMInputMouseTest
{
	int		nX, nY;		// the movement since the test started (mouse counts)
	int		nWheel;
	unsigned	nButtons;	// left 1, right 2, middle 4
	unsigned	nReports;	// since the test started
};

struct TRMInputModel
{
	TRMInputDevice		Players[4];	// pName 0: no pad (pPort: a dongle without a pad on its saved port, or 0)
	const TRMInputDevice	*pKeyboards = 0;
	int			nKeyboards = 0;
	const TRMInputDevice	*pMice = 0;
	int			nMice = 0;
	const TRMInputDevice	*pDongles = 0;	// dongles with no pad linked (pKind: what to do)
	int			nDongles = 0;
	const char		*pLayout = "US";	// the card's keyboard layout: "US", "SPANISH"
	const char		*pHeld = "ESC HELD 2 S";	// the keyboard's exit gesture: the keyboard TEST's way back
	// the app's own rows (the emulators' BUTTONS), under its own heading (0: none)
	const char		*pAppHeading = 0;
	const TRMLookSetting	*pAppRows = 0;
	int			nAppRows = 0;
	// live
	int			nMark = -1;	// a player's row marked * (its pad's X or Y), or -1
	int			nAssigning = 0;	// ASSIGN: the player asked for (0-3)
	TRMInputPadTest		Pad = {};	// the chosen player's pad
	// REMAP
	bool			bCustom = false;	// the chosen pad has a map of its own (the TEST says so; D forgets it)
	int			nAsk = -1;		// the sequence: the control asked (RMInCtl...), -1 "let go of everything"
	const char		*pSources[RMInControls] = {};	// the list: each control's source ("button 3", "axis 1 -", 0 none)
	unsigned		nLive = 0;		// the list: the controls pressed now through the new map (1 << RMInCtl...)
	int			nWaiting = -1;		// the list: the control waiting for its new source, or -1
	TRMInputKeyTest		Key = {};	// the chosen keyboard's TEST
	TRMInputMouseTest	Mouse = {};	// the chosen mouse's TEST
};

enum TRMInputView { RMInputMain, RMInputAssign, RMInputPadTest, RMInputKeyTest, RMInputMouseTest, RMInputRemapChoose,
		    RMInputRemap, RMInputRemapList };

// What the main view's rows are (the selection is one of them)
enum TRMInputRowKind { RMInputRowPlayer, RMInputRowAssign, RMInputRowKeyboard, RMInputRowLayout, RMInputRowMouse,
		       RMInputRowApp };

struct TRMInputState
{
	int		nSel = 0;	// the selectable row (RMInputRows' order)
	int		nTop = 0;	// the body's first line shown (a long list scrolls)
	TRMInputView	View = RMInputMain;
	int		nMethod = 0;	// REMAP's dialog: 0 the guided sequence, 1 the list
	int		nRemapSel = 0;	// the REMAP list's row: a control (RMInCtl...), or RMInControls for SAVE
	bool		bAskRevert = false;	// D pressed once in the TEST: "D again: revert to defaults"
	bool		bAskDiscard = false;	// Esc pressed once in the list: "ESC again: discard the changes"
	bool		bShown = false;	// the screen showing it says so (its caller's loop runs ASSIGN and the TESTs)
	unsigned	nDraws = 0;	// RMInputDraw's count: the Pi's host spaces the TESTs' redraws by it
};

enum TRMInputActionKind
{
	RMInputActNone,		// taken, nothing for the caller (the screen redrawn)
	RMInputActUnhandled,	// not the section's (the main view's Esc, a section key): the caller's
	RMInputActMovePad,	// player nIndex's pad to the player nDelta (-1, +1) away (rminput's SwapPlayers, saved)
	RMInputActLayout,	// the card's layout, the other one (US, SPANISH; saved)
	RMInputActAssign,	// ASSIGN starts: the pads answer through the caller (TakePressed)
	RMInputActAssignEnd,	// ASSIGN ends (Esc): the players saved
	RMInputActTest,		// a TEST opens: View says which, nIndex the player, keyboard or mouse
	RMInputActTestEnd,	// a TEST closes
	RMInputActApp,		// the app's row nIndex: nDelta -1, +1 (Left, Right) or 0 (Enter)
	RMInputActRemap,	// REMAP starts for player nIndex's pad: nDelta 0 the sequence ("let go of everything" first), 1 the list
	RMInputActRemapSkip,	// the sequence: the control asked keeps its source (Space), the next one asked
	RMInputActRemapBack,	// the sequence: the control before asked again (Backspace)
	RMInputActRemapChange,	// the list: control nIndex waits for its new source (Enter); Esc while waiting keeps it
	RMInputActRemapClear,	// the list: control nIndex gets none (Del)
	RMInputActRemapSave,	// the list's SAVE: the map written to the card, back to the TEST
	RMInputActRemapCancel,	// the sequence's Esc, the list's Esc twice: nothing saved, back to the TEST
	RMInputActRevert,	// the TEST's D twice: the pad's own map forgotten
	RMInputActRedraw	// REMAP's view changed by the key (the dialog, a question, the list's row): the caller redraws
};

struct TRMInputAction
{
	TRMInputActionKind	Kind;
	int			nIndex;
	int			nDelta;
};

// The main view's selectable rows in order: a row's kind and its index (the player, keyboard, mouse or app row)
int RMInputRows (const TRMInputModel &M, TRMInputRowKind *pKinds, int *pIndexes, int nMax);

// A key (rminput's code) in the section. The section keys and the main view's Esc come back unhandled
TRMInputAction RMInputKey (const TRMInputModel &M, TRMInputState *pState, unsigned nKey);

// The section's body from y (under the caller's header) to the footer: the main view, ASSIGN or a TEST, and the status
// line. The caller draws the header and the footer with RMInputFooter's keys (bLaunched: Esc goes to the launcher)
void RMInputDraw (const TRMLook &L, int y, const TRMInputModel &M, TRMInputState *pState);
const char *const *RMInputFooter (const TRMInputModel &M, const TRMInputState &St, bool bLaunched);

#endif
