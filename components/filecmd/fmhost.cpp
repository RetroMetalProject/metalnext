// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// File Commander's host on the Pi: see fmhost.h. Taken out of the filecmd app's kernel when MetalNext built
// File Commander in (FILES); modelled on the ESP32 version's firmware/filecmd/main/input.c (the
// keyboard and the pads as one queue, the d-pad's repeat, Home).
#include "fmhost.h"

#include <circle/logger.h>
#include <circle/sched/scheduler.h>
#include <circle/timer.h>
#include <circle/usb/usbgamepad.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rmapps.h"
#include "rmimagedevice.h"
#include "rminput.h"
#include "rmlink.h"
#include "rmprotect.h"
#include "rmsettings.h"
#include "rmvideo.h"
#include "rmlookvideo.h"
#include "fmkeys.h"
#include "fmscreen.h"

static const char From[] = "filecmd";

#define STICK_ON	64		// of 128: half way, as the launcher's
#define PUMP_US		5000		// the devices at most every 5 ms
#define KEY_FIRST_US	400000		// a key held repeats after 400 ms
#define KEY_NEXT_US	50000		// then every 50 ms
#define DPAD_FIRST_US	400000		// the d-pad as the launcher's: 400 ms, then every 100 ms
#define DPAD_NEXT_US	100000
#define HOME_EXIT_US	2000000		// a pad's Home held 2 s: leaving, as on the ESP32
#define LINK_GAP_US	80000		// the link's keys, one every 80 ms (each its own frame)

CFMHost *CFMHost::s_pThis = 0;

CFMHost::CFMHost (CRMInput *pInput)
:	m_pInput (pInput),
	m_Frame {0, 0, 0, 0},
	m_bCard (false),
	m_bRunning (false),
	m_nMono (-1),
	m_nIn (0),
	m_nOut (0),
	m_nUnget (0),
	m_nLastPump (0),
	m_nLastQueued (0),
	m_nRepeatKey (0),
	m_nRepeatAt (0),
	m_nPadsLast (0),
	m_nPadsIgnored (~0U),
	m_bStartAlone (false),
	m_bSelectAlone (false),
	m_nHomeSince (0),
	m_fPtrX (-1.0f),
	m_fPtrY (0.0f),
	m_nPtrCellX (-100),
	m_nPtrCellY (-100),
	m_nMouseButtons (0),
	m_bAsking (false),
	m_bRedraw (true),
	m_bStateWanted (false),
	m_bStateReady (false),
	m_nPresentUsMax (0),
	m_nPumps (0)
{
	s_pThis = this;
	memset (m_Swallow, 0, sizeof m_Swallow);
	memset (m_nDirAt, 0, sizeof m_nDirAt);
	m_State[0] = '\0';
}

CFMHost::~CFMHost (void)
{
	s_pThis = 0;
}

void CFMHost::Run (void)
{
	Flush ();
	m_bRedraw = true;
	m_bRunning = true;
	fm_run ();				// returns when left (or, in filecmd, Leave reboots into the launcher)
	m_bRunning = false;
	if (m_nMono == 1)			// composite's greys: the colour burst back for the app's screens
	{
		CRMVideo::SetMonochrome (0);
	}
	m_nMono = -1;
	m_bAsking = false;
}

// What was typed, moved or held before fm.c started (the keys that reached it, its pad's A) is not its: rminput keeps
// the presses since the last call, and an app that read only its keys until now left them there
void CFMHost::Flush (void)
{
	u16 Presses[RMINPUT_PRESSES * RMINPUT_MAX_KEYBOARDS];
	m_pInput->GetKeyPresses (Presses, sizeof Presses / sizeof Presses[0]);
	u8 Held[32], Pressed[32];
	m_pInput->GetKeyUsages (Held, Pressed);
	memcpy (m_Swallow, Held, sizeof m_Swallow);
	int dx, dy, nWheel;
	unsigned nButtons;
	m_pInput->GetMouse (&dx, &dy, &nWheel, &nButtons);
	m_nMouseButtons = nButtons & 7;
	m_nPadsIgnored = ~0U;			// the first read: what is held already
	m_nPadsLast = 0;
	m_nRepeatKey = 0;
	m_nHomeSince = 0;
	m_bStartAlone = m_bSelectAlone = false;
	m_nIn = m_nOut = m_nUnget = 0;
}

// ---- The screen

void CFMHost::Present (void)
{
	if (m_bStateWanted)				// the link's `fm`: the state between two steps
	{
		fm_state (m_State, sizeof m_State);
		m_bStateWanted = false;
		m_bStateReady = true;
	}
	const int nMono = FMScreenIsMono () ? 1 : 0;	// composite's greys: the colour burst off,
	if (nMono != m_nMono)				// at the first frame and at each F11 to or from them
	{
		CRMVideo::SetMonochrome (nMono);
		m_nMono = nMono;
	}
	const u64 nStart = CTimer::GetClockTicks64 ();
	bool bWritten = FMScreenPresent (m_Frame, m_bRedraw);
	m_bRedraw = false;
	const unsigned nUs = (unsigned) (CTimer::GetClockTicks64 () - nStart);
	m_nPresentUsMax = nUs > m_nPresentUsMax ? nUs : m_nPresentUsMax;
	if (m_bAsking)
	{
		// over the cells just put there: rmvideo's question after a switch as the KEEP dialog, V's
		// proposal (the F12 list's) as the band
		if (!RMLookVideoKeep (m_Frame, CRMVideo::GetOutput () == RMVideoComposite, "filecmd"))
		{
			FMScreenPrompt (m_Frame, m_Prompt);
		}
		m_Shown = m_Prompt;
		bWritten = true;
	}
	if (bWritten)		// the Pi 5: the cells written back from the cache, else the display
	{			// misses some (the frame is the page shown, never flipped); nothing on the Pi 3 and 4
		CRMVideo::ShowAsDrawn ();
	}
}

// ---- Input: the keyboards and the pads as one queue (input.c on the ESP32)

void CFMHost::Post (int nKey, u8 nMods, int nPad, u64 nAt)
{
	ui_input_t In = {UI_IN_KEY, nKey, nMods, nPad, 0, 0, 0, 0, 0};
	PostInput (In, nAt);
}

void CFMHost::PostInput (const ui_input_t &rInput, u64 nAt)
{
	const unsigned nNext = (m_nIn + 1) % FM_QUEUE;
	if (nNext == m_nOut)
	{
		return;					// full: dropped
	}
	m_Queue[m_nIn] = {rInput, nAt};
	m_nIn = nNext;
}

bool CFMHost::Input (ui_input_t *pInput, int nWaitMs)
{
	const u64 nUntil = CTimer::GetClockTicks64 () + (u64) (nWaitMs > 0 ? nWaitMs : 0) * 1000;
	for (;;)
	{
		Pump ();
		if (m_nUnget > 0)
		{
			*pInput = m_Unget[--m_nUnget];
			return true;
		}
		const u64 nNow = CTimer::GetClockTicks64 ();
		if (m_nOut != m_nIn && m_Queue[m_nOut].nAt <= nNow)
		{
			*pInput = m_Queue[m_nOut].Input;
			m_nOut = (m_nOut + 1) % FM_QUEUE;
			return true;
		}
		if (nNow >= nUntil)
		{
			return false;
		}
		CScheduler::Get ()->Yield ();
	}
}

void CFMHost::Unget (const ui_input_t *pInput)
{
	if (m_nUnget < sizeof m_Unget / sizeof m_Unget[0])
	{
		m_Unget[m_nUnget++] = *pInput;
	}
}

// Everything else, between fm.c's steps and while it waits: the app's housekeeping, USB, the exit gesture, rmvideo's
// question, the keys and pads
void CFMHost::Pump (void)
{
	const u64 nNow = CTimer::GetClockTicks64 ();
	if (nNow - m_nLastPump < PUMP_US)
	{
		return;
	}
	m_nLastPump = nNow;
	m_nPumps++;
	Housekeeping ();

	m_pInput->Update ();
	if (m_pInput->ExitRequested ())			// Select + Start held 1 s (Esc or F12 held 2 s on the keyboard)
	{
		ExitGesture ();
	}

	// rmvideo's question after a change of mode: its keys (the pads make menu keys while it asks), its
	// 10 s; meanwhile File Commander gets nothing
	boolean bReboot = FALSE;
	for (unsigned nKey; (nKey = m_pInput->GetKey ()) != RMKeyNone; )
	{
		boolean bKeyReboot = FALSE;
		CRMVideo::Key (nKey, FALSE, &bKeyReboot);	// FALSE: V and I start nothing (typing)
		bReboot |= bKeyReboot;
	}
	while (m_pInput->GetChar () != 0)
	{
	}
	if (!bReboot)
	{
		CRMVideo::Poll (&bReboot);
	}
	if (bReboot)
	{
		VideoReboot ();
	}
	CString Prompt;
	const bool bAsking = CRMVideo::GetPrompt (&Prompt);
	m_Prompt = Prompt;
	if (bAsking != m_bAsking)
	{
		m_bAsking = bAsking;
		m_pInput->SetPadKeys (bAsking);
		m_bRedraw = true;			// the band gone (or come): the screen again
		Present ();
		if (!bAsking)
		{
			u8 Held[32], Pressed[32];
			m_pInput->GetKeyUsages (Held, Pressed);
			memcpy (m_Swallow, Held, sizeof m_Swallow);	// the Enter that kept it
			m_nPadsIgnored = m_nPadsLast;
		}
	}
	else if (bAsking && strcmp (m_Prompt, m_Shown) != 0)
	{
		Present ();				// its seconds count down
	}

	Keys (nNow);
	Pads (nNow);
	Mouse ();
}

// The mice (rminput, R9): the pointer moved by their counts, a count a pixel at 720p and the same
// distance on the other screens, twice as far on fast moves (a touchpad's); an input to File Commander
// when its cell, a button or the wheel changes
void CFMHost::Mouse (void)
{
	int dx, dy, nWheel;
	unsigned nButtons;
	if (!m_pInput->GetMouse (&dx, &dy, &nWheel, &nButtons) || m_bAsking)
	{
		return;
	}
	nButtons &= 7;
	if (dx == 0 && dy == 0 && nWheel == 0 && nButtons == m_nMouseButtons)
	{
		return;
	}
	fmp_layout_t L;
	fmp_get_layout (&L);
	if (m_fPtrX < 0.0f)				// the first move: from the screen's middle
	{
		m_fPtrX = L.width / 2.0f;
		m_fPtrY = L.height / 2.0f;
	}
	const float fAccel = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) > 6 ? 2.0f : 1.0f;
	m_fPtrX += dx * fAccel * L.width / 1280.0f;
	m_fPtrY += dy * fAccel * L.height / 720.0f;
	m_fPtrX = m_fPtrX < 0.0f ? 0.0f : m_fPtrX > L.width - 1 ? L.width - 1 : m_fPtrX;
	m_fPtrY = m_fPtrY < 0.0f ? 0.0f : m_fPtrY > L.height - 1 ? L.height - 1 : m_fPtrY;
	int cx = ((int) m_fPtrX - L.x0 + 100 * L.cw) / L.cw - 100, cy = ((int) m_fPtrY - L.y0 + 100 * L.ch) / L.ch - 100;
	cx = cx < -1 ? -1 : cx > L.cols ? L.cols : cx;		// the key bar reaches a cell into the margins
	cy = cy < 0 ? 0 : cy >= L.rows ? L.rows - 1 : cy;
	if (cx != m_nPtrCellX || cy != m_nPtrCellY || nButtons != m_nMouseButtons || nWheel != 0)
	{
		ui_input_t In = {UI_IN_MOUSE, 0, 0, -1, 0, cx, cy, (int) nButtons, nWheel};
		PostInput (In);
		m_nPtrCellX = cx;
		m_nPtrCellY = cy;
		m_nMouseButtons = nButtons;
	}
}

// The keyboards: each key's press in the order typed, with the modifiers of its own report (two keys
// within a frame keep their order), a key held repeating (USB keyboards have no repeat of their
// own; the ESP32's PS/2 keyboard repeated by itself)
void CFMHost::Keys (u64 nNow)
{
	u8 Held[32], Pressed[32];
	m_pInput->GetKeyUsages (Held, Pressed);		// what is held: the repeat, the keys swallowed
	u16 Presses[RMINPUT_PRESSES * RMINPUT_MAX_KEYBOARDS];
	const unsigned nPresses = m_pInput->GetKeyPresses (Presses, sizeof Presses / sizeof Presses[0]);
	u8 nMods = 0;
	for (unsigned u = 0xE0; u <= 0xE7; u++)
	{
		if (Held[u / 8] & (1 << (u % 8)))
		{
			nMods |= (u8) (1 << (u - 0xE0));	// HID's bits: 0x11 Ctrl, 0x22 Shift, 0x04 the left Alt
		}
	}
	for (unsigned i = 0; i < 32; i++)
	{
		m_Swallow[i] &= Held[i];		// let go: File Commander's again
	}
	if (m_bAsking)
	{
		m_nRepeatKey = 0;
		return;
	}
	for (unsigned i = 0; i < nPresses; i++)
	{
		const unsigned u = Presses[i] & 0xFF;
		const u8 nBit = (u8) (1 << (u % 8));
		if (u >= 4 && u < 0xE0 && !(m_Swallow[u / 8] & nBit))
		{
			Post ((int) u, (u8) (Presses[i] >> 8), -1);
			m_nRepeatKey = u;
			m_nRepeatAt = nNow + KEY_FIRST_US;
		}
	}
	if (m_nRepeatKey != 0)
	{
		if (!(Held[m_nRepeatKey / 8] & (1 << (m_nRepeatKey % 8))))
		{
			m_nRepeatKey = 0;
		}
		else if (nNow >= m_nRepeatAt)
		{
			Post ((int) m_nRepeatKey, nMods, -1);
			m_nRepeatAt = nNow + KEY_NEXT_US;
		}
	}
}

// The pads (any player), as the ESP32's input.c: d-pad or stick, repeating after 400 ms every 100 ms;
// A, or Start let go without Select, opens; B back; X select; Y the menu; L1, R1 a page; Home pressed
// the menu, held 2 s leaves. What is held at the start makes no press until let go.
void CFMHost::Pads (u64 nNow)
{
	u32 nPads = 0;
	for (unsigned nPlayer = 0; nPlayer < RMINPUT_PLAYERS; nPlayer++)
	{
		unsigned nButtons;
		int x, y;
		if (m_pInput->GetPad (nPlayer, &nButtons, &x, &y))
		{
			nPads |= nButtons;
			if (x <= -STICK_ON) nPads |= GamePadButtonLeft;
			if (x >= STICK_ON) nPads |= GamePadButtonRight;
			if (y <= -STICK_ON) nPads |= GamePadButtonUp;
			if (y >= STICK_ON) nPads |= GamePadButtonDown;
		}
	}
	if (m_nPadsIgnored == ~0U)
	{
		m_nPadsIgnored = nPads;			// the first read: what is held already
	}
	m_nPadsIgnored &= nPads;
	const u32 nHeld = m_bAsking ? 0 : nPads & ~m_nPadsIgnored;
	const u32 nPressed = nHeld & ~m_nPadsLast, nReleased = m_nPadsLast & ~nHeld;
	m_nPadsLast = nHeld;

	static const struct { u32 nButton; int nPad; } Dirs[4] =
	{
		{GamePadButtonUp, PAD_UP}, {GamePadButtonDown, PAD_DOWN}, {GamePadButtonLeft, PAD_LEFT},
		{GamePadButtonRight, PAD_RIGHT},
	};
	for (unsigned i = 0; i < 4; i++)
	{
		if (nPressed & Dirs[i].nButton)
		{
			Post (0, 0, Dirs[i].nPad);
			m_nDirAt[i] = nNow + DPAD_FIRST_US;
		}
		else if ((nHeld & Dirs[i].nButton) && nNow >= m_nDirAt[i])
		{
			Post (0, 0, Dirs[i].nPad);
			m_nDirAt[i] = nNow + DPAD_NEXT_US;
		}
	}
	static const struct { u32 nButton; int nPad; } Buttons[] =
	{
		{GamePadButtonA, PAD_OK}, {GamePadButtonB, PAD_BACK}, {GamePadButtonX, PAD_SORT},
		{GamePadButtonY, PAD_SCAN}, {GamePadButtonLB, PAD_PAGE_L}, {GamePadButtonRB, PAD_PAGE_R},
		{GamePadButtonGuide, PAD_HOME},
	};
	for (const auto &B : Buttons)
	{
		if (nPressed & B.nButton)
		{
			Post (0, 0, B.nPad);
		}
	}

	// Start and Select act when let go, alone: held together they are rminput's exit gesture
	if (nPressed & GamePadButtonStart) m_bStartAlone = !(nHeld & GamePadButtonSelect);
	if (nPressed & GamePadButtonSelect) m_bSelectAlone = !(nHeld & GamePadButtonStart);
	if ((nHeld & GamePadButtonStart) && (nHeld & GamePadButtonSelect)) m_bStartAlone = m_bSelectAlone = false;
	if ((nReleased & GamePadButtonStart) && m_bStartAlone) Post (0, 0, PAD_OK);
	if ((nReleased & GamePadButtonSelect) && m_bSelectAlone) Post (0, 0, PAD_VIDEO);

	if (nHeld & GamePadButtonGuide)
	{
		if (m_nHomeSince == 0)
		{
			m_nHomeSince = nNow;
		}
		else if (nNow - m_nHomeSince >= HOME_EXIT_US)
		{
			m_nHomeSince = 0;
			m_nPadsIgnored |= GamePadButtonGuide;	// once: held on, it leaves no more
			Leave ();
		}
	}
	else
	{
		m_nHomeSince = 0;
	}
}

// ---- The link: `fm` for tests, as the ESP32's console

void CFMHost::Register (CRMLink *pLink)
{
	if (pLink == 0)
	{
		return;
	}
	pLink->Register ("fm", CmdFM, this, "fm [key <name>...|type <text>|mouse <col> <row> [buttons [wheel]]|"
			 "click <col> <row> [right|double]]: File Commander's state; keys as if typed, one a frame (f5, "
			 "ctrl+f3, alt+t, kp+, a, pad:a, pad:home ...); text typed; the mouse at a cell");
}

boolean CFMHost::CmdFM (int argc, char **argv, CString *pReply, void *pParam)
{
	CFMHost *pThis = (CFMHost *) pParam;
	if (!pThis->m_bRunning)
	{
		pReply->Format ("open 0 (File Commander is not open)");
		return argc < 2;			// the state is a state; keys for it are refused
	}
	u64 nAt = CTimer::GetClockTicks64 ();
	if (nAt < pThis->m_nLastQueued + LINK_GAP_US)
	{
		nAt = pThis->m_nLastQueued + LINK_GAP_US;
	}
	if (argc >= 3 && strcmp (argv[1], "key") == 0)
	{
		ui_input_t In[32];
		int n = 0;
		for (int i = 2; i < argc && n < 32; i++)
		{
			if (!FMKeyFromName (argv[i], &In[n]))
			{
				pReply->Format ("unknown key: %s", argv[i]);
				return FALSE;
			}
			n++;
		}
		for (int i = 0; i < n; i++, nAt += LINK_GAP_US)
		{
			pThis->Post (In[i].key, In[i].mods, In[i].pad, nAt);
			pThis->m_nLastQueued = nAt;
		}
		pReply->Format ("keys=%d", n);
		return TRUE;
	}
	if (argc >= 4 && (strcmp (argv[1], "mouse") == 0 || strcmp (argv[1], "click") == 0))
	{
		// fm mouse COL ROW [BUTTONS [WHEEL]]: the pointer at a cell, buttons held (1 left, 2 right);
		// fm click COL ROW [right|double]: a press and its release there (twice for a double click)
		const int x = atoi (argv[2]), y = atoi (argv[3]);
		if (argv[1][0] == 'm')
		{
			ui_input_t In = {UI_IN_MOUSE, 0, 0, -1, 0, x, y, argc >= 5 ? atoi (argv[4]) : 0,
					 argc >= 6 ? atoi (argv[5]) : 0};
			pThis->PostInput (In, nAt);
			pThis->m_nLastQueued = nAt;
			pReply->Format ("mouse=%d,%d", x, y);
			return TRUE;
		}
		const int nButton = argc >= 5 && strcmp (argv[4], "right") == 0 ? 2 : 1;
		const int nTimes = argc >= 5 && strcmp (argv[4], "double") == 0 ? 2 : 1;
		for (int i = 0; i < nTimes; i++)
		{
			ui_input_t In = {UI_IN_MOUSE, 0, 0, -1, 0, x, y, nButton, 0};
			pThis->PostInput (In, nAt);
			nAt += LINK_GAP_US;
			In.mbuttons = 0;
			pThis->PostInput (In, nAt);
			pThis->m_nLastQueued = nAt;
			nAt += LINK_GAP_US;
		}
		pReply->Format ("click=%d,%d", x, y);
		return TRUE;
	}
	if (argc >= 3 && strcmp (argv[1], "type") == 0)
	{
		// the words typed with a space between them
		char Text[256] = "";
		for (int i = 2; i < argc; i++)
		{
			if (i > 2) strncat (Text, " ", sizeof Text - strlen (Text) - 1);
			strncat (Text, argv[i], sizeof Text - strlen (Text) - 1);
		}
		int n = 0;
		for (const unsigned char *p = (const unsigned char *) Text; *p != '\0'; )
		{
			// UTF-8 to code points, each sent as it is (whatever the keyboard's layout: R15)
			unsigned u = *p++;
			const int k = u >= 0xF0 ? 3 : u >= 0xE0 ? 2 : u >= 0xC0 ? 1 : 0;
			if (k > 0) u &= 0x3F >> k;		// a lead byte's bits (ASCII as it is)
			for (int i = 0; i < k && (*p & 0xC0) == 0x80; i++) u = u << 6 | (*p++ & 0x3F);
			ui_input_t In = {UI_IN_KEY, 0, 0, -1, (int) u, 0, 0, 0, 0};
			pThis->PostInput (In, nAt);
			pThis->m_nLastQueued = nAt;
			nAt += LINK_GAP_US;
			n++;
		}
		pReply->Format ("chars=%d", n);
		return TRUE;
	}
	// the state, from the main task at its next present (at most 2 s)
	pThis->m_bStateReady = false;
	pThis->m_bStateWanted = true;
	const u64 nUntil = CTimer::GetClockTicks64 () + 2000000;
	while (!pThis->m_bStateReady && CTimer::GetClockTicks64 () < nUntil)
	{
		CScheduler::Get ()->Yield ();
	}
	if (!pThis->m_bStateReady)
	{
		pThis->m_bStateWanted = false;
		pReply->Format ("busy (no present for 2 s)");
		return FALSE;
	}
	pReply->Format ("%s asking=%d queued=%u present_max_us=%u", pThis->m_State, pThis->m_bAsking ? 1 : 0,
			(pThis->m_nIn + FM_QUEUE - pThis->m_nOut) % FM_QUEUE, pThis->m_nPresentUsMax);
	pThis->m_nPresentUsMax = 0;
	return TRUE;
}

// ---- fm_platform.h

static CString s_VideoName;

extern "C" int64_t fmp_us (void)
{
	return (int64_t) CTimer::GetClockTicks64 ();
}

extern "C" void fmp_log (const char *pFormat, ...)
{
	va_list ap;
	va_start (ap, pFormat);
	CLogger::Get ()->WriteV (From, LogNotice, pFormat, ap);
	va_end (ap);
}

extern "C" void fmp_present (void)
{
	CFMHost::Get ()->Present ();
}

extern "C" bool ui_input (ui_input_t *pInput, int nWaitMs)
{
	return CFMHost::Get ()->Input (pInput, nWaitMs);
}

extern "C" void ui_unget (const ui_input_t *pInput)
{
	CFMHost::Get ()->Unget (pInput);
}

extern "C" bool fmp_card_ready (void)
{
	return CFMHost::Get ()->IsCardReady ();
}

extern "C" const char *fmp_card_name (void)
{
	return "SD card";
}

// SD images: up to two (one in each panel), slot 0 on SD2: (emmc2), slot 1 on FD: (ufd1): rmfiles'
// slots, which MetalNext's card image maker shares
static const char *const s_pImageVolume[FMP_IMAGES] = {FMP_IMAGE_VOLUME0, FMP_IMAGE_VOLUME1};

extern "C" bool fmp_image_open (int nSlot, const char *pPath, char *pWhy, size_t nLen)
{
	CRMImage *pImage = nSlot >= 0 && nSlot < FMP_IMAGES ? RMImageSlot ((unsigned) nSlot) : 0;
	if (pImage == 0)
	{
		snprintf (pWhy, nLen, "no such slot");
		return false;
	}
	const u64 nStart = CTimer::GetClockTicks64 ();
	if (!pImage->Mount (pPath, s_pImageVolume[nSlot], pWhy, nLen))
	{
		fmp_log ("fm_image open \"%s\" slot %d failed: %s", pPath, nSlot, pWhy);
		return false;
	}
	fmp_log ("fm_image open \"%s\" slot %d sectors=%llu runs=%u ms=%u", pPath, nSlot,
		 (unsigned long long) pImage->GetSectors (), pImage->GetRuns (),
		 (unsigned) ((CTimer::GetClockTicks64 () - nStart) / 1000));
	return true;
}

extern "C" void fmp_image_close (int nSlot)
{
	CRMImage *pImage = nSlot >= 0 && nSlot < FMP_IMAGES ? RMImageSlot ((unsigned) nSlot) : 0;
	if (pImage != 0 && pImage->IsOpen ())
	{
		pImage->Unmount ();
		fmp_log ("fm_image close slot %d", nSlot);
	}
}

extern "C" int fmp_protection (const char *pPath)
{
	return (int) RMProtection (*pPath == '/' ? pPath + 1 : pPath);
}

extern "C" uint8_t fmp_load_u8 (const char *pKey, uint8_t nDefault)
{
	char Key[48];
	snprintf (Key, sizeof Key, "filecmd_%s", pKey);
	const char *p = CRMSettings::Get ()->GetString (Key, "");
	return *p != '\0' ? (uint8_t) atoi (p) : nDefault;
}

extern "C" void fmp_save_u8 (const char *pKey, uint8_t nValue)
{
	char Key[48], Value[8];
	snprintf (Key, sizeof Key, "filecmd_%s", pKey);
	snprintf (Value, sizeof Value, "%u", (unsigned) nValue);
	CRMSettings::Get ()->SetString (Key, Value);
	CRMSettings::Get ()->Save ();
}

extern "C" void fmp_get_setting (const char *pKey, char *pOut, size_t nLen)
{
	snprintf (pOut, nLen, "%s", CRMSettings::Get ()->GetString (pKey, ""));
}

extern "C" void fmp_set_setting (const char *pKey, const char *pValue)
{
	CRMSettings::Get ()->SetString (pKey, pValue);
	CRMSettings::Get ()->Save ();
}

extern "C" void fmp_exit (void)
{
	CFMHost::Get ()->Leave ();
}

// The video modes (F12): HDMI's the app's own (720p or 1080p at 50 or 60 Hz), composite's
// the four standards in either scan, the app's own
static const struct { const char *pName; unsigned nLines, nHz; } s_HDMIModes[] =
{
	{"HDMI 720p 50 Hz", 720, 50}, {"HDMI 720p 60 Hz", 720, 60}, {"HDMI 1080p 50 Hz", 1080, 50},
	{"HDMI 1080p 60 Hz", 1080, 60}, {"HDMI 576p 50 Hz", 576, 50}, {"HDMI 480p 60 Hz", 480, 60},
};

// run by the launcher in the card's root (not an app's folder, not standalone): its modes are the card's, as
// the launcher's SETTINGS' VIDEO (no 1080p, which the launcher doesn't draw)
static bool InLauncher (void)
{
	return strcmp (CRMApps::Slot (), "root") == 0 && !CRMApps::IsStandalone ();
}

// 480p and 576p only in a kernel that draws them (rmvideo's chooser modes: MetalNext's, the launcher's)
static bool HDMIModeShown (unsigned nLines, unsigned nHz)
{
	if (nLines == 1080 && InLauncher ()) return false;
	return    (nLines != 480 && nLines != 576)
	       || ((CRMVideo::GetChooserModes () & RMVIDEO_CHOOSE_SD) && CRMVideo::IsHDMIModeOffered (nLines, nHz));
}
static const struct { const char *pName; TRMVideoStandard Standard; boolean bInterlaced; } s_CompositeModes[] =
{
	{"PAL 288p", RMVideoPAL, FALSE}, {"PAL 576i", RMVideoPAL, TRUE}, {"PAL60 240p", RMVideoPAL60, FALSE},
	{"PAL60 480i", RMVideoPAL60, TRUE}, {"NTSC 4.43 240p", RMVideoNTSC443, FALSE},
	{"NTSC 4.43 480i", RMVideoNTSC443, TRUE}, {"NTSC 240p", RMVideoNTSC, FALSE}, {"NTSC 480i", RMVideoNTSC, TRUE},
};

extern "C" int fmp_video_modes (const char **ppNames, int nMax, int *pCurrent)
{
	*pCurrent = 0;
	int n = 0;
	if (CRMVideo::GetOutput () == RMVideoComposite)
	{
		for (const auto &M : s_CompositeModes)
		{
			if (n >= nMax) break;
			if (M.Standard == CRMVideo::GetShownStandard () && M.bInterlaced == CRMVideo::IsShownInterlaced ())
			{
				*pCurrent = n;
			}
			ppNames[n++] = M.pName;
		}
		return n;
	}
	for (const auto &M : s_HDMIModes)
	{
		if (n >= nMax) break;
		if (!HDMIModeShown (M.nLines, M.nHz)) continue;
		if (M.nLines == CRMVideo::GetHDMILines () && M.nHz == CRMVideo::GetDisplayHz ())
		{
			*pCurrent = n;
		}
		ppNames[n++] = M.pName;
	}
	return n;
}

extern "C" void fmp_video_choose (int nIndex)
{
	boolean bReboot = FALSE;
	if (CRMVideo::GetOutput () == RMVideoComposite)
	{
		if (nIndex < 0 || nIndex >= (int) (sizeof s_CompositeModes / sizeof s_CompositeModes[0])) return;
		CRMVideo::Choose (s_CompositeModes[nIndex].Standard, s_CompositeModes[nIndex].bInterlaced, &bReboot);
	}
	else
	{
		int i = -1;			// the nIndex-th mode shown
		for (int k = 0; k < (int) (sizeof s_HDMIModes / sizeof s_HDMIModes[0]) && nIndex >= 0; k++)
		{
			if (HDMIModeShown (s_HDMIModes[k].nLines, s_HDMIModes[k].nHz) && nIndex-- == 0) i = k;
		}
		if (i < 0) return;
		if (InLauncher ())			// the card's mode, as the launcher's SETTINGS
		{
			CRMVideo::ChooseHDMI (s_HDMIModes[i].nHz, &bReboot, s_HDMIModes[i].nLines);
		}
		else
		{
			CRMVideo::ChooseAppHDMI (s_HDMIModes[i].nLines, s_HDMIModes[i].nHz, &bReboot);
		}
	}
	if (bReboot)
	{
		CFMHost::Get ()->VideoReboot ();
	}
}

extern "C" const char *fmp_video_name (void)
{
	CRMVideo::Describe (&s_VideoName);
	return s_VideoName;
}
