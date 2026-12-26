// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// File Commander's screen, shared by the Pi's kernel and the PC's drafts: the modes of each
// output, the canvas fm.c draws its cells into (fm_platform.h's fmp_cell, fmp_fill, fmp_get_layout,
// fmp_set_mode), and putting what changed into the frame shown.
//
//   HDMI 720p (1280 x 720), Terminus Bold: 10 x 20 (128 x 36 cells), 8 x 16 (160 x 45), 16 x 32 (80 x 22)
//   HDMI 1080p (1920 x 1080): 16 x 32 (120 x 33), 12 x 24 (160 x 45), 12 x 24 at 2x (80 x 22)
//   composite (the firmware's 720 x 480 or 576 frame): the launcher's logical 720 x 240 (288 in
//     PAL; twice that interlaced), a pixel a sample, 72 columns of VGA 8 x 8 (Terminus Bold 8 x 16
//     interlaced); or 480 wide, 1.5 samples a pixel, 48 columns; each in colour or greys. 26 rows at
//     60 Hz, 30 in PAL; moved by the card's cvbs_x (2 samples a step) and cvbs_y (a line)
#ifndef FM_FMSCREEN_H
#define FM_FMSCREEN_H

#include "rmui.h"

enum TFMOutput
{
	FMOutput720,
	FMOutput1080,
	FMOutputComposite
};

struct TFMScreenSetup
{
	TFMOutput	Output;
	bool		bPAL;		// composite: 288 lines (else 240)
	bool		bInterlaced;	// composite
	int		nPosX, nPosY;	// composite: the TV's centre, as the Next games' (cvbs_x, cvbs_y)
	bool		bHDMI;		// FMOutputComposite on HDMI 480p or 576p: the TV's frame, no stripes
};

// The colours (before FMScreenSetup): 0 File Commander's, mc's on the launcher's palette; 1 MetalNext's metal
void FMScreenSetLook (int nLook);
// This boot's output and the mode to start in (the saved one; out of range: the first)
void FMScreenSetup (const TFMScreenSetup &rSetup, int nMode);
// The frame this output shows: HDMI 1280 x 720 or 1920 x 1080; composite 720 x 480 or 576
void FMScreenFrameSize (int *pWidth, int *pHeight);
// The canvas's rows changed since the last call (all: every row) into the frame; whether any was
bool FMScreenPresent (const TRMSurface &rFrame, bool bAll);
// The settings key of this output's mode: "mode_720", "mode_1080", "mode_cvbs"
const char *FMScreenModeKey (void);
// rmvideo's question in a band at the foot of the frame, over the picture (as the Next games' kernel
// draws it): on HDMI in the launcher's 20 x 10 letters, on composite in 8 x 8 above the TV's safe edge
void FMScreenPrompt (const TRMSurface &rFrame, const char *pText);
// Whether this mode is one of composite's greys (the Pi's kernel then turns the colour burst off,
// rmvideo's SetMonochrome)
bool FMScreenIsMono (void);
// The 8 x 8 font, for the log shown after a panic or a stall
const TRMFont &FMScreenSmallFont (void);

#endif
