// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// RaspMetal: a machine's own screens, drawn and driven by its app (MetalNext's: the outer
// screen with its sections, the inner menu and a long load's progress in its look). emu_platform keeps the frame
// loop, the video, the sound, the input and the link, and asks these; a machine without them (.ui NULL) keeps
// emu_screens.cpp's picker and menu. Written so that the screens can move into emu_platform for every machine later.
//
//
// Two modes: outer, the machine's screens with nothing running; inner, a game (a program, an image) running, its menu
// over it. EXIT TO MENU (the platform's row) stops the game and goes back to the outer screen.
#ifndef RM_EMU_UI_H
#define RM_EMU_UI_H

#include <stddef.h>
#include "rmui.h"
#include "emu_screens.h"
#include "emu_platform.h"
#include "rminputui.h"
#include "rmnetui.h"				// INPUT's section, every app's (RaspMetal)

// A setting the platform owns (the video, the picture, the players...), shown in the machine's settings
struct TEmuUISetting
{
	const char	*pLabel;	// "VIDEO", "PLAYER 1"
	const char	*pValue;	// "HDMI 720p50", "8BitDo Ultimate 2C", "none"
	const char	*pNote;		// "USB port 2.2", or 0
	bool		bChange;	// left and right change it (shown as < value >)
	bool		bFollow;	// the selection follows a change to the next or previous row (a pad moved)
	bool		bGap;		// a gap above it: a new group
	const char	*pAsk;		// the question while it is selected (the status line: "ENTER to switch"), or 0
};

// rmvideo's question after a video switch (RaspMetal: a dialog, not a line): the machine's
// screens draw it over whatever they show (the outer screen, the inner menu)
struct TEmuUIKeep
{
	const char	*pMode;		// on the screen now: "HDMI 1080p50", "NTSC 240p"
	const char	*pOld;		// what comes back: "HDMI 720p50"
	int		nSeconds;	// until it comes back
	int		nTotal;		// the question's whole time (10)
};

struct TEmuUIFrame
{
	TRMSurface	Full;		// HDMI: the frame; composite: the logical surface (720 x 240 or 288; 480, 576
					// interlaced), presented into the TV's frame by the platform
	bool		bComposite;	// the TV's frame (RaspMetal): composite, or HDMI 480p or 576p
	bool		b50;		// a 50 Hz composite standard (288 lines)
	bool		bOverscan;	// with bComposite: composite, a CRT's margins; else HDMI 480p or 576p, a flat panel's
					// (3.5 % a side: RaspMetal)
	bool		bLaunched;	// started from RaspMetal's launcher (else standalone)
	const char	*pVideo;	// this output's mode: "HDMI 720p50", "PAL"
	const char	*pMessage;	// the platform's line (a load's failure, a question before a switch), or 0
	const TEmuUIKeep *pKeep;	// rmvideo's question after a switch, or 0
	const char	*pBuild;	// "28084bf"
	const char	*pBoard;	// "Pi 3 Model B+"
	const TEmuUISetting *pSettings;	// the platform's settings, in order
	int		nSettings;
	int		nInput;		// the first nInput of them are INPUT's own rows (the machine's: BUTTONS), the rest
					// SETTINGS' (RaspMetal)
	// INPUT (RaspMetal): rminputui's section, the devices filled by the platform (CRMInputHost) and the
	// machine's own rows after them; the screens draw it, its keys go to RMInputKey, its actions back as EmuUIInput
	TRMInputModel	*pInput = 0;
	TRMInputState	*pInputState = 0;
	// NETWORK (RaspMetal): rmnetui's model, filled by the platform (CRMNetHost); its keys go back as EmuUINet.
	// 0: no network in this build. nCardChanges: counts the card's changes (the file server's, File Commander's): the
	// lists read again
	TRMNetModel	*pNet = 0;
	unsigned	nCardChanges = 0;
	// ABOUT's technical page (RaspMetal): rows filled by the platform once a second while
	// bShown (the screens set it: ABOUT's second page on screen); 0: no page, Enter does nothing on ABOUT
	struct TEmuInfo	*pInfo = 0;
};

// A row of ABOUT's technical page: a heading (pHeading not 0), or a label and its value
struct TEmuInfoRow
{
	const char	*pHeading;	// "BOARD", or 0
	const char	*pLabel;	// "MODEL"
	const char	*pValue;	// "Raspberry Pi 5 Model B rev 1.0 (a04171)"
};
struct TEmuInfo
{
	const TEmuInfoRow *pRows;
	int		nRows;
	bool		bShown;		// set by the screens: the page is on screen (the platform refreshes it once a second)
};

enum TEmuUIAction
{
	EmuUINone,		// nothing to do (the screen redrawn if it said so)
	EmuUIStart,		// start the game at the card path given
	EmuUISetting,		// a platform's setting: changed by nDelta (-1, +1), or 0 for Enter
	EmuUIRun,		// the machine's full-screen tool (MetalNext's FILES: File Commander): emu_ui's run
	EmuUILeave,		// the selection left the setting nRow (another row, another section): a choice not applied
				// there goes back (RaspMetal)
	EmuUILauncher,		// back to the launcher, asked once more already (RaspMetal: Esc at the top)
	EmuUIInput,		// INPUT's action (rAct.Input), carried out by the platform (RaspMetal)
	EmuUINet		// a key for NETWORK (rAct.nNetKey), carried out by the platform (RaspMetal)
};

// What a machine's full-screen tool gets while it runs (emu_ui's run; MetalNext's FILES, File Commander): the platform's
// loop waits, and the tool reads the input and draws itself until it is left. Nothing is running (the outer screen)
class CRMInput;
class CRMLink;

struct TEmuUIHost
{
	TRMSurface	Frame;		// the display's frame, shown as drawn: HDMI 1280 x 720 or 1920 x 1080; composite the
					// firmware's 720 x 480 or 576 (not the screens' logical surface: the tool fills it)
	CRMInput	*pInput;	// its pads' menu keys off; the tool reads keys, pads and mice itself
	CRMLink		*pLink;		// or 0 (standalone without devlink.txt): for the tool's own commands (registered once)
	bool		bCard;		// the card is mounted
	void		(*pPump) (void);	// often (every few ms): the platform's housekeeping (the CPU's clock)
	void		(*pExit) (void);	// rminput's exit gesture: to the launcher (does not return); 0 standalone
	void		(*pReboot) (void);	// rmvideo asked a boot (a video mode): back into this app (does not return)
};

struct TEmuUIAct
{
	char		Start[256];	// EmuUIStart: the card path
	int		nRow;		// EmuUISetting: the setting (pSettings's index)
	int		nDelta;
	TRMInputAction	Input;		// EmuUIInput
	unsigned	nNetKey;	// EmuUINet
};

struct emu_ui
{
	// At boot, once: the last game run ("METALNEXT/celeste.nex", "" for none) and whether F12, Esc or a pad's Home
	// was held as the app started (the way out of an image that hangs). EmuUIStart: run start now
	int (*open) (const char *pLast, bool bStay, char *pStart, size_t nStart);
	// The outer screen: drawn into rFrame.Full (the screens choose their own safe area)
	void (*draw) (const TEmuUIFrame &rFrame);
	// A key in the outer screen (rminput's): EmuUIStart, EmuUISetting or EmuUINone, rAct saying more; rFrame what was
	// last drawn (its settings)
	int (*key) (unsigned nKey, const TEmuUIFrame &rFrame, TEmuUIAct &rAct);
	// The inner menu over the paused game, the platform's rows in the machine's look; pRect gets the panel's x, y,
	// width and height in rFrame.Full, then rmvideo's dialog's (pKeep; its width 0 without it): composite presents only those
	void (*menu) (const TEmuUIFrame &rFrame, const TEmuMenuModel &rModel, int *pRect);
	// A long load's notice (emu_progress)
	void (*progress) (const TEmuUIFrame &rFrame, const emu_progress_t &rProgress);
	// After key's EmuUIRun: the full-screen tool, until it is left; the outer screen is drawn again afterwards (0: none)
	void (*run) (const TEmuUIHost &rHost);
	// The inner menu's CONTROLS:
	// the machine's keys and pads, page nPage of nControlsPages, drawn into rFrame.Full (0: no CONTROLS row)
	void (*controls) (const TEmuUIFrame &rFrame, int nPage);
	int nControlsPages;
};

#endif
