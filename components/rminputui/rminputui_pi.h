// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rminputui_pi: the INPUT section on the Pi, for the launcher and emu_platform alike: the model filled from
// rminput (the players, keyboards, mice, dongles, the card's layout, the chosen device's live state), the actions carried
// out (a pad moved, the layout, ASSIGN, a TEST), and once a frame ASSIGN's answers, a pad's X or Y marking its row and
// the TESTs kept live. Moved from the launcher's CONTROLLERS (apps/launcher/kernel.cpp: FillControllers,
// ControllersFrame, KeyControllers). REMAP: a pad's Y held 1 s in its TEST opens the dialog; the sequence and
// the list read the pad as it is (rminput's GetPadRaw) and make a map, saved by rminput (PADS/vvvv-pppp.txt).
#ifndef RM_RMINPUTUI_PI_H
#define RM_RMINPUTUI_PI_H

#include <circle/types.h>
#include "rminput.h"
#include "rminputui.h"

class CRMInputHost
{
public:
	CRMInputHost (CRMInput *pInput);

	// The model from rminput; the chosen row's device's live state (its TEST's counts since it started)
	void Fill (TRMInputModel *pModel, const TRMInputState &rState);

	// Once a pass of the caller's loop while the section shows: ASSIGN's answers (it ends after the last pad, or a pad's
	// B), a pad's X or Y marking its player's row for 0.6 s, a TEST whose device went away closed. TRUE: draw it again,
	// in this pass: a TEST when its device sent something new, never in the pass after a draw (
	//a redraw takes about 15 ms on the 4B, its flip can land a refresh late, and the next redraw went into the
	// half on screen); the main view ten times a second. *ppMessage: something to say, or 0. The caller doesn't redraw
	// for a key a TEST takes (RMInputActNone in a TEST)
	boolean Frame (TRMInputModel *pModel, TRMInputState *pState, const char **ppMessage);

	// RMInputKey's action carried out (not RMInputActApp, the app's own); returns something to say, or 0
	const char *Apply (const TRMInputAction &rAction, TRMInputModel *pModel, TRMInputState *pState);

	// The exit gesture while ASSIGN or a TEST shows: back to the main view (the caller doesn't leave)
	void Close (TRMInputState *pState);

private:
	void Selected (const TRMInputModel &M, const TRMInputState &St, TRMInputRowKind *pKind, int *pIndex) const;
	u32 Seen (const TRMInputModel &M, const TRMInputState &St) const;	// the TEST's device's state, as a number
	void RemapFrame (TRMInputModel *pModel, TRMInputState *pState);	// REMAP's sequence and the list's captures
	void RemapNext (TRMInputModel *pModel, TRMInputState *pState);	// the next control asked, the list after the last

private:
	CRMInput	*m_pInput;
	unsigned	m_nFrame;		// the caller's passes (Frame's calls)
	unsigned	m_nDraws;		// TRMInputState's nDraws when last seen
	unsigned	m_nDrawnPass;		// the pass of the last draw
	u32		m_nSeen;		// Seen's last
	boolean		m_bPending;		// the TEST's device sent something not drawn yet
	u64		m_nMarkUntil;
	int		m_nAssignPads;

	// the devices' texts, the model's devices point into them
	char		m_PadUsb[RMINPUT_PLAYERS][12], m_PadPort[RMINPUT_PLAYERS][20];
	TRMInputDevice	m_Keyboards[RMINPUT_MAX_KEYBOARDS];
	char		m_KeyUsb[RMINPUT_MAX_KEYBOARDS][12], m_KeyPort[RMINPUT_MAX_KEYBOARDS][20];
	unsigned	m_KeyIndex[RMINPUT_MAX_KEYBOARDS];	// rminput's keyboard behind the model's
	TRMInputDevice	m_Mice[RMINPUT_MAX_MICE];
	char		m_MouseUsb[RMINPUT_MAX_MICE][12], m_MousePort[RMINPUT_MAX_MICE][20];
	unsigned	m_MouseIndex[RMINPUT_MAX_MICE];
	TRMInputDevice	m_Dongles[RMINPUT_MAX_DONGLES];
	char		m_DongleUsb[RMINPUT_MAX_DONGLES][12], m_DonglePort[RMINPUT_MAX_DONGLES][20];

	// a TEST's counts from its start
	unsigned	m_nKeyReports0, m_nKeyRollOvers0;
	TRMMouseState	m_Mouse0;

	// REMAP: the map being made for player m_nRemapPlayer's pad
	int		m_nRemapPlayer;
	TRMPadMap	m_Map;
	boolean		m_bKnown;
	TRMPadRaw	m_Rest;			// the pad at rest
	boolean		m_bReleased;		// back at rest since the last capture
	u64		m_nRemapStart, m_nQuietFrom;	// the sequence's start; nothing held since ("let go of everything")
	TRMPadSource	m_Captured[RMInControls];	// this round's captures: one pressed again skips
	char		m_Sources[RMInControls][24];
	boolean		m_bInRemap, m_bRemapKeys;	// a REMAP view shows; the pads' keys set for it
	u64		m_nYSince;		// the TEST: its pad's Y held since (0: not held)
};

#endif
