// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// File Commander's keys by name, as the ESP32 version's `tools/filecmd keys`: for the link's
// `fm key` on the Pi and the drafts' scripts on the PC. A name is a key with any of the prefixes ctrl+,
// shift+, alt+ ("ctrl+f3", "alt+t", "shift+f4"): f1..f12, enter, kpenter, esc, tab, bksp, space, ins,
// del, home, end, pgup, pgdn, up, down, left, right, kp+, kp-, kp*, or one character as a US keyboard
// types it ("a", "A" is shift+a, ".", "/"); or a pad's input: pad:up, pad:down, pad:left, pad:right,
// pad:a (south or Start), pad:b, pad:x, pad:y, pad:l1, pad:r1, pad:select, pad:home.
#ifndef FM_FMKEYS_H
#define FM_FMKEYS_H

#include "fm_platform.h"

bool FMKeyFromName (const char *pName, ui_input_t *pInput);	// false: no such key
int FMKeyFromChar (char c, ui_input_t *pInput);		// a character typed: 1, or 0 if none

#endif
