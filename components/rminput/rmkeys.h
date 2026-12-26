// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rminput's key codes (GetKey's), in a header of their own without Circle, so portable screens (MetalNext's nxui.cpp,
// and its PC drafts) take the same keys.
#ifndef RM_RMKEYS_H
#define RM_RMKEYS_H

// Printable ASCII keys are their own code (letters lower case); the rest from 0x100
enum TRMKey
{
	RMKeyNone	= 0,
	RMKeyUp		= 0x100,
	RMKeyDown,
	RMKeyLeft,
	RMKeyRight,
	RMKeyPageUp,
	RMKeyPageDown,
	RMKeyHome,
	RMKeyEnd,
	RMKeyEnter,
	RMKeyEscape,
	RMKeyTab,
	RMKeyBackspace,
	RMKeyDelete,
	RMKeyInsert,
	RMKeyF1,
	RMKeyF12	= RMKeyF1 + 11,
	RMKeyBackTab,		// a pad's LB, a keyboard's Shift+Tab: Tab the other way (RB is Tab)
	RMKeyCtrlLeft,		// Ctrl+Left, Ctrl+Right: the previous, the next section
	RMKeyCtrlRight,
	RMKeyLimit
};

#endif
