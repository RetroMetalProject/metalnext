// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// The card's protected files: rmfiles' rule, in a header of its own so that code
// without Circle (File Commander's PC drafts) applies the same one. A path from the card's
// root, without the leading '/': 0 an ordinary file; 1 a firmware file (never written or removed); 2 a
// boot file (written only with force, never removed); 3 wpa_supplicant.conf, the Wi-Fi keys (never read,
// written only with force, never removed). Only the root's files are protected, and two of its folders
// with what is in them: overlays/ as the firmware's (the Pi 5's device-tree
// overlay, as the root's device trees), firmware/ as a boot file (the Wi-Fi chips').
#ifndef RM_RMPROTECT_H
#define RM_RMPROTECT_H

#include <string.h>

static inline int RMProtectEqualNoCase (const char *a, const char *b)
{
	for (; *a != '\0' && *b != '\0'; a++, b++)
	{
		char x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a;
		char y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
		if (x != y) return 0;
	}

	return *a == *b;
}

// The path is the root's folder pFolder (lower case), or inside it
static inline int RMProtectInFolder (const char *pRelative, const char *pFolder)
{
	for (; *pFolder != '\0'; pRelative++, pFolder++)
	{
		const char c = *pRelative >= 'A' && *pRelative <= 'Z' ? *pRelative + 32 : *pRelative;
		if (c != *pFolder) return 0;
	}

	return *pRelative == '\0' || *pRelative == '/';
}

static inline unsigned RMProtection (const char *pRelative)
{
	if (RMProtectInFolder (pRelative, "overlays")) return 1;
	if (RMProtectInFolder (pRelative, "firmware")) return 2;
	if (strchr (pRelative, '/') != 0)
	{
		return 0;	// only the root's files are the firmware's
	}

	static const char *s_Firmware[] = {"bootcode.bin", "start.elf", "start4.elf", "start_cd.elf",
		"start4cd.elf", "fixup.dat", "fixup4.dat", "fixup_cd.dat", "fixup4cd.dat",
		"LICENCE.broadcom", "COPYING.linux", 0};
	static const char *s_Boot[] = {"config.txt", "cmdline.txt", "kernel8.img", "kernel8-rpi4.img",
		"kernel_2712.img", "armstub8-rpi4.bin", "raspmetal.txt", 0};

	for (unsigned i = 0; s_Firmware[i] != 0; i++)
	{
		if (RMProtectEqualNoCase (pRelative, s_Firmware[i])) return 1;
	}
	const size_t nLength = strlen (pRelative);	// the boards' device trees
	if (nLength > 4 && RMProtectEqualNoCase (pRelative + nLength - 4, ".dtb")) return 1;
	if (RMProtectEqualNoCase (pRelative, "wpa_supplicant.conf")) return 3;	// the Wi-Fi keys
	for (unsigned i = 0; s_Boot[i] != 0; i++)
	{
		if (RMProtectEqualNoCase (pRelative, s_Boot[i])) return 2;
	}

	return 0;
}

#endif
