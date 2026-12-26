// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// MetalNext's card images (nxmake.cpp): made from System/Next's files and resized, through FatFs only, so the PC's
// test (host/nxmaketest.cpp) runs the same code as the Pi. The platform gives the two image slots, the progress screen
// and Esc (nxmake_pi.cpp on the Pi); NxMakeSetHost registers the maker with the screens (NxUISetMaker).
#ifndef METALNEXT_NXMAKE_H
#define METALNEXT_NXMAKE_H

#include "emu_platform.h"
#include "rmimage.h"
#include "nxmaker.h"

struct TNxMakeHost
{
	CRMImage *(*Slot) (unsigned nSlot);	// 0: the image written (Volume[0]); 1: the one copied from (Volume[1])
	const char *Volume[2];			// FatFs's volumes over the slots: "SD2:", "FD:"
	void (*Show) (const emu_progress_t *pProgress);
	bool (*Cancel) (void);			// Esc (a pad's B) since the last call; called every 64 KB
	void (*Log) (const char *pLine);
	unsigned (*Ms) (void);			// a millisecond clock, for the log
};

void NxMakeSetHost (const TNxMakeHost &rHost);
const TNxMaker &NxMaker (void);			// the PC's test calls it directly

#endif
