// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// File Commander's host on the Pi (MetalNext's FILES): what a Circle kernel needs to run
// fm.c, shared by the filecmd app and MetalNext. It gives fm.c its platform (fm_platform.h): the keyboards, pads and
// mice as one input queue (as the ESP32's input.c), the frame its cells are presented into, rmvideo's question drawn
// over them, the link's `fm`, the card, the settings, the SD images and the video modes. The kernel gives it rminput
// and the frame, and does what differs between apps (the subclass's): its housekeeping, leaving, rebooting.
//
// Circle's scheduler is cooperative: fm.c runs on the main task and calls the host for input, which is where
// everything else runs (USB, the link, rmvideo's question, the kernel's housekeeping).
#ifndef RM_FMHOST_H
#define RM_FMHOST_H

#include <circle/string.h>
#include <circle/types.h>
#include "fm_platform.h"
#include "rmui.h"

class CRMInput;
class CRMLink;

#define FM_QUEUE	64

class CFMHost
{
public:
	CFMHost (CRMInput *pInput);
	virtual ~CFMHost (void);

	// The frame fm.c's cells go into, shown as drawn (HDMI 1280 x 720 or 1920 x 1080; composite the firmware's 720 x
	// 480 or 576: fmscreen.cpp's FMScreenFrameSize), and whether the card is mounted
	void SetFrame (const TRMSurface &rFrame)	{ m_Frame = rFrame; m_bRedraw = true; }
	const TRMSurface &GetFrame (void) const		{ return m_Frame; }
	void SetCard (bool bReady)			{ m_bCard = bReady; }

	void Register (CRMLink *pLink);		// the link's `fm` (once)

	// fm.c until it is left (F10, the menu's Exit, a pad's Home held 2 s); what is held or was typed before it
	// started reaches it only once let go
	void Run (void);
	bool IsRunning (void) const		{ return m_bRunning; }

	unsigned GetPumps (void) const		{ return m_nPumps; }	// for a stall watch: grows while input is read

	static CFMHost *Get (void)		{ return s_pThis; }

	// fm_platform.h's
	void Present (void);
	bool Input (ui_input_t *pInput, int nWaitMs);
	void Unget (const ui_input_t *pInput);
	bool IsCardReady (void) const		{ return m_bCard; }

	// What the app does (fm_platform.h's fmp_exit and fmp_video_choose come here too)
	virtual void Housekeeping (void) {}	// every pump (5 ms at most): the CPU's clock, a watchdog
	virtual void Leave (void) = 0;		// F10, the menu's Exit, Home held 2 s: the launcher (filecmd, no return) or
						// back to the app's own screens (fm_leave, returns)
	virtual void ExitGesture (void) = 0;	// rminput's (Select + Start held; Esc or F12): the launcher, or nothing
	virtual void VideoReboot (void) = 0;	// a video mode that needs a boot: back into the app (no return)

private:
	void Pump (void);			// the devices, rmvideo's question, the app's housekeeping: often
	void Keys (u64 nNow);
	void Pads (u64 nNow);
	void Mouse (void);
	void Post (int nKey, u8 nMods, int nPad, u64 nAt = 0);
	void PostInput (const ui_input_t &rInput, u64 nAt = 0);
	void Flush (void);			// before a run: what was typed, moved or held until now is not fm.c's
	static boolean CmdFM (int argc, char **argv, CString *pReply, void *pParam);

private:
	CRMInput		*m_pInput;
	TRMSurface		m_Frame;	// shown as it is drawn (fm.c draws only the cells that change)
	bool			m_bCard;
	bool			m_bRunning;
	int			m_nMono;	// the colour burst as last set: 1 off, 0 on, -1 not yet

	// the input queue: keys and pad inputs, each not before its time (the link's keys come spaced)
	struct TEvent
	{
		ui_input_t	Input;
		u64		nAt;
	};
	TEvent			m_Queue[FM_QUEUE];
	unsigned		m_nIn, m_nOut;
	ui_input_t		m_Unget[8];
	unsigned		m_nUnget;
	u64			m_nLastPump, m_nLastQueued;
	u8			m_Swallow[32];	// keys held when rmvideo's question ended (or fm.c started): not fm.c's until let go
	unsigned		m_nRepeatKey;	// the key held repeats (0: none)
	u64			m_nRepeatAt;
	u32			m_nPadsLast;	// the pads' buttons (the stick as the d-pad) at the last pump
	u32			m_nPadsIgnored;	// held at the start or after the question: no press until let go
	u64			m_nDirAt[4];	// the d-pad's next repeat
	bool			m_bStartAlone, m_bSelectAlone;
	u64			m_nHomeSince;	// held since (0: not held)
	float			m_fPtrX, m_fPtrY;	// the mouse's pointer, in canvas pixels (R9)
	int			m_nPtrCellX, m_nPtrCellY;	// its cell at the last mouse input
	unsigned		m_nMouseButtons;

	// rmvideo's question ("...: Enter to keep it (7 s)"), drawn over the screen
	bool			m_bAsking;
	CString			m_Prompt;
	CString			m_Shown;	// the prompt last drawn
	bool			m_bRedraw;	// the whole canvas into the frame at the next present

	// the link's `fm`: the state, asked of the main task at its next present
	volatile bool		m_bStateWanted, m_bStateReady;
	char			m_State[1024];

	unsigned		m_nPresentUsMax;	// the slowest present since the link last asked
	unsigned		m_nPumps;

	static CFMHost		*s_pThis;
};

#endif
