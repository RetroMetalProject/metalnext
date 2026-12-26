// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rminputui_pi: see rminputui_pi.h. Moved from the launcher's CONTROLLERS (apps/launcher/kernel.cpp), with the mice.
//
#include "rminputui_pi.h"

#include <circle/string.h>
#include <circle/timer.h>
#include <circle/usb/usbgamepad.h>
#include <circle/util.h>
#include "rmsettings.h"

static unsigned PadBits (unsigned b)		// Circle's TGamePadButton -> rminputui.h's RMInPad...
{
	unsigned n = 0;
	if (b & GamePadButtonUp)	n |= RMInPadUp;
	if (b & GamePadButtonDown)	n |= RMInPadDown;
	if (b & GamePadButtonLeft)	n |= RMInPadLeft;
	if (b & GamePadButtonRight)	n |= RMInPadRight;
	if (b & GamePadButtonA)		n |= RMInPadA;
	if (b & GamePadButtonB)		n |= RMInPadB;
	if (b & GamePadButtonX)		n |= RMInPadX;
	if (b & GamePadButtonY)		n |= RMInPadY;
	if (b & GamePadButtonLB)	n |= RMInPadLB;
	if (b & GamePadButtonRB)	n |= RMInPadRB;
	if (b & GamePadButtonL3)	n |= RMInPadL3;
	if (b & GamePadButtonR3)	n |= RMInPadR3;
	if (b & GamePadButtonSelect)	n |= RMInPadSelect;
	if (b & GamePadButtonStart)	n |= RMInPadStart;
	if (b & GamePadButtonGuide)	n |= RMInPadGuide;
	return n;
}

// "046d:c52b", "port 1.3"; no IDs or port for a mouse that is no keyboard's (rminput doesn't know them)
static void Where (const TRMDeviceInfo &rInfo, char *pUsb, char *pPort, const char **ppUsb, const char **ppPort)
{
	*ppUsb = *ppPort = 0;
	if (rInfo.nVendor != 0 || rInfo.nProduct != 0)
	{
		CString Usb;
		Usb.Format ("%04x:%04x", (unsigned) rInfo.nVendor, (unsigned) rInfo.nProduct);
		strcpy (pUsb, Usb);
		*ppUsb = pUsb;
	}
	if (rInfo.Port[0] != '\0')
	{
		CString Port;
		Port.Format ("port %s", rInfo.Port);
		strcpy (pPort, Port);
		*ppPort = pPort;
	}
}

static boolean Spanish (void)
{
	return strcmp (CRMSettings::Get ()->GetString ("keyboard", "us"), "es") == 0;
}

CRMInputHost::CRMInputHost (CRMInput *pInput)
:	m_pInput (pInput),
	m_nFrame (0),
	m_nDraws (0),
	m_nDrawnPass (0),
	m_nSeen (0),
	m_bPending (FALSE),
	m_nMarkUntil (0),
	m_nAssignPads (0),
	m_nKeyReports0 (0),
	m_nKeyRollOvers0 (0),
	m_nRemapPlayer (0),
	m_bKnown (FALSE),
	m_bReleased (FALSE),
	m_nRemapStart (0),
	m_nQuietFrom (0),
	m_bInRemap (FALSE),
	m_bRemapKeys (FALSE),
	m_nYSince (0)
{
	memset (&m_Mouse0, 0, sizeof m_Mouse0);
	memset (&m_Map, 0, sizeof m_Map);
	memset (&m_Rest, 0, sizeof m_Rest);
	memset (m_Captured, 0, sizeof m_Captured);
	memset (m_Sources, 0, sizeof m_Sources);
}

static boolean HatsCentred (const TRMPadRaw &R)
{
	for (int h = 0; h < R.nHats; h++) if (R.Hats[h] >= 0 && R.Hats[h] <= 7) return FALSE;
	return TRUE;
}

void CRMInputHost::Selected (const TRMInputModel &M, const TRMInputState &St, TRMInputRowKind *pKind, int *pIndex) const
{
	TRMInputRowKind Kinds[64];
	int Indexes[64];
	const int n = RMInputRows (M, Kinds, Indexes, 64);
	const int i = St.nSel >= 0 && St.nSel < n && St.nSel < 64 ? St.nSel : 0;
	*pKind = Kinds[i];
	*pIndex = Indexes[i];
}

void CRMInputHost::Fill (TRMInputModel *pModel, const TRMInputState &St)
{
	TRMInputModel &M = *pModel;
	// the dongles without a pad, their ports as the settings keep them ("1.2")
	int d = 0;
	char DonglePort[RMINPUT_MAX_DONGLES][12];
	for (unsigned i = 0; i < RMINPUT_MAX_DONGLES; i++)
	{
		TRMDeviceInfo Info;
		if (m_pInput->GetDongleInfo (i, &Info))
		{
			TRMInputDevice &D = m_Dongles[d];
			D.pName = Info.pName;
			D.pKind = "turn its pad off and on";
			Where (Info, m_DongleUsb[d], m_DonglePort[d], &D.pUsb, &D.pPort);
			strcpy (DonglePort[d], Info.Port);
			d++;
		}
	}
	M.pDongles = m_Dongles;
	M.nDongles = d;

	TRMInputRowKind Kind;
	int nIndex;
	Selected (M, St, &Kind, &nIndex);
	for (unsigned p = 0; p < RMINPUT_PLAYERS && p < 4; p++)
	{
		TRMDeviceInfo Info;
		TRMPadState State;
		TRMInputDevice &D = M.Players[p];
		if (!m_pInput->GetPadInfo (p, &Info, &State))
		{
			// no pad: the port of a dongle without one, if it is this player's saved port
			D = {0, 0, 0, 0};
			char Key[] = "player1";
			Key[6] = (char) ('1' + p);
			const char *pSaved = CRMSettings::Get ()->GetString (Key);
			for (int i = 0; i < d; i++)
			{
				if (strcmp (DonglePort[i], pSaved) == 0) D.pPort = m_DonglePort[i];
			}
			continue;
		}
		D.pName = Info.pName;
		D.pKind = Info.pKind;
		Where (Info, m_PadUsb[p], m_PadPort[p], &D.pUsb, &D.pPort);
		if (Kind == RMInputRowPlayer && nIndex == (int) p)	// the chosen player's pad, live (its TEST)
		{
			M.Pad = {PadBits (State.nButtons), State.nLX, State.nLY, State.nRX, State.nRY, State.nLT, State.nRT,
				 State.nReports};
		}
	}

	int k = 0;
	for (unsigned i = 0; i < RMINPUT_MAX_KEYBOARDS; i++)
	{
		TRMDeviceInfo Info;
		if (m_pInput->GetKeyboardInfo (i, &Info))
		{
			TRMInputDevice &D = m_Keyboards[k];
			D.pName = Info.pName;
			D.pKind = Info.pKind;
			Where (Info, m_KeyUsb[k], m_KeyPort[k], &D.pUsb, &D.pPort);
			m_KeyIndex[k++] = i;
		}
	}
	M.pKeyboards = m_Keyboards;
	M.nKeyboards = k;

	int m = 0;
	for (unsigned i = 0; i < RMINPUT_MAX_MICE; i++)
	{
		TRMDeviceInfo Info;
		if (m_pInput->GetMouseInfo (i, &Info))
		{
			TRMInputDevice &D = m_Mice[m];
			D.pName = Info.pName;
			D.pKind = Info.pKind;
			Where (Info, m_MouseUsb[m], m_MousePort[m], &D.pUsb, &D.pPort);
			m_MouseIndex[m++] = i;
		}
	}
	M.pMice = m_Mice;
	M.nMice = m;

	M.pLayout = Spanish () ? "SPANISH" : "US";
	M.nMark = CTimer::GetClockTicks64 () < m_nMarkUntil ? M.nMark : -1;

	// REMAP: whether the chosen pad has a map of its own; the map being made, as text; the list's controls
	// pressed now through it
	Selected (M, St, &Kind, &nIndex);
	boolean bCustom = FALSE;
	M.bCustom = Kind == RMInputRowPlayer && m_pInput->GetPadMap ((unsigned) nIndex, 0, 0, &bCustom) && bCustom;
	if (St.View == RMInputRemap || St.View == RMInputRemapList)
	{
		for (int c = 0; c < RMInControls; c++)
		{
			RMPadSourceText (m_Map.Src[c], m_bKnown, m_Sources[c], sizeof m_Sources[c]);
			M.pSources[c] = m_Map.Src[c].nKind != RMSrcNone ? m_Sources[c] : 0;
		}
		M.nLive = 0;
		TRMPadRaw R;
		if (St.View == RMInputRemapList && m_pInput->GetPadRaw ((unsigned) m_nRemapPlayer, &R))
		{
			for (int c = 0; c < RMInControls; c++) if (RMPadControlOn (m_Map, R, c)) M.nLive |= 1u << c;
		}
	}

	// the chosen keyboard's report (its TEST adds up the keys tried and the most held at once)
	Selected (M, St, &Kind, &nIndex);
	TRMKeyboardState Key;
	if (Kind == RMInputRowKeyboard && nIndex < k && m_pInput->GetKeyboardState (m_KeyIndex[nIndex], &Key))
	{
		TRMInputKeyTest &T = M.Key;
		const boolean bTest = St.View == RMInputKeyTest;
		int nHeld = 0;
		for (unsigned i = 0; i < 6; i++)
		{
			T.Keys[i] = Key.Keys[i];
			if (Key.Keys[i] >= 0x04)
			{
				T.Tried[Key.Keys[i] / 8] |= bTest ? 1 << (Key.Keys[i] % 8) : 0;
				nHeld++;
			}
		}
		T.nMods = Key.Modifiers;
		for (unsigned b = 0; b < 8; b++) nHeld += (Key.Modifiers >> b) & 1;
		T.bRollOver = Key.bRollOver;
		T.bSpanish = Spanish ();
		if (bTest)
		{
			T.Tried[0xE0 / 8] |= Key.Modifiers;
			T.nMostHeld = nHeld > T.nMostHeld ? nHeld : T.nMostHeld;
			T.nReports = Key.nReports - m_nKeyReports0;
			T.nRollOvers = Key.nRollOvers - m_nKeyRollOvers0;
		}
	}
	// the chosen mouse's movement since its TEST started
	TRMMouseState Mouse;
	if (Kind == RMInputRowMouse && nIndex < m && m_pInput->GetMouseState (m_MouseIndex[nIndex], &Mouse))
	{
		M.Mouse = {Mouse.nX - m_Mouse0.nX, Mouse.nY - m_Mouse0.nY, Mouse.nWheel - m_Mouse0.nWheel, Mouse.nButtons,
			   Mouse.nReports - m_Mouse0.nReports};
	}
}

// FNV-1a over the TEST's device's state: a pad's buttons and axes, a keyboard's or a mouse's report count
static u32 Mix (u32 h, const void *p, unsigned n)
{
	for (unsigned i = 0; i < n; i++) h = (h ^ ((const u8 *) p)[i]) * 16777619u;
	return h;
}

u32 CRMInputHost::Seen (const TRMInputModel &M, const TRMInputState &St) const
{
	TRMInputRowKind Kind;
	int nIndex;
	Selected (M, St, &Kind, &nIndex);
	u32 h = 2166136261u;
	TRMDeviceInfo Info;
	TRMPadState Pad;
	TRMKeyboardState Key;
	TRMMouseState Mouse;
	if (St.View == RMInputPadTest && Kind == RMInputRowPlayer && m_pInput->GetPadInfo ((unsigned) nIndex, &Info, &Pad))
	{
		h = Mix (h, &Pad, sizeof Pad);			// ints alone: no padding
	}
	else if (St.View == RMInputRemap || St.View == RMInputRemapList)
	{
		h = Mix (h, &M.nAsk, sizeof M.nAsk);
		h = Mix (h, &M.nWaiting, sizeof M.nWaiting);
		h = Mix (h, &St.View, sizeof St.View);
		TRMPadRaw R;
		unsigned nLive = 0;
		if (St.View == RMInputRemapList && m_pInput->GetPadRaw ((unsigned) m_nRemapPlayer, &R))
		{
			for (int c = 0; c < RMInControls; c++) if (RMPadControlOn (m_Map, R, c)) nLive |= 1u << c;
		}
		h = Mix (h, &nLive, sizeof nLive);
		h = Mix (h, m_Map.Src, sizeof m_Map.Src);
	}
	else if (St.View == RMInputKeyTest && Kind == RMInputRowKeyboard && nIndex < M.nKeyboards
		 && m_pInput->GetKeyboardState (m_KeyIndex[nIndex], &Key))
	{
		h = Mix (h, &Key.nReports, sizeof Key.nReports);
	}
	else if (St.View == RMInputMouseTest && Kind == RMInputRowMouse && nIndex < M.nMice
		 && m_pInput->GetMouseState (m_MouseIndex[nIndex], &Mouse))
	{
		h = Mix (h, &Mouse.nReports, sizeof Mouse.nReports);
	}
	return h;
}

boolean CRMInputHost::Frame (TRMInputModel *pModel, TRMInputState *pSt, const char **ppMessage)
{
	TRMInputModel &M = *pModel;
	*ppMessage = 0;
	m_nFrame++;
	if (pSt->nDraws != m_nDraws)		// drawn since the last call: in the pass before (the callers draw after it)
	{
		m_nDraws = pSt->nDraws;
		m_nDrawnPass = m_nFrame - 1;
	}
	if (pSt->View == RMInputAssign)
	{
		boolean bChanged = FALSE;
		const int nPlayer = m_pInput->TakePressed (GamePadButtonA);
		if (nPlayer >= 0)
		{
			if (nPlayer != M.nAssigning && nPlayer >= M.nAssigning)
			{
				m_pInput->SwapPlayers ((unsigned) nPlayer, (unsigned) M.nAssigning);
			}
			if (nPlayer >= M.nAssigning)		// a pad already placed doesn't count again
			{
				M.nAssigning++;
			}
			bChanged = TRUE;
		}
		if (M.nAssigning >= m_nAssignPads || m_pInput->TakePressed (GamePadButtonB) >= 0)
		{
			m_pInput->SavePlayers ();		// also when no pad moved: the order pressed is the order kept
			CRMSettings::Get ()->Save ();
			pSt->View = RMInputMain;
			pSt->nSel = 0;
			m_pInput->SetPadKeys (TRUE);
			*ppMessage = "Players saved.";
			bChanged = TRUE;
		}
		return bChanged;
	}
	// REMAP: the pads' keys on in the dialog and the list (not while a control waits for its new source), off
	// in the sequence and back in the TEST
	const boolean bRemapView = pSt->View == RMInputRemapChoose || pSt->View == RMInputRemap
				   || pSt->View == RMInputRemapList;
	if (bRemapView)
	{
		const boolean bWant = pSt->View == RMInputRemapChoose || (pSt->View == RMInputRemapList && M.nWaiting < 0);
		if (!m_bInRemap || bWant != m_bRemapKeys)
		{
			m_pInput->SetPadKeys (bWant);
			m_bRemapKeys = bWant;
		}
		m_bInRemap = TRUE;
	}
	else if (m_bInRemap)
	{
		m_bInRemap = FALSE;
		if (pSt->View == RMInputPadTest) m_pInput->SetPadKeys (FALSE);
	}
	// a pad's X or Y marks its row for 0.6 s
	const int nPlayer = m_pInput->TakePressed (GamePadButtonX | GamePadButtonY);
	if (nPlayer >= 0 && pSt->View == RMInputMain)
	{
		M.nMark = nPlayer;
		m_nMarkUntil = CTimer::GetClockTicks64 () + 600000;
	}
	// a TEST whose device went away: back to the main view
	TRMInputRowKind Kind;
	int nIndex;
	Selected (M, *pSt, &Kind, &nIndex);
	const char *pGone = 0;
	if (pSt->View == RMInputKeyTest && (Kind != RMInputRowKeyboard || nIndex >= M.nKeyboards))
	{
		pGone = "The keyboard went away.";
	}
	else if (pSt->View == RMInputMouseTest && (Kind != RMInputRowMouse || nIndex >= M.nMice))
	{
		pGone = "The mouse went away.";
	}
	else if ((pSt->View == RMInputPadTest || bRemapView) && (Kind != RMInputRowPlayer || M.Players[nIndex].pName == 0))
	{
		pGone = "The pad went away.";
	}
	if (pGone != 0)
	{
		Close (pSt);
		*ppMessage = pGone;
		return TRUE;
	}
	// a TEST when its device sent something new, never in the pass after a draw; the main view ten times a second (what
	// is held, devices coming and going)
	if (pSt->View == RMInputMain)
	{
		return m_nFrame - m_nDrawnPass >= 6;
	}
	// the TEST: its pad's Y held 1 s opens REMAP's dialog
	TRMDeviceInfo PadInfo;
	TRMPadState PadState;
	if (   pSt->View == RMInputPadTest && Kind == RMInputRowPlayer
	    && m_pInput->GetPadInfo ((unsigned) nIndex, &PadInfo, &PadState) && (PadState.nButtons & GamePadButtonY))
	{
		const u64 nNow = CTimer::GetClockTicks64 ();
		if (m_nYSince == 0) m_nYSince = nNow;
		else if (nNow - m_nYSince >= 1000000)
		{
			m_nYSince = 0;
			pSt->View = RMInputRemapChoose;
			pSt->nMethod = 0;
			pSt->bAskRevert = false;
			return TRUE;
		}
	}
	else
	{
		m_nYSince = 0;
	}
	if (pSt->View == RMInputRemap || pSt->View == RMInputRemapList)
	{
		RemapFrame (&M, pSt);
	}
	const u32 nSeen = Seen (M, *pSt);
	if (nSeen != m_nSeen)
	{
		m_nSeen = nSeen;
		m_bPending = TRUE;
	}
	if (m_bPending && m_nFrame - m_nDrawnPass >= 2)
	{
		m_bPending = FALSE;
		return TRUE;
	}
	return FALSE;
}

const char *CRMInputHost::Apply (const TRMInputAction &A, TRMInputModel *pModel, TRMInputState *pSt)
{
	TRMInputModel &M = *pModel;
	switch (A.Kind)
	{
	case RMInputActMovePad:
	{
		const int nTo = A.nIndex + A.nDelta;
		if (nTo < 0 || nTo >= (int) RMINPUT_PLAYERS)
		{
			return 0;
		}
		m_pInput->SwapPlayers ((unsigned) A.nIndex, (unsigned) nTo);	// every player's port into the settings
		CRMSettings::Get ()->Save ();
		return 0;
	}
	case RMInputActLayout:
		CRMSettings::Get ()->SetString ("keyboard", Spanish () ? "us" : "es");
		CRMSettings::Get ()->Save ();
		return 0;
	case RMInputActAssign:
		m_nAssignPads = (int) m_pInput->GetPads ();
		if (m_nAssignPads == 0)
		{
			pSt->View = RMInputMain;
			return M.nDongles > 0 ? "No pad to assign: a dongle has none linked; turn its pad off and on."
					      : "No pad: plug one in or turn it on.";
		}
		m_pInput->ClearPressed ();
		m_pInput->SetPadKeys (FALSE);
		M.nAssigning = 0;
		return 0;
	case RMInputActAssignEnd:
		m_pInput->SavePlayers ();
		CRMSettings::Get ()->Save ();
		m_pInput->SetPadKeys (TRUE);
		return "Players saved.";
	case RMInputActTest:
		if (pSt->View == RMInputKeyTest)		// its counts from now
		{
			TRMKeyboardState Key;
			if (A.nIndex >= M.nKeyboards || !m_pInput->GetKeyboardState (m_KeyIndex[A.nIndex], &Key))
			{
				pSt->View = RMInputMain;
				return "The keyboard went away.";
			}
			M.Key = {};
			m_nKeyReports0 = Key.nReports;
			m_nKeyRollOvers0 = Key.nRollOvers;
		}
		else if (pSt->View == RMInputMouseTest)
		{
			if (A.nIndex >= M.nMice || !m_pInput->GetMouseState (m_MouseIndex[A.nIndex], &m_Mouse0))
			{
				pSt->View = RMInputMain;
				return "The mouse went away.";
			}
			M.Mouse = {};
		}
		m_pInput->SetPadKeys (FALSE);			// the pads' presses are the TEST's
		return 0;
	case RMInputActTestEnd:
		m_pInput->SetPadKeys (TRUE);
		return 0;
	case RMInputActRemap:				// the map in force to start from
	{
		m_nRemapPlayer = A.nIndex;
		if (!m_pInput->GetPadMap ((unsigned) A.nIndex, &m_Map, &m_bKnown, 0))
		{
			pSt->View = RMInputMain;
			return "The pad went away.";
		}
		memset (m_Captured, 0, sizeof m_Captured);
		M.nWaiting = -1;
		M.nAsk = -1;				// the sequence: "let go of everything" first
		m_bReleased = FALSE;
		TRMPadRaw R;
		if (m_pInput->GetPadRaw ((unsigned) A.nIndex, &R)) m_Rest = R;
		m_nRemapStart = m_nQuietFrom = CTimer::GetClockTicks64 ();
		return 0;
	}
	case RMInputActRemapSkip:			// the control keeps its source
		if (M.nAsk >= 0) RemapNext (pModel, pSt);
		return 0;
	case RMInputActRemapBack:
		if (M.nAsk > 0)
		{
			M.nAsk--;
			m_Captured[M.nAsk] = {RMSrcNone, 0};	// asked again: what it gets now counts
		}
		return 0;
	case RMInputActRemapChange:
		M.nWaiting = A.nIndex;			// -1: Esc, as it was
		m_bReleased = FALSE;
		return 0;
	case RMInputActRemapClear:
		if (A.nIndex >= 0 && A.nIndex < RMInControls) m_Map.Src[A.nIndex] = {RMSrcNone, 0};
		return 0;
	case RMInputActRemapSave:
		return m_pInput->SavePadMap ((unsigned) m_nRemapPlayer, m_Map) ? "Buttons saved."
										 : "In use, but not saved: the card didn't take it.";
	case RMInputActRemapCancel:
		return "Nothing changed.";
	case RMInputActRevert:
		return m_pInput->ForgetPadMap ((unsigned) A.nIndex) ? "Back to the pad's defaults." : "The card's file is still there.";
	default:
		return 0;
	}
}

// REMAP's sequence: "let go of everything" until nothing has been held for a second (3 s at most: a pad may hold a bit
// for good), then each control's capture, the pad back at rest before the next; a source captured already in this
// round skips the control. The list: a control waiting for its new source takes the next press; the rest kept up
// to date while nothing is held
void CRMInputHost::RemapFrame (TRMInputModel *pModel, TRMInputState *pSt)
{
	TRMInputModel &M = *pModel;
	TRMPadRaw R;
	if (!m_pInput->GetPadRaw ((unsigned) m_nRemapPlayer, &R))
	{
		return;					// gone: Frame closes the view
	}
	const u64 nNow = CTimer::GetClockTicks64 ();
	if (pSt->View == RMInputRemap && M.nAsk < 0)
	{
		if (R.nButtons != 0 || !HatsCentred (R)) m_nQuietFrom = nNow;
		if (nNow - m_nQuietFrom >= 1000000 || nNow - m_nRemapStart >= 3000000)
		{
			m_Rest = R;
			m_bReleased = TRUE;
			M.nAsk = 0;
		}
		return;
	}
	if (pSt->View == RMInputRemapList && M.nWaiting < 0)
	{
		if (R.nButtons == 0 && HatsCentred (R)) m_Rest = R;
		return;
	}
	if (!m_bReleased)
	{
		m_bReleased = RMPadAtRest (m_Rest, R);
		return;
	}
	const int nControl = pSt->View == RMInputRemap ? M.nAsk : M.nWaiting;
	const TRMPadSource S = RMPadDetect (m_Rest, R, nControl);
	if (S.nKind == RMSrcNone)
	{
		return;
	}
	m_bReleased = FALSE;
	if (pSt->View == RMInputRemapList)
	{
		m_Map.Src[nControl] = S;
		M.nWaiting = -1;
		return;
	}
	boolean bUsed = FALSE;
	for (int c = 0; c < RMInControls; c++) if (c != nControl && RMPadSame (m_Captured[c], S)) bUsed = TRUE;
	if (!bUsed)
	{
		m_Map.Src[nControl] = S;
		m_Captured[nControl] = S;
	}
	RemapNext (pModel, pSt);
}

void CRMInputHost::RemapNext (TRMInputModel *pModel, TRMInputState *pSt)
{
	TRMInputModel &M = *pModel;
	if (++M.nAsk >= RMInControls)		// the last one: the list, to check and save
	{
		M.nAsk = -1;
		M.nWaiting = -1;
		pSt->View = RMInputRemapList;
		pSt->nRemapSel = 0;
	}
}

void CRMInputHost::Close (TRMInputState *pSt)
{
	if (pSt->View == RMInputAssign)
	{
		m_pInput->SavePlayers ();
		CRMSettings::Get ()->Save ();
	}
	pSt->View = RMInputMain;
	m_pInput->SetPadKeys (TRUE);
}
