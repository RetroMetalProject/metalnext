// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// MetalNext: the lean ZX Spectrum Next emulator on components/emu_platform. The machine is
// machine/metalnext.c, the core components/metalnext.
#include <circle/startup.h>

#include "emu_platform.h"

extern "C" const emu_machine_t METALNEXT_MACHINE;

int main (void)
{
	if (emu_platform_run (&METALNEXT_MACHINE) == 1)
	{
		reboot ();
		return EXIT_REBOOT;
	}
	halt ();
	return EXIT_HALT;
}
