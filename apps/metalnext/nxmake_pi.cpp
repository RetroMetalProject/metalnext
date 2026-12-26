// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// MetalNext's card images on the Pi (nxmake.h): rmfiles' two image slots (SD2:, FD:; FILES' File Commander shares
// them, and nothing else is open meanwhile), the progress screen and Esc (emu_platform), Circle's log and clock.
#include "nxmake.h"

#include <circle/logger.h>
#include <circle/timer.h>

#include "rmimagedevice.h"

static CRMImage *Slot (unsigned nSlot)		{ return RMImageSlot (nSlot); }	// the device registered at the first call
static void Show (const emu_progress_t *pProgress)	{ emu_progress (pProgress); }
static bool Cancel (void)			{ return emu_progress_cancel (); }
static void Log (const char *pLine)		{ CLogger::Get ()->Write ("nxmake", LogNotice, "%s", pLine); }
static unsigned Ms (void)			{ return (unsigned) (CTimer::GetClockTicks64 () / 1000); }

// Registered as the kernel starts: a plain static (nxui.cpp's s_Maker), set before any constructor could clear it
static struct TMakeInit
{
	TMakeInit (void)	{ NxMakeSetHost ({Slot, {RMIMAGE_VOLUME, RMIMAGE_VOLUME2}, Show, Cancel, Log, Ms}); }
} s_MakeInit;
