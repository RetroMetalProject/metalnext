// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmfan: the Pi 5's fan connector (a case fan, the Active Cooler), switched by the SoC's temperature:
// full on from 65 °C, off at 55 °C, checked every 2 s by a task of its own. The connector is the RP1's
// GPIO45, active low (Circle's gpiofanpin=45, lib/cputhrottle.cpp); nothing drove it before.
// Circle's own way, gpiofanpin= in cmdline.txt, would reach the Pi 3 and 4 kernels of the same
// folder too, start the fan only at socmaxtemp, and leave out the launcher.
//
// Start once from the app's Initialize (CRMBoot::Keys does, and emu_platform's BootKeys); nothing on the Pi 3 and 4.
// The link's `fan` (registered once the link is up): the state, the temperature; `fan on|off|auto` this boot only.
#ifndef RM_RMFAN_H
#define RM_RMFAN_H

#include <circle/types.h>

class CRMFan
{
public:
	static void Start (void);
	static boolean IsOn (void);		// FALSE on the Pi 3 and 4
};

#endif
