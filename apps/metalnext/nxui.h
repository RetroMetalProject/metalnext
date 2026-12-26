// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// MetalNext's own screens (the look: Metal with the Spectrum
// 128's stripes): the outer screen's sections (GAMES, NEXTZXOS, FILES, INPUT, SETTINGS, ABOUT), the inner menu's panel and a
// long load's notice, through emu_platform's emu_ui hook; emu_platform's screens (emu_outer.h)
// with MetalNext's own ways. Portable: the Pi's kernel and the PC's drafts (host/draft.cpp) draw with the same code;
// only the card differs (EmuOuterSetCard: emu_card.cpp's on the Pi). FILES is emu_files.cpp's (EmuOuterSetFiles).
#ifndef METALNEXT_NXUI_H
#define METALNEXT_NXUI_H

#include <string>
#include <vector>
#include "emu_ui.h"
#include "nxmaker.h"					// the card image maker's side (nxmake.cpp)


extern "C" const struct emu_ui metalnext_ui;

#endif
