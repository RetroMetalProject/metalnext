// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmapps: switching apps by a boot file and a reboot.
// config.txt ends with "include app.txt"; app.txt holds "os_prefix=APPS/<name>/" to boot that app's
// folder, or nothing to boot the root (the launcher; in phase 0, Circle's network bootloader).
//
// Link commands: apps, slot, launch <name>, exit. Each app folder's cmdline.txt carries
// "rmapp=<name>", so a kernel knows which folder it was booted from (Slot ()).
//
// Needs the card mounted (components/rmfiles).
#ifndef RM_RMAPPS_H
#define RM_RMAPPS_H

#include <circle/string.h>
#include <circle/types.h>

#include "rmfiles.h"
#include "rmlink.h"

#define RMAPPS_FOLDER		"APPS"
#define RMAPPS_NAME_MAX		32

#if RASPPI == 3
#define RMAPPS_KERNEL		"kernel8.img"
#elif RASPPI == 4
#define RMAPPS_KERNEL		"kernel8-rpi4.img"
#else
#define RMAPPS_KERNEL		"kernel_2712.img"
#endif

class CRMApps
{
public:
	CRMApps (CRMFiles *pFiles);

	void Register (CRMLink *pLink);

	// Write app.txt for the app `pName` (0: the root), checking first that its folder has a kernel
	// for this model, with the app's own video modes if it has them (APPS/<name>/video.txt's HDMI and
	// composite lines, written by components/rmvideo). The caller reboots afterwards.
	boolean SetNext (const char *pName, CString *pError);

	// The folder this kernel was booted from: cmdline.txt's rmapp=<name>, or "root"
	static const char *Slot (void);

	// RaspMetal: this kernel is an app booted from the card's root, with no launcher on the
	// card (MetalNext's standalone card). Set by the app, before components/rmvideo is first asked
	// anything: the link's exit is refused (there is nowhere to go), and the app's own video modes
	// are the root's app.txt (components/rmvideo), read by the firmware at every boot
	static void SetStandalone (boolean bOn)	{ s_bStandalone = bOn; }
	static boolean IsStandalone (void)	{ return s_bStandalone; }

	// Folder names: letters, digits, '-' and '_', up to RMAPPS_NAME_MAX
	static boolean ValidName (const char *pName);

private:
	static boolean CmdApps (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdSlot (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdLaunch (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdExit (int argc, char **argv, CString *pReply, void *pParam);

private:
	CRMFiles	*m_pFiles;
	CRMLink		*m_pLink;

	static boolean	s_bStandalone;
};

#endif
