// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// RaspMetal: every machine's FILES on the Pi, MetalNext's nxfiles.cpp made general:
// File Commander (components/filecmd: fm.c and its Pi host, as the filecmd app runs it) in the look's metal palette
// (FMScreenSetLook (1)), full screen from the outer screen, where nothing is running. emu_platform hands over the
// display's frame and its input (emu_ui's run) and waits; F10, the menu's Exit or a pad's Home held 2 s come back to FILES.
//
// File Commander's settings are the card's (its text size, filecmd_mode_*, shared with the filecmd app); a video mode
// chosen with its F12 reboots the app into FILES (the outer screen remembered the section), where rmvideo asks to keep
// it. Its images open on rmfiles' slots (SD2:).
#include "emu_outer.h"

#include <circle/logger.h>
#include <stdlib.h>

#include "fmhost.h"
#include "fmscreen.h"
#include "rmsettings.h"
#include "rmvideo.h"

static const char From[] = "emu_files";

class CEmuFilesHost : public CFMHost
{
public:
	CEmuFilesHost (const TEmuUIHost &rHost)	: CFMHost (rHost.pInput), m_Host (rHost) {}

	void Set (const TEmuUIHost &rHost)	{ m_Host = rHost; SetFrame (rHost.Frame); SetCard (rHost.bCard); }

	void Housekeeping (void) override	{ if (m_Host.pPump != 0) m_Host.pPump (); }
	void Leave (void) override		{ fm_leave (); }	// back to FILES (fm_run returns)
	void ExitGesture (void) override	{ if (m_Host.pExit != 0) m_Host.pExit (); }	// launched: the launcher
	void VideoReboot (void) override	{ m_Host.pReboot (); }

private:
	TEmuUIHost	m_Host;
};

static CEmuFilesHost *s_pHost;

static void Run (const TEmuUIHost &rHost)
{
	if (s_pHost == 0)
	{
		// this boot's output and File Commander's mode on it (F11, saved), the composite centring the Next games use
		// (the card's cvbs_x, cvbs_y), as the filecmd app's kernel sets them; the look's metal palette
		TFMScreenSetup Setup = {FMOutput720, false, false, 0, 0, false};
		if (CRMVideo::IsTVFrame ())	// composite, or HDMI 480p or 576p: the TV's frame
		{
			Setup.Output = FMOutputComposite;
			Setup.bPAL = CRMVideo::GetDisplayHz () == 50;
			Setup.bInterlaced = CRMVideo::IsTVFullLines ();
			Setup.bHDMI = CRMVideo::GetOutput () != RMVideoComposite;
			if (!Setup.bHDMI)	// the TV's centring is composite's
			{
				Setup.nPosX = atoi (CRMSettings::Get ()->GetString ("cvbs_x", "0"));
				Setup.nPosY = atoi (CRMSettings::Get ()->GetString ("cvbs_y", "0"));
			}
		}
		else if (CRMVideo::GetHDMILines () == 1080)
		{
			Setup.Output = FMOutput1080;
		}
		FMScreenSetLook (1);
		FMScreenSetup (Setup, 0);
		FMScreenSetup (Setup, fmp_load_u8 (FMScreenModeKey (), 0));
		int nWidth, nHeight;
		FMScreenFrameSize (&nWidth, &nHeight);
		if (nWidth != rHost.Frame.nWidth || nHeight != rHost.Frame.nHeight)
		{
			CLogger::Get ()->Write (From, LogError, "File Commander wants %dx%d, the frame is %dx%d", nWidth, nHeight,
						rHost.Frame.nWidth, rHost.Frame.nHeight);
			return;
		}
		s_pHost = new CEmuFilesHost (rHost);
		s_pHost->Register (rHost.pLink);
	}
	s_pHost->Set (rHost);
	s_pHost->Run ();
}

static struct TFilesInit
{
	TFilesInit (void)	{ EmuOuterSetFiles (Run); }
} s_FilesInit;
