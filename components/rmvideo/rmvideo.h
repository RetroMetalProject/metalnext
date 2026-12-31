// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmvideo: the video output for every app: HDMI, or composite in one of four standards,
// progressive or interlaced. The firmware sets up the output at boot from config.txt, which includes
// the card's video.txt; this component writes that file from the settings, so a change takes effect at
// the next boot:
//   `video` auto (default) | hdmi | composite: auto is the firmware's rule, HDMI when a display answers
//           at power-on and composite otherwise (the Pi 4 family: AutoSwitch makes it, by a restart); the others
//           force one;
//   `tv`    ntsc | pal (default, as the CVBS launcher) | ntsc443 | pal60;
//   `scan`  progressive (default: 240 lines at 60 Hz, 288 at 50 Hz) | interlaced (480, 576);
//   `hdmi_hz` 60 (default) | 50: HDMI's 1280 x 720 at 60 Hz (CEA mode 4) or 50 Hz (CEA mode 19);
//   `hdmi_lines` 720 (default) | 480 | 576: HDMI's 4:3 SD modes instead, 720 x 480 at 59.94 Hz
//           (CEA 2, with `hdmi_hz` 60) or 720 x 576 at 50 Hz (CEA 17, with 50), on every HDMI display.
// video.txt always carries the standard's sdtv_mode (16 or 18 progressive, 0 or 2 interlaced), so the
// firmware's composite is right whenever it falls back to it, and disable_overscan=1 after it (the sdtv
// lines bring the firmware's default overscan back, on HDMI too). NTSC 4.43 and PAL60 boot as
// NTSC; ApplyAtBoot rewrites the composite encoder (the VEC) for them.
// Within the 60 Hz family a standard changes at once (the VEC's colour registers); to or from PAL it
// needs a reboot. video.txt also carries HDMI's mode (hdmi_group=1 and hdmi_mode 4 or
// 19, after the app's config.txt, so it wins); a change of HDMI rate always needs a reboot.
//
// Two sets of modes (the output is chosen by plugging HDMI in or not; V or Select goes round the composite modes on composite, and 50
// and 60 Hz on HDMI): the chooser works on this boot's
// output, the four standards and the scan on composite, HDMI's modes on HDMI: 720p at 60 and 50 Hz, and
// 480p60 and 576p50 for an app that draws them, 1080p at 60 and 50 Hz for one that draws it
// (SetChooserModes). In the root they are the card's; in an app its own (APPS/<slot>/video.txt), as
// a composite standard is.
//
// The TV frame: composite, and HDMI at 480 or 576 lines, are drawn alike, into a 720 x 480
// or 576 frame whose pixels have the TV's shape (Rec. 601's 720 samples a line). IsTVFrame says which
// an app lays out for; what belongs to composite as an output (the VEC, the jack's sound) still goes by
// GetOutput.
//
// Which output this boot has: the setting when it forces one; with auto, HDMI if the firmware reads an
// HDMI display's EDID, else composite (GetOutput); on the Pi 4 family the firmware's display ID, over both: its
// composite needs enable_tvout=1 (video.txt has it when composite is forced), which turns HDMI off while the EDID still
// reads, and without it the firmware never falls back to composite. Taken once, the first time it is asked. On composite
// the timing (PAL's 625 lines or the 60 Hz family's 525) and the scan are then read back from the
// encoder, which wins over the files: an app.txt left with an old standard once had the firmware show
// PAL while the app drew for NTSC.
//
// Link commands (Register): `video` (the setting, this boot's output, the standard, the scan, HDMI's
// rate, mono), `video auto|hdmi|composite [ntsc|pal|ntsc443|pal60] [progressive|interlaced] [50|60]`
// (settings and video.txt; a reboot applies them), `vec` (the VEC's main registers), `vec <offset> [value]` (one
// register). The VEC is touched only while this boot's output is composite: on HDMI its clock may be
// off, where a read could hang the bus (not confirmed).
#ifndef RM_RMVIDEO_H
#define RM_RMVIDEO_H

#include <circle/string.h>
#include <circle/types.h>

#include "rmlink.h"

class CBcmFrameBuffer;

// CRMFrameBuffer: every app's framebuffer outside emu_platform. The Pi 3 and 4:
// Circle's own, the same code as before. The Pi 5, whose firmware gives one RGB565 plane at the display's mode and
// neither flips pages nor takes 32 bits: the frames in memory, in 32 bits, the pages one after the other as
// Circle's virtual framebuffer has them, each shown by an HVS list of our own (SetPlane32), SetVirtualOffset flipping to
// one from the HVS's next frame (FlipPlane32: the page written back from the cache first), emu_platform's way.
// The mode is set before, at boot (TakeBoot's SetMode5). Draw into a page, then flip to it, as on the Pi 3 and 4.
// Also as there: a frame smaller than the display is stretched to it, nearest neighbour (the GPU with
// scaling_kernel=8 on the Pi 3 and 4: pixphant01's 640 x 360, Cannonball's ARCADE GPU at 1080p), by the CPU at each flip
// into two display-sized pages of its own; and what is drawn into the page shown without a flip (File Commander, a
// prompt over a still picture, a panic screen) reaches the display: at the next refresh wait (WaitForVerticalSync),
// or at once with CRMVideo::ShowAsDrawn. On the Pi 3 and 4 the GPU's memory is uncached and shows writes as they come
#if RASPPI <= 4
typedef CBcmFrameBuffer CRMFrameBuffer;
#else
class CRMFrameBuffer
{
public:
	CRMFrameBuffer (unsigned nWidth, unsigned nHeight, unsigned nDepth, unsigned nVirtualWidth = 0,
			unsigned nVirtualHeight = 0);
	~CRMFrameBuffer (void);

	boolean Initialize (void);		// 32 bits, one or two pages

	u32 GetWidth (void) const	{ return m_nWidth; }
	u32 GetHeight (void) const	{ return m_nHeight; }
	u32 GetPitch (void) const	{ return m_nPitch; }		// bytes: a multiple of 256 (the HVS's alignment)
	u32 GetBuffer (void) const	{ return (u32) (uintptr) m_pBuffer; }	// below 4 GB: Circle's low heap

	boolean SetVirtualOffset (u32 nOffsetX, u32 nOffsetY);	// nOffsetY: a page's first line (0 or the height)

	// rmvideo's: the page shown again (written back from the cache, or stretched again) unless a page was shown since
	// the last call (bAlways: in any case)
	void Refresh (boolean bAlways);
	static CRMFrameBuffer *GetLive (void)	{ return s_pLive; }

private:
	void Show (unsigned nPage);		// the page written back (or stretched to the display) and flipped to

private:
	unsigned m_nWidth, m_nHeight, m_nDepth, m_nPages, m_nPitch;
	u8 *m_pBlock;				// the pages' block (the first page 256-byte aligned in it)
	unsigned m_nBlockBytes;
	u8 *m_pBuffer;
	boolean m_bShown;			// our lists are the channel's (RestorePlane when deleted)
	unsigned m_nShownPage;
	boolean m_bFlipped;			// a page shown since the last Refresh
	// a frame smaller than the display: its two display-sized pages (after the frame's in the block), the one last
	// shown, each display column's frame column
	unsigned m_nOutWidth, m_nOutHeight, m_nOutPitch, m_nOut;
	u8 *m_pOut;
	u16 *m_pColumn;
	static CRMFrameBuffer *s_pLive;		// the one initialized (ShowAsDrawn's)
};
#endif

#define RMVIDEO_BOOT_FILE	"SD:/video.txt"

enum TRMVideoOutput
{
	RMVideoAuto,		// a setting only: the firmware's rule
	RMVideoHDMI,
	RMVideoComposite
};

enum TRMVideoStandard
{
	RMVideoNTSC,
	RMVideoPAL,
	RMVideoNTSC443,
	RMVideoPAL60,
	RMVideoStandards
};

// An app's own video modes: APPS/<slot>/video.txt, whichever parts the app chose; for an app
// standalone in the card's root (CRMApps::IsStandalone), the root's app.txt
struct TRMVideoAppModes
{
	boolean			bHDMI;		// its HDMI mode: 720 or 1080 lines at 50 or 60 Hz, 480 at
						// 60 or 576 at 50
	unsigned		nLines, nHz;
	boolean			bComposite;	// its composite standard and scan
	TRMVideoStandard	Standard;
	boolean			bInterlaced;
};

class CRMVideo
{
public:
	// The card's settings (what the next boot of the launcher and of an app without its own modes
	// gets). An app draws for this boot's: GetShownStandard, IsShownInterlaced
	static TRMVideoOutput GetSetting (void);
	static TRMVideoStandard GetStandard (void);
	static boolean IsInterlaced (void);
	static unsigned GetHDMIRate (void);		// 60 or 50

	// This boot's output: HDMI or composite (never auto)
	static TRMVideoOutput GetOutput (void);
	// This boot's display rate: 50 for composite PAL or HDMI at 50 Hz, else 60
	static unsigned GetDisplayHz (void);
	// This boot's frame period in microseconds: composite PAL 19,968 (312 lines of 64 us), its 60 Hz
	// family 16,652 (262 of 63.556), HDMI 20,000 or 16,667
	static unsigned GetFrameUs (void);
	// This boot's HDMI picture: 720 or 1080 lines, or 480 or 576 (the display size the firmware reports)
	static unsigned GetHDMILines (void);
	// The Pi 4 family's HDMI port the picture is on, as the firmware found the display at boot: 0, 1, or -1 (no HDMI
	// display, another output, a Pi 3). On HDMI1 config.txt's HDMI lines don't apply and Circle's HDMI sound doesn't
	// start: the apps ask for HDMI0
	static int GetHDMIPort (void);
	// The card's HDMI lines (the settings' hdmi_lines): 720, 480 or 576
	static unsigned GetHDMICardLines (void);
	// this boot draws the TV frame, 720 x 480 or 576 (composite, or HDMI 480p or 576p); its lines
	// are 576 when GetDisplayHz is 50, else 480
	static boolean IsTVFrame (void);
	// the TV frame's screens at 480 or 576 lines (TRUE: composite interlaced's layouts) or at 240
	// or 288, each row in both rows of its pair (composite progressive's). Composite: this boot's scan.
	// HDMI 480p or 576p: always every line
	static boolean IsTVFullLines (void);
	// whether an HDMI mode exists to offer: 720p and 1080p at 60 or 50 Hz, 480p at 60, 576p at 50,
	// on every HDMI display (an EDID may not list a mode the display takes)
	static boolean IsHDMIModeOffered (unsigned nLines, unsigned nHz);
	// the HDMI modes V offers in this kernel, besides 720p at 60 and 50 Hz (the default):
	// RMVIDEO_CHOOSE_1080 (1080p60, 1080p50), RMVIDEO_CHOOSE_SD (480p60, 576p50, where offered)
	#define RMVIDEO_CHOOSE_1080	1
	#define RMVIDEO_CHOOSE_SD	2
	static void SetChooserModes (unsigned nModes)	{ s_nChooserModes = nModes; }
	static unsigned GetChooserModes (void)		{ return s_nChooserModes; }
	// Whether this boot's HDMI mode is the app's own (APPS/<slot>/video.txt), not the card's
	static boolean HasAppHDMI (void);

	static const char *StandardName (TRMVideoStandard Standard);	// "ntsc", "pal", "ntsc443", "pal60"
	static boolean StandardFromName (const char *pName, TRMVideoStandard *pStandard);
	static const char *OutputName (TRMVideoOutput Output);		// "auto", "hdmi", "composite"

	// Sets the output, standard, scan and HDMI's rate (0: as it is) in the settings, saves them and
	// writes video.txt; the next boot applies them. Uses the card: call from the main loop
	// nHDMILines: 720, 480 (with 60 Hz) or 576 (with 50); 0: as it is, or 720 where the rate
	// given doesn't fit it
	static boolean Set (TRMVideoOutput Output, TRMVideoStandard Standard, boolean bInterlaced,
			    CString *pError, unsigned nHDMIHz = 0, unsigned nHDMILines = 0);

	// The display size the firmware reports (the framebuffer's, also on composite), FALSE if no answer
	static boolean GetDisplaySize (unsigned *pWidth, unsigned *pHeight);
	// Whether the firmware reads an HDMI display's EDID (a display answers)
	static boolean HasHDMIDisplay (void);
	// The Pi 4 and 5 families: the firmware's display 0, by its numbering (2 HDMI0, 3 composite, 7 HDMI1); -1 elsewhere
	static int FindDisplayId (void);

	// A key at boot (A for auto): C or H force that output in
	// the settings and video.txt (as `video composite|hdmi`); A sets auto again (the plug's rule). TRUE says reboot now:
	// when this boot's output isn't the one it gives. The way back from either output without seeing the screen, on
	// every model; on the Pi 4 family the only one, its firmware never falling back to composite by itself.
	// Composite is refused on the Pi 400, which has none. Uses the card: call from the main loop
	static boolean BootKey (TRMVideoOutput Output);
	// What auto gives with this boot's display: composite when no HDMI display answers (never on the Pi 400)
	static boolean AutoComposite (void);
	// The OUTPUT row (AUTO, HDMI, COMPOSITE in SETTINGS and the emulators' menu) and
	// the keys: the output a setting gives with this boot's display (HDMI or composite); the setting chosen (the settings
	// and video.txt), *pbRestart when this boot's output isn't the one it gives; no question after it (C, H and A
	// at boot are the way back). Composite refused where there is none (HasComposite: the Pi 400). Uses the card
	static TRMVideoOutput OutputGiven (TRMVideoOutput Setting);
	static boolean ChooseOutput (TRMVideoOutput Output, boolean *pbRestart, const char *pWho = "output");
	static boolean HasComposite (void);
	// The Pi 4 family set to auto: its firmware never falls back to composite, so the app
	// does, the 3B+'s rule by a reboot: composite when no HDMI display answers at boot, HDMI again when one does (video.txt
	// with or without enable_tvout=1). TRUE: video.txt written, reboot now. Never right after a switch (a setting for
	// one boot), never to composite on the Pi 400. FALSE elsewhere. Uses the card: call from the main loop, at boot
	static boolean AutoSwitch (void);

	// The wait for the next refresh, for every app's frame pacing. The Pi 4 family: the HVS's frame count of the
	// channel that feeds the display, found on the first call (BMC64's way, read only); if it stops, the firmware's
	// again. On composite the firmware's own wait answers every other field (25 a second on PAL), while the HVS composes
	// every field; on HDMI it answers a refresh late about once in 60 when no other call reached the firmware in the
	// frame and the wait is asked 3 ms ahead (the pickers, menus, a 50 Hz game's repeated refresh).
	// The 3B+: the firmware's (Circle's WaitForVerticalSync)
	static boolean WaitForVerticalSync (CBcmFrameBuffer *pFrameBuffer);
#if RASPPI >= 5
	static boolean WaitForVerticalSync (CRMFrameBuffer *pFrameBuffer);	// the same wait (the HVS's count)
#endif
	// Whether WaitForVerticalSync goes by the HVS's count (looked for on the first call). The Pi 5: an app
	// asks this before the firmware's wait, which may never answer there (not confirmed)
	static boolean HasHVSCount (void);
	// The HVS's line in the refresh channel (the Pi 5's), -1 without one; its frame count (6 bits), -1 without one
	static int GetHVSLine (void);
	static int GetHVSFrame (void);
	// The Pi 5: its firmware's screen is its own RGB565 plane at the display's mode, shown as it
	// is written. A frame drawn in 32 bits (0xAARRGGBB) goes there converted: call right after WaitForVerticalSync, so the
	// copy starts as the HVS starts the frame and runs ahead of its line (checked every 32 rows: the link's `present` says
	// the cost and the frames the HVS overtook). pDst: the plane at the frame's place; pitches in pixels. The Pi 5 only
	static void Present565 (const u32 *pSrc, unsigned nSrcPitch, unsigned nWidth, unsigned nHeight,
				u16 *pDst, unsigned nDstPitch);
	// the no-copy probe (the Pi 5): two display lists of our own, each showing a 32-bit frame (256-byte aligned);
	// FlipPlane32 shows one from the HVS's next frame (the frame written back from the cache first); RestorePlane: the
	// firmware's list again
	// HW 2X on the Pi 5: nOutWidth x nOutHeight (not 0) has the
	// HVS scale the frame to that size at the display's top left, by the filter chosen (SetScalerFilter), through its
	// PPF scalers, a filter kernel in its list memory and a share of its line buffer (LBM)
	// The Pi 5's INTEGER and FILTERED: nOutX, nOutY the scaled frame's place on the display; Kernel PlaneExact a
	// whole multiple, exactly: the nearest kernel and the scale words rounded up; PlaneArea area-weighted, as the CPU's
	// FILTERED: kernels across and down computed from the scales, the phase centred; PlaneChosen the filter chosen
	enum TPlaneKernel { PlaneChosen, PlaneExact, PlaneArea };
	static boolean SetPlane32 (unsigned nSlot, const u32 *pFrame, unsigned nPitchBytes, unsigned nWidth, unsigned nHeight,
				   unsigned nOutWidth = 0, unsigned nOutHeight = 0, unsigned nOutX = 0, unsigned nOutY = 0,
				   TPlaneKernel Kernel = PlaneChosen);
#if RASPPI <= 4
	// the Pi 3's (and the 4's) HVS scaling our framebuffer by a whole multiple, exactly, whatever scaling_kernel the
	// firmware booted with: the firmware writes our plane into channel 1's display lists at every vertical sync (two,
	// alternated); FixHVSScale writes our words into every list seen: the position (nX, nY) and size, the scale words
	// (rounded up, made even, the phase -1/2 pixel) and both kernel pointers to Linux's nearest-neighbour kernel, kept in
	// the list memory below the firmware's own (4084 on the 3B+) and read uncached (cached, the HVS kept other
	// coefficients). Only a plane that matches: valid, 14 words, our source size, the firmware's kernel or ours. Call
	// FixHVSScale after each WaitForVerticalSync and while the frame's spare time is yielded (the firmware writes some
	// time after the sync); HVSScaleSeen: our plane found since SetHVSScale (FALSE: the firmware lays its lists out
	// otherwise, leave it the firmware's scaling)
	// pPage0: the framebuffer's first page (GetBuffer), nPageBytes a page (pitch x height); FlipHVSScale shows page nPage by
	// our plane's pointer word, in place of the firmware's virtual offset. Once our plane is written, WaitForVerticalSync
	// waits by the HVS's own frame count (DISPSTAT1) instead of the firmware's: the firmware then writes its lists no
	// more, so our words stay (with its wait it wrote a fresh list at every sync)
	// bArea: AREA's instead, area-weighted as the CPU's FILTERED, any scale: two kernels from the scales (across at
	// list word 4060, down at 4072), Linux's scale words with the Pi 5's centred phase. Kernel: PlaneExact the
	// whole multiples (across and down each its own), PlaneArea AREA, PlaneChosen HW 2X's smooth one (Mitchell-Netravali)
	static void SetHVSScale (unsigned nSrcWidth, unsigned nSrcHeight, unsigned nX, unsigned nY, unsigned nDstWidth,
				 unsigned nDstHeight, const void *pPage0, unsigned nPageBytes, TPlaneKernel Kernel = PlaneExact);
	// another part of the same framebuffer shown (its top left, nSrcWidth x nSrcHeight, up to SetHVSScale's size) at
	// another place, by the same kernel: written with the next FlipHVSScale, so the size changes with the picture and the
	// framebuffer isn't made again
	static void ResizeHVSScale (unsigned nSrcWidth, unsigned nSrcHeight, unsigned nX, unsigned nY, unsigned nDstWidth,
				    unsigned nDstHeight);
	static void FlipHVSScale (unsigned nPage);
	static void ClearHVSScale (void);
	static void FixHVSScale (void);
	static boolean HVSScaleSeen (void);
#endif
	enum TScalerFilter { ScalerMitchell, ScalerNearest, ScalerCustom, ScalerFilters };
	// The scaled lists' filter, at once (both slots rewritten): Mitchell-Netravali B = C = 1/3 (Linux's default),
	// nearest neighbour, or the kernel loaded by LoadScalerKernel (16 coefficients, Linux's linear-phase layout)
	static void SetScalerFilter (TScalerFilter Filter);
	static TScalerFilter GetScalerFilter (void);
	static void LoadScalerKernel (const int *pCoefficients16);
	// The byte order of the frames SetPlane32 is given from now on: red first in memory (a GPU's R8G8B8A8 image, the PS2
	// probe's) instead of our 0xAARRGGBB words
	static void SetPlaneRedFirst (boolean bRedFirst);
	static void FlipPlane32 (unsigned nSlot, const void *pFrame, unsigned nBytes);
	static void RestorePlane (void);
	// The Pi 5: HDMI audio's CTS for HDMI's own pixel clock (Circle's comes from another): call once the
	// sound runs
	static void FixAudioClock (void);
	// The page shown by CRMFrameBuffer written back now, after drawing into it without a flip (File Commander's cells, a
	// panic screen), on the Pi 5; nothing on the Pi 3 and 4, whose framebuffer memory is uncached
	static void ShowAsDrawn (void);
	// The HDMI display's name from its EDID (its monitor-name descriptor; the Pi 5's over DDC: a few ms); FALSE: none
	static boolean GetDisplayName (CString *pName);
	// A development card (the link's commands that write the display's registers): rmdev=1 in cmdline.txt, or devlink.txt
	// in the card's root
	static boolean IsDevelopment (void);

	// After the settings are loaded: this boot's NTSC 4.43 or PAL60 written into the VEC (composite only)
	static void ApplyAtBoot (void);

	// composite's picture moved on the TV by its timing (one frame, one line longer or shorter), the whole signal,
	// nothing drawn again: CRT H OFFSET, 2 samples a step (right +), and CRT V OFFSET, a TV line (down +), the card's cvbs_x
	// and cvbs_y
	static boolean HasCRTOffset (void);				// composite, on a board whose pixel valve is known
	static void CentreAtBoot (void);				// the card's, once its settings are read
	static int GetCRTOffset (boolean bVertical);
	static void StepCRTOffset (boolean bVertical, int nDelta);	// moved by Poll, and saved a second after the last step
	// Every app's V and I, in two
	// steps. Choosing: V (a pad's Select alone) proposes the next mode of this boot's output, nothing
	// changed yet ("PAL60 240p? Enter to switch", "HDMI 720p50? Enter to switch"); V, Right, PgDn the
	// next, Left, PgUp the one before, I the other scan (composite only); any other key, or 10 s, lets
	// it be. Enter switches; then the CVBS launcher's safety: Enter within 10 s keeps it, any other key
	// or nothing goes back, so a display that can't show it never leaves the user blind. A change within
	// composite's 60 Hz family shows at once; one that needs a reboot (PAL, the scan, HDMI's rate) is
	// saved with the old one beside it (`video_trial` in the settings), and the next boot asks.
	//   Key: give it each key; TRUE when it took the key (every key while it asks). bAllowStart: V and I
	//        may start a change here (not while the user types text)
	//   Poll: every frame; the 10 s
	//   *pbReboot: reboot now (CRMClock::LeaveTime first, as for any restart)
	//   GetPrompt: what to show while it asks ("PAL60: Enter to keep it (7 s)"), FALSE when it doesn't
	static boolean Key (unsigned nKey, boolean bAllowStart, boolean *pbReboot);
	static void Poll (boolean *pbReboot);
	static boolean GetPrompt (CString *pPrompt);
	// The question after a switch as a dialog's parts (RaspMetal: MetalNext's dialog): the mode
	// shown ("HDMI 1080p50", "NTSC 240p"), the one that comes back, the seconds left of nTotal; FALSE when not asking
	static boolean GetTrial (CString *pMode, CString *pOld, unsigned *pnSeconds, unsigned *pnTotal);
	// A row of composite's standards chosen in place (then Choose): the standard nDelta steps
	// from this one in V's order; its name with its lines ("NTSC 4.43 240p", "PAL 576i"); whether Choose shows it at once
	// (within the 60 Hz family, the same scan) rather than by a reboot
	static TRMVideoStandard StepStandard (TRMVideoStandard Standard, int nDelta);
	static void DescribeStandard (TRMVideoStandard Standard, boolean bInterlaced, CString *pOut);
	static boolean SwitchesAtOnce (TRMVideoStandard Standard, boolean bInterlaced);
	// An app's own menu chose a mode (ESPectrum's Video row): as Enter on the chooser's proposal, then the
	// same question (Poll, GetPrompt, Key). Choose on composite, ChooseHDMI on HDMI. In an app (not the
	// launcher in the root) a composite standard is the app's own,
	// saved in its APPS/<slot>/video.txt as its HDMI mode is (ChooseAppHDMI); the launcher's is
	// the card's, every app's until it chooses
	static void Choose (TRMVideoStandard Standard, boolean bInterlaced, boolean *pbReboot);
	static void ChooseHDMI (unsigned nHz, boolean *pbReboot, unsigned nLines = 720);	// nLines: the 480, 576 too
	// An app's own HDMI mode: 720 or 1080 lines at 50 or 60 Hz, saved in the app's folder
	// (APPS/<slot>/video.txt), which components/rmapps puts into app.txt each time it boots the app, so
	// the launcher and the other apps keep the card's 720p. Then a reboot back into the app (the caller
	// does it, as for any of these) and the same question; going back restores the app's old choice
	static void ChooseAppHDMI (unsigned nLines, unsigned nHz, boolean *pbReboot);
	static TRMVideoStandard GetShownStandard (void);	// composite: the standard showing now
	static boolean IsShownInterlaced (void);		// composite: this boot's scan (the app's own or the card's)
	// Composite only: the colour burst and the chroma off (TRUE) or on, at once, as Linux's monochrome TV
	// mode and the ESP32's greys (the VEC's BURDIS and CHRDIS). The TV's colour killer then drops its
	// chroma filter: a little sharper at 72 columns on a CRT. Until the next boot; a live
	// change of standard keeps it
	static void SetMonochrome (boolean bMono);
	// What this boot shows: "HDMI 720p50", "composite NTSC 4.43 240p"
	static void Describe (CString *pOut);

	static void Register (CRMLink *pLink);

private:
	static void TakeBoot (void);
	static void StartTrial (void);			// the 10 s from now
	static void Switch (TRMVideoStandard Next, boolean bInterlaced, boolean *pbReboot);
	static void SwitchHDMI (unsigned nLines, unsigned nHz, boolean *pbReboot);	// the card's mode
	static void Revert (boolean *pbReboot);
	static boolean ApplyColour (TRMVideoStandard Standard);	// 60 Hz family, on composite
	static boolean WriteBootFile (TRMVideoOutput Output, TRMVideoStandard Standard, boolean bInterlaced,
				      unsigned nHDMIHz, unsigned nHDMILines, CString *pError);
	static boolean AppFile (CString *pPath);	// this app's video.txt (standalone: app.txt; FALSE in the root: the card's)
	static boolean ReadAppModes (TRMVideoAppModes *pModes);	// FALSE: no file
	static boolean WriteAppModes (const TRMVideoAppModes &rModes);	// neither part: the file removed
	// The composite standard and scan saved for this app's boots: its own (an app), else the card's
	static void SavedStandard (TRMVideoStandard *pStandard, boolean *pbInterlaced);
	static boolean SaveStandard (TRMVideoStandard Standard, boolean bInterlaced, CString *pError);

	static boolean CmdVideo (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdVec (int argc, char **argv, CString *pReply, void *pParam);
	static boolean MoveCRT (void);
	static void PollCRT (void);
	static boolean CmdPV (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdEDID (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdHVS (int argc, char **argv, CString *pReply, void *pParam);	// the Pi 4 and 5 families
	static boolean CmdVSync (int argc, char **argv, CString *pReply, void *pParam);	// the firmware's wait timed
	static boolean CmdHVSDL (int argc, char **argv, CString *pReply, void *pParam);	// the Pi 5's display list
	static boolean CmdScaler (int argc, char **argv, CString *pReply, void *pParam);	// HW 2X's filter (the Pi 5)
	static boolean CmdHVSMem (int argc, char **argv, CString *pReply, void *pParam);	// the Pi 3 and 4's list memory
	static boolean CmdPresent (int argc, char **argv, CString *pReply, void *pParam);	// Present565's numbers
	static boolean CmdDisplay (int argc, char **argv, CString *pReply, void *pParam);	// the Pi 5's timing
	static boolean CmdDDC (int argc, char **argv, CString *pReply, void *pParam);	// the Pi 5's EDID over DDC
	static boolean SetMode5 (unsigned nLines, unsigned nHz, CString *pNote);	// the Pi 5: a CEA mode, live
	static boolean SwitchFrom50 (void);		// TRUE when it wrote a 60 Hz mode (a reboot due)
	static void StepHDMI (int nDelta);		// the pending HDMI mode nDelta steps on among those V offers

	static boolean s_bBootTaken;
	static TRMVideoOutput s_BootOutput;	// this boot's: HDMI or composite
	static boolean s_bBootEDID;
	static int s_nBootHDMIPort;		// GetHDMIPort's: 0, 1 or -1
	static TRMVideoStandard s_BootTiming;	// the standard whose timing this boot has (PAL or NTSC)
	static unsigned s_nBootHz;		// HDMI's rate this boot (its setting at boot, or the app's own)
	static unsigned s_nBootLines;		// HDMI's lines this boot: 720 or 1080, 480 or 576
	static boolean s_bBootApp;		// this boot's HDMI mode is the app's own
	static TRMVideoStandard s_BootStandard;	// this boot's composite standard (the app's own or the card's)
	static TRMVideoStandard s_Shown;	// the standard shown now
	static boolean s_bBootInterlaced;
	static boolean s_bMono;			// SetMonochrome's, this boot
	static boolean s_bTrial;			// asking: Enter keeps it
	static u64 s_nTrialUntil;			// CTimer's ticks
	static TRMVideoStandard s_TrialOldStandard;	// what goes back
	static boolean s_bTrialOldInterlaced;
	static unsigned s_nTrialOldHz;			// HDMI: the rate that goes back; 0 for composite
	static unsigned s_nTrialOldLines;		// HDMI: the card's lines that go back
	static boolean s_bTrialApp;			// the app's own HDMI mode is being asked about
	static unsigned s_nTrialAppLines, s_nTrialAppHz;	// what goes back (0 lines: no file of its own)
	static boolean s_bTrialSaved;			// the settings hold the new one (it needed a reboot)
	static boolean s_bChoosing;			// proposing a standard: Enter switches to it
	static boolean s_bNo50Checked;			// this boot's display checked for 50 Hz
	static boolean s_bPretendNo50;			// the link's `edid pretend`: the display taken as having no 50 Hz
	static u64 s_nChooseUntil;
	static TRMVideoStandard s_Pending;
	static boolean s_bPendingInterlaced;
	static unsigned s_nPendingHz;			// HDMI's proposal
	static unsigned s_nPendingLines;
	static unsigned s_nChooserModes;		// SetChooserModes'
	static int s_nHVSCount;			// WaitForVerticalSync's HVS frame count: 0-2, -1 the firmware's, -2 not looked for
	static boolean FindHVSCount (void);
	static boolean s_bAutoTVOut;		// auto: video.txt gets the Pi 4 family's enable_tvout=1 (this boot's composite)
};

#endif
