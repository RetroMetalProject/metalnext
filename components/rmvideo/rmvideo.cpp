// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmvideo: see rmvideo.h. The VEC's register offsets are from the Linux driver's register list
// (drivers/gpu/drm/vc4/vc4_vec.c), as facts; no code is taken from it.
#include "rmvideo.h"

#include <circle/bcm2835.h>
#include <circle/bcmframebuffer.h>
#include <circle/bcmpropertytags.h>
#include <circle/koptions.h>
#include <circle/logger.h>
#include <circle/machineinfo.h>
#include <circle/memio.h>
#include <circle/synchronize.h>
#include <circle/timer.h>
#include <circle/util.h>
#include "rmapps.h"
#include "rmfatfs.h"
#include "rminput.h"
#include "rmsettings.h"

static const char From[] = "rmvideo";

static const char BootTmp[] = "SD:/video.tmp";

// The framebuffer's "get display ID" (the firmware's mailbox; Linux's RPI_FIRMWARE_FRAMEBUFFER_GET_DISPLAY_ID) and the IDs
#define PROPTAG_GET_DISPLAY_ID	0x00040016
#define DISPLAY_ID_HDMI0	2
#define DISPLAY_ID_COMPOSITE	3
#define DISPLAY_ID_HDMI1	7

// The composite encoder: Pi 1-3 and Zero at bus address 0x7E806000, the Pi 4 at 0x7EC13000 (the bcm2711 device tree)
#if RASPPI <= 3
#define VEC_BASE		(ARM_IO_BASE + 0x806000)
#elif RASPPI == 4
#define VEC_BASE		(ARM_IO_BASE + 0xC13000)
#endif
#define VEC_LAST		0x220		// the highest register offset we touch

// the pixel valve that feeds the encoder (Linux's vc4_crtc.c, vc4_regs.h, v6.14): number 2 at 0x7E807000 on the
// Pi 3, number 3 at 0x7EC12000 on the Pi 4 (the firmware's device trees). The blank samples and lines round the picture
#if RASPPI <= 3
#define PV_BASE			(ARM_IO_BASE + 0x807000)
#elif RASPPI == 4
#define PV_BASE			(ARM_IO_BASE + 0xC12000)
#endif
#define PV_HORZA		0x0C		// 31:16 the blank samples left of the picture, 15:0 the sync
#define PV_HORZB		0x10		// 31:16 the blank samples right of it, 15:0 the picture's
#define PV_VERTA		0x14		// the same in lines: above, the sync
#define PV_VERTB		0x18		// below, the picture's
#define PV_VERTA_EVEN		0x1C		// interlaced: the other field's
#define PV_VERTB_EVEN		0x20
#define PV_LAST			0x34

#if RASPPI >= 5
static unsigned MeasureHVSPeriod (unsigned nChannel);	// the Pi 5's real rate (the HVS, below)
static unsigned s_nDDCPort = 0;				// the HDMI port whose DDC gives the EDID: the firmware's display's
#endif

#define VEC_CONFIG0		0x104		// bits 1:0 the colour standard, bit 6 the black-level set-up,
						// bit 7 chroma off, bit 8 the burst off
#define VEC_FREQ3_2		0x180		// the custom subcarrier word's top 16 bits
#define VEC_FREQ1_0		0x184		// its bottom 16 bits
#define VEC_CONFIG1		0x188		// bit 0: use the custom subcarrier
#define VEC_CONFIG2		0x18C		// bit 15: progressive scan
#define VEC_PROG_SCAN		(1 << 15)
#define VEC_STD_NTSC		0
#define VEC_STD_PAL		1		// B, D, G, H, I: 625 lines
#define VEC_STD_PAL_M		2
#define VEC_STD_PAL_N		3		// 625 lines
#define VEC_SETUP		(1 << 6)
#define VEC_CHRDIS		(1 << 7)
#define VEC_BURDIS		(1 << 8)
#define VEC_CUSTOM_FREQ		(1 << 0)
#define FSC_443			0x2A098ACBU	// 4.43361875 MHz x 2^32 / 27 MHz

static const struct
{
	const char		*pName;
	unsigned		nProgressive;	// config.txt's sdtv_mode: 16 NTSC 240p, 18 PAL 288p
	unsigned		nInterlaced;	// 0 NTSC 480i, 2 PAL 576i
	const char		*pLabel;
}
Standards[RMVideoStandards] =
{
	{"ntsc",	16, 0, "NTSC, 60 Hz"},
	{"pal",		18, 2, "PAL, 50 Hz"},
	{"ntsc443",	16, 0, "NTSC 4.43, 60 Hz (booted as NTSC, the VEC rewritten after boot)"},
	{"pal60",	16, 0, "PAL60, 60 Hz (booted as NTSC, the VEC rewritten after boot)"},
};

static const char *const ShortNames[RMVideoStandards] = {"NTSC", "PAL", "NTSC 4.43", "PAL60"};

// The V key's order: the 60 Hz family together, so only two of the four steps reboot
static const TRMVideoStandard CycleOrder[RMVideoStandards] =
	{RMVideoPAL, RMVideoPAL60, RMVideoNTSC443, RMVideoNTSC};

static boolean Is60Hz (TRMVideoStandard Standard)
{
	return Standard != RMVideoPAL;
}

boolean CRMVideo::s_bBootTaken = FALSE;
TRMVideoOutput CRMVideo::s_BootOutput = RMVideoHDMI;
boolean CRMVideo::s_bBootEDID = FALSE;
int CRMVideo::s_nBootHDMIPort = -1;
TRMVideoStandard CRMVideo::s_BootTiming = RMVideoPAL;
unsigned CRMVideo::s_nBootHz = 60;
unsigned CRMVideo::s_nBootLines = 720;
boolean CRMVideo::s_bBootApp = FALSE;
TRMVideoStandard CRMVideo::s_Shown = RMVideoPAL;
TRMVideoStandard CRMVideo::s_BootStandard = RMVideoPAL;
boolean CRMVideo::s_bBootInterlaced = FALSE;
boolean CRMVideo::s_bMono = FALSE;
boolean CRMVideo::s_bTrial = FALSE;
u64 CRMVideo::s_nTrialUntil = 0;
TRMVideoStandard CRMVideo::s_TrialOldStandard = RMVideoPAL;
boolean CRMVideo::s_bTrialOldInterlaced = FALSE;
unsigned CRMVideo::s_nTrialOldHz = 0;
unsigned CRMVideo::s_nTrialOldLines = 0;
boolean CRMVideo::s_bTrialApp = FALSE;
unsigned CRMVideo::s_nTrialAppLines = 0;
unsigned CRMVideo::s_nTrialAppHz = 0;
boolean CRMVideo::s_bTrialSaved = FALSE;
boolean CRMVideo::s_bChoosing = FALSE;
boolean CRMVideo::s_bNo50Checked = FALSE;
boolean CRMVideo::s_bPretendNo50 = FALSE;
u64 CRMVideo::s_nChooseUntil = 0;
TRMVideoStandard CRMVideo::s_Pending = RMVideoPAL;
boolean CRMVideo::s_bPendingInterlaced = FALSE;
unsigned CRMVideo::s_nPendingHz = 60;
unsigned CRMVideo::s_nPendingLines = 720;
unsigned CRMVideo::s_nChooserModes = 0;
int CRMVideo::s_nHVSCount = -2;
boolean CRMVideo::s_bAutoTVOut = FALSE;

#define TRIAL_US		10000000	// Enter within 10 s keeps it

TRMVideoOutput CRMVideo::GetSetting (void)
{
	const char *pValue = CRMSettings::Get ()->GetString ("video", "auto");

	return   strcmp (pValue, "composite") == 0 ? RMVideoComposite
	       : strcmp (pValue, "hdmi") == 0 ? RMVideoHDMI : RMVideoAuto;
}

TRMVideoStandard CRMVideo::GetStandard (void)
{
	TRMVideoStandard Standard;
	if (!StandardFromName (CRMSettings::Get ()->GetString ("tv", "pal"), &Standard))
	{
		Standard = RMVideoPAL;		// the CVBS launcher's default (its)
	}

	return Standard;
}

boolean CRMVideo::IsInterlaced (void)
{
	return strcmp (CRMSettings::Get ()->GetString ("scan", "progressive"), "interlaced") == 0;
}

unsigned CRMVideo::GetHDMIRate (void)
{
	return strcmp (CRMSettings::Get ()->GetString ("hdmi_hz", "60"), "50") == 0 ? 50 : 60;
}

unsigned CRMVideo::GetHDMICardLines (void)
{
	const char *pValue = CRMSettings::Get ()->GetString ("hdmi_lines", "720");
	return strcmp (pValue, "480") == 0 ? 480 : strcmp (pValue, "576") == 0 ? 576 : 720;
}

// a card mode that fits: 480 lines only at 60 Hz, 576 only at 50, else 720
static unsigned CardLines (unsigned nLines, unsigned nHz)
{
	return (nLines == 480 && nHz == 60) || (nLines == 576 && nHz == 50) ? nLines : 720;
}

// HDMI's mode for config.txt (group 1, CEA): 1280 x 720 at 60 or 50 Hz
static unsigned HDMIMode (unsigned nHz)
{
	return nHz == 50 ? 19 : 4;
}

// A decimal number at the start of a text
static unsigned Decimal (const char *p)
{
	unsigned n = 0;
	while (*p >= '0' && *p <= '9' && n < 100000)
	{
		n = n * 10 + (unsigned) (*p++ - '0');
	}
	return n;
}

// An app's own: also 1920 x 1080 at 60 Hz (CEA 16) or 50 Hz (CEA 31); and (the 240p
// Test Suite's) 720 x 480 at 59.94 Hz (CEA 2) or 720 x 576 at 50 Hz (CEA 17), both 4:3
static unsigned HDMIModeOf (unsigned nLines, unsigned nHz)
{
	switch (nLines)
	{
	case 1080:	return nHz == 50 ? 31 : 16;
	case 480:	return 2;
	case 576:	return 17;
	default:	return HDMIMode (nHz);
	}
}

static unsigned HDMIWidthOf (unsigned nLines)
{
	return nLines == 1080 ? 1920 : nLines == 720 ? 1280 : 720;
}

boolean CRMVideo::AppFile (CString *pPath)
{
	// RaspMetal: an app standalone in the card's root keeps its own modes in the root's app.txt,
	// which config.txt includes after video.txt: the same lines components/rmapps copies there for a
	// launched app, read by the firmware at every boot
	if (CRMApps::IsStandalone ())
	{
		*pPath = "SD:/app.txt";
		return TRUE;
	}
	const char *pSlot = CKernelOptions::Get ()->GetAppOptionString ("rmapp", "root");
	if (strcmp (pSlot, "root") == 0 || strlen (pSlot) > 32)
	{
		return FALSE;
	}
	pPath->Format ("SD:/APPS/%s/video.txt", pSlot);

	return TRUE;
}

// The app's own modes: its hdmi_mode= line, its "# composite <standard> <scan>" line
boolean CRMVideo::ReadAppModes (TRMVideoAppModes *pModes)
{
	pModes->bHDMI = FALSE;
	pModes->bComposite = FALSE;
	CString Path;
	FIL File;
	if (!AppFile (&Path) || f_open (&File, Path, FA_READ | FA_OPEN_EXISTING) != FR_OK)
	{
		return FALSE;
	}
	char Line[80];
	while (f_gets (Line, sizeof Line, &File) != 0)
	{
		char *pEnd = strchr (Line, '\n');
		if (pEnd != 0)
		{
			*pEnd = '\0';
		}
		if (strncmp (Line, "hdmi_mode=", 10) == 0)
		{
			switch (Decimal (Line + 10))
			{
			case 4:		pModes->nLines = 720;	pModes->nHz = 60;	pModes->bHDMI = TRUE;	break;
			case 19:	pModes->nLines = 720;	pModes->nHz = 50;	pModes->bHDMI = TRUE;	break;
			case 16:	pModes->nLines = 1080;	pModes->nHz = 60;	pModes->bHDMI = TRUE;	break;
			case 31:	pModes->nLines = 1080;	pModes->nHz = 50;	pModes->bHDMI = TRUE;	break;
			case 2:		pModes->nLines = 480;	pModes->nHz = 60;	pModes->bHDMI = TRUE;	break;
			case 17:	pModes->nLines = 576;	pModes->nHz = 50;	pModes->bHDMI = TRUE;	break;
			default:	break;
			}
		}
		else if (strncmp (Line, "# composite ", 12) == 0)
		{
			char *pScan = strchr (Line + 12, ' ');
			if (pScan != 0)
			{
				*pScan++ = '\0';
			}
			if (StandardFromName (Line + 12, &pModes->Standard))
			{
				pModes->bComposite = TRUE;
				pModes->bInterlaced = pScan != 0 && strcmp (pScan, "interlaced") == 0;
			}
		}
	}
	f_close (&File);

	return TRUE;
}

boolean CRMVideo::WriteAppModes (const TRMVideoAppModes &rModes)
{
	CString Path;
	if (!AppFile (&Path))
	{
		return FALSE;
	}
	if (!rModes.bHDMI && !rModes.bComposite && !CRMApps::IsStandalone ())	// standalone: app.txt kept, its lines gone
	{
		const FRESULT Result = f_unlink (Path);
		return Result == FR_OK || Result == FR_NO_FILE;
	}
	// the app's scaling_kernel= line (the GPU's filter for its own frame sizes), kept
	char Kernel[40] = "";
	FIL Old;
	if (f_open (&Old, Path, FA_READ | FA_OPEN_EXISTING) == FR_OK)
	{
		char Line[80];
		while (f_gets (Line, sizeof Line, &Old) != 0)
		{
			if (strncmp (Line, "scaling_kernel=", 15) == 0 && strlen (Line) < sizeof Kernel - 1)
			{
				strcpy (Kernel, Line);
				if (Kernel[strlen (Kernel) - 1] != '\n')
				{
					strcat (Kernel, "\n");
				}
			}
		}
		f_close (&Old);
	}
	CString Content (CRMApps::IsStandalone ()
			 ? "# Written by RetroMetal (components/rmvideo): this app's own video modes, standalone in\n"
			   "# the card's root (no launcher): read by the firmware at every boot, after video.txt\n"
			 : "# Written by RetroMetal (components/rmvideo): this app's own video modes;\n"
			   "# components/rmapps copies its settings into app.txt when it boots the app\n");
	if (rModes.bHDMI)
	{
		CString Part;
		Part.Format ("# hdmi %ux%u at %u Hz\n"
			     "hdmi_group=1\n"
			     "hdmi_mode=%u\n", HDMIWidthOf (rModes.nLines), rModes.nLines, rModes.nHz,
			     HDMIModeOf (rModes.nLines, rModes.nHz));
		Content.Append (Part);
	}
	if (rModes.bComposite)
	{
		// after the sdtv lines disable_overscan=1, which they would bring back otherwise
		CString Part;
		Part.Format ("# composite %s %s\n"
			     "sdtv_mode=%u\n"
			     "sdtv_aspect=1\n"
			     "disable_overscan=1\n", StandardName (rModes.Standard),
			     rModes.bInterlaced ? "interlaced" : "progressive",
			     rModes.bInterlaced ? Standards[rModes.Standard].nInterlaced
						: Standards[rModes.Standard].nProgressive);
		Content.Append (Part);
	}
	if (Kernel[0] != '\0')
	{
		Content.Append ("# the GPU's filter for this app's own frame sizes, kept\n");
		Content.Append (Kernel);
	}
	FIL File;
	if (f_open (&File, Path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
	{
		return FALSE;
	}
	UINT nWritten;
	const FRESULT Result = f_write (&File, (const char *) Content, Content.GetLength (), &nWritten);
	return f_close (&File) == FR_OK && Result == FR_OK && nWritten == Content.GetLength ();
}

void CRMVideo::SavedStandard (TRMVideoStandard *pStandard, boolean *pbInterlaced)
{
	TRMVideoAppModes Modes;
	if (ReadAppModes (&Modes) && Modes.bComposite)
	{
		*pStandard = Modes.Standard;
		*pbInterlaced = Modes.bInterlaced;
		return;
	}
	*pStandard = GetStandard ();
	*pbInterlaced = IsInterlaced ();
}

// A composite standard kept: an app's own (its video.txt; the next boot of it shows it), or in the root
// the card's (the settings and the card's video.txt)
boolean CRMVideo::SaveStandard (TRMVideoStandard Standard, boolean bInterlaced, CString *pError)
{
	CString Path;
	if (!AppFile (&Path))
	{
		return Set (GetSetting (), Standard, bInterlaced, pError);
	}
	TRMVideoAppModes Modes;
	ReadAppModes (&Modes);
	Modes.bComposite = TRUE;
	Modes.Standard = Standard;
	Modes.bInterlaced = bInterlaced;
	if (!WriteAppModes (Modes))
	{
		*pError = "the app's video.txt not written";
		return FALSE;
	}
	CLogger::Get ()->Write (From, LogNotice, "the app's composite: %s %s", ShortNames[Standard],
				bInterlaced ? "interlaced" : "progressive");

	return TRUE;
}

// This boot's output, from the setting as the boot found it (before any Set)
void CRMVideo::TakeBoot (void)
{
	if (s_bBootTaken)
	{
		return;
	}
	s_bBootTaken = TRUE;
	const int nDisplayId = FindDisplayId ();
	s_nBootHDMIPort = nDisplayId == DISPLAY_ID_HDMI0 ? 0 : nDisplayId == DISPLAY_ID_HDMI1 ? 1 : -1;
#if RASPPI >= 5
	s_nDDCPort = s_nBootHDMIPort == 1 ? 1 : 0;	// the EDID from the port shown on (the Pi 5: over DDC, below)
#endif
	s_bBootEDID = HasHDMIDisplay ();
	const TRMVideoOutput Setting = GetSetting ();
#if RASPPI >= 5
	s_BootOutput = RMVideoHDMI;		// the Pi 5 family has no composite Circle drives (the RP1's own encoder)
#elif RASPPI == 4
	// the Pi 4 family: the firmware's display only, whatever the files and the EDID say. With enable_tvout=1 it is
	// composite even with an HDMI display answering (its EDID still reads; HDMI is off), without it never: then the VEC
	// isn't touched, its clock may be off
	s_BootOutput = nDisplayId == DISPLAY_ID_COMPOSITE ? RMVideoComposite : RMVideoHDMI;
#else
	s_BootOutput =   Setting == RMVideoAuto ? (s_bBootEDID ? RMVideoHDMI : RMVideoComposite)
		       : Setting;
#endif
	s_bAutoTVOut = s_BootOutput == RMVideoComposite;
	TRMVideoAppModes App;
	const boolean bApp = ReadAppModes (&App);	// the app's own modes, through app.txt
	s_Shown = bApp && App.bComposite ? App.Standard : GetStandard ();
	s_BootStandard = s_Shown;
	s_BootTiming = Is60Hz (s_Shown) ? RMVideoNTSC : RMVideoPAL;	// what the sdtv_mode line gave
	s_bBootInterlaced = bApp && App.bComposite ? App.bInterlaced : IsInterlaced ();
#ifdef VEC_BASE
	if (s_BootOutput == RMVideoComposite)
	{
		// what the firmware set up in the encoder, over what the files say (an app.txt left with an
		// old standard showed PAL while the app drew for NTSC). Read before ApplyAtBoot writes
		const u32 nStd = read32 (VEC_BASE + VEC_CONFIG0) & 3;
		const boolean bPAL = nStd == VEC_STD_PAL || nStd == VEC_STD_PAL_N;
		const boolean bInterlaced = !(read32 (VEC_BASE + VEC_CONFIG2) & VEC_PROG_SCAN);
		if (bPAL != (s_BootTiming == RMVideoPAL) || bInterlaced != s_bBootInterlaced)
		{
			CLogger::Get ()->Write (From, LogWarning, "the encoder has %s %s, the files %s %s: going by the encoder",
						bPAL ? "PAL" : "NTSC", bInterlaced ? "interlaced" : "progressive",
						ShortNames[s_BootStandard], s_bBootInterlaced ? "interlaced" : "progressive");
			if (bPAL != (s_BootTiming == RMVideoPAL))
			{
				s_BootTiming = bPAL ? RMVideoPAL : RMVideoNTSC;
				s_BootStandard = s_Shown = s_BootTiming;	// no colour of the other family written
			}
			s_bBootInterlaced = bInterlaced;
		}
	}
#endif
	s_nBootHz = GetHDMIRate ();
	if (bApp && App.bHDMI)
	{
		s_nBootHz = App.nHz;
		s_bBootApp = TRUE;
	}
	unsigned nWidth, nHeight;
	s_nBootLines = 720;
	if (s_BootOutput == RMVideoHDMI && GetDisplaySize (&nWidth, &nHeight))
	{
		// 1080p, or an app's 480p or 576p; else 720p
		s_nBootLines = nHeight >= 1080 ? 1080 : nHeight == 480 || nHeight == 576 ? nHeight : 720;
	}
#if RASPPI >= 5
	// the Pi 5's firmware runs the display's preferred mode whatever the files say, so the files'
	// mode is set here, live (the app's own, else the card's), on HDMI0; then the rate measured on the HVS's
	// channel 0 (the firmware's display), the lines from the mode set
	if (s_BootOutput == RMVideoHDMI && s_nBootHDMIPort != 1)
	{
		const unsigned nHz = s_nBootHz;
		const unsigned nLines = bApp && App.bHDMI ? App.nLines : CardLines (GetHDMICardLines (), nHz);
		CString Note;
		if (SetMode5 (nLines, nHz, &Note))
		{
			s_nBootLines = nLines;
			CTimer::SimpleMsDelay (60);		// a few refreshes in the new timing before it is measured
		}
		CLogger::Get ()->Write (From, LogNotice, "the Pi 5's mode: %s", (const char *) Note);
	}
	const unsigned nPeriod = MeasureHVSPeriod (0);
	if (nPeriod != 0)
	{
		const unsigned nHz = nPeriod > 18000 ? 50 : 60;
		if (nHz != s_nBootHz)
		{
			CLogger::Get ()->Write (From, LogWarning, "the display runs at %u Hz (a refresh every %u us), not the files' %u",
						nHz, nPeriod, s_nBootHz);
		}
		s_nBootHz = nHz;
	}
#endif
	if (Is60Hz (s_Shown))
	{
		s_Shown = RMVideoNTSC;		// until ApplyAtBoot writes the colour
	}
	CLogger::Get ()->Write (From, LogNotice, "%s (setting %s, HDMI display %s, HDMI %up%u%s)%s",
				OutputName (s_BootOutput), OutputName (Setting), s_bBootEDID ? "answers" : "none",
				s_nBootLines, s_nBootHz, s_bBootApp ? ", the app's own" : "",
				s_nBootHDMIPort == 1 ? ": the display on HDMI1" : "");
}

int CRMVideo::GetHDMIPort (void)
{
	TakeBoot ();

	return s_nBootHDMIPort;
}

TRMVideoOutput CRMVideo::GetOutput (void)
{
	TakeBoot ();

	return s_BootOutput;
}

unsigned CRMVideo::GetDisplayHz (void)
{
	TakeBoot ();

	return s_BootOutput == RMVideoComposite ? (s_BootTiming == RMVideoPAL ? 50 : 60) : s_nBootHz;
}

unsigned CRMVideo::GetFrameUs (void)
{
	TakeBoot ();
	if (s_BootOutput == RMVideoComposite)
	{
		return s_BootTiming == RMVideoPAL ? 19968 : 16652;	// 312 lines of 64 us; 262 of 63.556
	}

	if (s_nBootLines == 480)
	{
		return 16683;			// CEA 480p: 858 x 525 at 27 MHz, 59.94 Hz
	}
	return s_nBootHz == 50 ? 20000 : 16667;	// CEA 720p: 1980 or 1650 x 750 at 74.25 MHz; 1080p: 2640 or
							// 2200 x 1125 at 148.5 MHz; 576p: 864 x 625 at 27 MHz
}

unsigned CRMVideo::GetHDMILines (void)
{
	TakeBoot ();
	return s_nBootLines;
}

boolean CRMVideo::IsTVFrame (void)
{
	TakeBoot ();
	return s_BootOutput == RMVideoComposite || s_nBootLines == 480 || s_nBootLines == 576;
}

boolean CRMVideo::IsTVFullLines (void)
{
	TakeBoot ();
	if (s_BootOutput == RMVideoComposite)
	{
		return s_bBootInterlaced;
	}
	return IsTVFrame ();		// HDMI 480p or 576p: every line
}

boolean CRMVideo::HasAppHDMI (void)
{
	TakeBoot ();
	return s_bBootApp;
}

const char *CRMVideo::StandardName (TRMVideoStandard Standard)
{
	return Standard < RMVideoStandards ? Standards[Standard].pName : "?";
}

boolean CRMVideo::StandardFromName (const char *pName, TRMVideoStandard *pStandard)
{
	for (unsigned i = 0; i < RMVideoStandards; i++)
	{
		if (strcmp (pName, Standards[i].pName) == 0)
		{
			*pStandard = (TRMVideoStandard) i;
			return TRUE;
		}
	}

	return FALSE;
}

const char *CRMVideo::OutputName (TRMVideoOutput Output)
{
	return Output == RMVideoComposite ? "composite" : Output == RMVideoHDMI ? "hdmi" : "auto";
}

boolean CRMVideo::Set (TRMVideoOutput Output, TRMVideoStandard Standard, boolean bInterlaced,
		       CString *pError, unsigned nHDMIHz, unsigned nHDMILines)
{
	TakeBoot ();		// this boot's output stays what it was
	if (nHDMIHz != 50 && nHDMIHz != 60)
	{
		nHDMIHz = GetHDMIRate ();
	}
	nHDMILines = CardLines (nHDMILines != 0 ? nHDMILines : GetHDMICardLines (), nHDMIHz);

	if (!WriteBootFile (Output, Standard, bInterlaced, nHDMIHz, nHDMILines, pError))
	{
		return FALSE;
	}

	CRMSettings *pSettings = CRMSettings::Get ();
	pSettings->SetString ("video", Output == RMVideoAuto ? "" : OutputName (Output));	// "": the default
	pSettings->SetString ("tv", StandardName (Standard));
	pSettings->SetString ("scan", bInterlaced ? "interlaced" : "");
	pSettings->SetString ("hdmi_hz", nHDMIHz == 50 ? "50" : "");
	pSettings->SetString ("hdmi_lines", nHDMILines == 480 ? "480" : nHDMILines == 576 ? "576" : "");
	if (!pSettings->Save ())
	{
		*pError = "settings_not_saved";
		return FALSE;
	}

	CLogger::Get ()->Write (From, LogNotice, "next boot: %s, %s, %s, HDMI %up%u", OutputName (Output),
				Standards[Standard].pLabel, bInterlaced ? "interlaced" : "progressive", nHDMILines, nHDMIHz);

	return TRUE;
}

// video.txt, which config.txt includes before app.txt: the composite standard and scan always (used
// whenever the firmware's output is composite), HDMI's mode always (after the app's own config.txt, so
// it wins), and HDMI's hotplug ignored or forced when the setting says so. Written beside it, then put
// in its place
boolean CRMVideo::WriteBootFile (TRMVideoOutput Output, TRMVideoStandard Standard, boolean bInterlaced,
				 unsigned nHDMIHz, unsigned nHDMILines, CString *pError)
{
	CString Content;
	Content.Format ("# Written by RetroMetal (components/rmvideo): the video output, read at boot\n"
			"# Composite: %s, %s\n"
			"sdtv_mode=%u\n"
			"sdtv_aspect=1\n",
			Standards[Standard].pLabel, bInterlaced ? "interlaced" : "progressive",
			bInterlaced ? Standards[Standard].nInterlaced : Standards[Standard].nProgressive);
	// after the sdtv lines, which bring the firmware's default overscan back (48 pixels a side on
	// HDMI's 720p, a margin on composite) when they follow it
	Content.Append ("disable_overscan=1\n");
	CString HDMI;
	HDMI.Format ("# HDMI: %ux%u, %u Hz (CEA mode %u)\n"
		     "hdmi_group=1\n"
		     "hdmi_mode=%u\n", HDMIWidthOf (nHDMILines), nHDMILines, nHDMIHz, HDMIModeOf (nHDMILines, nHDMIHz),
		     HDMIModeOf (nHDMILines, nHDMIHz));
	Content.Append (HDMI);
	switch (Output)
	{
	case RMVideoComposite:
		// the Pi 4 family's composite only with enable_tvout=1, which turns HDMI off whatever is on it; the
		// section closed again before app.txt's lines
		Content.Append ("# Composite, whatever is on HDMI\n"
				"hdmi_force_hotplug=0\n"
				"hdmi_ignore_hotplug=1\n"
				"[pi4]\n"
				"enable_tvout=1\n"
				"[all]\n");
		break;

	case RMVideoHDMI:
		Content.Append ("# HDMI, even if the display doesn't answer at power-on\n"
				"hdmi_ignore_hotplug=0\n"
				"hdmi_force_hotplug=1\n");
		break;

	default:
		Content.Append ("# The firmware's rule: HDMI when a display answers at power-on, composite otherwise\n");
		if (s_bAutoTVOut)
		{
			// the Pi 4 family's firmware never falls back to composite: the app does, by a reboot (
			//AutoSwitch), and the next boot keeps the output this one has
			Content.Append ("# The Pi 4 family: composite, no HDMI display answered (rmvideo's rule, by a reboot)\n"
					"[pi4]\n"
					"enable_tvout=1\n"
					"[all]\n");
		}
		break;
	}

	FIL File;
	FRESULT Result = f_open (&File, BootTmp, FA_WRITE | FA_CREATE_ALWAYS);
	if (Result != FR_OK)
	{
		pError->Format ("open fresult=%d", (int) Result);
		return FALSE;
	}
	UINT nWritten;
	Result = f_write (&File, (const char *) Content, Content.GetLength (), &nWritten);
	FRESULT CloseResult = f_close (&File);
	if (Result != FR_OK || CloseResult != FR_OK || nWritten != Content.GetLength ())
	{
		f_unlink (BootTmp);
		pError->Format ("write fresult=%d", (int) (Result != FR_OK ? Result : CloseResult));
		return FALSE;
	}
	f_unlink (RMVIDEO_BOOT_FILE);
	Result = f_rename (BootTmp, RMVIDEO_BOOT_FILE);
	if (Result != FR_OK)
	{
		pError->Format ("rename fresult=%d", (int) Result);
		return FALSE;
	}

	return TRUE;
}

boolean CRMVideo::GetDisplaySize (unsigned *pWidth, unsigned *pHeight)
{
	CBcmPropertyTags Tags;
	TPropertyTagDisplayDimensions Dimensions;
	if (!Tags.GetTag (PROPTAG_GET_DISPLAY_DIMENSIONS, &Dimensions, sizeof Dimensions))
	{
		return FALSE;
	}
	*pWidth = Dimensions.nWidth;
	*pHeight = Dimensions.nHeight;

	return TRUE;
}

// The firmware's display 0 (the one Circle's framebuffer draws on, unless it is given another): its ID, by the
// firmware's numbering (Linux's vc4_firmware_kms.c: 2 HDMI0, 7 HDMI1, 3 composite), asked with the framebuffer tag
// "get display ID" (0x00040016, which Circle doesn't name); only on the Pi 4 and 5 families, which can have two; else -1.
// The Pi 5's numbering: not confirmed (the probe logs it)
int CRMVideo::FindDisplayId (void)
{
#if RASPPI >= 4
	CBcmPropertyTags Tags;
	TPropertyTagSimple Count;
	if (!Tags.GetTag (PROPTAG_GET_NUM_DISPLAYS, &Count, sizeof Count) || Count.nValue == 0)
	{
		return -1;
	}
	TPropertyTagSimple Id;
	Id.nValue = 0;			// in: the display's index; out: its ID
	if (!Tags.GetTag (PROPTAG_GET_DISPLAY_ID, &Id, sizeof Id, 4))
	{
		CLogger::Get ()->Write (From, LogWarning, "the firmware didn't give display 0's ID");
		return -1;
	}
	CLogger::Get ()->Write (From, LogNotice, "%u display(s); display 0: firmware ID %u", Count.nValue, Id.nValue);

	return (int) Id.nValue;
#else
	return -1;
#endif
}

// The HVS's frame counts on BCM2711 (Linux's vc4_regs.h, v6.14): channel 0 in DISPSTAT1 (0x58) bits 25:20, channel 1 in
// DISPSTAT1 19:14, channel 2 in DISPSTAT2 (0x68) 19:14; 6 bits each. on composite channel 1 counts every field
#if RASPPI <= 4
#define HVS_BASE		(ARM_IO_BASE + 0x400000)
static const struct { unsigned nOffset, nShift; } HVSCount[3] = {{0x58, 20}, {0x58, 14}, {0x68, 14}};

static unsigned ReadHVSCount (int nChannel)
{
	return (read32 (HVS_BASE + HVSCount[nChannel].nOffset) >> HVSCount[nChannel].nShift) & 0x3F;
}
#else
// the BCM2712's HVS (Linux's vc4_regs.h, v6.15, SCALER6_*; at 0x10_7c58_0000 by the rpi-6.12.y device tree, inside
// Circle's ARM_IO_BASE range): SCALER6_VERSION's low byte 0x53 the C1 stepping, 0x54 D0, whose channel registers sit
// elsewhere. Each channel's DISPx_STATUS: the frame count in bits 21:16, the mode in 14:13 (0 off, 1 init, 2 run, 3 end of
// frame), the line being composed in 12:0; DISPx_CTRL0: bit 31 enabled, the frame's lines in 12:0, its width in 28:16
#define HVS_BASE		(ARM_IO_BASE + 0x580000)
#define HVS6_VERSION		0x00
static const unsigned HVS6StatusC[3] = {0x44, 0x64, 0x84}, HVS6StatusD[3] = {0x118, 0x158, 0x198};
static const unsigned HVS6Ctrl0C[3] = {0x30, 0x50, 0x70}, HVS6Ctrl0D[3] = {0x100, 0x140, 0x180};

static const unsigned *HVS6Status (void)		// 0: a version neither stepping has
{
	const unsigned nVersion = read32 (HVS_BASE + HVS6_VERSION) & 0xFF;
	return nVersion == 0x53 ? HVS6StatusC : nVersion == 0x54 ? HVS6StatusD : 0;
}

static const unsigned *s_pHVS6Status = 0;	// set by FindHVSCount, which runs before any read

static unsigned ReadHVSCount (int nChannel)
{
	return s_pHVS6Status == 0 ? 0 : (read32 (HVS_BASE + s_pHVS6Status[nChannel]) >> 16) & 0x3F;
}

// a channel's refresh period, from up to four steps of its count in 80 ms; 0 when it doesn't count
static unsigned MeasureHVSPeriod (unsigned nChannel)
{
	const unsigned *pStatus = HVS6Status ();
	if (pStatus == 0)
	{
		return 0;
	}
	unsigned nLast = (read32 (HVS_BASE + pStatus[nChannel]) >> 16) & 0x3F, nSteps = 0;
	u64 nFirst = 0, nAt = 0;
	const u64 nStart = CTimer::GetClockTicks64 ();
	for (u64 nNow = nStart; nNow < nStart + 80000 && nSteps < 4; nNow = CTimer::GetClockTicks64 ())
	{
		const unsigned n = (read32 (HVS_BASE + pStatus[nChannel]) >> 16) & 0x3F;
		if (n != nLast)
		{
			nLast = n;
			nAt = nNow;
			if (nSteps++ == 0)
			{
				nFirst = nAt;
			}
		}
	}
	return nSteps >= 3 ? (unsigned) ((nAt - nFirst) / (nSteps - 1)) : 0;
}
#endif

// The channel whose frame count steps at this boot's frame period (within an eighth); failing that, one that steps steadily
// at a display's rate, 14 to 21.5 ms (rmvideo's idea of the mode can be wrong: a video.txt edited by hand, a mode the
// display refused). Watched for three and a half of the slowest periods (75 ms)
boolean CRMVideo::FindHVSCount (void)
{
	s_nHVSCount = -1;
#if RASPPI >= 5
	s_pHVS6Status = HVS6Status ();
	if (s_pHVS6Status == 0)
	{
		CLogger::Get ()->Write (From, LogWarning, "the HVS's version %02x: neither the C1's nor the D0's, the firmware's vsync",
					read32 (HVS_BASE + HVS6_VERSION) & 0xFF);
		return FALSE;
	}
#endif
#if RASPPI >= 4
	static const unsigned MinUs = 14000, MaxUs = 21500;
	const unsigned nPeriod = GetFrameUs ();
	unsigned nLast[3], nSteps[3] = {0, 0, 0}, nShortest[3] = {~0U, ~0U, ~0U}, nLongest[3] = {0, 0, 0};
	u64 nFirst[3] = {0, 0, 0}, nAt[3] = {0, 0, 0};
	for (int c = 0; c < 3; c++) nLast[c] = ReadHVSCount (c);
	const u64 nStart = CTimer::GetClockTicks64 ();
	for (u64 nNow = nStart; nNow < nStart + 3 * MaxUs + MaxUs / 2; nNow = CTimer::GetClockTicks64 ())
	{
		for (int c = 0; c < 3; c++)
		{
			const unsigned n = ReadHVSCount (c);
			if (n != nLast[c])
			{
				if (nSteps[c]++ == 0)
				{
					nFirst[c] = nNow;
				}
				else
				{
					const unsigned nStep = (unsigned) (nNow - nAt[c]);
					nShortest[c] = nStep < nShortest[c] ? nStep : nShortest[c];
					nLongest[c] = nStep > nLongest[c] ? nStep : nLongest[c];
				}
				nAt[c] = nNow;
				nLast[c] = n;
			}
		}
	}
	int nSteady = -1;
	unsigned nSteadyUs = 0;
	for (int c = 0; c < 3; c++)
	{
		if (nSteps[c] >= 3)
		{
			const unsigned nMeasured = (unsigned) ((nAt[c] - nFirst[c]) / (nSteps[c] - 1));
			if (nMeasured > nPeriod - nPeriod / 8 && nMeasured < nPeriod + nPeriod / 8)
			{
				s_nHVSCount = c;
				CLogger::Get ()->Write (From, LogNotice, "the refresh from the HVS: channel %d, every %u us", c, nMeasured);
				return TRUE;
			}
			if (   nSteady < 0 && nMeasured >= MinUs && nMeasured <= MaxUs		// steady: each step within an eighth
			    && nShortest[c] > nMeasured - nMeasured / 8 && nLongest[c] < nMeasured + nMeasured / 8)
			{
				nSteady = c;
				nSteadyUs = nMeasured;
			}
		}
	}
	if (nSteady >= 0)
	{
		s_nHVSCount = nSteady;
		CLogger::Get ()->Write (From, LogWarning, "the refresh from the HVS: channel %d, every %u us, not the %u us expected",
					nSteady, nSteadyUs, nPeriod);
		return TRUE;
	}
	CLogger::Get ()->Write (From, LogWarning, "no HVS channel counts every %u us: the firmware's vsync", nPeriod);
#endif
	return FALSE;
}

// The HVS's polyphase scalers, every model (VC4's PPF: Linux's vc4_hvs.c, vc4_plane.c)
// A kernel's 16 coefficients (Linux's VC4_LINEAR_PHASE_KERNEL, symmetric) packed as the list memory holds them: 11 words
static void PackKernel (const int *pC, u32 *pWords)
{
	u32 Words[6];
	for (unsigned i = 0; i < 6; i++)
	{
		const int c0 = pC[3 * i], c1 = 3 * i + 1 < 16 ? pC[3 * i + 1] : pC[15], c2 = 3 * i + 2 < 16 ? pC[3 * i + 2] : 0;
		Words[i] = ((u32) c0 & 0x1FF) | (((u32) c1 & 0x1FF) << 9) | (((u32) c2 & 0x1FF) << 18);
	}
	for (unsigned i = 0; i < 11; i++)
	{
		pWords[i] = Words[i < 6 ? i : 10 - i];
	}
}

// AREA's (once FILTERED) kernel for nSrc -> nDst (up): each source pixel's share of an output
// pixel's footprint, a trapezoid in source pixels, the CPU's area weighting (emu_screens' DrawFiltered); coefficient i at
// x = (15.5 - i) / 8 source pixels from the centre (Linux's layout: 4 taps, 8 phases)
static void AreaCoefficients (unsigned nSrc, unsigned nDst, int *pC)
{
	for (unsigned i = 0; i < 16; i++)
	{
		// ((1 + w) / 2 - x) / w for an output pixel w = nSrc / nDst wide, in 256ths, from 0 to 255 (9 bits, signed)
		const int nNum = (int) (8 * (nSrc + nDst)) - (int) ((31 - 2 * i) * nDst);	// 16 nDst ((1 + w) / 2 - x)
		const int c = (nNum * 256 / 16 + (int) nSrc / 2) / (int) nSrc;
		pC[i] = c < 0 ? 0 : c > 255 ? 255 : c;
	}
	// a coefficient holds 255 at most, so a pixel lying within one source pixel sums to 255 of 256, and the phases
	// that mix two summed to 256: a flat colour rippled by a level. Every phase (i and 23 - i, the two inner taps; the outer
	// ones are 0 going up) sums to 255
	for (unsigned i = 8; i < 12; i++)
	{
		const int nOver = pC[i] + pC[23 - i] - 255;
		if (nOver > 0) pC[23 - i] -= nOver;
	}
}

static u32 PPFWord (unsigned nSrc, unsigned nDst, boolean bNearest)	// vc4_write_ppf for channel 0, the source at 0
{
	const u32 nScale = (u32) (((u64) nSrc << 16) / nDst) & ~1U;
	int nPhase = -(1 << 6 >> 1) + (((int) ((nSrc << 16) - nDst * nScale) >> (16 - 6)) >> 1);
	if (nPhase >= 1 << 6) nPhase = (1 << 6) - 1;
	return (bNearest ? 0x80000000U : 0) | 0x40000000U | ((nScale & 0x1FFFF) << 8) | ((u32) nPhase & 0x7F);
}

// AREA's scale word: Linux's phase starts 0.3 of an output pixel off the CPU's picture (right, down, on
// the Pi 5); 3/8 of an output pixel more, 24 nSrc / nDst 64ths of a source pixel, puts it on it (measured at 3.75x, 4.22x)
static u32 PPFWordArea (unsigned nSrc, unsigned nDst)
{
	const u32 nWord = PPFWord (nSrc, nDst, FALSE);
	int nPhase = (int) (nWord & 0x7F) - (nWord & 0x40 ? 0x80 : 0);
	nPhase += (int) ((24 * nSrc + nDst / 2) / nDst);
	nPhase = nPhase > 63 ? 63 : nPhase;
	return (nWord & ~0x7FU) | ((u32) nPhase & 0x7F);
}

#if RASPPI <= 4
// the Pi 3's and 4's whole-multiple scaling by the HVS (rmvideo.h). The display lists: Linux's
// vc4_regs.h; our plane as the firmware writes it (the 4B): the Pi 3's 14 words: 1 the position
// (x 11:0, y 23:12, alpha above), 2 the scaled size, 3 the source's, 5 the pointer (PTR0), 9 and 10 the H and V scale
// words (AGC, the scale in 16.16 at bit 8, the initial phase in 64ths), 12 and 13 the H and V kernel pointers (bit 31:
// uncached); the Pi 4's (HVS5) 15: CTL2 (the alpha) inserted at 2, the others one further on, the position x 12:0 and y
// at 16, the lists' memory at 0x4000
#define HVS_DISPLIST1		0x24
#if RASPPI == 3
#define HVS_DLIST		0x2000
#define HS_WORDS		14		// our plane's words, and their places in it
#define HS_POS1			2
#else
#define HVS_DLIST		0x4000
#define HS_WORDS		15
#define HS_POS1			3
#endif
#define HS_POS2			(HS_POS1 + 1)
#define HS_PTR0			(HS_POS1 + 3)
#define HS_HPPF			(HS_POS1 + 7)
#define HS_VPPF			(HS_POS1 + 8)
#define HS_KERNEL		(HS_POS1 + 10)
#define HVS_DLIST_WORDS		4096
#define HVS_FIRMWARE_KERNEL	4084		// the firmware's one kernel (scaling_kernel=), 11 words, on the 3B+ and the 4B
#define HVS_NEAREST_AT		4072		// ours below it (unused words there)
#define HVS_AREA_H_AT		4060		// AREA's: across here, down at HVS_NEAREST_AT (4060-4083 unused)
static const u32 s_NearestKernel[11] =		// Linux's nearest_neighbour_kernel, VC4_LINEAR_PHASE_KERNEL's layout
	{0x00000000, 0x00000000, 0x00040000, 0x00040201, 0x03fdfeff, 0x0001feff, 0x03fdfeff, 0x00040201, 0x00040000,
	 0x00000000, 0x00000000};
static struct
{
	boolean bOn, bSeen;
	boolean bArea;			// AREA's two kernels (across at 4060, down at 4072), else one for both at 4072
	CRMVideo::TPlaneKernel Kernel;
	u32 KernelH[11], KernelV[11];	// as written into the list memory
	u32 nSrc, nXY, nSize, nH, nV;
	u32 nPlaneSrc, nSrcWas, nHWas, nVWas;	// the firmware's own source size; the words before the last ResizeHVSScale
	u32 nPtr0;			// page 0's bus address (the plane's word 5, PTR0)
	unsigned nPageBytes, nPage;
	unsigned Lists[4], nLists;
} s_HS;

static u32 HSWord (unsigned i)		{ return read32 (HVS_BASE + HVS_DLIST + 4 * i); }

static void HSKernels (boolean bAlways)		// ours into the list memory, again where written over
{
	for (unsigned k = 0; k < (s_HS.bArea ? 2U : 1U); k++)
	{
		const unsigned nAt = k == 0 ? HVS_NEAREST_AT : HVS_AREA_H_AT;
		const u32 *pWords = k == 0 ? s_HS.KernelV : s_HS.KernelH;
		if (bAlways || HSWord (nAt + 4) != pWords[4] || HSWord (nAt + 3) != pWords[3])
		{
			for (unsigned i = 0; i < 11; i++)
			{
				write32 (HVS_BASE + HVS_DLIST + 4 * (nAt + i), pWords[i]);
			}
		}
	}
}

static u32 HSScale (unsigned nSrc, unsigned nDst)	// the scale word: src / dst rounded up and made even, phase -32
{
	u32 nScale = (u32) ((((u64) nSrc << 16) + nDst - 1) / nDst);
	nScale += nScale & 1;
	return 0x40000000U | ((nScale & 0x1FFFF) << 8) | (u32) (-32 & 0x7F);
}

static void HSWords (unsigned nSrcWidth, unsigned nSrcHeight, unsigned nX, unsigned nY, unsigned nDstWidth, unsigned nDstHeight,
		     CRMVideo::TPlaneKernel Kernel)	// the plane's words and its kernels, not written yet
{
	const boolean bArea = Kernel == CRMVideo::PlaneArea;
	s_HS.Kernel = Kernel;
	s_HS.nSrc = (nSrcHeight << 16) | nSrcWidth;
#if RASPPI == 3
	s_HS.nXY = 0xFF000000U | (nY << 12) | nX;	// opaque, as the firmware writes it
#else
	s_HS.nXY = (nY << 16) | nX;			// the alpha in CTL2 (the firmware's, left)
#endif
	s_HS.nSize = (nDstHeight << 16) | nDstWidth;
	s_HS.bArea = bArea;
	if (bArea)			// AREA, kernels from the scales, the phase as the Pi 5's
	{
		int C[16];
		AreaCoefficients (nSrcWidth, nDstWidth, C);
		PackKernel (C, s_HS.KernelH);
		AreaCoefficients (nSrcHeight, nDstHeight, C);
		PackKernel (C, s_HS.KernelV);
		s_HS.nH = PPFWordArea (nSrcWidth, nDstWidth);
		s_HS.nV = PPFWordArea (nSrcHeight, nDstHeight);
#if RASPPI == 3
		// without AGC. The HVS4's AGC with a kernel that has zero taps lights the output only near some phases (a
		// mesh, a fifth of the brightness); without it the output is the plain sum of the taps (coefficients / 256), as
		// the area kernels' phases sum to 256. The Pi 4's (HVS5) keeps it, as tested
		s_HS.nH &= ~0x40000000U;
		s_HS.nV &= ~0x40000000U;
#endif
	}
	else if (Kernel == CRMVideo::PlaneChosen)	// HW 2X in its place: the firmware's scaling_kernel=0, with AGC as it has it
	{
		static const int Mitchell[16] = {0, -2, -6, -8, -10, -8, -3, 2, 18, 50, 82, 119, 155, 187, 213, 227};
		PackKernel (Mitchell, s_HS.KernelV);
		s_HS.nH = PPFWord (nSrcWidth, nDstWidth, FALSE);
		s_HS.nV = PPFWord (nSrcHeight, nDstHeight, FALSE);
	}
	else
	{
		memcpy (s_HS.KernelV, s_NearestKernel, sizeof s_HS.KernelV);
		s_HS.nH = HSScale (nSrcWidth, nDstWidth);
		s_HS.nV = HSScale (nSrcHeight, nDstHeight);
	}
}

void CRMVideo::SetHVSScale (unsigned nSrcWidth, unsigned nSrcHeight, unsigned nX, unsigned nY, unsigned nDstWidth,
			     unsigned nDstHeight, const void *pPage0, unsigned nPageBytes, TPlaneKernel Kernel)
{
	s_HS.bOn = FALSE;
	s_HS.nPtr0 = BUS_ADDRESS ((u32) (uintptr) pPage0);	// as the firmware writes it (its uncached alias)
	s_HS.nPageBytes = nPageBytes;
	s_HS.nPage = 0;
	s_HS.nPlaneSrc = (nSrcHeight << 16) | nSrcWidth;
	HSWords (nSrcWidth, nSrcHeight, nX, nY, nDstWidth, nDstHeight, Kernel);
	s_HS.nSrcWas = s_HS.nSrc;
	s_HS.nHWas = s_HS.nH;
	s_HS.nVWas = s_HS.nV;
	s_HS.nLists = 0;
	s_HS.bSeen = FALSE;
	HSKernels (TRUE);
	s_HS.bOn = TRUE;
}

void CRMVideo::ResizeHVSScale (unsigned nSrcWidth, unsigned nSrcHeight, unsigned nX, unsigned nY, unsigned nDstWidth,
				unsigned nDstHeight)
{
	if (!s_HS.bOn)
	{
		return;
	}
	s_HS.nSrcWas = s_HS.nSrc;
	s_HS.nHWas = s_HS.nH;
	s_HS.nVWas = s_HS.nV;
	HSWords (nSrcWidth, nSrcHeight, nX, nY, nDstWidth, nDstHeight, s_HS.Kernel);
}

static boolean HSSource (u32 nSize)		// our plane by its source size: the firmware's, ours, ours before a resize
{
	return nSize == s_HS.nPlaneSrc || nSize == s_HS.nSrc || nSize == s_HS.nSrcWas;
}

void CRMVideo::FlipHVSScale (unsigned nPage)
{
	s_HS.nPage = nPage;
	FixHVSScale ();			// from the HVS's next frame (its context word keeps the frame's own pointer)
}

void CRMVideo::ClearHVSScale (void)
{
	s_HS.bOn = FALSE;
}

boolean CRMVideo::HVSScaleSeen (void)
{
	return s_HS.bSeen;
}

void CRMVideo::FixHVSScale (void)
{
	if (!s_HS.bOn)
	{
		return;
	}
	const unsigned nStart = read32 (HVS_BASE + HVS_DISPLIST1);
	boolean bKnown = FALSE;
	for (unsigned i = 0; i < s_HS.nLists; i++)
	{
		bKnown |= s_HS.Lists[i] == nStart;
	}
	if (!bKnown && nStart < HVS_DLIST_WORDS)
	{
		s_HS.Lists[s_HS.nLists % 4] = nStart;
		s_HS.nLists = s_HS.nLists < 4 ? s_HS.nLists + 1 : 4;
	}
	HSKernels (FALSE);			// the kernels' words written over: again
	const u32 nOurs = 0x80000000U | HVS_NEAREST_AT, nOursH = s_HS.bArea ? 0x80000000U | HVS_AREA_H_AT : nOurs;
	for (unsigned l = 0; l < s_HS.nLists; l++)
	{
		unsigned p = s_HS.Lists[l];
		for (unsigned n = 0; n < 16 && p + HS_WORDS <= HVS_DLIST_WORDS; n++)	// the list's planes, to its end
		{
			const u32 nCtl = HSWord (p);
			const unsigned nWords = (nCtl >> 24) & 0x3F;
			if ((nCtl & 0x80000000U) || !(nCtl & 0x40000000U) || nWords == 0)
			{
				break;
			}
			const u32 nKernel = HSWord (p + HS_KERNEL);
			if (   nWords == HS_WORDS && HSSource (HSWord (p + HS_POS2) & 0x0FFF0FFF)
			    && ((HSWord (p + HS_HPPF) & 0x40000000U) || HSWord (p + HS_HPPF) == s_HS.nH || HSWord (p + HS_HPPF) == s_HS.nHWas)	// the firmware's (AGC) or ours
			    && ((HSWord (p + HS_VPPF) & 0x40000000U) || HSWord (p + HS_VPPF) == s_HS.nV || HSWord (p + HS_VPPF) == s_HS.nVWas)
			    && (   nKernel == HVS_FIRMWARE_KERNEL || nKernel == nOurs
				|| nKernel == (0x80000000U | HVS_AREA_H_AT)))	// INTEGER's or AREA's before
			{
				// every word ours, none taken from the list: one read while the firmware wrote the list carried another
				// word's top byte into the position's alpha (frames darkened, then half bright for good)
				const uintptr a = HVS_BASE + HVS_DLIST + 4 * p;
				const u32 nPtr = s_HS.nPtr0 + s_HS.nPage * s_HS.nPageBytes;
				if (HSWord (p + HS_PTR0) != nPtr)	write32 (a + 4 * HS_PTR0, nPtr);
				if (HSWord (p + 1) != s_HS.nXY)		write32 (a + 4 * 1, s_HS.nXY);
				if (HSWord (p + HS_POS1) != s_HS.nSize)	write32 (a + 4 * HS_POS1, s_HS.nSize);
				if ((HSWord (p + HS_POS2) & 0x0FFF0FFF) != s_HS.nSrc)	// a resized picture
				{
					write32 (a + 4 * HS_POS2, (HSWord (p + HS_POS2) & ~0x0FFF0FFFU) | s_HS.nSrc);
				}
				if (HSWord (p + HS_HPPF) != s_HS.nH)	write32 (a + 4 * HS_HPPF, s_HS.nH);
				if (HSWord (p + HS_VPPF) != s_HS.nV)	write32 (a + 4 * HS_VPPF, s_HS.nV);
				if (nKernel != nOursH)			write32 (a + 4 * HS_KERNEL, nOursH);	// across
				if (HSWord (p + HS_KERNEL + 1) != nOurs) write32 (a + 4 * (HS_KERNEL + 1), nOurs);	// down
				s_HS.bSeen = TRUE;
				break;
			}
			p += nWords;
		}
	}
}
#endif

boolean CRMVideo::WaitForVerticalSync (CBcmFrameBuffer *pFrameBuffer)
{
#if RASPPI == 3
	if (s_HS.bOn && s_HS.bSeen)		// channel 1's frame count (DISPSTAT1 bits 17:12), not the
	{					// firmware's wait, which has it write a fresh list over our words at every sync
		const u32 nCount = (read32 (HVS_BASE + 0x58) >> 12) & 0x3F;
		const u64 nGiveUp = CTimer::GetClockTicks64 () + 2 * GetFrameUs ();
		while (((read32 (HVS_BASE + 0x58) >> 12) & 0x3F) == nCount)
		{
			if (CTimer::GetClockTicks64 () > nGiveUp)
			{
				break;
			}
		}
		return TRUE;
	}
#endif
	if (s_nHVSCount == -2)
	{
		FindHVSCount ();
	}
	if (s_nHVSCount >= 0)
	{
		const unsigned nCount = ReadHVSCount (s_nHVSCount);
		const u64 nGiveUp = CTimer::GetClockTicks64 () + 2 * GetFrameUs ();
		while (ReadHVSCount (s_nHVSCount) == nCount)
		{
			if (CTimer::GetClockTicks64 () > nGiveUp)
			{
				CLogger::Get ()->Write (From, LogWarning, "the HVS's frame count stopped: the firmware's vsync");
				s_nHVSCount = -1;
				break;
			}
		}
		if (s_nHVSCount >= 0)
		{
			return TRUE;
		}
	}

#if RASPPI >= 5
	// For now: the firmware's wait may never answer on the Pi 5 (the link's vsync measures it), so the timer
	// keeps the frame period instead: a frame repeated or skipped whenever it drifts from the display
	static u64 s_nDue = 0;
	const u64 nNow = CTimer::GetClockTicks64 ();
	const unsigned nPeriod = GetFrameUs ();
	s_nDue = s_nDue + nPeriod < nNow ? nNow + nPeriod : s_nDue + nPeriod;
	while (CTimer::GetClockTicks64 () < s_nDue)
	{
	}
	return TRUE;
#else
	return pFrameBuffer->WaitForVerticalSync ();
#endif
}

// What auto gives with this boot's display: composite when no HDMI display answers (the 3B+'s firmware rule), never on
// the Pi 400, which has none
boolean CRMVideo::AutoComposite (void)
{
	TakeBoot ();
	return !s_bBootEDID && CMachineInfo::Get ()->GetMachineModel () != MachineModel400;
}

boolean CRMVideo::AutoSwitch (void)
{
#if RASPPI == 4
	TakeBoot ();
	CRMSettings *pSettings = CRMSettings::Get ();
	const boolean bSwitchedLast = strcmp (pSettings->GetString ("video_auto_switched", ""), "1") == 0;
	if (bSwitchedLast)
	{
		pSettings->SetString ("video_auto_switched", "");	// the guard lasts one boot
		pSettings->Save ();
	}
	if (GetSetting () != RMVideoAuto)
	{
		return FALSE;
	}
	const boolean bComposite = AutoComposite ();
	if (bComposite == (s_BootOutput == RMVideoComposite))
	{
		return FALSE;
	}
	if (bSwitchedLast)
	{
		CLogger::Get ()->Write (From, LogWarning, "auto: %s wanted again right after a switch: kept as it is",
					bComposite ? "composite" : "HDMI");
		return FALSE;
	}
	s_bAutoTVOut = bComposite;
	CString Error;
	if (!Set (RMVideoAuto, GetStandard (), IsInterlaced (), &Error))
	{
		s_bAutoTVOut = !bComposite;
		CLogger::Get ()->Write (From, LogError, "auto: video.txt not written: %s", (const char *) Error);
		return FALSE;
	}
	pSettings->SetString ("video_auto_switched", "1");
	pSettings->Save ();
	CLogger::Get ()->Write (From, LogNotice, "auto: %s from the next boot (%s)", bComposite ? "composite" : "HDMI",
				bComposite ? "no HDMI display answers" : "an HDMI display answers");

	return TRUE;
#else
	return FALSE;
#endif
}

boolean CRMVideo::HasComposite (void)
{
#if RASPPI >= 5
	return FALSE;			// the RP1's encoder has no driver
#else
	return CMachineInfo::Get ()->GetMachineModel () != MachineModel400;
#endif
}

int CRMVideo::GetHVSFrame (void)
{
#if RASPPI >= 5
	if (s_nHVSCount >= 0 && s_pHVS6Status != 0)
	{
		return (int) ReadHVSCount (s_nHVSCount);
	}
#endif
	return -1;
}

int CRMVideo::GetHVSLine (void)
{
#if RASPPI >= 5
	if (s_nHVSCount >= 0 && s_pHVS6Status != 0)
	{
		return (int) (read32 (HVS_BASE + s_pHVS6Status[s_nHVSCount]) & 0x1FFF);
	}
#endif
	return -1;
}

#if RASPPI >= 5
#include <arm_neon.h>

static unsigned s_nPresents = 0, s_nPresentUsMax = 0, s_nOvertaken = 0;
static u64 s_nPresentUsSum = 0;
static int s_nPresentLineMin = 0x7FFF, s_nPresentLineMax = -1;

void CRMVideo::Present565 (const u32 *pSrc, unsigned nSrcPitch, unsigned nWidth, unsigned nHeight,
			   u16 *pDst, unsigned nDstPitch)
{
	const u64 nStart = CTimer::GetClockTicks64 ();
	const int nLine0 = GetHVSLine ();
	boolean bOvertaken = FALSE;
	// The plane is device memory to Circle (above the ARM's RAM: Device-nGnRE, stores never merged), so each store is a bus
	// write of its own (16-bit stores, 19 ns each): eight pixels go in one 128-bit store where the row is aligned
	const uint32x4_t R = vdupq_n_u32 (0xF800), G = vdupq_n_u32 (0x07E0), B = vdupq_n_u32 (0x001F);
	for (unsigned y = 0; y < nHeight; y++)
	{
		const u32 *s = pSrc + (uintptr) y * nSrcPitch;
		u16 *d = pDst + (uintptr) y * nDstPitch;
		unsigned x = 0;
		if (((uintptr) d & 15) == 0)
		{
			for (; x + 8 <= nWidth; x += 8)
			{
				const uint32x4_t a = vld1q_u32 (s + x), b = vld1q_u32 (s + x + 4);
				const uint32x4_t pa = vorrq_u32 (vorrq_u32 (vandq_u32 (vshrq_n_u32 (a, 8), R),
									    vandq_u32 (vshrq_n_u32 (a, 5), G)),
								 vandq_u32 (vshrq_n_u32 (a, 3), B));
				const uint32x4_t pb = vorrq_u32 (vorrq_u32 (vandq_u32 (vshrq_n_u32 (b, 8), R),
									    vandq_u32 (vshrq_n_u32 (b, 5), G)),
								 vandq_u32 (vshrq_n_u32 (b, 3), B));
				*(uint16x8_t *) (d + x) = vcombine_u16 (vmovn_u32 (pa), vmovn_u32 (pb));	// one str q
			}
		}
		for (; x < nWidth; x++)
		{
			const u32 c = s[x];
			d[x] = (u16) (((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
		}
		if ((y & 31) == 31 && nLine0 >= 0 && !bOvertaken)
		{
			// the HVS composing below this row (or done, 1080 at 1080p): it read rows not yet written this frame
			bOvertaken = GetHVSLine () > (int) y;
		}
	}
	const unsigned nUs = (unsigned) (CTimer::GetClockTicks64 () - nStart);
	s_nPresents++;
	s_nPresentUsSum += nUs;
	s_nPresentUsMax = nUs > s_nPresentUsMax ? nUs : s_nPresentUsMax;
	s_nOvertaken += bOvertaken ? 1 : 0;
	s_nPresentLineMin = nLine0 < s_nPresentLineMin ? nLine0 : s_nPresentLineMin;
	s_nPresentLineMax = nLine0 > s_nPresentLineMax ? nLine0 : s_nPresentLineMax;
}

// the 50 Hz probe. The BCM2712's pixel valve 0 (Linux's bcm2712.dtsi: 0x7c410000 on the SoC bus) and HDMI0's
// timing block (0x7c701400), as Linux's vc4_crtc.c and vc4_hdmi.c (rpi-6.12.y) program them: PV_HORZA 0x0c (back porch
// 31:16, sync 15:0), PV_HORZB 0x10 (front porch 31:16, active 15:0), PV_VERTA 0x14, PV_VERTB 0x18 (alike); HDMI_HORZA 0xec
// (front porch 28:16, active 13:0, VPOS 15, HPOS 14), HDMI_HORZB 0xf0 (back porch 26:16, sync 10:0), HDMI_VERTA0 0xf4
// (sync 28:24, front porch 22:16, active 12:0), HDMI_VERTB0 0xf8, HDMI_VERTB1 0x104 (VSPO 29:16: half the line,
// progressive, in VERTB1; back porch 8:0). CEA's 50 Hz modes are their 60 Hz ones with a longer front porch at the same
// pixel clock (1080p: 88 -> 528, a line 2200 -> 2640; 720p: 110 -> 440, 1650 -> 1980)
#define PV0_BASE		(ARM_IO_BASE + 0x410000)
#define HDMI0_BASE		(ARM_IO_BASE + 0x701400)
// HDMI0's packet RAM ("packet", 0x7c703800): each InfoFrame 0x24 bytes, the AVI one (type 0x82) the third, written as Linux's
// vc4_hdmi_write_infoframe does: word 0 the header (82 02 0d), word 1 PB0 (the checksum) to PB3, word 2 PB4 (the VIC) to PB6
#define HDMI0_AVI		(ARM_IO_BASE + 0x703800 + 2 * 0x24)

// HDMI0's PHY (0x7c701d00) and rate manager (0x7c702000), as Linux's vc6_hdmi_phy_init programs them (vc4_hdmi_phy.c,
// rpi-6.12.y): the PLL's VCO at the TMDS rate x 10 x a divider, the divider the middle of those giving 8 to 12 GHz; the rate
// manager's offset the VCO / 54 MHz in 9.22 (bit 31: offset only). The lane settings are one band from 0 to 222 MHz, so
// 720p and 1080p share them: kept as the firmware set them
#define HDMI0_PHY		(ARM_IO_BASE + 0x701d00)
#define HDMI0_RM		(ARM_IO_BASE + 0x702000)

static unsigned VC6VCODivider (u64 nRate, u64 *pVCO)
{
	unsigned nDiv = 0;
	while (nRate * nDiv * 10 < 8000000000ULL) nDiv++;
	const unsigned nMin = nDiv;
	while (nRate * (nDiv + 1) * 10 < 12000000000ULL) nDiv++;
	nDiv = nMin + (nDiv - nMin) / 2;
	*pVCO = nRate * nDiv * 10;
	return nDiv;
}

static u32 RMOffset (u64 nVCO)
{
	return (u32) ((((nVCO * 2) << 22) / 54000000ULL) >> 2);
}

// The PLL moved to nRate: Linux's sequence, every other register as the firmware left it
static void SetPHYRate (u64 nRate)
{
	static const unsigned Kept[] = {0x008, 0x00c, 0x010, 0x014, 0x01c, 0x028, 0x044, 0x054, 0x060, 0x064, 0x068, 0x06c,
					0x070, 0x074, 0x078, 0x07c, 0x080};	// CTL_0..CK, REFCLK, POST_KDIV, PLL_CFG, WORD_SEL, MISC_0..8
	u32 Saved[sizeof Kept / sizeof Kept[0]];
	for (unsigned i = 0; i < sizeof Kept / sizeof Kept[0]; i++) Saved[i] = read32 (HDMI0_PHY + Kept[i]);
	const u32 nPowerUp = read32 (HDMI0_PHY + 0x004), nPLLPowerUp = read32 (HDMI0_PHY + 0x194);
	u64 nVCO;
	const unsigned nDiv = VC6VCODivider (nRate, &nVCO);
	write32 (HDMI0_PHY + 0x000, 0);				// reset: RESET_CTL, POWERUP_CTL, POST_KDIV's bypass
	write32 (HDMI0_PHY + 0x004, 0);
	write32 (HDMI0_PHY + 0x028, 1U << 4);
	for (unsigned i = 8; i < sizeof Kept / sizeof Kept[0]; i++) write32 (HDMI0_PHY + Kept[i], Saved[i]);	// MISC
	write32 (HDMI0_PHY + 0x01c, Saved[4]);			// REFCLK
	write32 (HDMI0_PHY + 0x000, 0x7f);
	write32 (HDMI0_RM + 0x018, (1U << 31) | RMOffset (nVCO));
	write32 (HDMI0_PHY + 0x02c, (1U << 10) | nDiv);
	write32 (HDMI0_PHY + 0x044, Saved[6]);			// PLL_CFG
	write32 (HDMI0_PHY + 0x028, Saved[5]);			// POST_KDIV
	for (unsigned i = 0; i < 4; i++) write32 (HDMI0_PHY + Kept[i], Saved[i]);	// the lanes
	write32 (HDMI0_PHY + 0x054, Saved[7]);			// WORD_SEL
	write32 (HDMI0_PHY + 0x004, nPowerUp);
	write32 (HDMI0_PHY + 0x194, nPLLPowerUp);
	write32 (HDMI0_PHY + 0x190, read32 (HDMI0_PHY + 0x190) & ~1U);	// the PLL's reset pulsed: it locks again
	write32 (HDMI0_PHY + 0x190, read32 (HDMI0_PHY + 0x190) | 1U);
}

// The AVI InfoFrame's VIC changed to nVIC, the checksum kept right (a frame or two may go out half written); FALSE when
// the packet there isn't an AVI InfoFrame
// The no-copy lists (SetPlane32, below): the firmware's entry, kept once captured
static u32 s_FirmwareEntry[8];
static unsigned s_nFirmwareList = 0;
static const unsigned s_ListAt[2] = {3584, 3616};

static uintptr ListPointer (void)
{
	const unsigned *pStatus = HVS6Status ();
	return pStatus == 0 ? 0 : HVS_BASE + (pStatus == HVS6StatusC ? 0x3c : 0x110);
}

// bWide: the picture's aspect, PB2's bits 5:4 (2 16:9, 1 4:3)
static boolean SetAVIVIC (unsigned nVIC, CString *pNote, boolean bWide = TRUE)
{
	const u32 nHead = read32 (HDMI0_AVI), nWord1Old = read32 (HDMI0_AVI + 4), nWord2 = read32 (HDMI0_AVI + 8);
	if ((nHead & 0xFFFFFF) != 0x0D0282)
	{
		pNote->Format ("no AVI InfoFrame (%08x)", nHead);
		return FALSE;
	}
	const unsigned nOld = nWord2 & 0x7F;
	const unsigned nPB2Old = (nWord1Old >> 16) & 0xFF, nPB2 = (nPB2Old & ~0x30U) | (bWide ? 0x20U : 0x10U);
	const u32 nWord1 = (nWord1Old & ~(0xFFU << 16)) | (nPB2 << 16);
	const unsigned nSum = ((nWord1 & 0xFF) + nOld - nVIC + nPB2Old - nPB2) & 0xFF;	// the bytes' sum stays 0 mod 256
	// as Linux's vc4_hdmi_stop_packet and write_infoframe: the packet off (RAM_PACKET_CONFIG 0xc4 bit 2), its status
	// (0xcc) idle, written, on again
	write32 (HDMI0_BASE + 0xc4, read32 (HDMI0_BASE + 0xc4) & ~(1U << 2));
	const u64 nGiveUp = CTimer::GetClockTicks64 () + 100000;
	while ((read32 (HDMI0_BASE + 0xcc) & (1U << 2)) && CTimer::GetClockTicks64 () < nGiveUp)
	{
	}
	const boolean bIdle = !(read32 (HDMI0_BASE + 0xcc) & (1U << 2));
	write32 (HDMI0_AVI + 8, (nWord2 & ~0x7FU) | nVIC);
	write32 (HDMI0_AVI + 4, (nWord1 & ~0xFFU) | nSum);
	write32 (HDMI0_BASE + 0xc4, read32 (HDMI0_BASE + 0xc4) | (1U << 2));
	pNote->Format ("AVI VIC %u -> %u (%s; read back %u)", nOld, nVIC, bIdle ? "stopped first" : "never idle",
		       read32 (HDMI0_AVI + 8) & 0x7F);
	return TRUE;
}

struct TPropertyTagTimings		// the firmware's GET_DISPLAY_TIMING (0x00040017), SET_TIMING (0x00048017): Linux's set_timings
{
	TPropertyTag	Tag;
	u8		nDisplay;
	u8		nPadding;
	u16		nVIC;
	u32		nClockKHz;
	u16		nHDisplay, nHSyncStart, nHSyncEnd, nHTotal, nHSkew, nVDisplay;
	u16		nVSyncStart, nVSyncEnd, nVTotal, nVScan, nVRefresh, nPadding2;
	u32		nFlags;			// 1 hsync +, 2 vsync +, (2 << 4) 16:9
}
PACKED;

struct TPropertyTagEDIDDisplay		// GET_EDID_BLOCK_DISPLAY (0x00030023)
{
	TPropertyTag	Tag;
	u32		nBlock;
	u32		nDisplay;
	u8		EDID[128];
}
PACKED;

// a CEA mode of our own on the Pi 5's HDMI0, live: the firmware's plane cropped and HVS
// channel 0 resized (when the firmware's list is the one shown), pixel valve 0's and HDMI0's timing, the PLL when the
// clock changes, HDMI audio's CTS, the AVI VIC and aspect. At a frame's start of channel 0
boolean CRMVideo::SetMode5 (unsigned nLines, unsigned nHz, CString *pNote)
{
	struct TMode { unsigned nLines, nHz, nW, nFP, nSync, nBP, nVFP, nVSync, nVBP, nVIC; u64 nClock; boolean bPos, bWide; };
	static const TMode Modes[] =
	{	// CEA-861: 1080p60 (16), 1080p50 (31), 720p60 (4), 720p50 (19), 576p50 (17), 480p60 (2, 59.94 Hz)
		{1080, 60, 1920, 88, 44, 148, 4, 5, 36, 16, 148500000ULL, TRUE, TRUE},
		{1080, 50, 1920, 528, 44, 148, 4, 5, 36, 31, 148500000ULL, TRUE, TRUE},
		{720, 60, 1280, 110, 40, 220, 5, 5, 20, 4, 74250000ULL, TRUE, TRUE},
		{720, 50, 1280, 440, 40, 220, 5, 5, 20, 19, 74250000ULL, TRUE, TRUE},
		{576, 50, 720, 12, 64, 68, 5, 5, 39, 17, 27000000ULL, FALSE, FALSE},
		{480, 60, 720, 16, 62, 60, 9, 6, 30, 2, 27000000ULL, FALSE, FALSE},
	};
	const TMode *pM = 0;
	for (unsigned i = 0; i < sizeof Modes / sizeof Modes[0]; i++)
	{
		if (Modes[i].nLines == nLines && Modes[i].nHz == nHz) pM = &Modes[i];
	}
	const unsigned *pStatus = HVS6Status ();
	if (pM == 0 || pStatus == 0)
	{
		pNote->Format ("%up%u: %s", nLines, nHz, pM == 0 ? "not a mode known here" : "no HVS");
		return FALSE;
	}
	const TMode &M = *pM;
	const u32 nHorzB = read32 (PV0_BASE + 0x10);
	const unsigned nPPC = (read32 (HDMI0_BASE + 0xec) & 0x3FFF) == 2 * (nHorzB & 0xFFFF) ? 2 : 1;
	const unsigned nOldW = (nHorzB & 0xFFFF) * nPPC;
	const u64 nOldClock = nOldW == 1920 ? 148500000ULL : nOldW == 1280 ? 74250000ULL : 27000000ULL;
	const unsigned nFirmware = read32 (ListPointer ()) & 0xFFF;
	const unsigned nList = s_nFirmwareList != 0 ? s_nFirmwareList : nFirmware;	// the firmware's plane, shown or not
	const uintptr nEntry = HVS_BASE + 0x4000 + 4 * nList;
	const boolean bEntry = (read32 (nEntry) & 0x40008000) == 0x40008000;		// valid and unity: POS2 its fourth word
	const unsigned *pCtrl0 = pStatus == HVS6StatusC ? HVS6Ctrl0C : HVS6Ctrl0D;

	const unsigned nCount = (read32 (HVS_BASE + pStatus[0]) >> 16) & 0x3F;
	const u64 nGiveUp = CTimer::GetClockTicks64 () + 50000;
	while (((read32 (HVS_BASE + pStatus[0]) >> 16) & 0x3F) == nCount && CTimer::GetClockTicks64 () < nGiveUp)
	{
	}
	if (bEntry)
	{
		write32 (nEntry + 12, ((M.nLines - 1) << 16) | (M.nW - 1));
	}
	write32 (HVS_BASE + pCtrl0[0], (read32 (HVS_BASE + pCtrl0[0]) & ~((0x1FFFU << 16) | 0x1FFFU))
					 | ((M.nW - 1) << 16) | (M.nLines - 1));
	write32 (PV0_BASE + 0x0c, ((M.nBP / nPPC) << 16) | (M.nSync / nPPC));
	write32 (PV0_BASE + 0x10, ((M.nFP / nPPC) << 16) | (M.nW / nPPC));
	write32 (PV0_BASE + 0x14, (M.nVBP << 16) | M.nVSync);
	write32 (PV0_BASE + 0x18, (M.nVFP << 16) | M.nLines);
	write32 (HDMI0_BASE + 0xec, (M.bPos ? 3U << 14 : 0) | (M.nFP << 16) | M.nW);	// VPOS, HPOS: the syncs' polarity
	write32 (HDMI0_BASE + 0xf0, (M.nBP << 16) | M.nSync);
	const u32 nVA = (M.nVSync << 24) | ((M.nVFP - 4) << 16) | M.nLines;	// the firmware's front porch 4 lines less
	write32 (HDMI0_BASE + 0xf4, nVA);
	write32 (HDMI0_BASE + 0x100, nVA);
	write32 (HDMI0_BASE + 0xf8, M.nVBP);
	write32 (HDMI0_BASE + 0x104, M.nVBP);
	if (M.nClock != nOldClock)
	{
		SetPHYRate (M.nClock);
	}
	FixAudioClock ();
	CString AVI;
	SetAVIVIC (M.nVIC, &AVI, M.bWide);
	pNote->Format ("%ux%u at %u Hz (syncs %s)%s%s; %s", M.nW, M.nLines, M.nHz, M.bPos ? "+" : "-",
		       M.nClock != nOldClock ? ", the PLL" : "", bEntry ? "" : ", the firmware's plane not seen", (const char *) AVI);
	return TRUE;
}

// Circle's HDMI sound takes the pixel clock from the firmware's PIXEL_BVB clock, not HDMI's on the
// Pi 5 (CTS 324,000 at 1080p); with its N (the rate x 128 / 1000) CTS is the pixel clock / 1000. Written while sound runs
void CRMVideo::FixAudioClock (void)
{
	const u32 nHorzB = read32 (PV0_BASE + 0x10);
	const unsigned nPPC = (read32 (HDMI0_BASE + 0xec) & 0x3FFF) == 2 * (nHorzB & 0xFFFF) ? 2 : 1;
	const unsigned nW = (nHorzB & 0xFFFF) * nPPC;
	const u32 nCTS = nW == 1920 ? 148500 : nW == 1280 ? 74250 : 27000;
	if (read32 (HDMI0_BASE + 0xd4) != 0 && read32 (HDMI0_BASE + 0xd4) != nCTS)
	{
		CLogger::Get ()->Write (From, LogNotice, "HDMI audio's CTS %u -> %u", read32 (HDMI0_BASE + 0xd4), nCTS);
		write32 (HDMI0_BASE + 0xd4, nCTS);
		write32 (HDMI0_BASE + 0xd8, nCTS);
	}
}

boolean CRMVideo::CmdDisplay (int argc, char **argv, CString *pReply, void *pParam)
{
	const u32 nHorzA = read32 (PV0_BASE + 0x0c), nHorzB = read32 (PV0_BASE + 0x10);
	const u32 nVertA = read32 (PV0_BASE + 0x14), nVertB = read32 (PV0_BASE + 0x18);
	// the firmware runs the pixel valve at two pixels a clock (960 for HDMI0's 1920): its horizontal fields in clocks
	const unsigned nPPC = (read32 (HDMI0_BASE + 0xec) & 0x3FFF) == 2 * (nHorzB & 0xFFFF) ? 2 : 1;
	const unsigned nHActive = (nHorzB & 0xFFFF) * nPPC, nHFP = (nHorzB >> 16) * nPPC;
	const unsigned nHSync = (nHorzA & 0xFFFF) * nPPC, nHBP = (nHorzA >> 16) * nPPC;
	const unsigned nVActive = nVertB & 0xFFFF, nVFP = nVertB >> 16, nVSync = nVertA & 0xFFFF, nVBP = nVertA >> 16;
	const unsigned nHTotal = nHActive + nHFP + nHSync + nHBP, nVTotal = nVActive + nVFP + nVSync + nVBP;

	const boolean bWrites =    (argc >= 4 && strcmp (argv[1], "mode") == 0)
				|| (argc >= 3 && (strcmp (argv[1], "fw") == 0 || strcmp (argv[1], "regs") == 0));
	if (bWrites && !IsDevelopment ())	// they write the display's registers: development cards only
	{
		pReply->Format ("display %s: a development card's only (rmdev=1 in cmdline.txt, or devlink.txt)", argv[1]);
		return FALSE;
	}

	if (argc >= 4 && strcmp (argv[1], "mode") == 0)	// a CEA mode of our own, live
	{
		return SetMode5 ((unsigned) atoi (argv[2]), (unsigned) atoi (argv[3]), pReply);
	}

	if (argc >= 3 && (strcmp (argv[2], "50") == 0 || strcmp (argv[2], "60") == 0))
	{
		const boolean b50 = argv[2][0] == '5';
		const boolean b1080 = nHActive == 1920 && nVActive == 1080;
		if (!b1080 && !(nHActive == 1280 && nVActive == 720))
		{
			pReply->Format ("the display is %ux%u: only CEA 1080p and 720p are known", nHActive, nVActive);
			return FALSE;
		}
		const unsigned nWantTotal = b1080 ? (b50 ? 2640 : 2200) : (b50 ? 1980 : 1650);
		const unsigned nWantFP = nWantTotal - nHActive - nHSync - nHBP;
		if (strcmp (argv[1], "fw") == 0)
		{
			TPropertyTagTimings T;
			memset (&T, 0, sizeof T);
			T.nDisplay = 0;
			T.nVIC = b1080 ? (b50 ? 31 : 16) : (b50 ? 19 : 4);
			T.nClockKHz = b1080 ? 148500 : 74250;
			T.nHDisplay = nHActive;
			T.nHSyncStart = nHActive + nWantFP;
			T.nHSyncEnd = T.nHSyncStart + nHSync;
			T.nHTotal = nWantTotal;
			T.nVDisplay = nVActive;
			T.nVSyncStart = nVActive + nVFP;
			T.nVSyncEnd = T.nVSyncStart + nVSync;
			T.nVTotal = nVTotal;
			T.nVRefresh = b50 ? 50 : 60;
			T.nFlags = 1 | 2 | (2 << 4);
			CBcmPropertyTags Tags;
			const boolean bOK = Tags.GetTag (0x00048017, &T, sizeof T, sizeof T - sizeof (TPropertyTag));
			pReply->Format ("SET_TIMING %s: answered %d", b50 ? "50" : "60", bOK);
			return bOK;
		}
		if (strcmp (argv[1], "regs") == 0)
		{
			const int nCount = GetHVSFrame ();		// at a frame's start, the change lands in the blanking (or near it)
			const u64 nGiveUp = CTimer::GetClockTicks64 () + 50000;
			while (nCount >= 0 && GetHVSFrame () == nCount && CTimer::GetClockTicks64 () < nGiveUp)
			{
			}
			// the pixel valve's in its clocks, HDMI0's in pixels; VSPO left as the firmware set it (0)
			write32 (PV0_BASE + 0x10, ((nWantFP / nPPC) << 16) | (nHActive / nPPC));
			const u32 nHDMIHorzA = read32 (HDMI0_BASE + 0xec);
			write32 (HDMI0_BASE + 0xec, (nHDMIHorzA & ~(0x1FFFU << 16)) | (nWantFP << 16));
			CString AVI;
			SetAVIVIC (b1080 ? (b50 ? 31 : 16) : (b50 ? 19 : 4), &AVI);
			pReply->Format ("front porch %u -> %u, line %u -> %u (%s Hz at the same clock, %u pixel(s) a clock); hdmi horza %08x "
					"-> %08x, pv0 horzb %08x; %s", nHFP, nWantFP, nHTotal, nWantTotal, b50 ? "50" : "60", nPPC, nHDMIHorzA,
					read32 (HDMI0_BASE + 0xec), read32 (PV0_BASE + 0x10), (const char *) AVI);
			return TRUE;
		}
	}

	pReply->Format ("pv0 (%u px a clock) %ux%u h fp %u sync %u bp %u (line %u) v fp %u sync %u bp %u (frame %u) ctl=%08x vctl=%08x "
			"stat=%08x;", nPPC, nHActive, nVActive, nHFP, nHSync, nHBP, nHTotal, nVFP, nVSync, nVBP, nVTotal,
			read32 (PV0_BASE + 0x00),
			read32 (PV0_BASE + 0x04), read32 (PV0_BASE + 0x2c));
	const u32 nHA = read32 (HDMI0_BASE + 0xec), nHB = read32 (HDMI0_BASE + 0xf0);
	const u32 nVA = read32 (HDMI0_BASE + 0xf4), nVB0 = read32 (HDMI0_BASE + 0xf8), nVB1 = read32 (HDMI0_BASE + 0x104);
	CString Item;
	Item.Format (" hdmi0 h active %u fp %u bp %u sync %u pos %u%u v active %u fp %u sync %u vspo %u/%u bp %u (horza=%08x horzb=%08x "
		     "verta0=%08x vertb0=%08x vertb1=%08x);", nHA & 0x3FFF, (nHA >> 16) & 0x1FFF, (nHB >> 16) & 0x7FF, nHB & 0x7FF,
		     (nHA >> 15) & 1, (nHA >> 14) & 1, nVA & 0x1FFF, (nVA >> 16) & 0x7F, (nVA >> 24) & 0x1F, (nVB0 >> 16) & 0x3FFF,
		     (nVB1 >> 16) & 0x3FFF, nVB1 & 0x1FF, nHA, nHB, nVA, nVB0, nVB1);
	pReply->Append (Item);
	u64 nVCO;
	const unsigned nDiv = VC6VCODivider (nHActive == 1920 ? 148500000ULL : nHActive == 1280 ? 74250000ULL : 27000000ULL, &nVCO);
	Item.Format (" phy rm_offset=%08x vcoclk_div=%08x (Linux's for this mode: %08x, %08x) cts=%u/%u crp=%08x;",
		     read32 (HDMI0_RM + 0x018), read32 (HDMI0_PHY + 0x02c), (1U << 31) | RMOffset (nVCO), (1U << 10) | nDiv,
		     read32 (HDMI0_BASE + 0xd4), read32 (HDMI0_BASE + 0xd8), read32 (HDMI0_BASE + 0xd0));
	pReply->Append (Item);
	Item.Format (" avi %08x %08x %08x (vic %u) packets on %08x;", read32 (HDMI0_AVI), read32 (HDMI0_AVI + 4),
		     read32 (HDMI0_AVI + 8), read32 (HDMI0_AVI + 8) & 0x7F, read32 (HDMI0_BASE + 0xc4));
	pReply->Append (Item);
	TPropertyTagTimings T;
	memset (&T, 0, sizeof T);
	CBcmPropertyTags Tags;
	if (Tags.GetTag (0x00040017, &T, sizeof T, sizeof T - sizeof (TPropertyTag)))
	{
		Item.Format (" fw timing: display %u vic %u %u kHz h %u %u %u %u v %u %u %u %u %u Hz flags %x;", T.nDisplay, T.nVIC,
			     T.nClockKHz, T.nHDisplay, T.nHSyncStart, T.nHSyncEnd, T.nHTotal, T.nVDisplay, T.nVSyncStart,
			     T.nVSyncEnd, T.nVTotal, T.nVRefresh, T.nFlags);
	}
	else
	{
		Item = " fw timing: no answer;";
	}
	pReply->Append (Item);
	TPropertyTagEDIDDisplay E;
	memset (&E, 0, sizeof E);
	if (Tags.GetTag (0x00030023, &E, sizeof E, 8))
	{
		Item.Format (" fw edid (display): block %u display %u bytes %02x %02x %02x %02x %02x %02x %02x %02x, name at 0x5f %c%c%c%c",
			     E.nBlock, E.nDisplay, E.EDID[0], E.EDID[1], E.EDID[2], E.EDID[3], E.EDID[4], E.EDID[5], E.EDID[6],
			     E.EDID[7], E.EDID[0x5f], E.EDID[0x60], E.EDID[0x61], E.EDID[0x62]);
	}
	else
	{
		Item = " fw edid (display): no answer";
	}
	pReply->Append (Item);

	return TRUE;
}

// the no-copy probe: our own display lists for HVS channel 0, in its list memory at words 3584 and 3616 (the head
// field is 12 bits; the firmware's list at 672), each a copy of the firmware's plane entry (captured once) made RGBA8888,
// order ARGB (Linux's XRGB8888), alpha fixed, our frame's address and pitch, then the end. A flip writes the channel's list
// pointer (SCALER6_DISPX_LPTRS: the C1's 0x3c, the D0's 0x110), which the HVS takes at its next frame, as Linux does.
//
// HW 2X: a scaled entry, the BCM2712's layout from Linux's vc6_plane_mode_set (rpi-6.12.y's
// vc4_plane.c, as facts): CTL0 without UNITY, both channels' scaling PPF horizontally and vertically (mode 0); POS0, CTL2;
// POS1 the scaled size; POS2 the source's; POS3 context; PTR0 to PTR2; the line buffer's start (LBM units); the H-PPF and
// V-PPF words (vc4_write_ppf: the scale src/dst in 16.16, its low bit cleared, an initial phase of -1/2 pixel in 64ths, AGC;
// NOINTERP for nearest neighbour) and the V-PPF context; four filter-kernel pointers (H and V, both channels); the end:
// 17 words before it. The kernels: 11 words each in the list memory beside our lists (vc4_hvs.c's linear-phase layout:
// 16 coefficients of 9 bits, three a word, then the first five words mirrored); the LBM at the pool's top
// (SCALER6_LBM_SIZE), ceil (width x 4 words x 3 components / 128) units for an RGB plane (__vc6_lbm_size)
#define HVS6_CXM_SIZE		0x04		// the list memory, in words
#define HVS6_LBM_SIZE		0x08		// the line buffer, in its units
#define HVS6_UBM_SIZE		0x0c
#define HVS6D_FETCH_STATUS	0x28		// the D0's (the C1's map differs from 0x28 on)
#define HVS6D_HANDLE_ERROR	0x2c
#define HVS6D_DL_STATUS		0x34
#define HVS6C_BAD_LBM		0x228		// the C1's
static const unsigned s_KernelAt[CRMVideo::ScalerFilters] = {3648, 3660, 3672};	// after our two lists' 32 words each
#define AREA_H_AT	3684		// FILTERED's kernels, across and down, from the scales
#define AREA_V_AT	3696
static boolean s_bKernelsLoaded = FALSE;
static CRMVideo::TScalerFilter s_ScalerFilter = CRMVideo::ScalerMitchell;
static int s_CustomKernel[16] = {0, -2, -6, -8, -10, -8, -3, 2, 18, 50, 82, 119, 155, 187, 213, 227};
static struct
{
	const u32 *pFrame;
	unsigned nPitch, nWidth, nHeight, nOutWidth, nOutHeight, nOutX, nOutY;
	CRMVideo::TPlaneKernel Kernel;
} s_Slot[2];

static void WriteKernel (unsigned nAt, const int *pC)	// 16 coefficients, Linux's VC4_LINEAR_PHASE_KERNEL
{
	u32 Words[11];
	PackKernel (pC, Words);
	for (unsigned i = 0; i < 11; i++)
	{
		write32 (HVS_BASE + 0x4000 + 4 * (nAt + i), Words[i]);
	}
}

static void LoadKernels (void)
{
	static const int Mitchell[16] = {0, -2, -6, -8, -10, -8, -3, 2, 18, 50, 82, 119, 155, 187, 213, 227};
	static const int Nearest[16] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 255, 255, 255, 255};
	WriteKernel (s_KernelAt[CRMVideo::ScalerMitchell], Mitchell);
	WriteKernel (s_KernelAt[CRMVideo::ScalerNearest], Nearest);
	WriteKernel (s_KernelAt[CRMVideo::ScalerCustom], s_CustomKernel);
	s_bKernelsLoaded = TRUE;
}

// FILTERED's (AREA's) kernel, written where it goes
static void WriteAreaKernel (unsigned nAt, unsigned nSrc, unsigned nDst)
{
	int C[16];
	AreaCoefficients (nSrc, nDst, C);
	WriteKernel (nAt, C);
}

// a whole multiple's scale word, exactly: src / dst rounded up and made even, the phase -1/2 pixel, nearest
static u32 PPFWordExact (unsigned nSrc, unsigned nDst)
{
	u32 nScale = (u32) ((((u64) nSrc << 16) + nDst - 1) / nDst);
	nScale += nScale & 1;
	return 0x80000000U | 0x40000000U | ((nScale & 0x1FFFF) << 8) | (u32) (-32 & 0x7F);
}

// The planes' byte order: 2, blue first in memory (0xAARRGGBB words), ours; 3, red first (a GPU's R8G8B8A8 image)
static u32 s_nPlaneOrder = 2;

void CRMVideo::SetPlaneRedFirst (boolean bRedFirst)
{
	s_nPlaneOrder = bRedFirst ? 3 : 2;
}

boolean CRMVideo::SetPlane32 (unsigned nSlot, const u32 *pFrame, unsigned nPitchBytes, unsigned nWidth, unsigned nHeight,
			      unsigned nOutWidth, unsigned nOutHeight, unsigned nOutX, unsigned nOutY, TPlaneKernel Kernel)
{
	const uintptr nLPTRS = ListPointer ();
	if (nLPTRS == 0 || nSlot > 1)
	{
		return FALSE;
	}
	if (s_nFirmwareList == 0)
	{
		const unsigned nList = read32 (nLPTRS) & 0xFFF;
		for (unsigned i = 0; i < 8; i++) s_FirmwareEntry[i] = read32 (HVS_BASE + 0x4000 + 4 * (nList + i));
		if ((s_FirmwareEntry[0] & 0xC000801F) != 0x40008004)	// valid, unity, RGB565, not the end: the entry seen
		{
			CLogger::Get ()->Write (From, LogWarning, "plane32: the firmware's entry is %08x", s_FirmwareEntry[0]);
			return FALSE;
		}
		s_nFirmwareList = nList;
	}
	const boolean bScaled = nOutWidth != 0 && nOutHeight != 0 && (nOutWidth != nWidth || nOutHeight != nHeight);
	if (bScaled && (nWidth > nOutWidth || nHeight > nOutHeight || nOutWidth > 4096 || nOutHeight > 4096))
	{
		return FALSE;					// up only (the PPF; TPZ for down isn't written)
	}
	s_Slot[nSlot] = {pFrame, nPitchBytes, nWidth, nHeight, bScaled ? nOutWidth : 0, bScaled ? nOutHeight : 0, nOutX, nOutY,
			 Kernel};
	const boolean bExact = Kernel == PlaneExact;
	const uintptr L = HVS_BASE + 0x4000 + 4 * s_ListAt[nSlot];
	const u64 nAddress = (u64) (uintptr) pFrame;
	const u32 nCtl0 = s_FirmwareEntry[0] & ~((0x3FU << 24) | (3U << 13) | (0x3FU << 5) | 0x1FU);	// size, order, SCL0/1, format
	if (!bScaled)
	{
		write32 (L + 0, nCtl0 | (8U << 24) | (s_nPlaneOrder << 13) | 7U);
		write32 (L + 4, s_FirmwareEntry[1]);
		write32 (L + 8, (s_FirmwareEntry[2] & ~(3U << 30)) | (1U << 30));	// alpha fixed: the pixels' own ignored
		write32 (L + 12, ((nHeight - 1) << 16) | (nWidth - 1));
		write32 (L + 16, 0xC0C0C0C0);
		write32 (L + 20, (s_FirmwareEntry[5] & ~0xFFU) | (u32) ((nAddress >> 32) & 0xFF));
		write32 (L + 24, (u32) nAddress);
		write32 (L + 28, nPitchBytes);
		write32 (L + 32, 0x80000000);			// the end
		return TRUE;
	}
	if (!s_bKernelsLoaded)
	{
		if (read32 (HVS_BASE + HVS6_CXM_SIZE) < s_KernelAt[ScalerCustom] + 11)
		{
			CLogger::Get ()->Write (From, LogWarning, "plane32: the list memory is %u words", read32 (HVS_BASE + HVS6_CXM_SIZE));
			return FALSE;
		}
		LoadKernels ();
	}
	unsigned nLBMSize = read32 (HVS_BASE + HVS6_LBM_SIZE);
	nLBMSize = nLBMSize != 0 && nLBMSize <= 0x10000 ? nLBMSize : 1024;
	const unsigned nLBM = (((nWidth + 3) & ~3U) * 4 * 3 + 127) / 128;
	if (nLBM > nLBMSize)
	{
		return FALSE;
	}
	const boolean bNearest = s_ScalerFilter == ScalerNearest;
	u32 nKernel = s_KernelAt[bExact ? ScalerNearest : s_ScalerFilter] & 0x3FFF, nKernelV = nKernel;
	boolean bArea = Kernel == PlaneArea;
	if (bArea && read32 (HVS_BASE + HVS6_CXM_SIZE) < AREA_V_AT + 11)
	{
		bArea = FALSE;					// no room: the filter chosen
	}
	if (bArea)
	{
		WriteAreaKernel (AREA_H_AT, nWidth, nOutWidth);
		WriteAreaKernel (AREA_V_AT, nHeight, nOutHeight);
		nKernel = AREA_H_AT;
		nKernelV = AREA_V_AT;
	}
	write32 (L + 0, (nCtl0 & ~(1U << 15)) | (17U << 24) | (s_nPlaneOrder << 13) | 7U);	// not unity; SCL0, SCL1 0: H PPF, V PPF
	// POS0: the place (SCALER6_POS0's x 12:0 and y 28:16, as Linux's vc6_plane_mode_set; 0, 0 before)
	write32 (L + 4, (s_FirmwareEntry[1] & ~((0x1FFFU << 16) | 0x1FFFU)) | (nOutY << 16) | nOutX);
	write32 (L + 8, (s_FirmwareEntry[2] & ~(3U << 30)) | (1U << 30));
	write32 (L + 12, ((nOutHeight - 1) << 16) | (nOutWidth - 1));	// POS1: the scaled size
	write32 (L + 16, ((nHeight - 1) << 16) | (nWidth - 1));	// POS2: the source's
	write32 (L + 20, 0xC0C0C0C0);				// POS3: context
	write32 (L + 24, (s_FirmwareEntry[5] & ~0xFFU) | (u32) ((nAddress >> 32) & 0xFF));
	write32 (L + 28, (u32) nAddress);
	write32 (L + 32, nPitchBytes);
	write32 (L + 36, nLBMSize - nLBM);			// the line buffer: the pool's top
	write32 (L + 40,   bExact ? PPFWordExact (nWidth, nOutWidth) : bArea ? PPFWordArea (nWidth, nOutWidth)
			 : PPFWord (nWidth, nOutWidth, bNearest));
	write32 (L + 44,   bExact ? PPFWordExact (nHeight, nOutHeight) : bArea ? PPFWordArea (nHeight, nOutHeight)
			 : PPFWord (nHeight, nOutHeight, bNearest));
	write32 (L + 48, 0xC0C0C0C0);				// the V-PPF's context
	for (unsigned i = 0; i < 4; i++) write32 (L + 52 + 4 * i, i & 1 ? nKernelV : nKernel);	// H, V PPF: planes 0, 1
	write32 (L + 68, 0x80000000);				// the end
	return TRUE;
}

void CRMVideo::SetScalerFilter (TScalerFilter Filter)
{
	if (Filter >= ScalerFilters)
	{
		return;
	}
	s_ScalerFilter = Filter;
	for (unsigned i = 0; i < 2; i++)			// the scaled entries written again with it
	{
		if (s_Slot[i].pFrame != 0 && s_Slot[i].nOutWidth != 0)
		{
			SetPlane32 (i, s_Slot[i].pFrame, s_Slot[i].nPitch, s_Slot[i].nWidth, s_Slot[i].nHeight, s_Slot[i].nOutWidth,
				    s_Slot[i].nOutHeight, s_Slot[i].nOutX, s_Slot[i].nOutY, s_Slot[i].Kernel);
		}
	}
}

CRMVideo::TScalerFilter CRMVideo::GetScalerFilter (void)
{
	return s_ScalerFilter;
}

void CRMVideo::LoadScalerKernel (const int *pCoefficients16)
{
	memcpy (s_CustomKernel, pCoefficients16, sizeof s_CustomKernel);
	if (s_bKernelsLoaded)
	{
		WriteKernel (s_KernelAt[ScalerCustom], s_CustomKernel);
	}
}

void CRMVideo::FlipPlane32 (unsigned nSlot, const void *pFrame, unsigned nBytes)
{
	const uintptr nLPTRS = ListPointer ();
	if (nLPTRS == 0 || s_nFirmwareList == 0)
	{
		return;
	}
	CleanDataCacheRange ((u64) (uintptr) pFrame, nBytes);	// the HVS reads memory, not the cache
	DataSyncBarrier ();
	write32 (nLPTRS, s_ListAt[nSlot]);
}

void CRMVideo::RestorePlane (void)
{
	const uintptr nLPTRS = ListPointer ();
	if (nLPTRS != 0 && s_nFirmwareList != 0)
	{
		write32 (nLPTRS, s_nFirmwareList);
	}
}

#if RASPPI >= 5
// CRMFrameBuffer on the Pi 5 (rmvideo.h). The firmware's plane is asked for once, black: its list entry is what
// SetPlane32 copies (emu_platform's SetFrameBuffer does the same). A deleted framebuffer's block is kept for the next
// one (Cannonball makes its own again): Circle's heap never reuses a freed block this big
static CBcmFrameBuffer *s_pFirmwarePlane = 0;
static u8 *s_pSpareBlock = 0;
static unsigned s_nSpareBytes = 0;
static unsigned s_nShows = 0, s_nShowUsMax = 0;		// the link's `present`: what Show costs
static u64 s_nShowUsSum = 0;
CRMFrameBuffer *CRMFrameBuffer::s_pLive = 0;

CRMFrameBuffer::CRMFrameBuffer (unsigned nWidth, unsigned nHeight, unsigned nDepth, unsigned nVirtualWidth,
				unsigned nVirtualHeight)
:	m_nWidth (nWidth),
	m_nHeight (nHeight),
	m_nDepth (nDepth),
	m_nPages (nVirtualHeight >= 2 * nHeight ? 2 : 1),
	m_nPitch ((nWidth * 4 + 255) & ~255U),
	m_pBlock (0),
	m_nBlockBytes (0),
	m_pBuffer (0),
	m_bShown (FALSE),
	m_nShownPage (0),
	m_bFlipped (FALSE),
	m_nOutWidth (0),
	m_nOutHeight (0),
	m_nOutPitch (0),
	m_nOut (0),
	m_pOut (0),
	m_pColumn (0)
{
	(void) nVirtualWidth;
}

CRMFrameBuffer::~CRMFrameBuffer (void)
{
	if (s_pLive == this)
	{
		s_pLive = 0;
	}
	if (m_bShown)
	{
		CRMVideo::RestorePlane ();		// the firmware's list again, taken at the HVS's next frame
		CTimer::SimpleMsDelay (50);		// before the pages can be written again
	}
	delete [] m_pColumn;
	if (m_pBlock != 0)
	{
		if (s_pSpareBlock == 0 || s_nSpareBytes < m_nBlockBytes)
		{
			delete [] s_pSpareBlock;
			s_pSpareBlock = m_pBlock;
			s_nSpareBytes = m_nBlockBytes;
		}
		else
		{
			delete [] m_pBlock;
		}
	}
}

boolean CRMFrameBuffer::Initialize (void)
{
	if (m_nDepth != 32 || m_nWidth == 0 || m_nHeight == 0 || m_pBlock != 0)
	{
		CLogger::Get ()->Write (From, LogError, "the frames %ux%ux%u: the Pi 5 takes 32 bits", m_nWidth, m_nHeight, m_nDepth);
		return FALSE;
	}
	if (s_pFirmwarePlane == 0)
	{
		unsigned nW, nH;
		if (!CRMVideo::GetDisplaySize (&nW, &nH))
		{
			nW = m_nWidth;
			nH = m_nHeight;
		}
		CBcmFrameBuffer *pPlane = new CBcmFrameBuffer (nW, nH, 16, nW, nH);
		if (pPlane == 0 || !pPlane->Initialize ())
		{
			CLogger::Get ()->Write (From, LogError, "the firmware's plane %ux%ux16 failed", nW, nH);
			delete pPlane;
			return FALSE;
		}
		u8 *pPixels = (u8 *) (uintptr) pPlane->GetBuffer ();
		for (unsigned y = 0; y < nH; y++)
		{
			memset (pPixels + y * pPlane->GetPitch (), 0, nW * 2);
		}
		s_pFirmwarePlane = pPlane;
	}

	// the display: the mode TakeBoot set (the firmware's dimensions may still be its own preferred mode's)
	const unsigned nLines = CRMVideo::GetHDMILines ();
	const unsigned nDisplayW = nLines >= 1080 ? 1920 : nLines == 720 ? 1280 : 720;
	const unsigned nDisplayH = nLines;
	const boolean bStretch =    m_nWidth <= nDisplayW && m_nHeight <= nDisplayH
				 && (m_nWidth < nDisplayW || m_nHeight < nDisplayH);
	if (bStretch)
	{
		m_nOutWidth = nDisplayW;
		m_nOutHeight = nDisplayH;
		m_nOutPitch = (nDisplayW * 4 + 255) & ~255U;
		m_pColumn = new u16[nDisplayW];
		if (m_pColumn == 0)
		{
			CLogger::Get ()->Write (From, LogError, "the frames %ux%u: no memory", m_nWidth, m_nHeight);
			return FALSE;
		}
		for (unsigned x = 0; x < nDisplayW; x++)	// each display pixel's centre, in the frame
		{
			m_pColumn[x] = (u16) (((2 * x + 1) * m_nWidth) / (2 * nDisplayW));
		}
	}

	const unsigned nPage = m_nPitch * m_nHeight;
	const unsigned nOutPage = m_nOutPitch * m_nOutHeight;
	const unsigned nNeed = m_nPages * nPage + 2 * nOutPage + 256;
	if (s_pSpareBlock != 0 && s_nSpareBytes >= nNeed)
	{
		m_pBlock = s_pSpareBlock;
		m_nBlockBytes = s_nSpareBytes;
		s_pSpareBlock = 0;
		s_nSpareBytes = 0;
	}
	else
	{
		m_pBlock = new u8[nNeed];
		m_nBlockBytes = nNeed;
	}
	if (m_pBlock == 0)
	{
		CLogger::Get ()->Write (From, LogError, "the frames %ux%u: no memory", m_nWidth, m_nHeight);
		return FALSE;
	}
	m_pBuffer = (u8 *) (((uintptr) m_pBlock + 255) & ~(uintptr) 255);
	memset (m_pBuffer, 0, m_nPages * nPage + 2 * nOutPage);
	if (bStretch)
	{
		m_pOut = m_pBuffer + m_nPages * nPage;		// nPage is a multiple of 256: so is m_pOut
	}
	for (unsigned i = 0; i < (bStretch ? 2 : m_nPages); i++)
	{
		const boolean bOk = bStretch
			? CRMVideo::SetPlane32 (i, (const u32 *) (m_pOut + i * nOutPage), m_nOutPitch, m_nOutWidth, m_nOutHeight)
			: CRMVideo::SetPlane32 (i, (const u32 *) (m_pBuffer + i * nPage), m_nPitch, m_nWidth, m_nHeight);
		if (!bOk)
		{
			CLogger::Get ()->Write (From, LogError, "the frames %ux%u: our HVS lists refused", m_nWidth, m_nHeight);
			return FALSE;
		}
	}
	m_bShown = TRUE;
	s_pLive = this;
	m_nOut = 1;					// Show's first goes to the display's page 0
	Show (0);
	if (bStretch)
	{
		CLogger::Get ()->Write (From, LogNotice, "the frames %ux%u, %u page(s), stretched to %ux%u by the CPU: our HVS "
					"lists (32 bits)", m_nWidth, m_nHeight, m_nPages, m_nOutWidth, m_nOutHeight);
	}
	else
	{
		CLogger::Get ()->Write (From, LogNotice, "the frames %ux%u, %u page(s), pitch %u: our HVS lists (32 bits)",
					m_nWidth, m_nHeight, m_nPages, m_nPitch);
	}
	return TRUE;
}

boolean CRMFrameBuffer::SetVirtualOffset (u32 nOffsetX, u32 nOffsetY)
{
	const unsigned nPage = nOffsetY / m_nHeight;
	if (nOffsetX != 0 || nOffsetY % m_nHeight != 0 || nPage >= m_nPages || !m_bShown)
	{
		return FALSE;
	}
	Show (nPage);
	return TRUE;
}

void CRMFrameBuffer::Refresh (boolean bAlways)
{
	if (m_bShown && (bAlways || !m_bFlipped))
	{
		Show (m_nShownPage);
	}
	m_bFlipped = FALSE;
}

// A page to the display from the HVS's next frame: written back from the cache, or (smaller than the display) stretched
// into the display page not shown, row by row: a frame row's first display row by its columns, the rows repeating it
// copied from the one above
void CRMFrameBuffer::Show (unsigned nPage)
{
	const u64 nStart = CTimer::GetClockTicks64 ();
	const u8 *pPage = m_pBuffer + nPage * m_nPitch * m_nHeight;
	if (m_pOut == 0)
	{
		CRMVideo::FlipPlane32 (nPage, pPage, m_nPitch * m_nHeight);
	}
	else
	{
		m_nOut ^= 1;
		u8 *pOut = m_pOut + m_nOut * m_nOutPitch * m_nOutHeight;
		unsigned nLast = ~0U;
		for (unsigned y = 0; y < m_nOutHeight; y++)
		{
			u32 *pDst = (u32 *) (pOut + y * m_nOutPitch);
			const unsigned nRow = ((2 * y + 1) * m_nHeight) / (2 * m_nOutHeight);
			if (nRow == nLast)
			{
				memcpy (pDst, pOut + (y - 1) * m_nOutPitch, m_nOutWidth * 4);
				continue;
			}
			const u32 *pSrc = (const u32 *) (pPage + nRow * m_nPitch);
			for (unsigned x = 0; x < m_nOutWidth; x++)
			{
				pDst[x] = pSrc[m_pColumn[x]];
			}
			nLast = nRow;
		}
		CRMVideo::FlipPlane32 (m_nOut, pOut, m_nOutPitch * m_nOutHeight);
	}
	m_nShownPage = nPage;
	m_bFlipped = TRUE;
	const unsigned nUs = (unsigned) (CTimer::GetClockTicks64 () - nStart);
	s_nShows++;
	s_nShowUsSum += nUs;
	s_nShowUsMax = nUs > s_nShowUsMax ? nUs : s_nShowUsMax;
}

boolean CRMVideo::WaitForVerticalSync (CRMFrameBuffer *pFrameBuffer)
{
	if (pFrameBuffer != 0)
	{
		pFrameBuffer->Refresh (FALSE);		// drawn into the page shown, not flipped: shown as drawn
	}
	return WaitForVerticalSync ((CBcmFrameBuffer *) 0);	// the Pi 5's never touches the firmware's
}
#endif

// rmdev=1 or devlink.txt (rmvideo.h)
boolean CRMVideo::IsDevelopment (void)
{
	if (CKernelOptions::Get ()->GetAppOptionDecimal ("rmdev", 0) == 1)
	{
		return TRUE;
	}
	FILINFO Info;
	return f_stat ("SD:/devlink.txt", &Info) == FR_OK;
}

boolean CRMVideo::CmdPresent (int argc, char **argv, CString *pReply, void *pParam)
{
	pReply->Format ("frames=%u us=%u/%u (mean, longest) overtaken=%u line_at_start=%d..%d", s_nPresents,
			s_nPresents != 0 ? (unsigned) (s_nPresentUsSum / s_nPresents) : 0, s_nPresentUsMax, s_nOvertaken,
			s_nPresents != 0 ? s_nPresentLineMin : -1, s_nPresentLineMax);
#if RASPPI >= 5
	CString Shows;					// CRMFrameBuffer's flips (a stretch's cost among them)
	Shows.Format (" fb_shows=%u fb_us=%u/%u", s_nShows, s_nShows != 0 ? (unsigned) (s_nShowUsSum / s_nShows) : 0,
		      s_nShowUsMax);
	pReply->Append (Shows);
	s_nShows = s_nShowUsMax = 0;
	s_nShowUsSum = 0;
#endif
	s_nPresents = s_nPresentUsMax = s_nOvertaken = 0;		// counted again from here
	s_nPresentUsSum = 0;
	s_nPresentLineMin = 0x7FFF;
	s_nPresentLineMax = -1;

	return TRUE;
}

// ---- HDMI0's DDC: the Pi 5's firmware answers no GET_EDID_BLOCK, so the display's
// EDID is read here, through the BCM2712's BSC for HDMI0 (Broadcom's I2C master: bcm2712.dtsi's ddc0, "brcm,brcmstb-i2c"
// at 0x7d508200, clock-frequency 97500). The registers, their bits and the order of a transfer's start and stop
// conditions are from Linux's drivers/i2c/busses/i2c-brcmstb.c (rpi-6.12.y), as facts; no code is taken from it. Polled
#define DDC0_BASE		(ARM_IO_BASE + 0x1508200)
#define DDC1_BASE		(ARM_IO_BASE + 0x1508280)	// HDMI1's (ddc1)
#define BSC_CHIP_ADDRESS	0x00		// the 8-bit address: the 7-bit one << 1, bit 0 set to read
#define BSC_DATA_IN(i)		(0x04 + 4 * (i))	// 8 words to send, the first byte in bits 7:0
#define BSC_CNT_REG		0x24		// bits 5:0 this command's bytes (up to 32)
#define BSC_CTL_REG		0x28		// bits 1:0 the direction (0 write, 1 read), 5:4 SCL's select, 6 the
						// interrupt line's enable, 7 SCL divided by 4
#define BSC_IIC_ENABLE		0x2C		// bit 0 go, 1 done, 2 no ACK seen, 4 no stop, 5 no start, 6 restart
#define BSC_DATA_OUT(i)		(0x30 + 4 * (i))	// 8 words received, the first byte in bits 7:0
#define BSC_CTLHI_REG		0x50		// bit 6 four-byte data registers, bit 1 ACKs ignored
#define BSC_SCL_PARAM		0x54
#define BSC_CTL_97K		(0x10 | 0x80)	// the 390 kHz select divided by 4: 97.5 kHz, the device tree's
#define BSC_CTL_READ		0x01
#define BSC_CTL_INT_EN		0x40
#define BSC_EN_GO		0x01
#define BSC_EN_DONE		0x02
#define BSC_EN_NOACK		0x04
#define BSC_EN_NOSTOP		0x10
#define BSC_EN_NOSTART		0x20
#define BSC_EN_RESTART		0x40
#define BSC_CTLHI_DATA32	0x40
#define BSC_MAX_BYTES		32
#define BSC_TIMEOUT_US		100000		// Linux's I2C_TIMEOUT

// One command: up to 32 bytes written to or read from the address set, with a transfer's conditions; 0, or what failed
static const char *BSCCommand (uintptr nBase, u32 nCond, boolean bRead, u8 *pBuf, unsigned nLen)
{
	u64 nUntil = CTimer::GetClockTicks64 () + BSC_TIMEOUT_US;
	while (read32 (nBase + BSC_IIC_ENABLE) & BSC_EN_DONE)		// a command before not cleared
	{
		if (CTimer::GetClockTicks64 () > nUntil) return "busy";
	}
	write32 (nBase + BSC_CTLHI_REG, BSC_CTLHI_DATA32);
	write32 (nBase + BSC_CNT_REG, nLen & 0x3F);
	for (unsigned i = 0; !bRead && i * 4 < nLen; i++)
	{
		u32 nWord = 0;
		for (unsigned b = 0; b < 4 && i * 4 + b < nLen; b++) nWord |= (u32) pBuf[i * 4 + b] << (8 * b);
		write32 (nBase + BSC_DATA_IN (i), nWord);
	}
	const u32 nCtl = BSC_CTL_97K | (bRead ? BSC_CTL_READ : 0);
	write32 (nBase + BSC_CTL_REG, nCtl | BSC_CTL_INT_EN);		// as Linux: the line enabled while it runs
	write32 (nBase + BSC_IIC_ENABLE, nCond | BSC_EN_GO);
	const char *pError = 0;
	nUntil = CTimer::GetClockTicks64 () + BSC_TIMEOUT_US;
	while (!(read32 (nBase + BSC_IIC_ENABLE) & BSC_EN_DONE))
	{
		if (CTimer::GetClockTicks64 () > nUntil)
		{
			pError = "timeout";
			break;
		}
	}
	if (pError == 0 && (read32 (nBase + BSC_IIC_ENABLE) & BSC_EN_NOACK))
	{
		pError = "no ACK";
	}
	write32 (nBase + BSC_CTL_REG, nCtl);
	write32 (nBase + BSC_CNT_REG, 0);
	write32 (nBase + BSC_IIC_ENABLE, 0);
	for (unsigned i = 0; pError == 0 && bRead && i * 4 < nLen; i++)
	{
		const u32 nWord = read32 (nBase + BSC_DATA_OUT (i));
		for (unsigned b = 0; b < 4 && i * 4 + b < nLen; b++) pBuf[i * 4 + b] = (u8) (nWord >> (8 * b));
	}

	return pError;
}

// An EDID block over E-DDC (VESA): the segment pointer (0x30) for blocks 2 and up only (as Linux's drm_edid.c, not to
// upset displays without one), the offset written to 0x50, 128 bytes read in four commands, a repeated start between
// the messages, a stop at the end (i2c-brcmstb.c's conditions for each command); its checksum checked. 0, or what failed
static const char *DDCReadBlock (unsigned nBlock, u8 *pBlock, unsigned nPort)
{
	const uintptr nBase = nPort == 1 ? DDC1_BASE : DDC0_BASE;
	const char *pError;
	u8 nSegment = (u8) (nBlock / 2), nOffset = (u8) ((nBlock & 1) * 128);
	if (nSegment != 0)
	{
		write32 (nBase + BSC_CHIP_ADDRESS, 0x30 << 1);
		if ((pError = BSCCommand (nBase, BSC_EN_RESTART | BSC_EN_NOSTOP, FALSE, &nSegment, 1)) != 0) return pError;
	}
	write32 (nBase + BSC_CHIP_ADDRESS, 0x50 << 1);
	if ((pError = BSCCommand (nBase, BSC_EN_RESTART | BSC_EN_NOSTOP, FALSE, &nOffset, 1)) != 0) return pError;
	write32 (nBase + BSC_CHIP_ADDRESS, 0x50 << 1 | 1);
	for (unsigned i = 0; i < 128; i += BSC_MAX_BYTES)
	{
		const u32 nCond =   i == 0 ? BSC_EN_NOSTOP				// the read's start, more to come
				  : i + BSC_MAX_BYTES < 128 ? BSC_EN_NOSTART | BSC_EN_NOSTOP
				  : BSC_EN_NOSTART;					// the last: the stop
		if ((pError = BSCCommand (nBase, nCond, TRUE, pBlock + i, BSC_MAX_BYTES)) != 0) return pError;
	}
	u8 nSum = 0;
	for (unsigned i = 0; i < 128; i++) nSum += pBlock[i];

	return nSum == 0 ? 0 : "checksum";
}

// The link's `ddc [block [port]]`: the BSC's registers as found, then one block read and timed, in hex
boolean CRMVideo::CmdDDC (int argc, char **argv, CString *pReply, void *pParam)
{
	const unsigned nBlock = argc >= 2 ? Decimal (argv[1]) : 0;
	const unsigned nPort = argc >= 3 ? Decimal (argv[2]) : s_nDDCPort;
	if (nBlock > 3 || nPort > 1)
	{
		*pReply = "block: 0 to 3; port: 0 or 1";
		return FALSE;
	}
	const uintptr nBase = nPort == 1 ? DDC1_BASE : DDC0_BASE;
	pReply->Format ("port=%u regs chip=%02x cnt=%08x ctl=%08x en=%08x ctlhi=%08x scl=%08x", nPort, read32 (nBase + BSC_CHIP_ADDRESS),
			read32 (nBase + BSC_CNT_REG), read32 (nBase + BSC_CTL_REG), read32 (nBase + BSC_IIC_ENABLE),
			read32 (nBase + BSC_CTLHI_REG), read32 (nBase + BSC_SCL_PARAM));
	u8 Block[128];
	memset (Block, 0, sizeof Block);
	const u64 nStart = CTimer::GetClockTicks64 ();
	const char *pError = DDCReadBlock (nBlock, Block, nPort);
	const unsigned nUs = (unsigned) (CTimer::GetClockTicks64 () - nStart);
	CString Item;
	Item.Format (" block=%u us=%u %s bytes", nBlock, nUs, pError != 0 ? pError : "ok");
	pReply->Append (Item);
	for (unsigned i = 0; i < 128; i++)
	{
		Item.Format ("%s%02x", i % 16 == 0 ? " " : "", Block[i]);
		pReply->Append (Item);
	}

	return pError == 0;
}
#endif

// The page CRMFrameBuffer shows written back after drawing into it (rmvideo.h): the Pi 5's only
void CRMVideo::ShowAsDrawn (void)
{
#if RASPPI >= 5
	CRMFrameBuffer *pLive = CRMFrameBuffer::GetLive ();
	if (pLive != 0)
	{
		pLive->Refresh (TRUE);
	}
#endif
}

// An EDID block: on the Pi 5 from the DDC of the HDMI port the firmware shows on (three tries: a display may be slow to
// answer), else from the firmware
static boolean ReadEDIDBlock (unsigned nBlock, u8 *pBlock)
{
#if RASPPI >= 5
	for (unsigned nTry = 0; nTry < 3; nTry++)
	{
		if (DDCReadBlock (nBlock, pBlock, s_nDDCPort) == 0) return TRUE;
	}
	return FALSE;
#else
	CBcmPropertyTags Tags;
	TPropertyTagEDIDBlock EDID;
	EDID.nBlockNumber = nBlock;
	if (!Tags.GetTag (PROPTAG_GET_EDID_BLOCK, &EDID, sizeof EDID, 4) || EDID.nStatus != EDID_STATUS_SUCCESS)
	{
		return FALSE;
	}
	memcpy (pBlock, EDID.Block, 128);
	return TRUE;
#endif
}

boolean CRMVideo::HasHVSCount (void)
{
	if (s_nHVSCount == -2)
	{
		FindHVSCount ();
	}
	return s_nHVSCount >= 0;
}

TRMVideoOutput CRMVideo::OutputGiven (TRMVideoOutput Setting)
{
	return Setting == RMVideoAuto ? (AutoComposite () ? RMVideoComposite : RMVideoHDMI) : Setting;
}

boolean CRMVideo::ChooseOutput (TRMVideoOutput Output, boolean *pbRestart, const char *pWho)
{
	TakeBoot ();
	*pbRestart = FALSE;
	if (Output == RMVideoComposite && !HasComposite ())
	{
		CLogger::Get ()->Write (From, LogWarning, "%s: composite refused, this board has none", pWho);
		return FALSE;
	}
	const TRMVideoOutput Given = OutputGiven (Output);
	if (Output == RMVideoAuto)
	{
		s_bAutoTVOut = Given == RMVideoComposite;	// the Pi 4 family's enable_tvout=1 in video.txt
	}
	CString Error;
	if (!Set (Output, GetStandard (), IsInterlaced (), &Error))
	{
		CLogger::Get ()->Write (From, LogError, "%s: %s not set: %s", pWho, OutputName (Output), (const char *) Error);
		return FALSE;
	}
	*pbRestart = Given != s_BootOutput;
#if RASPPI == 4
	if (Output == RMVideoAuto && *pbRestart)	// AutoSwitch's guard: the next boot doesn't switch back
	{
		CRMSettings::Get ()->SetString ("video_auto_switched", "1");
		CRMSettings::Get ()->Save ();
	}
#endif
	CLogger::Get ()->Write (From, LogNotice, "%s: %s (%s)%s", pWho, OutputName (Output),
				Given == RMVideoComposite ? "composite" : "HDMI", *pbRestart ? ", from the next boot" : "");

	return TRUE;
}

boolean CRMVideo::BootKey (TRMVideoOutput Output)
{
	TakeBoot ();
	if (Output == RMVideoAuto && GetSetting () == RMVideoAuto)	// A on auto: the rule as at any boot
	{
		return AutoSwitch ();
	}
	if (GetSetting () == Output && OutputGiven (Output) == s_BootOutput)
	{
		return FALSE;
	}
	boolean bRestart;
	return ChooseOutput (Output, &bRestart, "a key at boot") && bRestart;
}

boolean CRMVideo::HasHDMIDisplay (void)
{
	u8 Block[128];
	if (!ReadEDIDBlock (EDID_FIRST_BLOCK, Block))
	{
		return FALSE;
	}

	// a block read, with the EDID header 00 FF FF FF FF FF FF 00
	static const u8 Header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
	return memcmp (Block, Header, sizeof Header) == 0;
}

boolean CRMVideo::ApplyColour (TRMVideoStandard Standard)
{
#ifdef VEC_BASE
	if (GetOutput () != RMVideoComposite || !Is60Hz (Standard) || s_BootTiming != RMVideoNTSC)
	{
		return FALSE;
	}

	u32 nConfig0 = read32 (VEC_BASE + VEC_CONFIG0) & ~(VEC_SETUP | 3);
	u32 nConfig1 = read32 (VEC_BASE + VEC_CONFIG1);
	switch (Standard)
	{
	case RMVideoNTSC443:
	case RMVideoPAL60:
		write32 (VEC_BASE + VEC_FREQ3_2, FSC_443 >> 16);
		write32 (VEC_BASE + VEC_FREQ1_0, FSC_443 & 0xFFFF);
		nConfig1 |= VEC_CUSTOM_FREQ;
		nConfig0 |= Standard == RMVideoPAL60 ? VEC_STD_PAL_M : VEC_STD_NTSC;	// no set-up
		break;

	default:
		nConfig1 &= ~VEC_CUSTOM_FREQ;
		nConfig0 |= VEC_STD_NTSC | VEC_SETUP;
		break;
	}
	write32 (VEC_BASE + VEC_CONFIG1, nConfig1);
	write32 (VEC_BASE + VEC_CONFIG0, nConfig0);
	s_Shown = Standard;

	return TRUE;
#else
	return FALSE;
#endif
}

void CRMVideo::ApplyAtBoot (void)
{
	TakeBoot ();
	const TRMVideoStandard Standard = s_BootStandard;	// the app's own or the card's
	if (   (Standard == RMVideoNTSC443 || Standard == RMVideoPAL60)
	    && ApplyColour (Standard))
	{
		CLogger::Get ()->Write (From, LogNotice, "%s written into the encoder", ShortNames[Standard]);
	}

	// a change that needed this reboot: asked for now (what goes back: "pal progressive" on composite,
	// "hdmi 60" on HDMI)
	char Old[32];
	strncpy (Old, CRMSettings::Get ()->GetString ("video_trial"), sizeof Old - 1);
	Old[sizeof Old - 1] = '\0';
	char *pArg = strchr (Old, ' ');
	if (pArg == 0)
	{
		return;
	}
	*pArg++ = '\0';
	const boolean bApp = strcmp (Old, "app") == 0;	// "app <lines> <hz>": the app's own HDMI mode
	const boolean bHDMI = bApp || strcmp (Old, "hdmi") == 0;
	if (bApp)
	{
		s_nTrialAppLines = Decimal (pArg);
		const char *pHz = strchr (pArg, ' ');
		s_nTrialAppHz = pHz != 0 ? Decimal (pHz + 1) : 60;
		s_bTrialApp = TRUE;
		s_nTrialOldHz = 0;
	}
	else if (bHDMI)
	{
		// "hdmi <hz> [<lines>]" (the lines; none written before it: 720)
		s_nTrialOldHz = Decimal (pArg) == 50 ? 50 : 60;
		const char *pLines = strchr (pArg, ' ');
		s_nTrialOldLines = CardLines (pLines != 0 ? Decimal (pLines + 1) : 720, s_nTrialOldHz);
	}
	else if (StandardFromName (Old, &s_TrialOldStandard))
	{
		s_nTrialOldHz = 0;
		s_bTrialOldInterlaced = strcmp (pArg, "interlaced") == 0;
	}
	else
	{
		return;
	}
	if (bHDMI != (s_BootOutput == RMVideoHDMI))
	{
		// asked of the other output (plugged or unplugged across the reboot): nothing here shows it to
		// judge, so the new one stays
		s_nTrialOldHz = 0;
		s_bTrialApp = FALSE;
		CRMSettings::Get ()->SetString ("video_trial", "");
		CRMSettings::Get ()->Save ();
		CLogger::Get ()->Write (From, LogNotice, "not asking: the change was for %s",
					bHDMI ? "HDMI" : "composite");
		return;
	}
	s_bTrialSaved = TRUE;
	s_bTrial = TRUE;
	s_nTrialUntil = 0;		// the 10 s from the first frame shown (Poll), not from now
	if (bApp)
	{
		CLogger::Get ()->Write (From, LogNotice, "asking: HDMI %up%u (the app's) or back to %s", s_nBootLines,
					s_nBootHz, s_nTrialAppLines != 0 ? "its old one" : "the card's");
	}
	else if (bHDMI)
	{
		CLogger::Get ()->Write (From, LogNotice, "asking: HDMI %up%u or back to %up%u", s_nBootLines, s_nBootHz,
					s_nTrialOldLines, s_nTrialOldHz);
	}
	else
	{
		CLogger::Get ()->Write (From, LogNotice, "asking: %s %s or back to %s", ShortNames[s_BootStandard],
					s_bBootInterlaced ? "interlaced" : "progressive", ShortNames[s_TrialOldStandard]);
	}
}

void CRMVideo::StartTrial (void)
{
	s_bTrial = TRUE;
	s_nTrialUntil = CTimer::GetClockTicks64 () + TRIAL_US;
}

// The standard nDelta steps from this one in the V key's order
static TRMVideoStandard Step (TRMVideoStandard Standard, int nDelta)
{
	int i = 0;
	while (i < RMVideoStandards && CycleOrder[i] != Standard)
	{
		i++;
	}

	return CycleOrder[(i + nDelta + 2 * RMVideoStandards) % RMVideoStandards];
}

// The HDMI modes V offers, in its order: 720p, then 1080p for an app that draws it, then 4:3's SD
static const struct { unsigned nLines, nHz, nNeeds; } s_ChooserHDMI[] =
{
	{720, 60, 0}, {720, 50, 0}, {1080, 60, RMVIDEO_CHOOSE_1080}, {1080, 50, RMVIDEO_CHOOSE_1080},
	{480, 60, RMVIDEO_CHOOSE_SD}, {576, 50, RMVIDEO_CHOOSE_SD}
};

void CRMVideo::StepHDMI (int nDelta)
{
	const int nModes = (int) (sizeof s_ChooserHDMI / sizeof s_ChooserHDMI[0]);
	int i = 0;
	while (i < nModes && !(s_ChooserHDMI[i].nLines == s_nPendingLines && s_ChooserHDMI[i].nHz == s_nPendingHz))
	{
		i++;
	}
	if (i == nModes)
	{
		i = nDelta > 0 ? -1 : 0;	// a mode V doesn't offer here (an app's 1080p...): from the first
	}
	for (int n = 0; n < nModes; n++)
	{
		i = (i + nDelta + nModes) % nModes;
		const unsigned nNeeds = s_ChooserHDMI[i].nNeeds;
		if (   (nNeeds & s_nChooserModes) == nNeeds
		    && IsHDMIModeOffered (s_ChooserHDMI[i].nLines, s_ChooserHDMI[i].nHz))
		{
			s_nPendingLines = s_ChooserHDMI[i].nLines;
			s_nPendingHz = s_ChooserHDMI[i].nHz;
			return;
		}
	}
}

boolean CRMVideo::Key (unsigned nKey, boolean bAllowStart, boolean *pbReboot)
{
	*pbReboot = FALSE;
	TakeBoot ();
	CString Error;
	const boolean bHDMI = s_BootOutput != RMVideoComposite;	// this boot's output's modes

	// asking, after a change: Enter keeps it, anything else goes back
	if (s_bTrial)
	{
		if (nKey == RMKeyEnter)
		{
			// kept: what shows now saved (a live change wasn't yet), the old one forgotten
			s_bTrial = FALSE;
			s_bTrialSaved = FALSE;
			CRMSettings::Get ()->SetString ("video_trial", "");
			if (s_bTrialApp)
			{
				s_bTrialApp = FALSE;	// the app's file holds the new mode already
				CRMSettings::Get ()->Save ();
				CLogger::Get ()->Write (From, LogNotice, "kept HDMI %up%u (the app's)", s_nBootLines, s_nBootHz);
				return TRUE;
			}
			if (s_nTrialOldHz != 0)
			{
				s_nTrialOldHz = 0;	// HDMI: the settings hold the new mode already
				CRMSettings::Get ()->Save ();
				CLogger::Get ()->Write (From, LogNotice, "kept HDMI %up%u", s_nBootLines, s_nBootHz);
				return TRUE;
			}
			CRMSettings::Get ()->Save ();	// the trial forgotten on the card too: an app's SaveStandard writes only its own
							// file, so the root's settings kept video_trial and every boot asked again
			SaveStandard (s_Shown, s_bBootInterlaced, &Error);
			CLogger::Get ()->Write (From, LogNotice, "kept %s", ShortNames[s_Shown]);
			return TRUE;
		}
		Revert (pbReboot);
		return TRUE;
	}

	// choosing, nothing changed yet (Select waits for button A or Enter):
	// V, Right, PgDn the next mode, Left, PgUp the one before
	// (on HDMI the next or previous of those offered), I the other scan (composite); Enter switches; in
	// an app the HDMI mode is its own, as its composite standard is; anything else lets it be
	if (s_bChoosing)
	{
		switch (nKey)
		{
		case 'v':
		case RMKeyRight:
		case RMKeyPageDown:
		case RMKeyLeft:
		case RMKeyPageUp:
			if (bHDMI)
			{
				StepHDMI (nKey == RMKeyLeft || nKey == RMKeyPageUp ? -1 : 1);
			}
			else
			{
				s_Pending = Step (s_Pending, nKey == RMKeyLeft || nKey == RMKeyPageUp ? -1 : 1);
			}
			break;
		case 'i':
			if (!bHDMI)
			{
				s_bPendingInterlaced = !s_bPendingInterlaced;
			}
			break;
		case RMKeyEnter:
			s_bChoosing = FALSE;
			if (bHDMI)
			{
				CString Path;
				if (AppFile (&Path))
				{
					ChooseAppHDMI (s_nPendingLines, s_nPendingHz, pbReboot);
				}
				else
				{
					SwitchHDMI (s_nPendingLines, s_nPendingHz, pbReboot);
				}
			}
			else
			{
				Switch (s_Pending, s_bPendingInterlaced, pbReboot);
			}
			return TRUE;
		default:
			s_bChoosing = FALSE;
			return TRUE;
		}
		s_nChooseUntil = CTimer::GetClockTicks64 () + TRIAL_US;
		return TRUE;
	}

	if (!(bAllowStart && (nKey == 'v' || (nKey == 'i' && !bHDMI))))
	{
		return FALSE;
	}
	// V proposes the next mode after the one shown (on HDMI the next one offered), I the other scan
	s_bChoosing = TRUE;
	s_nPendingLines = s_nBootLines;
	s_nPendingHz = s_nBootHz;
	StepHDMI (1);
	s_Pending = nKey == 'v' ? Step (s_Shown, 1) : s_Shown;
	s_bPendingInterlaced = nKey == 'i' ? !s_bBootInterlaced : s_bBootInterlaced;
	s_nChooseUntil = CTimer::GetClockTicks64 () + TRIAL_US;

	return TRUE;
}

// Enter on a composite proposal: shown at once within the 60 Hz family, else saved with the old one
// beside it and a reboot; then the question
void CRMVideo::Switch (TRMVideoStandard Next, boolean bInterlaced, boolean *pbReboot)
{
	*pbReboot = FALSE;
	CString Error;
	if (Next == s_Shown && bInterlaced == s_bBootInterlaced)
	{
		return;				// what shows now
	}
	SavedStandard (&s_TrialOldStandard, &s_bTrialOldInterlaced);	// the app's own or the card's
	s_nTrialOldHz = 0;
	if (bInterlaced == s_bBootInterlaced && ApplyColour (Next))
	{
		StartTrial ();			// shown at once; saved only if kept
		CLogger::Get ()->Write (From, LogNotice, "showing %s, Enter to keep it", ShortNames[Next]);
		return;
	}
	if (SaveStandard (Next, bInterlaced, &Error))
	{
		CString Old;
		Old.Format ("%s %s", StandardName (s_TrialOldStandard), s_bTrialOldInterlaced ? "interlaced" : "progressive");
		CRMSettings::Get ()->SetString ("video_trial", Old);
		CRMSettings::Get ()->Save ();
		*pbReboot = TRUE;
		CLogger::Get ()->Write (From, LogNotice, "rebooting to show %s %s", ShortNames[Next],
					bInterlaced ? "interlaced" : "progressive");
	}
}

void CRMVideo::Choose (TRMVideoStandard Standard, boolean bInterlaced, boolean *pbReboot)
{
	TakeBoot ();
	s_bChoosing = FALSE;
	Switch (Standard, bInterlaced, pbReboot);
}

void CRMVideo::ChooseHDMI (unsigned nHz, boolean *pbReboot, unsigned nLines)
{
	TakeBoot ();
	s_bChoosing = FALSE;
	SwitchHDMI (nLines, nHz, pbReboot);
}

void CRMVideo::ChooseAppHDMI (unsigned nLines, unsigned nHz, boolean *pbReboot)
{
	*pbReboot = FALSE;
	TakeBoot ();
	s_bChoosing = FALSE;
	if (nLines == s_nBootLines && nHz == s_nBootHz)
	{
		return;				// what shows now
	}
	TRMVideoAppModes Modes;
	ReadAppModes (&Modes);
	const unsigned nOldLines = Modes.bHDMI ? Modes.nLines : 0;	// none of its own: back to the card's
	const unsigned nOldHz = Modes.bHDMI ? Modes.nHz : 0;
	Modes.bHDMI = TRUE;
	Modes.nLines = nLines;
	Modes.nHz = nHz;
	if (!WriteAppModes (Modes))
	{
		CLogger::Get ()->Write (From, LogError, "the app's video.txt not written");
		return;
	}
	CString Old;
	Old.Format ("app %u %u", nOldLines, nOldHz);
	CRMSettings::Get ()->SetString ("video_trial", Old);
	CRMSettings::Get ()->Save ();
	*pbReboot = TRUE;
	CLogger::Get ()->Write (From, LogNotice, "rebooting to show HDMI %up%u (the app's)", nLines, nHz);
}

TRMVideoStandard CRMVideo::GetShownStandard (void)
{
	TakeBoot ();
	return s_Shown;
}

boolean CRMVideo::IsShownInterlaced (void)
{
	TakeBoot ();
	return s_bBootInterlaced;
}

// ApplyColour changes only the standard and the set-up, so the two bits stay through a live change
void CRMVideo::SetMonochrome (boolean bMono)
{
#ifdef VEC_BASE
	if (GetOutput () != RMVideoComposite)
	{
		return;
	}
	u32 nConfig0 = read32 (VEC_BASE + VEC_CONFIG0) & ~(VEC_BURDIS | VEC_CHRDIS);
	if (bMono)
	{
		nConfig0 |= VEC_BURDIS | VEC_CHRDIS;
	}
	write32 (VEC_BASE + VEC_CONFIG0, nConfig0);
	if (bMono != s_bMono)
	{
		CLogger::Get ()->Write (From, LogNotice, "colour burst and chroma %s", bMono ? "off" : "on");
	}
	s_bMono = bMono;
#endif
}

// Enter on an HDMI proposal in the root: the card's mode saved with the old one beside it, and a reboot (the
// firmware sets HDMI's mode at boot); then the question
void CRMVideo::SwitchHDMI (unsigned nLines, unsigned nHz, boolean *pbReboot)
{
	*pbReboot = FALSE;
	CString Error;
	nLines = CardLines (nLines, nHz);
	if (nHz == s_nBootHz && nLines == s_nBootLines)
	{
		if (GetHDMIRate () != nHz || GetHDMICardLines () != nLines)	// changed over the link since the boot
		{
			Set (GetSetting (), GetStandard (), IsInterlaced (), &Error, nHz, nLines);
		}
		return;
	}
	if (Set (GetSetting (), GetStandard (), IsInterlaced (), &Error, nHz, nLines))
	{
		CString Old;
		Old.Format ("hdmi %u %u", s_nBootHz, CardLines (s_nBootLines, s_nBootHz));
		CRMSettings::Get ()->SetString ("video_trial", Old);
		CRMSettings::Get ()->Save ();
		*pbReboot = TRUE;
		CLogger::Get ()->Write (From, LogNotice, "rebooting to show HDMI %up%u", nLines, nHz);
	}
}

void CRMVideo::Revert (boolean *pbReboot)
{
	*pbReboot = FALSE;
	s_bTrial = FALSE;
	CString Error;
	if (s_bTrialApp)
	{
		// the app's own mode: its old one written back (or its file removed), shown after a reboot
		s_bTrialApp = FALSE;
		s_bTrialSaved = FALSE;
		CRMSettings::Get ()->SetString ("video_trial", "");
		CRMSettings::Get ()->Save ();
		TRMVideoAppModes Modes;
		ReadAppModes (&Modes);
		Modes.bHDMI = s_nTrialAppLines != 0;
		Modes.nLines = s_nTrialAppLines;
		Modes.nHz = s_nTrialAppHz;
		WriteAppModes (Modes);
		*pbReboot = TRUE;
		CLogger::Get ()->Write (From, LogNotice, "back to the app's old HDMI mode, rebooting");
		return;
	}
	if (s_nTrialOldHz != 0)
	{
		// HDMI: the old mode saved again, shown after a reboot
		const unsigned nOld = s_nTrialOldHz, nOldLines = s_nTrialOldLines;
		s_nTrialOldHz = 0;
		s_bTrialSaved = FALSE;
		CRMSettings::Get ()->SetString ("video_trial", "");
		Set (GetSetting (), GetStandard (), IsInterlaced (), &Error, nOld, nOldLines != 0 ? nOldLines : 720);
		*pbReboot = TRUE;
		CLogger::Get ()->Write (From, LogNotice, "back to HDMI %up%u, rebooting", nOldLines, nOld);
		return;
	}
	if (s_bTrialSaved)
	{
		// the settings hold the new one: the old one saved again
		s_bTrialSaved = FALSE;
		CRMSettings::Get ()->SetString ("video_trial", "");
		CRMSettings::Get ()->Save ();	// as when kept: an app's SaveStandard doesn't save the settings
		SaveStandard (s_TrialOldStandard, s_bTrialOldInterlaced, &Error);
	}
	// shown at once if this boot's timing and scan allow it, else after a reboot
	if (s_bTrialOldInterlaced == s_bBootInterlaced && ApplyColour (s_TrialOldStandard))
	{
		CLogger::Get ()->Write (From, LogNotice, "back to %s", ShortNames[s_TrialOldStandard]);
		return;
	}
	*pbReboot = TRUE;
	CLogger::Get ()->Write (From, LogNotice, "back to %s, rebooting", ShortNames[s_TrialOldStandard]);
}

void CRMVideo::Poll (boolean *pbReboot)
{
	*pbReboot = FALSE;
	if (!s_bNo50Checked)			// once a boot, from the app's loop (its files ready)
	{
		s_bNo50Checked = TRUE;
		if (!s_bTrial && SwitchFrom50 ())
		{
			*pbReboot = TRUE;
			return;
		}
	}
	PollCRT ();
	if (s_bTrial && s_nTrialUntil == 0)
	{
		StartTrial ();			// asked at boot: the 10 s from the app's first frame
	}
	if (s_bTrial && CTimer::GetClockTicks64 () >= s_nTrialUntil)
	{
		Revert (pbReboot);
	}
	if (s_bChoosing && CTimer::GetClockTicks64 () >= s_nChooseUntil)
	{
		s_bChoosing = FALSE;		// nothing chosen: nothing changes
	}
}

boolean CRMVideo::GetPrompt (CString *pPrompt)
{
	const u64 nNow = CTimer::GetClockTicks64 ();
	const boolean bHDMI = GetOutput () != RMVideoComposite;
	if (s_bChoosing)
	{
		const unsigned nLeft = nNow < s_nChooseUntil ? (unsigned) ((s_nChooseUntil - nNow + 999999) / 1000000) : 0;
		if (bHDMI)
		{
			pPrompt->Format ("HDMI %up%u? Enter to switch (%u s)", s_nPendingLines, s_nPendingHz, nLeft);
			return TRUE;
		}
		const unsigned nLines = (s_Pending == RMVideoPAL ? 288 : 240) * (s_bPendingInterlaced ? 2 : 1);
		pPrompt->Format ("%s %u%c? Enter to switch (%u s)", ShortNames[s_Pending], nLines,
				 s_bPendingInterlaced ? 'i' : 'p', nLeft);
		return TRUE;
	}
	if (!s_bTrial)
	{
		return FALSE;
	}
	const unsigned nLeft =   s_nTrialUntil == 0 ? TRIAL_US / 1000000
			       : nNow < s_nTrialUntil ? (unsigned) ((s_nTrialUntil - nNow + 999999) / 1000000) : 0;
	if (bHDMI)
	{
		pPrompt->Format ("HDMI %up%u: Enter to keep it (%u s)", s_nBootLines, s_nBootHz, nLeft);
		return TRUE;
	}
	// short: a composite launcher's footer
	const unsigned nLines = (s_BootTiming == RMVideoPAL ? 288 : 240) * (s_bBootInterlaced ? 2 : 1);
	pPrompt->Format ("%s %u%c: Enter to keep it (%u s)", ShortNames[s_Shown], nLines, s_bBootInterlaced ? 'i' : 'p',
			 nLeft);

	return TRUE;
}

boolean CRMVideo::GetTrial (CString *pMode, CString *pOld, unsigned *pnSeconds, unsigned *pnTotal)
{
	if (!s_bTrial)
	{
		return FALSE;
	}
	TakeBoot ();
	const u64 nNow = CTimer::GetClockTicks64 ();
	*pnTotal = TRIAL_US / 1000000;
	*pnSeconds =   s_nTrialUntil == 0 ? TRIAL_US / 1000000
		     : nNow < s_nTrialUntil ? (unsigned) ((s_nTrialUntil - nNow + 999999) / 1000000) : 0;
	if (s_BootOutput != RMVideoComposite)
	{
		pMode->Format ("HDMI %up%u", s_nBootLines, s_nBootHz);
		if (s_bTrialApp && s_nTrialAppLines == 0)	// the app had none of its own: the card's comes back
		{
			pOld->Format ("HDMI %up%u", CardLines (GetHDMICardLines (), GetHDMIRate ()), GetHDMIRate ());
		}
		else if (s_bTrialApp)
		{
			pOld->Format ("HDMI %up%u", s_nTrialAppLines, s_nTrialAppHz);
		}
		else
		{
			pOld->Format ("HDMI %up%u", s_nTrialOldLines != 0 ? s_nTrialOldLines : 720, s_nTrialOldHz);
		}
		return TRUE;
	}
	DescribeStandard (s_Shown, s_bBootInterlaced, pMode);
	DescribeStandard (s_TrialOldStandard, s_bTrialOldInterlaced, pOld);

	return TRUE;
}

TRMVideoStandard CRMVideo::StepStandard (TRMVideoStandard Standard, int nDelta)
{
	return Step (Standard, nDelta);
}

void CRMVideo::DescribeStandard (TRMVideoStandard Standard, boolean bInterlaced, CString *pOut)
{
	const unsigned nLines = (Standard == RMVideoPAL ? 288 : 240) * (bInterlaced ? 2 : 1);
	pOut->Format ("%s %u%c", ShortNames[Standard], nLines, bInterlaced ? 'i' : 'p');
}

// As Switch decides: ApplyColour's test, without writing the encoder
boolean CRMVideo::SwitchesAtOnce (TRMVideoStandard Standard, boolean bInterlaced)
{
	TakeBoot ();
#ifdef VEC_BASE
	return    GetOutput () == RMVideoComposite && bInterlaced == s_bBootInterlaced && Is60Hz (Standard)
	       && s_BootTiming == RMVideoNTSC;
#else
	(void) Standard;
	(void) bInterlaced;
	return FALSE;
#endif
}

void CRMVideo::Describe (CString *pOut)
{
	TakeBoot ();
	if (s_BootOutput != RMVideoComposite)
	{
		pOut->Format ("HDMI %up%u", s_nBootLines, s_nBootHz);
		return;
	}
	const unsigned nLines = s_BootTiming == RMVideoPAL ? 288 : 240;
	pOut->Format ("composite %s %u%c", ShortNames[s_Shown], s_bBootInterlaced ? 2 * nLines : nLines,
		      s_bBootInterlaced ? 'i' : 'p');
}

void CRMVideo::Register (CRMLink *pLink)
{
	TakeBoot ();
	pLink->Register ("video", CmdVideo, 0, "video [auto|hdmi|composite [ntsc|pal|ntsc443|pal60] "
			 "[progressive|interlaced] [50|60]]: the output, composite's standard and scan, HDMI's rate "
			 "(a change applies at the next boot)");
	pLink->Register ("vec", CmdVec, 0, "vec [offset [value]]: the composite encoder's registers (composite only)");
	pLink->Register ("pv", CmdPV, 0, "pv [offset value]... | slip <lines> <samples> [times]: composite's pixel valve, its timing; the picture moved");
#if RASPPI <= 4
	pLink->Register ("hvsmem", CmdHVSMem, 0, "hvsmem [word [n]]: the HVS's list memory, read only: the three channels' list "
			 "heads (DISPLIST0-2) and each head's first entry; or n words (up to 48) from a word (HW 2X's kernel 0, 2026-12-11)");
#endif
#if RASPPI == 4
	pLink->Register ("hvs", CmdHVS, 0, "hvs [ms]: the HVS's DISPSTAT0-2 sampled for ms (default 500): each frame-count field's changes");
#elif RASPPI >= 5
	pLink->Register ("hvs", CmdHVS, 0, "hvs [ms]: the BCM2712 HVS's three channels sampled for ms (default 500): enabled, lines, "
			 "mode, the frame count's changes and period, the lines seen and the line at each count");
	pLink->Register ("display", CmdDisplay, 0, "display [fw|regs 50|60]: the Pi 5's display timing: pixel valve 0's and HDMI0's "
			 "registers, the firmware's GET_DISPLAY_TIMING and EDID; fw: its SET_TIMING; regs: the front porch rewritten "
			 "for CEA's 50 or 60 Hz at the same pixel clock (a probe; a reboot undoes it)");
	pLink->Register ("present", CmdPresent, 0, "present: the frames copied into the screen since the last ask: their cost, "
			 "how many the HVS overtook, its line as each started");
	pLink->Register ("ddc", CmdDDC, 0, "ddc [block [port]]: an HDMI port's DDC controller's registers, then an EDID block "
			 "(default 0) read from the display over DDC, timed, in hex; the port by default the one shown on (the "
			 "Pi 5's firmware gives no EDID)");
	pLink->Register ("hvsdl", CmdHVSDL, 0, "hvsdl [channel]: the BCM2712 HVS's active display list for a channel (default 0), "
			 "word by word to its end: each plane's format, position, sizes, pitch");
	pLink->Register ("scaler", CmdScaler, 0, "scaler [mitchell|nearest|custom] | scaler kernel <16 coefficients>: the HVS's "
			 "filter for a scaled frame (HW 2X), at once; the custom filter's coefficients (Linux's linear-phase layout)");
#endif
	pLink->Register ("vsync", CmdVSync, 0, "vsync [n]: the firmware's wait for vsync timed n times (default 30): answered, "
			 "shortest, mean, longest (on a Pi 5 it may never answer)");
	pLink->Register ("edid", CmdEDID, 0, "edid [pretend]: the HDMI display's EDID decoded (its name, modes, rate range, 50 Hz); pretend: run the switch to 60 Hz as if it listed no 50 Hz");
}

// ---- the display's EDID (does it take 50 Hz?): the blocks read through the firmware (the Pi 5: HDMI0's
// DDC, ReadEDIDBlock), decoded
// (VESA E-EDID 1.3/1.4: the detailed timings and the descriptors of block 0; CEA-861 extensions: their video data
// block's VICs and their detailed timings)
static const u8 s_Vic50[] = {17, 18, 19, 20, 21, 22, 23, 24, 31, 39};	// CEA-861's 50 Hz modes (576p, 720p50, 1080i50...)

static int TimingHz (const u8 *d, unsigned *pW, unsigned *pH)	// a detailed timing's refresh, 0 if none
{
	const unsigned nClock = (d[0] | d[1] << 8) * 10000u;
	if (nClock == 0) return 0;
	const unsigned hA = d[2] | (d[4] >> 4) << 8, hB = d[3] | (d[4] & 15) << 8;
	const unsigned vA = d[5] | (d[7] >> 4) << 8, vB = d[6] | (d[7] & 15) << 8;
	*pW = hA;
	*pH = vA;
	const unsigned nTotal = (hA + hB) * (vA + vB);
	return nTotal != 0 ? (int) ((nClock + nTotal / 2) / nTotal) : 0;
}

struct TEDIDInfo
{
	char		Maker[4];
	unsigned	nProduct;
	char		Name[14];
	int		nVMin, nVMax;		// the range limits' vertical rates, 0 if none
	CString		Timings, Vics;
	boolean		bHas50;			// a 50 Hz VIC or detailed timing listed
	unsigned	nBlocks;
};

// The display's EDID read and decoded; FALSE if none answers
static boolean ReadEDID (TEDIDInfo *pInfo)
{
	u8 Blocks[4][128];
	unsigned nBlocks = 0, nExt = 1;
	for (unsigned b = 0; b < 4 && b < nExt; b++)
	{
		if (!ReadEDIDBlock (b, Blocks[b]))
		{
			break;
		}
		nBlocks++;
		if (b == 0) nExt = 1 + Blocks[0][126];
	}
	static const u8 Header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
	if (nBlocks == 0 || memcmp (Blocks[0], Header, 8) != 0)
	{
		return FALSE;
	}
	const u8 *b0 = Blocks[0];
	const u16 nMaker = (u16) (b0[8] << 8 | b0[9]);
	pInfo->Maker[0] = (char) ('@' + (nMaker >> 10 & 31));
	pInfo->Maker[1] = (char) ('@' + (nMaker >> 5 & 31));
	pInfo->Maker[2] = (char) ('@' + (nMaker & 31));
	pInfo->Maker[3] = 0;
	pInfo->nProduct = b0[10] | b0[11] << 8;
	pInfo->Name[0] = 0;
	pInfo->nVMin = pInfo->nVMax = 0;
	pInfo->Timings = "";
	pInfo->Vics = "";
	pInfo->bHas50 = FALSE;
	pInfo->nBlocks = nBlocks;
	auto Descriptor = [pInfo] (const u8 *d)
	{
		unsigned w, h;
		const int nHz = TimingHz (d, &w, &h);
		if (nHz != 0)
		{
			CString T;
			T.Format ("%s%ux%up%d", pInfo->Timings.GetLength () != 0 ? "," : "", w, h, nHz);	// no @: the link's separator
			pInfo->Timings.Append (T);
			pInfo->bHas50 |= nHz >= 49 && nHz <= 51;
		}
		else if (d[3] == 0xFC)		// the display's name
		{
			memcpy (pInfo->Name, d + 5, 13);
			pInfo->Name[13] = 0;
			for (char *p = pInfo->Name; *p != 0; p++) if (*p == '\n') *p = 0; else if (*p == ' ') *p = '_';
		}
		else if (d[3] == 0xFD)		// the range limits: its vertical rates
		{
			pInfo->nVMin = d[5] + ((d[4] & 1) ? 255 : 0);
			pInfo->nVMax = d[6] + ((d[4] & 2) ? 255 : 0);
		}
	};
	for (unsigned i = 0; i < 4; i++) Descriptor (b0 + 54 + 18 * i);
	for (unsigned b = 1; b < nBlocks; b++)
	{
		const u8 *e = Blocks[b];
		if (e[0] != 0x02) continue;		// a CEA-861 extension
		const unsigned nDtd = e[2] < 4 ? 4 : e[2];
		for (unsigned i = 4; i < nDtd && i < 127; )
		{
			const unsigned nTag = e[i] >> 5, nLen = e[i] & 31;
			for (unsigned k = 1; nTag == 2 && k <= nLen && i + k < 127; k++)	// the video data block
			{
				const u8 v = e[i + k], nVic = v >= 129 && v <= 192 ? v & 0x7F : v;
				CString V;
				V.Format ("%s%u", pInfo->Vics.GetLength () != 0 ? "," : "", nVic);
				pInfo->Vics.Append (V);
				for (u8 f : s_Vic50) pInfo->bHas50 |= nVic == f;
			}
			i += 1 + nLen;
		}
		for (unsigned i = nDtd; i + 18 <= 127; i += 18) Descriptor (e + i);
	}
	return TRUE;
}

boolean CRMVideo::IsHDMIModeOffered (unsigned nLines, unsigned nHz)
{
	// on every HDMI display, whatever its EDID lists (a capture card's handed-on EDID listed
	// no SD mode and took both); the 10 s question keeps a blind display safe
	return nLines == 480 ? nHz == 60 : nLines == 576 ? nHz == 50 : TRUE;
}

#if RASPPI <= 4
// HW 2X's kernel 0: the Pi 3 and 4 firmware's lists read, never written. The list memory at
// HVS + 0x2000 on the BCM2835's HVS, 0x4000 on the BCM2711's (Linux's SCALER_DLIST_START, SCALER5_DLIST_START); each
// channel's list head in SCALER_DISPLISTx (0x20, 0x24, 0x28), in words
boolean CRMVideo::CmdHVSMem (int argc, char **argv, CString *pReply, void *pParam)
{
	const uintptr nMem = HVS_BASE + (RASPPI == 4 ? 0x4000 : 0x2000);
	const unsigned nWords = RASPPI == 4 ? 0x4000 : 0x1000;		// not confirmed sizes: the reads kept below them
	if (argc >= 2)
	{
		const unsigned nAt = Decimal (argv[1]);
		unsigned nCount = argc >= 3 ? Decimal (argv[2]) : 16;
		nCount = nCount > 48 ? 48 : nCount;
		if (nAt >= nWords || nAt + nCount > nWords)
		{
			pReply->Format ("words 0 to %u", nWords - 1);
			return FALSE;
		}
		pReply->Format ("at %u:", nAt);
		for (unsigned i = 0; i < nCount; i++)
		{
			CString Item;
			Item.Format (" %08x", read32 (nMem + 4 * (nAt + i)));
			pReply->Append (Item);
		}
		return TRUE;
	}
	pReply->Format ("lists:");
	for (unsigned n = 0; n < 3; n++)
	{
		const unsigned nHead = read32 (HVS_BASE + 0x20 + 4 * n) & (nWords - 1);
		CString Item;
		Item.Format (" | ch%u at %u:", n, nHead);
		pReply->Append (Item);
		for (unsigned i = 0; i < 24 && nHead + i < nWords; i++)
		{
			const u32 nWord = read32 (nMem + 4 * (nHead + i));
			Item.Format (" %08x", nWord);
			pReply->Append (Item);
			if (i == 0 && (nWord & 0x80000000))
			{
				break;					// the list's end: no plane
			}
		}
	}
	return TRUE;
}
#endif

#if RASPPI == 4
// A probe: the HVS (bus 0x7E400000) composes the picture each refresh; its DISPSTATx (0x48 + 0x10 x) hold 6-bit
// frame counts, on BCM2711 at bits 25:20 and 19:14 (Linux's vc4_regs.h, v6.14). Read only. Every field of the three
// registers sampled, each one's changes counted, and the first and last change's times, so the rate each counts at
boolean CRMVideo::CmdHVS (int argc, char **argv, CString *pReply, void *pParam)
{
	unsigned nMs = argc >= 2 ? Decimal (argv[1]) : 500;
	if (nMs < 50 || nMs > 2000)
	{
		*pReply = "ms: 50 to 2000";
		return FALSE;
	}
	const uintptr nHVS = ARM_IO_BASE + 0x400000;
	static const unsigned Shift[2] = {20, 14};
	u32 nLast[3][2];
	unsigned nChanges[3][2] = {{0}};
	u64 nFirst[3][2] = {{0}}, nLastAt[3][2] = {{0}};
	for (unsigned r = 0; r < 3; r++)
	{
		const u32 n = read32 (nHVS + 0x48 + 0x10 * r);
		for (unsigned f = 0; f < 2; f++) nLast[r][f] = (n >> Shift[f]) & 0x3F;
	}
	const u64 nStart = CTimer::GetClockTicks64 ();
	const u64 nEnd = nStart + nMs * 1000ULL;
	for (u64 nNow = nStart; nNow < nEnd; nNow = CTimer::GetClockTicks64 ())
	{
		for (unsigned r = 0; r < 3; r++)
		{
			const u32 n = read32 (nHVS + 0x48 + 0x10 * r);
			for (unsigned f = 0; f < 2; f++)
			{
				const u32 nCount = (n >> Shift[f]) & 0x3F;
				if (nCount != nLast[r][f])
				{
					if (nChanges[r][f]++ == 0) nFirst[r][f] = nNow;
					nLastAt[r][f] = nNow;
					nLast[r][f] = nCount;
				}
			}
		}
	}
	pReply->Format ("ms=%u", nMs);
	for (unsigned r = 0; r < 3; r++)
	{
		CString Item;
		Item.Format (" dispstat%u=%08x", r, read32 (nHVS + 0x48 + 0x10 * r));
		pReply->Append (Item);
		for (unsigned f = 0; f < 2; f++)
		{
			const unsigned nPeriod = nChanges[r][f] >= 2
						 ? (unsigned) ((nLastAt[r][f] - nFirst[r][f]) / (nChanges[r][f] - 1)) : 0;
			Item.Format (" s%u_%u:%u=%u/%uus", r, Shift[f] + 5, Shift[f], nChanges[r][f], nPeriod);
			pReply->Append (Item);
		}
	}

	return TRUE;
}
#elif RASPPI >= 5
// the probe: the BCM2712's HVS read only. Per channel: CTRL0's enable and lines, STATUS's mode; the frame count's
// changes and their mean period; the lowest and highest line seen; the line read right after each change of the count
// (its lowest and highest: where in the frame the count steps)
boolean CRMVideo::CmdHVS (int argc, char **argv, CString *pReply, void *pParam)
{
	unsigned nMs = argc >= 2 ? Decimal (argv[1]) : 500;
	if (nMs < 50 || nMs > 2000)
	{
		*pReply = "ms: 50 to 2000";
		return FALSE;
	}
	const unsigned nVersion = read32 (HVS_BASE + HVS6_VERSION);
	const unsigned *pStatus = HVS6Status ();
	if (pStatus == 0)
	{
		pReply->Format ("version=%08x: neither the C1's (53) nor the D0's (54)", nVersion);
		return FALSE;
	}
	const unsigned *pCtrl0 = pStatus == HVS6StatusC ? HVS6Ctrl0C : HVS6Ctrl0D;
	u32 nLast[3];
	unsigned nChanges[3] = {0}, nLineMin[3], nLineMax[3] = {0}, nAtMin[3], nAtMax[3] = {0};
	u64 nFirst[3] = {0}, nLastAt[3] = {0};
	for (unsigned c = 0; c < 3; c++)
	{
		nLast[c] = (read32 (HVS_BASE + pStatus[c]) >> 16) & 0x3F;
		nLineMin[c] = nAtMin[c] = ~0U;
	}
	const u64 nStart = CTimer::GetClockTicks64 ();
	const u64 nEnd = nStart + nMs * 1000ULL;
	for (u64 nNow = nStart; nNow < nEnd; nNow = CTimer::GetClockTicks64 ())
	{
		for (unsigned c = 0; c < 3; c++)
		{
			const u32 n = read32 (HVS_BASE + pStatus[c]);
			const unsigned nLine = n & 0x1FFF;
			nLineMin[c] = nLine < nLineMin[c] ? nLine : nLineMin[c];
			nLineMax[c] = nLine > nLineMax[c] ? nLine : nLineMax[c];
			const u32 nCount = (n >> 16) & 0x3F;
			if (nCount != nLast[c])
			{
				if (nChanges[c]++ == 0) nFirst[c] = nNow;
				nLastAt[c] = nNow;
				nLast[c] = nCount;
				nAtMin[c] = nLine < nAtMin[c] ? nLine : nAtMin[c];
				nAtMax[c] = nLine > nAtMax[c] ? nLine : nAtMax[c];
			}
		}
	}
	pReply->Format ("ms=%u version=%08x (%s)", nMs, nVersion, pStatus == HVS6StatusC ? "C1" : "D0");
	for (unsigned c = 0; c < 3; c++)
	{
		const u32 nCtrl0 = read32 (HVS_BASE + pCtrl0[c]);
		const u32 n = read32 (HVS_BASE + pStatus[c]);
		const unsigned nPeriod = nChanges[c] >= 2 ? (unsigned) ((nLastAt[c] - nFirst[c]) / (nChanges[c] - 1)) : 0;
		CString Item;
		Item.Format (" ch%u: ctrl0=%08x en=%u w=%u lines=%u status=%08x mode=%u count=%u/%uus line=%u..%u at_count=%d..%d",
			     c, nCtrl0, nCtrl0 >> 31, (nCtrl0 >> 16) & 0x1FFF, nCtrl0 & 0x1FFF, n, (n >> 13) & 3,
			     nChanges[c], nPeriod, nLineMin[c] == ~0U ? 0 : nLineMin[c], nLineMax[c],
			     nAtMin[c] == ~0U ? -1 : (int) nAtMin[c], nChanges[c] == 0 ? -1 : (int) nAtMax[c]);
		pReply->Append (Item);
	}
	CString Item;
	Item.Format (" used=%d", s_nHVSCount);
	pReply->Append (Item);

	return TRUE;
}
#endif

#if RASPPI >= 5
// the probe: what the firmware set the HVS to show. The channel's DISPx_DL (4 bytes after its STATUS) bits 11:0: its
// active display list, in words of the list memory at HVS + 0x4000 (Linux's vc6_hvs_debugfs_dlist). Each entry's first
// word (CTL0): bit 31 the list's end, 29:24 the entry's size in words, 4:0 the pixel format (4 RGB565, 7 RGBA8888), 14:13
// the order; the rest raw (POS0: x, y; POS2: the source's width and lines; then pointer and pitch words)
boolean CRMVideo::CmdHVSDL (int argc, char **argv, CString *pReply, void *pParam)
{
	const unsigned nChannel = argc >= 2 ? Decimal (argv[1]) : 0;
	const unsigned *pStatus = HVS6Status ();
	if (nChannel > 2 || pStatus == 0)
	{
		*pReply = "channel 0 to 2, on the C1 or D0 HVS";
		return FALSE;
	}
	const unsigned nList = read32 (HVS_BASE + pStatus[nChannel] + 4) & 0xFFF;
	const boolean bD0 = (read32 (HVS_BASE + HVS6_VERSION) & 0xFF) == 0x54;
	pReply->Format ("cxm=%u lbm=%u ubm=%u %s=%08x", read32 (HVS_BASE + HVS6_CXM_SIZE), read32 (HVS_BASE + HVS6_LBM_SIZE),
			read32 (HVS_BASE + HVS6_UBM_SIZE), bD0 ? "handle_error" : "bad_lbm",
			read32 (HVS_BASE + (bD0 ? HVS6D_HANDLE_ERROR : HVS6C_BAD_LBM)));
	if (bD0)
	{
		CString Item;
		Item.Format (" fetch_status=%08x dl_status=%08x", read32 (HVS_BASE + HVS6D_FETCH_STATUS),
			     read32 (HVS_BASE + HVS6D_DL_STATUS));
		pReply->Append (Item);
	}
	CString Head;
	Head.Format (" | ch%u dl=%u:", nChannel, nList);
	pReply->Append (Head);
	unsigned nNextEntry = nList;
	for (unsigned j = nList; j < nList + 48 && j < 0x1000; j++)
	{
		const u32 nWord = read32 (HVS_BASE + 0x4000 + 4 * j);
		CString Item;
		Item.Format (" %08x", nWord);
		pReply->Append (Item);
		if (j == nNextEntry)
		{
			if (nWord & 0x80000000)
			{
				pReply->Append (" (end)");
				break;
			}
			const unsigned nSize = (nWord >> 24) & 0x3F;
			Item.Format (" (entry: %u words, format %u, order %u)", nSize, nWord & 0x1F, (nWord >> 13) & 3);
			pReply->Append (Item);
			nNextEntry = j + (nSize != 0 ? nSize : 1);
		}
	}

	return TRUE;
}

#endif

#if RASPPI >= 5
// HW 2X: the scaled frames' filter, switched live for a look side by side
boolean CRMVideo::CmdScaler (int argc, char **argv, CString *pReply, void *pParam)
{
	static const char *const Names[] = {"mitchell", "nearest", "custom"};
	if (argc == 18 && strcmp (argv[1], "kernel") == 0)
	{
		int C[16];
		for (unsigned i = 0; i < 16; i++) C[i] = atoi (argv[2 + i]);
		LoadScalerKernel (C);
		*pReply = "kernel loaded (the custom filter's)";
		return TRUE;
	}
	if (argc == 2)
	{
		for (unsigned i = 0; i < ScalerFilters; i++)
		{
			if (strcmp (argv[1], Names[i]) == 0)
			{
				SetScalerFilter ((TScalerFilter) i);
			}
		}
	}
	else if (argc != 1)
	{
		*pReply = "usage: scaler [mitchell|nearest|custom] | scaler kernel <16 coefficients>";
		return FALSE;
	}
	pReply->Format ("filter=%s", Names[GetScalerFilter ()]);
	return TRUE;
}
#endif

// the firmware's own wait (PROPTAG_WAIT_FOR_VSYNC, as Circle's WaitForVerticalSync asks it on display 0) timed
boolean CRMVideo::CmdVSync (int argc, char **argv, CString *pReply, void *pParam)
{
	const unsigned nTimes = argc >= 2 ? Decimal (argv[1]) : 30;
	if (nTimes < 1 || nTimes > 300)
	{
		*pReply = "n: 1 to 300";
		return FALSE;
	}
	unsigned nOK = 0, nMin = ~0U, nMax = 0;
	u64 nSum = 0;
	for (unsigned i = 0; i < nTimes; i++)
	{
		const u64 nBefore = CTimer::GetClockTicks64 ();
		CBcmPropertyTags Tags;
		TPropertyTagSimple Dummy;
		if (Tags.GetTag (PROPTAG_WAIT_FOR_VSYNC, &Dummy, sizeof Dummy))
		{
			nOK++;
		}
		const unsigned nUs = (unsigned) (CTimer::GetClockTicks64 () - nBefore);
		nMin = nUs < nMin ? nUs : nMin;
		nMax = nUs > nMax ? nUs : nMax;
		nSum += nUs;
	}
	pReply->Format ("n=%u answered=%u us=%u/%u/%u (shortest, mean, longest)", nTimes, nOK, nMin,
			(unsigned) (nSum / nTimes), nMax);

	return TRUE;
}

boolean CRMVideo::GetDisplayName (CString *pName)
{
	TEDIDInfo E;
	if (s_BootOutput != RMVideoHDMI || !ReadEDID (&E) || E.Name[0] == 0)
	{
		return FALSE;
	}
	for (char *p = E.Name; *p != 0; p++) if (*p == '_') *p = ' ';	// ReadEDID's spaces, kept for the link
	*pName = E.Name;
	return TRUE;
}

boolean CRMVideo::CmdEDID (int argc, char **argv, CString *pReply, void *pParam)
{
	if (argc >= 2 && strcmp (argv[1], "pretend") == 0)	// the switch tried on any display
	{
		s_bPretendNo50 = TRUE;
		s_bNo50Checked = FALSE;
		*pReply = "pretending the display lists no 50 Hz: the switch runs at the app's next frame";
		return TRUE;
	}
	TEDIDInfo E;
	if (!ReadEDID (&E))
	{
		*pReply = "no EDID (no HDMI display answers)";
		return FALSE;
	}
	pReply->Format ("maker=%s product=0x%04x name=%s blocks=%u range=%d-%d timings=%s vics=%s has50=%d no50=%s",
			E.Maker, E.nProduct, E.Name[0] != 0 ? E.Name : "-", E.nBlocks, E.nVMin, E.nVMax,
			E.Timings.GetLength () != 0 ? (const char *) E.Timings : "-", E.Vics.GetLength () != 0 ? (const char *) E.Vics : "-",
			E.bHas50 ? 1 : 0, CRMSettings::Get ()->GetString ("video_no50", "-"));
	return TRUE;
}

// a display that can't take 50 Hz shows nothing in a 50 Hz mode. At the first Poll of a boot in
// HDMI 720p50 or 1080p50: if the display's EDID is read, lists no 50 Hz mode and its range (if given) leaves 50 Hz
// out, the same lines at 60 Hz are written where the mode came from (the app's own modes, else the card's), with no
// keep-it question (nobody can see it), the display remembered (rmsettings' video_no50: a 50 Hz mode chosen on it
// later is left alone), and a reboot asked. No EDID: nothing (the user's guide says how to choose 60 Hz by hand)
boolean CRMVideo::SwitchFrom50 (void)
{
	const boolean bPretend = s_bPretendNo50;
	s_bPretendNo50 = FALSE;
	if (s_BootOutput != RMVideoHDMI || s_nBootHz != 50 || (s_nBootLines != 720 && s_nBootLines != 1080))
	{
		return FALSE;			// composite, 60 Hz, or a 576p of the 240p suite's
	}
	TEDIDInfo E;
	if (!ReadEDID (&E))
	{
		return FALSE;
	}
	CString Id;
	Id.Format ("%s%04x", E.Maker, E.nProduct);
	const boolean bRange50 = E.nVMax != 0 && E.nVMin <= 50 && E.nVMax >= 50;
	if (!bPretend && (E.bHas50 || bRange50 || strcmp (CRMSettings::Get ()->GetString ("video_no50", ""), Id) == 0))
	{
		return FALSE;
	}
	CString Error;
	if (s_bBootApp)
	{
		TRMVideoAppModes Modes;
		ReadAppModes (&Modes);
		Modes.bHDMI = TRUE;
		Modes.nLines = s_nBootLines;
		Modes.nHz = 60;
		if (!WriteAppModes (Modes))
		{
			return FALSE;
		}
	}
	else if (!Set (GetSetting (), GetStandard (), IsInterlaced (), &Error, 60))
	{
		return FALSE;
	}
	CRMSettings::Get ()->SetString ("video_no50", Id);
	CRMSettings::Get ()->Save ();
	CLogger::Get ()->Write (From, LogNotice, "the display %s (%s) %s no 50 Hz mode: HDMI %up60 written, rebooting",
				(const char *) Id, E.Name[0] != 0 ? E.Name : "-", bPretend ? "taken as listing" : "lists",
				s_nBootLines);
	return TRUE;
}

boolean CRMVideo::CmdVideo (int argc, char **argv, CString *pReply, void *pParam)
{
	if (argc >= 2)
	{
		TRMVideoOutput Output;
		if (strcmp (argv[1], "auto") == 0)
		{
			Output = RMVideoAuto;
		}
		else if (strcmp (argv[1], "hdmi") == 0)
		{
			Output = RMVideoHDMI;
		}
		else if (strcmp (argv[1], "composite") == 0)
		{
			Output = RMVideoComposite;
		}
		else
		{
			*pReply = "usage: video [auto|hdmi|composite [ntsc|pal|ntsc443|pal60] [progressive|interlaced] [50|60] [720|480|576]]";
			return FALSE;
		}
		TRMVideoStandard Standard = GetStandard ();
		boolean bInterlaced = IsInterlaced ();
		unsigned nHz = GetHDMIRate ();
		unsigned nLines = 0;		// as it is (720 where the rate doesn't fit it)
		for (int i = 2; i < argc; i++)
		{
			if (strcmp (argv[i], "50") == 0 || strcmp (argv[i], "60") == 0)
			{
				nHz = argv[i][0] == '5' ? 50 : 60;
			}
			else if (strcmp (argv[i], "720") == 0 || strcmp (argv[i], "480") == 0 || strcmp (argv[i], "576") == 0)
			{
				nLines = Decimal (argv[i]);	// 480 takes 60 Hz, 576 50 Hz
				nHz = nLines == 480 ? 60 : nLines == 576 ? 50 : nHz;
			}
			else if (strcmp (argv[i], "progressive") == 0)
			{
				bInterlaced = FALSE;
			}
			else if (strcmp (argv[i], "interlaced") == 0)
			{
				bInterlaced = TRUE;
			}
			else if (!StandardFromName (argv[i], &Standard))
			{
				pReply->Format ("unknown: %s", argv[i]);
				return FALSE;
			}
		}
		CString Error;
		if (!Set (Output, Standard, bInterlaced, &Error, nHz, nLines))
		{
			*pReply = Error;
			return FALSE;
		}
	}

	unsigned nWidth = 0, nHeight = 0;
	GetDisplaySize (&nWidth, &nHeight);
	pReply->Format ("output=%s setting=%s tv=%s scan=%s hdmi_hz=%u hdmi_card_lines=%u hdmi_display=%s display=%ux%u hz=%u"
			" hdmi_lines=%u app_mode=%s mono=%s shown=%s_%s tv_frame=%s hdmi_port=%d",
			OutputName (GetOutput ()), OutputName (GetSetting ()), StandardName (GetStandard ()),
			IsInterlaced () ? "interlaced" : "progressive", GetHDMIRate (), GetHDMICardLines (),
			s_bBootEDID ? "yes" : "no",
			nWidth, nHeight, GetDisplayHz (), GetHDMILines (), HasAppHDMI () ? "yes" : "no",
			s_bMono ? "yes" : "no", StandardName (GetShownStandard ()),
			IsShownInterlaced () ? "interlaced" : "progressive", IsTVFrame () ? (IsTVFullLines () ? "full" : "half") : "no",
			GetHDMIPort ());
	if (argc >= 2)
	{
		pReply->Append (" next_boot");	// the settings changed; output= is still this boot's
	}

	return TRUE;
}

// How the picture is moved. Progressive, the encoder keeps its own sync and the pixel valve runs beside it at the
// same rate: what places the picture is how far apart the two run. One frame some lines longer (or shorter) moves it down
// (or up) by them for good, one line some samples longer moves it right; how the blank is split round the picture changes
// nothing. Interlaced, the encoder follows the valve's sync, and the split is what places it
static int s_nCRTOffset[2];			// across, down: where the picture is from the firmware's place
static int s_nCRTAsked[2];			// and where it was asked to go
static u64 s_nCRTSaveAt = 0;			// the card's settings written then; 0: nothing to save
#define CRT_SAVE_US		1000000
#define CRT_MOST_H		12		// steps of 2 samples either way
#define CRT_MOST_V		16		// TV lines
#ifdef PV_BASE
#define PV_STAT			0x2C		// 7:4 the frame's part being sent, 3:0 the line's: 1 the sync, 2 the blank
						// after it, 4 the picture, 8 the blank after the picture
#define PV_IN_SYNC		1
#define PV_IN_PICTURE		4
static u32 s_PVBoot[6];				// the firmware's HORZA, HORZB, VERTA, VERTB and the other field's

static boolean WaitPV (unsigned nShift, unsigned nPart, boolean bIn)	// FALSE: not seen in 60 ms
{
	const u64 nUntil = CTimer::GetClockTicks64 () + 60000;
	while (((read32 (PV_BASE + PV_STAT) >> nShift & nPart) != 0) != (bIn != FALSE))
	{
		if (CTimer::GetClockTicks64 () > nUntil) return FALSE;
	}
	return TRUE;
}

// Progressive: one frame nLines longer. Written as a picture starts, so it is the next blank's (15 ms to do it in); the
// firmware's back in the next picture
static boolean SlipLines (int nLines)
{
	const u32 A = s_PVBoot[2], B = s_PVBoot[3];
	const int nBelow = nLines < 1 - (int) (B >> 16) ? 1 - (int) (B >> 16) : nLines, nAbove = nLines - nBelow;
	if ((int) (A >> 16) + nAbove < 2 || !WaitPV (4, PV_IN_PICTURE, FALSE) || !WaitPV (4, PV_IN_PICTURE, TRUE))
	{
		return FALSE;
	}
	write32 (PV_BASE + PV_VERTB, B + ((u32) nBelow << 16));
	write32 (PV_BASE + PV_VERTA, A + ((u32) nAbove << 16));
	const boolean bOK = WaitPV (4, PV_IN_PICTURE, FALSE) && WaitPV (4, PV_IN_PICTURE, TRUE);
	write32 (PV_BASE + PV_VERTB, B);
	write32 (PV_BASE + PV_VERTA, A);
	return bOK;
}

// Progressive: one line nSamples longer, in the same way within its 63 us, so nothing may come between
static boolean SlipSamples (int nSamples)
{
	const u32 B = s_PVBoot[1];
	if ((int) (B >> 16) + nSamples < 2)
	{
		return FALSE;
	}
	EnterCritical (IRQ_LEVEL);
	boolean bOK = WaitPV (0, PV_IN_PICTURE, FALSE) && WaitPV (0, PV_IN_PICTURE, TRUE);
	if (bOK)
	{
		write32 (PV_BASE + PV_HORZB, B + ((u32) nSamples << 16));
		bOK = WaitPV (0, PV_IN_SYNC, TRUE);
		write32 (PV_BASE + PV_HORZB, B);
	}
	LeaveCritical ();
	return bOK;
}

// Interlaced: nMove of the blank from after the picture to before it, as far as it leaves (Linux's
// vc4_vec_encoder_atomic_check: 1 line below, 4 above; across, the colour burst's 44 samples and the sync's front)
static int Room (int nMove, const u32 *pBoot, int nLeastBefore, int nLeastAfter)
{
	const int nLeast = nLeastBefore - (int) (pBoot[0] >> 16), nMost = (int) (pBoot[1] >> 16) - nLeastAfter;
	return nMove < nLeast ? nLeast : nMove > nMost ? nMost : nMove;
}

static void SplitBlank (unsigned nBefore, unsigned nAfter, const u32 *pBoot, int nMove)
{
	write32 (PV_BASE + nBefore, pBoot[0] + ((u32) nMove << 16));
	write32 (PV_BASE + nAfter, pBoot[1] - ((u32) nMove << 16));
}
#endif

boolean CRMVideo::HasCRTOffset (void)
{
#ifdef PV_BASE
	return GetOutput () == RMVideoComposite;
#else
	return FALSE;
#endif
}

// The nearest place this output can take
static void ClampCRTOffset (int *pH, int *pV, boolean bInterlaced)
{
	int nH = *pH, nV = *pV;
	nH = nH < -CRT_MOST_H ? -CRT_MOST_H : nH > CRT_MOST_H ? CRT_MOST_H : nH;
	nV = nV < -CRT_MOST_V ? -CRT_MOST_V : nV > CRT_MOST_V ? CRT_MOST_V : nV;
#ifdef PV_BASE
	if (bInterlaced)
	{
		nH = Room (2 * nH, s_PVBoot, 44, 2) / 2;
		nV = Room (Room (nV, s_PVBoot + 2, 4, 1), s_PVBoot + 4, 4, 1);
	}
#endif
	*pH = nH;
	*pV = nV;
}

// One move towards the place asked: up to 8 lines (two or three frames' wait) or 4 steps across. FALSE: there already, or
// the valve didn't answer
boolean CRMVideo::MoveCRT (void)
{
#ifdef PV_BASE
	const int nH = s_nCRTAsked[0] - s_nCRTOffset[0], nV = s_nCRTAsked[1] - s_nCRTOffset[1];
	if (nH == 0 && nV == 0)
	{
		return FALSE;
	}
	if (s_bBootInterlaced)
	{
		SplitBlank (PV_HORZA, PV_HORZB, s_PVBoot, 2 * s_nCRTAsked[0]);
		SplitBlank (PV_VERTA, PV_VERTB, s_PVBoot + 2, s_nCRTAsked[1]);
		SplitBlank (PV_VERTA_EVEN, PV_VERTB_EVEN, s_PVBoot + 4, s_nCRTAsked[1]);
		s_nCRTOffset[0] = s_nCRTAsked[0];
		s_nCRTOffset[1] = s_nCRTAsked[1];
		return TRUE;
	}
	if (nV != 0)
	{
		const int n = nV < -8 ? -8 : nV > 8 ? 8 : nV;
		if (!SlipLines (n)) return FALSE;
		s_nCRTOffset[1] += n;
	}
	else
	{
		const int n = nH < -4 ? -4 : nH > 4 ? 4 : nH;
		if (!SlipSamples (2 * n)) return FALSE;
		s_nCRTOffset[0] += n;
	}
	return TRUE;
#else
	return FALSE;
#endif
}

void CRMVideo::CentreAtBoot (void)
{
	if (!HasCRTOffset ())
	{
		return;
	}
#ifdef PV_BASE
	for (unsigned i = 0; i < 6; i++) s_PVBoot[i] = read32 (PV_BASE + PV_HORZA + 4 * i);
#endif
	const int nH = atoi (CRMSettings::Get ()->GetString ("cvbs_x", "0")), nV = atoi (CRMSettings::Get ()->GetString ("cvbs_y", "0"));
	s_nCRTAsked[0] = nH;
	s_nCRTAsked[1] = nV;
	ClampCRTOffset (&s_nCRTAsked[0], &s_nCRTAsked[1], s_bBootInterlaced);
	while (MoveCRT ()) {}
	CLogger::Get ()->Write (From, LogNotice, "crt offset %d,%d (the card's %d,%d)", s_nCRTOffset[0], s_nCRTOffset[1], nH, nV);
}

int CRMVideo::GetCRTOffset (boolean bVertical)
{
	return s_nCRTAsked[bVertical ? 1 : 0];
}

// Only asked here: Poll moves the picture, one move a pass of the app's loop however many keys came, and saves once they
// stop. (Moved and saved at each key, a few quick ones held the app's loop long enough to stop its network link)
void CRMVideo::StepCRTOffset (boolean bVertical, int nDelta)
{
	const int i = bVertical ? 1 : 0, nWas = s_nCRTAsked[i];
	s_nCRTAsked[i] += nDelta;
	ClampCRTOffset (&s_nCRTAsked[0], &s_nCRTAsked[1], s_bBootInterlaced);
	if (s_nCRTAsked[i] == nWas)
	{
		return;						// as far as it goes
	}
	CString Value;
	if (s_nCRTAsked[i] != 0) Value.Format ("%d", s_nCRTAsked[i]);
	CRMSettings::Get ()->SetString (bVertical ? "cvbs_y" : "cvbs_x", Value);
	s_nCRTSaveAt = CTimer::GetClockTicks64 () + CRT_SAVE_US;
}

void CRMVideo::PollCRT (void)
{
	if (MoveCRT ())
	{
		return;
	}
	if (s_nCRTSaveAt != 0 && CTimer::GetClockTicks64 () >= s_nCRTSaveAt)
	{
		s_nCRTSaveAt = 0;
		CRMSettings::Get ()->Save ();
	}
}

boolean CRMVideo::CmdPV (int argc, char **argv, CString *pReply, void *pParam)
{
#ifdef PV_BASE
	if (GetOutput () != RMVideoComposite)
	{
		*pReply = "hdmi: composite's pixel valve may be off";
		return FALSE;
	}
	if (argc >= 4 && strcmp (argv[1], "slip") == 0 && s_PVBoot[0] != 0 && !s_bBootInterlaced)
	{
		// lines, samples, how many times: beside the setting, for tests (0 2 429: a whole line, to the same place across)
		const int nV = atoi (argv[2]), nH = atoi (argv[3]), nTimes = argc >= 5 ? atoi (argv[4]) : 1;
		boolean bOK = TRUE;
		for (int i = 0; i < nTimes && bOK; i++)
		{
			bOK = (nV == 0 || SlipLines (nV)) && (nH == 0 || SlipSamples (nH));
		}
		*pReply = bOK ? "slipped" : "not slipped";
		return bOK;
	}
	unsigned Offsets[8];
	u32 Values[8];
	unsigned n = 0;
	for (int i = 1; i + 1 < argc && n < 8; i += 2, n++)
	{
		Offsets[n] = strtoul (argv[i], 0, 16);
		Values[n] = strtoul (argv[i + 1], 0, 16);
		if (Offsets[n] > PV_LAST || (Offsets[n] & 3) != 0)
		{
			pReply->Format ("offset: hex, a multiple of 4, up to %x", PV_LAST);
			return FALSE;
		}
	}
	for (unsigned i = 0; i < n; i++)
	{
		write32 (PV_BASE + Offsets[i], Values[i]);
	}
	for (unsigned i = 0; i <= PV_LAST; i += 4)
	{
		CString Item;
		Item.Format ("%s%02x=%08x", i > 0 ? " " : "", i, read32 (PV_BASE + i));
		pReply->Append (Item);
	}
	return TRUE;
#else
	*pReply = "no composite pixel valve known for this model";
	return FALSE;
#endif
}

boolean CRMVideo::CmdVec (int argc, char **argv, CString *pReply, void *pParam)
{
#ifdef VEC_BASE
	if (GetOutput () != RMVideoComposite)
	{
		*pReply = "hdmi: the VEC may be off";
		return FALSE;
	}

	if (argc == 1)
	{
		// the registers the Linux driver sets when it starts the encoder, and the config ones
		static const struct { unsigned nOffset; const char *pName; } Main[] =
		{
			{0x104, "CONFIG0"}, {0x108, "SCHPH"}, {0x144, "CLMP0_START"}, {0x148, "CLMP0_END"},
			{0x180, "FREQ3_2"}, {0x184, "FREQ1_0"}, {0x188, "CONFIG1"}, {0x18C, "CONFIG2"},
			{0x190, "INTERRUPT_CONTROL"}, {0x1A0, "CONFIG3"}, {0x204, "MASK0"}, {0x208, "CFG"},
			{0x210, "DAC_CONFIG"}, {0x214, "DAC_MISC"}, {0x0C4, "WSE_CONTROL"},
		};
		pReply->Format ("base=%08lx", (unsigned long) VEC_BASE);
		for (const auto &R : Main)
		{
			CString Item;
			Item.Format (" %s=%08x", R.pName, read32 (VEC_BASE + R.nOffset));
			pReply->Append (Item);
		}
		return TRUE;
	}

	char *pEnd;
	const unsigned long nOffset = strtoul (argv[1], &pEnd, 16);
	if (*pEnd != '\0' || nOffset > VEC_LAST || (nOffset & 3) != 0)
	{
		pReply->Format ("offset: hex, a multiple of 4, up to %x", VEC_LAST);
		return FALSE;
	}
	if (argc >= 3)
	{
		const unsigned long nValue = strtoul (argv[2], &pEnd, 16);
		if (*pEnd != '\0')
		{
			*pReply = "value: hex";
			return FALSE;
		}
		write32 (VEC_BASE + nOffset, (u32) nValue);
		CLogger::Get ()->Write (From, LogNotice, "vec %03lx <- %08lx", nOffset, nValue);
	}
	pReply->Format ("%03lx=%08x", nOffset, read32 (VEC_BASE + nOffset));

	return TRUE;
#else
	*pReply = "no VEC address for this model yet";
	return FALSE;
#endif
}
