// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// emu_platform for the Pi: the kernel that runs a machine. One loop, locked to the vertical
// sync as the test pattern: the picker, the game, or the menu over the paused game; the machine's frames
// paced for its 50 or 60 Hz; its sound through HDMI, each frame's samples stretched to the time it is
// shown, with a servo on the queue's fill (as the ESP32 version's sound.c stretches them to the field).
//
// Files (circle-stdlib's stdio on the card that rmfiles mounts): the games in <dir>/, battery RAM in
// <dir>/<game>.sav, states in <dir>/<game>.st1 ... .stZ, as on the ESP32 cards; the menu's settings in
// <dir>/settings.txt.
#include <sys/stat.h>
#include <circle/actled.h>
#include <circle/bcmwatchdog.h>
#include <circle/bcmframebuffer.h>
#include <circle/cputhrottle.h>
#include <circle/devicenameservice.h>
#include <circle/exceptionhandler.h>
#include <circle/input/console.h>
#include <circle/interrupt.h>
#include <circle/koptions.h>
#include <circle/logger.h>
#include <circle/bcmpropertytags.h>
#include <circle/machineinfo.h>
#include <circle/memory.h>
#include <circle/net/netdevlayer.h>
#include <circle/version.h>
#include <circle/net/netsubsystem.h>
#include <circle/sched/scheduler.h>
#include <circle/serial.h>
#include <circle/startup.h>
#include <circle/string.h>
#include <circle/timer.h>
#include <circle/usb/usbhcidevice.h>
#include <circle_glue.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

#include "emu_platform.h"
#include "emu_outer.h"
#include "emu_screens.h"
#include "emu_ui.h"
#ifdef EMU_RMNET
#include "rmnet.h"			// RaspMetal: Ethernet or Wi-Fi, as the launcher
#include "rmnetui_pi.h"			// RaspMetal: NETWORK's Pi side, the launcher's
#endif
#include "rmapps.h"
#include "rmfiles.h"
#include "rmfatfs.h"				// ABOUT's technical page: the card's space (f_getfree)
#include "rminput.h"
#include "rminputui_pi.h"
#include "rmlink.h"
#include "rmsettings.h"
#include "rmclock.h"
#include "rmfan.h"			// RaspMetal: the Pi 5's fan (rmboot)
#include "rmui.h"
#include "rmvideo.h"
#include "rmsound.h"
#include <math.h>
#include "fonts/fixed5x7.h"
#include "fonts/terminusbold16x8.h"
#include "fonts/terminusbold20x10.h"
#include "fonts/terminusbold32x16.h"
#include "fonts/vga8x8.h"

#ifndef RM_BUILD
#define RM_BUILD "unknown"
#endif

static const char From[] = "emu";

#define SCREEN_W	1280
#define SCREEN_H	720
#define AUDIO_HZ	RMSOUND_HZ
#define SAVE_EVERY_US	60000000ULL	// battery RAM to the card at most once a minute while playing

static const TRMFont *s_pFont = &terminusbold20x10;	// HDMI's; composite's chosen at boot

/* ---------------------------------------------------------------- what the machine's glue calls */

volatile uint32_t cvbsfb_debug_tag = 0;		// compat/cvbs_fb.h declares it extern "C"

static const emu_machine_t *s_pMachine;
static CRMInput *s_pInput;		// RaspMetal: for the machine's own keyboard and mouse
static uint8_t *s_pFrame;		// the framebuffer the machine draws into (+ overdraw, + guard)
static uint32_t s_Lut[256];
static int s_nPalette;

// RaspMetal: the rows a machine draws
static int ScreenRows (const emu_machine_t *pMachine)
{
	const int n = pMachine->screen_height;
	return n <= 0 ? EMU_SCREEN_H : n > EMU_SCREEN_H_MAX ? EMU_SCREEN_H_MAX : n;
}

static uint32_t Colour (uint8_t b)
{
	if (s_pMachine->color_rgb != 0)
	{
		return 0xFF000000U | s_pMachine->color_rgb (b, s_nPalette);
	}
	// from cvbs_fb's Y, U, V: U = 0.493 (B - Y), V = 0.877 (R - Y)
	const cvbsfb_yuv_t c = s_pMachine->color (b, s_nPalette);
	float r = c.y + c.v / 0.877f, bl = c.y + c.u / 0.493f;
	float g = (c.y - 0.299f * r - 0.114f * bl) / 0.587f;
	int ri = (int) (r * 255 + 0.5f), gi = (int) (g * 255 + 0.5f), bi = (int) (bl * 255 + 0.5f);
	ri = ri < 0 ? 0 : ri > 255 ? 255 : ri;
	gi = gi < 0 ? 0 : gi > 255 ? 255 : gi;
	bi = bi < 0 ? 0 : bi > 255 ? 255 : bi;

	return 0xFF000000U | ri << 16 | gi << 8 | bi;
}

extern "C" const emu_machine_t *emu_machine (void)
{
	return s_pMachine;
}

extern "C" uint8_t *emu_framebuffer (void)
{
	return s_pFrame + s_pMachine->overdraw;
}

extern "C" esp_err_t video_update_colors (const uint8_t *bytes, int n)
{
	for (int i = 0; i < n; i++)
	{
		s_Lut[bytes[i]] = Colour (bytes[i]);
	}

	return ESP_OK;
}

// RaspMetal: the whole keyboard as HID usages, and the mice, for a machine that takes them (the ZX
// Spectrum Next's keyboard and Kempston mouse); see emu_platform.h
// RaspMetal: the keys held as the game resumed, kept from the machine until each is let go
static uint8_t s_KeyMask[32];

extern "C" void emu_key_usages (uint8_t held[32], uint8_t pressed[32])
{
	s_pInput->GetKeyUsages (held, pressed);
	for (unsigned i = 0; i < 32; i++)
	{
		const uint8_t m = s_KeyMask[i];
		s_KeyMask[i] = m & held[i];		// let go: the key is the machine's again
		held[i] &= (uint8_t) ~m;
		pressed[i] &= (uint8_t) ~m;
	}
}

// The game resumes (from the picker or the menu): the presses made meanwhile dropped, the keys held kept from the
// machine until let go (Enter that chose CONTINUE, Esc that closed the menu: no BREAK in a running program)
static void KeysIntoGame (void)
{
	uint8_t pressed[32];
	s_pInput->GetKeyUsages (s_KeyMask, pressed);
}

extern "C" bool emu_mouse (int *dx, int *dy, int *wheel, unsigned *buttons)
{
	return s_pInput->GetMouse (dx, dy, wheel, buttons);
}

// RaspMetal: a pad with its analog controls (see emu_platform.h). The left stick and the buttons as GetPad
// gives them (what is held in a pad's first seconds masked), the rest as the TEST shows it
extern "C" bool emu_pad_analog (int player, emu_analog_t *pad)
{
	static const struct { u32 nFrom; uint32_t nTo; } Map[] =
	{
		{GamePadButtonA, EMU_ANALOG_A}, {GamePadButtonB, EMU_ANALOG_B}, {GamePadButtonX, EMU_ANALOG_X},
		{GamePadButtonY, EMU_ANALOG_Y}, {GamePadButtonLB, EMU_ANALOG_LB}, {GamePadButtonRB, EMU_ANALOG_RB},
		{GamePadButtonSelect, EMU_ANALOG_SELECT}, {GamePadButtonStart, EMU_ANALOG_START},
		{GamePadButtonL3, EMU_ANALOG_L3}, {GamePadButtonR3, EMU_ANALOG_R3}, {GamePadButtonUp, EMU_ANALOG_UP},
		{GamePadButtonDown, EMU_ANALOG_DOWN}, {GamePadButtonLeft, EMU_ANALOG_LEFT},
		{GamePadButtonRight, EMU_ANALOG_RIGHT},
	};
	unsigned nButtons;
	int x, y;
	TRMPadState State;
	if (!s_pInput->GetPad (player, &nButtons, &x, &y) || !s_pInput->GetPadInfo (player, 0, &State))
	{
		return false;
	}
	pad->lx = (int8_t) x;
	pad->ly = (int8_t) y;
	pad->rx = (int8_t) State.nRX;
	pad->ry = (int8_t) State.nRY;
	pad->lt = (uint8_t) State.nLT;
	pad->rt = (uint8_t) State.nRT;
	pad->buttons = 0;
	for (const auto &M : Map) if (nButtons & M.nFrom) pad->buttons |= M.nTo;
	return true;
}

extern "C" bool emu_pad_rumble (int player, unsigned ms)
{
	return s_pInput->Rumble (player, ms);
}

extern "C" bool emu_pad_rumble_weak (int player, unsigned ms)
{
	return s_pInput->Rumble (player, ms, TRUE);
}

// RaspMetal (zepto8): this boot's display rate (see emu_platform.h)
extern "C" int emu_display_hz (void)
{
	return CRMVideo::GetDisplayHz () == 50 ? 50 : 60;
}

// RaspMetal: whether the frame being run is shown (see emu_platform.h; RunFrame sets it)
static boolean s_bFrameShown = TRUE;

static unsigned s_nDrawUsLately = 4000;		// up at once, down slowly (RunFrame)

extern "C" unsigned emu_draw_us (void)
{
	return s_nDrawUsLately;
}

extern "C" bool emu_frame_shown (void)
{
	return s_bFrameShown;
}

// RaspMetal: Circle keeps local time (rmclock sets it and the zone's offset)
extern "C" bool emu_local_time (struct tm *now)
{
	unsigned nSeconds, nMicroSeconds;
	if (!CRMClock::HasTime () || !CTimer::Get ()->GetLocalTime (&nSeconds, &nMicroSeconds))
	{
		return false;
	}
	const time_t t = (time_t) nSeconds;
	return gmtime_r (&t, now) != 0;
}

extern "C" uint32_t emu_crc32 (uint32_t crc, const uint8_t *buf, size_t len)
{
	static uint32_t s_Table[256];
	if (s_Table[1] == 0)
	{
		for (uint32_t i = 0; i < 256; i++)
		{
			uint32_t c = i;
			for (int k = 0; k < 8; k++)
			{
				c = c & 1 ? 0xEDB88320U ^ (c >> 1) : c >> 1;
			}
			s_Table[i] = c;
		}
	}
	crc = ~crc;
	while (len--)
	{
		crc = s_Table[(crc ^ *buf++) & 0xFF] ^ (crc >> 8);
	}

	return ~crc;
}

/* ---------------------------------------------------------------- the kernel */

enum TState { StatePicker, StateGame, StateMenu };

// RaspMetal: the tasks' least time a frame, when the frame overran its refresh
#define MIN_TASKS_US	1500
#define TIGHT_GIVE_EVERY	60	// RaspMetal: tight frames in a row before the link's chance

// RaspMetal: the VIDEO row's modes on HDMI (an app's own, ChooseAppHDMI), as the WORK games'
static const struct { const char *pName; unsigned nLines, nHz; } s_HDMIModes[] =
	{{"HDMI 720p60", 720, 60}, {"HDMI 720p50", 720, 50}, {"HDMI 1080p60", 1080, 60}, {"HDMI 1080p50", 1080, 50},
	 {"HDMI 480p60", 480, 60}, {"HDMI 576p50", 576, 50}};	// 4:3, drawn as composite
#define HDMI_MODES	6

// The VIDEO row's HDMI mode nDelta steps on from i, among those rmvideo offers
static unsigned NextHDMIMode (unsigned i, int nDelta)
{
	for (unsigned n = 0; n < HDMI_MODES; n++)
	{
		i = (i + (nDelta < 0 ? HDMI_MODES - 1 : 1)) % HDMI_MODES;
		if (CRMVideo::IsHDMIModeOffered (s_HDMIModes[i].nLines, s_HDMIModes[i].nHz))
		{
			break;
		}
	}
	return i;
}

// RaspMetal: the scale drawn, for `emu` (TEmuScale's order)
static const char *const s_GameScaleLabel[] = {"4:3", "NATIVE", "SHARP", "INTEGER", "AREA", "HW 2X", "2X", "FIT", "4:3", "4:3", "4:3"};	// AREA: once FILTERED
// RaspMetal: ASPECT RATIO's values, and settings.txt's names for them (TEmuAspect's order)
static const char *const s_AspectLabel[] = {"TV", "4:3", "SQUARE"};
static const char *const s_AspectSetting[] = {"tv", "4:3", "square"};
// RaspMetal: HW 2X on the Pi 5 too, the frame scaled by our own HVS lists
// RaspMetal: INTEGER, HW 2X, FILTERED, independent of VIDEO CROP (F7); the old CROP 240P is
// INTEGER with CROP 240P
// (every machine's with a choice, but a small picture's)
static const TEmuScale s_TallScales[] = {EmuScaleInteger, EmuScaleHW2, EmuScaleFiltered};
#define TALL_SCALES	3
// RaspMetal: VIDEO CROP (F6), a tall machine's rows shown on HDMI 720p and 1080p: all, or the middle ones
static const int s_CropRows[] = {0, 270, 256, 240, 216};
static const char *const s_CropLabel[] = {"NONE", "270P", "256P", "240P", "216P"};
static const char *const s_CropSetting[] = {"none", "270", "256", "240", "216"};
#define CROPS		5
static int CropIndex (int nRows)	// a machine's crop_rows: its s_CropRows index, NONE when not there
{
	for (int i = 1; i < CROPS; i++)
	{
		if (s_CropRows[i] == nRows)
		{
			return i;
		}
	}
	return 0;
}
#define TALL_DEFAULT	EmuScaleFiltered	// AREA (by the HVS on the three families); once HW 2X
					//
// RaspMetal (zepto8): a small picture's on HDMI; composite's 2X and FIT are the PIXELS row's
static const TEmuScale s_SmallScales[] = {EmuScaleInteger, EmuScaleFiltered};
#define SMALL_SCALES	2
// RaspMetal: settings.txt's names for them (TEmuScale's order)
static const char *const s_ScaleSetting[] = {"4:3", "native", "sharp", "integer", "filtered", "hw2", "2x", "fit",
					      "4:3", "4:3", "4:3"};
// RaspMetal: TIMING, every machine's: MACHINE, its own 50 or 60 Hz (five frames in six
// refreshes, or six in five, where the display differs: the right pitch and speed), or VIDEO, a frame a refresh
static const char *const s_TimingLabel[] = {"VIDEO", "MACHINE"};

// RaspMetal: SETTINGS' RESTART, Enter then Enter again within this
#define RESTART_ASK_US		5000000
#define RESTART_QUESTION	"Enter again: restart. Other key: no"
#define EXIT_QUESTION		"Enter again: exit. Other key: no"

// RaspMetal: OUTPUT's values
static const char *OutputLabel (TRMVideoOutput Output)
{
	return Output == RMVideoComposite ? "COMPOSITE" : Output == RMVideoHDMI ? "HDMI" : "AUTO";
}

enum TMenuItem { MenuContinue, MenuSave, MenuLoad, MenuPicture, MenuPixels, MenuTiming, MenuVideo, MenuButtons,
		 MenuPalette, MenuSetting, MenuGames, MenuReset, MenuExit, MenuNmi, MenuDrive, MenuOutput, MenuControls, MenuOsd,
		 MenuCrop, MenuAspect,
		 MenuSetting2, MenuSetting3, MenuSetting4,	// RaspMetal: the machine's rows after the first
		 MenuDisc,					// METALSTATION
		 MenuCount };
// The rows' order: every machine's; RaspMetal (114): a machine with its own screens (MetalNext's) has NMI,
// RESET, DRIVE, then GAMES as EXIT TO MENU
static const int s_MenuOrder[] = {MenuContinue, MenuSave, MenuLoad, MenuDisc, MenuCrop, MenuPicture, MenuAspect, MenuPixels, MenuTiming, MenuOutput,
				  MenuVideo, MenuOsd, MenuButtons, MenuPalette, MenuSetting, MenuSetting2, MenuSetting3,
				  MenuSetting4, MenuGames, MenuReset, MenuExit};
static const int s_UIMenuOrder[] = {MenuContinue, MenuSave, MenuLoad, MenuDisc, MenuCrop, MenuPicture, MenuAspect, MenuPixels, MenuTiming, MenuVideo,
				    MenuOsd, MenuButtons, MenuPalette, MenuSetting, MenuSetting2, MenuSetting3, MenuSetting4, MenuNmi,
				    MenuReset, MenuDrive, MenuControls, MenuGames, MenuExit};		// RaspMetal: CONTROLS above EXIT TO MENU

// RaspMetal: a menu row's machine row (MenuSetting the first), or -1
static int MenuMachineRow (int item)
{
	return item == MenuSetting ? 0 : item >= MenuSetting2 && item <= MenuSetting4 ? item - MenuSetting2 + 1 : -1;
}

// What a link command asks of the main loop. FatFs yields to the other tasks whenever it lets go of its
// lock (CMutex::Release), so a command that touched the machine from the link's task let the main loop
// run frames in the middle of it: a `load` ran a frame on the unloaded machine. The commands
// now hand the work to the main loop, which does it between frames, and wait for it.
enum TRequest { RequestNone, RequestLoad, RequestLoadPath, RequestStateSave, RequestStateLoad, RequestMenu };

struct TGameFile
{
	std::string	Dir;		// its folder on the card (the machine's; RaspMetal: anywhere)
	std::string	Name;		// without the extension
	std::string	Ext;
	unsigned	nBytes;
	bool		bSave;
	unsigned	nStates;
	std::string	Tag, Info;	// RaspMetal: the release (the machine's), or empty
	bool		bTagMarked;
};

// RaspMetal: development (rmdev=1): a stuck board restarts into the launcher, as the PS2 probe's. The timer's
// interrupt feeds the hardware's watchdog (15 s at most) while the loop gave a sign of life in the last minute (a game's load,
// a file's copy) and, once the link's `guard <s>` asked for it, while the PC has said `guard` again in time (a test left alone:
// a game that runs on with the link dead)
#define WATCHDOG_QUIET_US	60000000u
static CBcmWatchdog *s_pWatchdog;
static volatile u64 s_nHeartbeat, s_nGuardUs, s_nGuardAt;
static volatile int s_nHang;
static void WatchdogTick (void)			// 100 times a second
{
	static unsigned s_nTicks;
	const u64 nNow = CTimer::GetClockTicks64 ();
	if (   ++s_nTicks % 100 == 0 && s_pWatchdog != 0 && nNow - s_nHeartbeat < WATCHDOG_QUIET_US
	    && (s_nGuardUs == 0 || nNow - s_nGuardAt < s_nGuardUs))
	{
		s_pWatchdog->Start (CBcmWatchdog::MaxTimeoutSeconds);
	}
}

class CEmuKernel
{
public:
	CEmuKernel (const emu_machine_t *pMachine);

	boolean Initialize (void);
	int Run (void);			// 0: halt, 1: reboot
	void Progress (const emu_progress_t *pProgress);	// RaspMetal: emu_progress
	void Toast (const char *pTitle, const char *pValue);	// RaspMetal: emu_toast
	bool ProgressCancel (void);				// RaspMetal: emu_progress_cancel
	int WrongHDMIPort (void);				// RaspMetal: the display on HDMI1
	int RestartHere (void);
	void CancelRestart (void);				// RaspMetal: SETTINGS' RESTART not confirmed
	std::string OutputNote (bool bCapital);			// RaspMetal: OUTPUT's note (SETTINGS, the menu)
	void SetOsd (boolean bOn);				// RaspMetal: the OSD on or off (off: the borders drawn again)
	void OsdSecond (boolean bStart);			// its figures, once a second (bStart: a new window, "--")
	void DrawOsd (unsigned nBuffer);			// over the game in this page, before it is shown
	void DrawToast (unsigned nBuffer);			// RaspMetal: F6's, F7's toast, over the game too
	void StepOutput (int nDelta);
	void DoOutput (void);					// Enter on OUTPUT: the choice applied, a restart if due
	std::string OutputAsk (void);				// RaspMetal: OUTPUT's question, or ""
	boolean PixelsDiffer (void) const;			// RaspMetal: composite's NATIVE and SHARP draw different pictures
	boolean CropShown (void) const;				// RaspMetal: VIDEO CROP and F6, F7 (a tall machine on HDMI)
	void StepCrop (int nDelta);				// RaspMetal: VIDEO CROP's next value (F6, the rows)
	void StepScale (int nDelta);				// VIDEO SCALING's (F7, the rows)
	boolean AspectShown (void) const;			// RaspMetal: ASPECT RATIO's row, the picture placed by EmuPlace
	void StepAspect (int nDelta);
	void FullFrame (void);					// RaspMetal: the frame at the display's size again (screens)
	// RaspMetal: VIDEO's mode chosen in its row on both outputs, its question under it, Enter
	// switches; the rows back to what is set when the selection leaves them (ResetChoices)
	void ResetChoices (void);
	boolean VideoChosen (void);				// the row shows another mode than this boot's
	std::string VideoNow (void);				// this boot's mode: "HDMI 720p50", "PAL 288p"
	std::string VideoValue (void);				// the row's
	std::string VideoAsk (void);				// its question, or ""
	void StepVideo (int nDelta);
	void DoVideo (void);					// Enter on VIDEO: the mode chosen switched to
	boolean BootKeys (void);				// RaspMetal: TRUE, restart for another output
	// RaspMetal (FILES): what a machine's full-screen tool calls (TEmuUIHost)
	void ToolPump (void);			// the CPU's clock; the Pi 5's copy
	void ToolExit (void);
	void ToolReboot (void);

private:
	void RunTool (void);				// RaspMetal: emu_ui's run, the loop waiting
	void StartLink (void);
#ifdef EMU_RMNET
	void NetPass (void);			// RaspMetal: NETWORK's work in each pass
	unsigned DefaultGain (boolean bTV) const;	// the machine's gain for an output
	void ApplySound (void);			// the sound started or switched, its output's gain and the channels to rmsound
	boolean SoundOnJack (void) const;	// the sound's output: the jack (composite, chosen, or HDMI without sound), else HDMI
	void CancelExit (void);			// SETTINGS' EXIT not confirmed
	void FillInfo (boolean bSlow);		// ABOUT's technical page's rows (bSlow: the card's space, the display's name too)
	void InfoPass (void);			// its refresh while shown
	void TakeNetHost (void);
#endif
	void LoadSettings (void);
	void SaveSettings (void);
	void Scan (void);
	boolean Load (unsigned nGame);
	void Unload (void);
	void SaveBattery (boolean bForce);
	const char *BatteryExt (void) const	{ return m_pMachine->battery_ext != 0 ? m_pMachine->battery_ext () : ".sav"; }
	char StateChar (int nSlot) const	{ return nSlot <= 9 ? '0' + nSlot : 'A' + nSlot - 10; }
	std::string Path (const TGameFile &rGame, const char *pSuffix) const;	// beside the game
	std::string OwnFile (const char *pName) const;	// RaspMetal
	const char *StateExt (void) const;
	int StartPath (const std::string &rPath);	// RaspMetal: a game anywhere on the card, started; -1: not
	void BuildEntries (void);
	TEmuUIFrame UIFrame (unsigned nBuffer);		// RaspMetal: what the machine's screens draw into
	void BuildSettings (void);			// RaspMetal: the settings a machine's screens show
	void ChangeSetting (int nRow, int nDelta);
	void BuildMenu (void);
	void MenuChange (int nDelta);
	boolean MenuDo (void);		// TRUE: leave the kernel (exit to the launcher)
	void HandleKey (unsigned nKey);
	boolean VideoKey (unsigned nKey);	// rmvideo's chooser: TRUE if it took the key
	TEmuScale GameScale (void) const;
	TEmuGame Game (void) const;		// RaspMetal: the frame to draw, its width and kind
	unsigned HDMICurrent (void) const;	// RaspMetal: this boot's HDMI mode in s_HDMIModes
	const char *ScaleLabel (TEmuScale Scale) const;	// RaspMetal: X4 at 1080p
	TEmuScale ScaleSetting (const char *pName) const;	// RaspMetal: settings.txt's picture=
	TEmuScale NextScale (int nDelta) const;		// RaspMetal: the PICTURE row's next value
	void CollectPads (uint8_t Pads[EMU_PADS]);
	void CollectPads6 (uint16_t Pads[EMU_PADS]);	// RaspMetal
	void RunFrame (void);
	void PushSound (unsigned nOutFrames);
	void Redraw (void);
	void WaitFrame (void);
	void ResizePicture (const TEmuGame &G, unsigned nBack);	// RaspMetal: the HVS's picture at this frame's size
	int m_nGameHeight = 0, m_nPictureW = 0, m_nPictureH = 0;	// its size as the HVS shows it
	int m_nDisc = -1;					// METALSTATION: the DISC row's choice, -1 the one in
	std::string DiscAsk (void)				// the row's question while another is chosen
	{
		int nNow = 0;
		return m_pMachine->discs != 0 && m_pMachine->discs (&nNow) > 1 && m_nDisc >= 0 && m_nDisc != nNow
		       ? (m_pMachine->disc_label != 0 ? std::string ("ENTER to insert ") + m_pMachine->disc_label (m_nDisc)
					      : "ENTER: insert disc " + std::to_string (m_nDisc + 1)) : std::string ();
	}
	int m_nPictureOf[2] = {0, 0};				// the Pi 5's: each list's size (w << 16 | h)
	void UpdateFrameBuffer (void);		// RaspMetal: HW 2X's own frame size
	void SetFrameBuffer (unsigned nWidth, unsigned nHeight);
	// RaspMetal: a drawn frame shown: the virtual offset (it takes effect at the refresh); on the Pi 5, whose
	// firmware neither flips nor shows 32 bits, the frame in memory copied into its plane after the next wait (Present)
	void ShowFrame (unsigned nFrame);
	void Present (void);
	void Exit (void);
	boolean Request (TRequest Request, int nArg);	// from the link's task: wait for the main loop
	void DoRequest (void);				// in the main loop, between frames

	static boolean CmdGames (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdLoad (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdEmu (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdGuard (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdHang (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdState (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdMenu (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdTone (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdGain (int argc, char **argv, CString *pReply, void *pParam);

private:
	CActLED			m_ActLED;
	CKernelOptions		m_Options;
	CDeviceNameService	m_DeviceNameService;
	CSerialDevice		m_Serial;
	CExceptionHandler	m_ExceptionHandler;
	CInterruptSystem	m_Interrupt;
	CTimer			m_Timer;
	CBcmWatchdog		m_Watchdog;	// RaspMetal: development (WatchdogTick)
	CLogger			m_Logger;
	CScheduler		m_Scheduler;
	CUSBHCIDevice		m_USBHCI;
#ifdef EMU_RMNET
	CRMNet			m_Net;		// RaspMetal: the cable or Wi-Fi by the board and the card's `net`
	TRMNetModel		m_NetModel;	// RaspMetal: NETWORK's model (before its host, which fills it)
	CRMNetHost		m_NetHost;
#else
	CNetSubSystem		m_Net;
#endif
	CRMFiles		m_Files;
	CRMApps			m_Apps;
	CRMInput		m_Input;
	CConsole		m_Console;
	CCPUThrottle		m_CPU;		// fast=true in the app's cmdline.txt: 1.4 GHz on the 3B+
	CRMSound		m_Sound;		// HDMI's, or the jack's (PWM) on composite
	CBcmFrameBuffer		*m_pFrameBuffer;
	TRMSurface		m_Frame[2];		// the two halves of the virtual framebuffer: the game
	TRMSurface		m_Full[2];		// the picker's and menu's: the halves, or composite's logical surface
	TRMSurface		m_Surface[2];		// their safe areas
	uint32_t		*m_pLogical;		// composite: 480 x 240 (288; twice interlaced), presented
	int			m_nRowsEach;		// composite: frame rows a logical row (2, 1 interlaced)
	boolean			m_bSharp;		// composite's PIXELS: SHARP (2 samples), else NATIVE (2.5);
							// RaspMetal: a small picture's FIT, else 2X
	int			m_nMarginX, m_nMarginY;
	unsigned		m_nScreenH;
	boolean			m_bComposite;		// this boot's output: the VEC, the jack's sound
	boolean			m_bTV;			// the TV's frame, 720 x 480 or 576 (composite, HDMI 480p, 576p)
	boolean			m_bDisplay50;		// composite PAL or HDMI 50 Hz: every game a frame a field
	unsigned		m_nShown;
#if RASPPI >= 5
	uint32_t		*m_pRAM[2];		// the two frames, in memory
	uint16_t		*m_pPlane;		// the firmware's plane: the display's mode, RGB565
	unsigned		m_nPlanePitch, m_nPlaneW, m_nPlaneH;	// in pixels
	boolean			m_bPresentDue;		// a frame shown since the last copy
	boolean			m_bPlane32;		// the frames shown by our own HVS lists, flipped, no copy
	uint32_t		*m_pRAMBlock[2];	// the frames' blocks (the frames 256-byte aligned in them)
	unsigned		m_nRAMWords;		// their size: kept for a smaller frame (HW 2X's), as Circle's heap
						// never reuses a freed block over 512 KB
	unsigned		m_nToolHVS;		// the tool's last copy: the HVS's frame count then
#endif
	CRMLink			*m_pLink;

	const emu_machine_t	*m_pMachine;
	std::vector<TGameFile>	m_Games;
	std::vector<TEmuPickerEntry> m_Entries;
	TState			m_State;
	int			m_nSelected, m_nTop;
	int			m_nLoaded;		// index in m_Games, -1: none
	uint8_t			*m_pRom;
	boolean			m_bDirty;		// redraw the screen
	unsigned		m_nBars;		// buffers still to get black bars
	int			m_nGameWidth;		// RaspMetal: the last frame's width, for the bars
	unsigned		m_nVideoPending;	// RaspMetal: the VIDEO row's HDMI mode, s_HDMIModes
	TRMVideoStandard	m_StandardPending;	// RaspMetal: its composite standard and scan
	boolean			m_bInterlacedPending;
	bool			m_bTags;		// RaspMetal: some game has a release tag
	u64			m_nDrawUsSum;		// RaspMetal: EmuDrawGame's time, for `emu`
	int			m_nPicW;		// RaspMetal: the game's picture as drawn, its width
	unsigned		m_nDrawUsMax;
	unsigned		m_nDraws;
	unsigned		m_nTight;		// RaspMetal: tight frames in a row (WaitFrame)
	unsigned		m_nGiveEvery;		// RaspMetal: of them, the link's turn every so many
	unsigned		m_nFullW, m_nFullH;	// RaspMetal: the frame's size for the screens
	int			m_nFrameScale;		// RaspMetal: 2 while HW 2X has its frame: 1 the HVS scales the game's 1x frame (INTEGER, FILTERED)
	int			m_nFrameRows;		// RaspMetal: the rows in that frame (VIDEO CROP's)
	boolean			m_bHVSFailed;		// RaspMetal: the Pi 3's or 4's HVS scaling not found: INTEGER by the CPU
	unsigned		m_nHVSFrames;		// frames since the HVS's scaling was set, until our plane is seen
	unsigned		m_nHVSOutX, m_nHVSOutY, m_nHVSOutW, m_nHVSOutH;	// the Pi 5: INTEGER's place and size, 0: none
	CRMVideo::TPlaneKernel	m_HVSKernel;		// the HVS's frame INTEGER (exact), AREA, or HW 2X (chosen)
	int			m_nPlacedAs = -1;	// the scale and shape the HVS's frame was made for
	TEmuAspect		m_Aspect = EmuAspectTV;	// ASPECT RATIO

	// settings (the menu's, saved in <dir>/settings.txt)
	TEmuScale		m_Scale;
	int			m_nCrop;		// RaspMetal: VIDEO CROP, s_CropRows' index
	boolean			m_bOwnTiming;		// RaspMetal: TIMING MACHINE, the machine's own rate (else VIDEO)
	boolean			m_bInvert;		// BUTTONS: INVERT, south and west are A
	emu_setting_t		m_MachineRow[EMU_MACHINE_ROWS];	// RaspMetal: `setting`, then more_settings
	int			m_nMachineRows;
	int			m_nRowValue[EMU_MACHINE_ROWS];	// settings.txt's setting=, setting2=...
	void ApplyMachineRows (void);
	// RaspMetal: the games' own rows (EMU_ROW_PER_GAME), <dir>/games.txt
	struct TGameRow { std::string Path; int nRow; int nValue; };
	std::vector<TGameRow>	m_GameRows;
	std::string GameNow (void) const;		// the game running, else the last one: its card path, or ""
	void TakeGameRows (const std::string &rPath);	// the per-game rows' values for a game
	void RememberRow (int k);			// a per-game row changed: kept for GameNow ()
	void LoadGameRows (void);
	void SaveGameRows (void);
	int SavedRowValue (int k) const;		// settings.txt's: a per-game row's default
	int			m_nSlot;		// 1..35

	TEmuMenuRow		m_Rows[MenuCount];
	int			m_RowItem[MenuCount];
	int			m_nRows, m_nMenuSel;
	std::string		m_Values[MenuCount];
	std::string		m_Note;
	std::string		m_LastPath;		// RaspMetal: the last game run, its card path
	int			m_nConfirm;		// RaspMetal: the row whose Enter was asked once
						// more (EXIT TO MENU, RESET, EXIT TO LAUNCHER), or -1
	boolean			m_bResetHard;		// RaspMetal: RESET's kind, when the machine has two
	std::string		m_RequestPath;		// RaspMetal: the link's `load <path>`
	// RaspMetal: the settings shown by a machine's own screens (the outer screen's SETTINGS)
	enum TSetting { SetVideo, SetPicture, SetTiming, SetLink, SetRestart, SetOutput, SetButtons, SetPalette, SetMachine,
			SetGain, SetChannels, SetExit,	// AUDIO GAIN, AUDIO CHANNELS, EXIT
			SetAudioOut,			// AUDIO OUTPUT
			SetCrop,			// VIDEO CROP
			SetAspect,			// ASPECT RATIO
			SetCRTH, SetCRTV,		// CRT H OFFSET, CRT V OFFSET
			SetMachine2, SetMachine3, SetMachine4,	// the machine's rows after the first
			SetCount };	// RaspMetal: the machine's own rows too: the devices are INPUT's
	TEmuUISetting		m_Settings[SetCount];
	int			m_SettingKind[SetCount];
	std::string		m_SettingValue[SetCount], m_SettingNote[SetCount], m_SettingAsk[SetCount];
	int			m_nSettings;
	int			m_nInputSettings;	// the first rows, INPUT's own (BUTTONS)
	std::string		m_Message;
	// INPUT (RaspMetal): rminputui's section, run by its Pi host
	TRMInputModel		m_InModel;
	TRMInputState		m_InState;
	CRMInputHost		m_InHost;
	std::string		m_InSaid;		// what INPUT said (the players saved, a device gone), until the next key
	boolean			m_bInShown;		// INPUT showed in the last pass
	// NETWORK (RaspMetal): rmnetui's section, run by its Pi host (with EMU_RMNET)
	std::string		m_NetSaid;		// what NETWORK said, until the next key
	unsigned		m_nNetSecond;		// the uptime's second NETWORK's clock last drew
	// SETTINGS' audio and EXIT: the gain on HDMI [0] and composite [1], 1, 2, 4 or 8, the
	// machine's own by default; a stereo machine mixed down; EXIT asked, until then (0: not)
	unsigned		m_nGain[2];		// [1]: the jack's (composite's, or chosen on HDMI)
	boolean			m_bMono;
	// AUDIO OUTPUT: the jack's sound on HDMI, chosen (a board with the jack); HDMI's sound
	// refused this boot (a display without sound, a DVI monitor: the jack's then); the sound started once
	boolean			m_bJackChosen;
	boolean			m_bNoHDMISound;
	boolean			m_bSoundTried;
	u64			m_nExitAsk;
	// ABOUT's technical page: its rows, refreshed once a second while shown; the card's space and
	// the display's name, slow, only as it opens
	static const int	InfoRows = 40, InfoText = 64;
	TEmuInfo		m_Info;
	TEmuInfoRow		m_InfoRows[InfoRows];
	char			m_InfoText[InfoRows][InfoText];
	char			m_InfoCard[InfoText], m_InfoDisplay[InfoText];
	boolean			m_bInfoWas;
	unsigned		m_nInfoSecond;
	unsigned		m_nCardChanges;		// File Commander's runs (the file server's count adds to it)
	unsigned		m_nNetRestart;		// passes left before a network change restarts (its message read)
	boolean			m_bNetRestart;
	boolean			m_bFilesTried;		// the catalog's files asked for, once a boot

	// timing and sound
	u64			m_nLastVSync;
	unsigned		m_nPeriodUs;
	u32			m_nVSyncs, m_nFrames, m_nLate;
	u64			m_nFrameUsSum;
	unsigned		m_nFrameUsMax;
	// RaspMetal (the Pi 400's late frame a second): where a pass's time goes, the most since the last emu
	unsigned		m_nInputUsMax;		// m_Input.Update (USB plug and play, the keys)
	unsigned		m_nTasksOverUsMax;	// the tasks' turn past its end (nUntil), and how often over 2 ms
	unsigned		m_nTasksOver2ms;
	unsigned		m_nVSyncWaitUsMax;	// WaitForVerticalSync
	u64			m_nLastSave;
	u32			m_nBatteryCrc;
	boolean			m_bExit;
	boolean			m_bVideoReboot;		// rmvideo: a reboot shows or undoes a standard
	u64			m_nRestartAsk;		// RaspMetal: SETTINGS' RESTART asked, until then; 0 not
	boolean			m_bRestart;		// confirmed: the main loop restarts the Pi
	TRMVideoOutput		m_OutputPending;	// RaspMetal: OUTPUT's choice, Enter applies it
	boolean			m_bControls;		// RaspMetal: the menu's CONTROLS shown
	// RaspMetal: the OSD, F11 or the menu's OSD row, off at every boot; its figures once a second
	boolean			m_bOsd;
	u64			m_nOsdT0;		// this second's start
	u32			m_nOsdFrames0, m_nOsdLate0;	// m_nFrames, m_nLate then
	u32			m_nOsdPasses;		// the loop's passes this second, their busy time, the most
	u64			m_nOsdBusySum;
	unsigned		m_nOsdBusyMax;
	unsigned		m_nOsdLate[10];		// late refreshes in each of the last ten seconds
	unsigned		m_nOsdLatePos;
	char			m_OsdValue[10][16], m_OsdLabel[16];
	TEmuOsdLine		m_OsdLines[10];
	int			m_nOsdLines;
	unsigned		m_nOsdDrawUsMax;	// DrawOsd's longest since the last `emu`
	unsigned		m_nOsdRenderUsMax;	// of it, the box drawn again (once a second)
	u64			m_nOsdDrawUsSum;
	unsigned		m_nOsdDraws;
	std::vector<uint32_t>	m_OsdImage;		// HDMI: the box drawn once a second in cached memory, copied each frame
	int			m_nOsdImageW, m_OsdRect[4];
	const TRMFont		*m_pOsdImageFont;	// 0: to be drawn again
	// RaspMetal: F6's and F7's toast, 1 s at the bottom right in the OSD's look ("CROP",
	// "240P"), only for the keys in the game; drawn once into cached memory, copied each frame as the OSD's box
	u64			m_nToastUntil;		// 0: none
	std::string		m_ToastTitle, m_ToastValue;
	std::vector<uint32_t>	m_ToastImage;
	int			m_nToastImageW, m_nToastImageH, m_ToastRect[4];
	const TRMFont		*m_pToastImageFont;	// 0: to be drawn again
	unsigned		m_nRedrawUsMax;		// RaspMetal: Redraw's longest since the last `emu` (a screen, the menu)
	unsigned		m_nMenuGameUs, m_nMenuPanelUs;	// the last menu's: the game behind it, the panel
	unsigned		m_nMenuBuildUs;		// of the panel's, BuildMenu
	int			m_nStateChecked;	// the slot whose state file BuildMenu looked for (-1: none), and whether it is there
	bool			m_bStateThere;
	boolean			m_bOsdTVDrawn;		// the TV frame's: the box in the logical surface (the screens draw over it)
	int			m_OsdTVRect[4];		// its place there, the whole surface's pixels
	int			m_nControlsPage;
	boolean			m_bStandalone;		// RaspMetal: in the card's root, no launcher
	boolean			m_bBootRestart;		// RaspMetal: BootKeys chose another output, Run restarts at once
	boolean			m_bBootStay;		// F12, Esc or a pad's Home at boot: the machine's own screens
	boolean			m_bVideoPrompt;		// its question is on the screen
	boolean			m_bKeep;		// RaspMetal: the question as the machine's screens'
	TEmuUIKeep		m_Keep;			// dialog (a machine with its own screens; the others keep the line)
	std::string		m_KeepMode, m_KeepOld;
	volatile TRequest	m_Request;
	int			m_nRequestArg;
	int			m_nRequestResult;
	volatile boolean	m_bRequestDone;
	volatile boolean	m_bInTool;		// RaspMetal: a machine's full-screen tool runs (FILES): the main loop
						// serves no request meanwhile
};

CEmuKernel::CEmuKernel (const emu_machine_t *pMachine)
:	m_Timer (&m_Interrupt),
	m_Logger (m_Options.GetLogLevel (), &m_Timer),
	m_USBHCI (&m_Interrupt, &m_Timer, TRUE),
#ifdef EMU_RMNET
	m_NetHost (&m_Net, &m_NetModel, pMachine->net_full != 0),	// MetalNext's the launcher's page whole
#endif
	m_Files (&m_Interrupt, &m_Timer),
	m_Apps (&m_Files),
	m_Input (&m_USBHCI),
	m_Console (&m_Serial, &m_Serial),
	m_Sound (&m_Interrupt),
	m_pFrameBuffer (0),
	m_pLogical (0),
	m_nRowsEach (0),
	m_bSharp (FALSE),
	m_nMarginX (0),
	m_nMarginY (0),
	m_nScreenH (SCREEN_H),
	m_bComposite (FALSE),
	m_bTV (FALSE),
	m_bDisplay50 (FALSE),
	m_nShown (0),
	m_pLink (0),
	m_pMachine (pMachine),
	m_State (StatePicker),
	m_nSelected (0),
	m_nTop (0),
	m_nLoaded (-1),
	m_pRom (0),
	m_bDirty (TRUE),
	m_nBars (0),
	m_nGameWidth (0),
	m_nVideoPending (0),
	m_StandardPending (RMVideoPAL),
	m_bInterlacedPending (FALSE),
	m_bTags (false),
	m_nDrawUsSum (0),
	m_nPicW (0),
	m_nDrawUsMax (0),
	m_nDraws (0),
	m_nTight (0),
	m_nGiveEvery (CKernelOptions::Get ()->GetAppOptionDecimal ("rmdev", 0) == 1 ? 10 : TIGHT_GIVE_EVERY),
	m_nFullW (SCREEN_W),
	m_nFullH (SCREEN_H),
	m_nFrameScale (0),
	m_nFrameRows (0),
	m_bHVSFailed (CKernelOptions::Get ()->GetAppOptionDecimal ("rmhvs", 1) == 0),	// the HVS's INTEGER, rmhvs=0
						// turns it off (darkened frames: our alpha)
	m_nHVSFrames (0),
	m_HVSKernel (CRMVideo::PlaneExact),
	m_Scale (pMachine->small_picture ? EmuScaleInteger						// RaspMetal
		 : TALL_DEFAULT),			// RaspMetal (every machine's)
	m_nCrop (CropIndex (pMachine->crop_rows)),	// RaspMetal: the machine's (MetalNext 256P since test 19)
	m_bInvert (!pMachine->buttons_normal),	// RaspMetal: the PC Engine NORMAL
	m_nSlot (1),
	m_nRows (0),
	m_nMenuSel (0),
	m_InHost (&m_Input),
	m_bInShown (FALSE),
	m_nNetSecond (0),
	m_bMono (FALSE),
	m_bJackChosen (FALSE),
	m_bNoHDMISound (FALSE),
	m_bSoundTried (FALSE),
	m_nExitAsk (0),
	m_bInfoWas (FALSE),
	m_nInfoSecond (0),
	m_nCardChanges (0),
	m_nNetRestart (0),
	m_bNetRestart (FALSE),
	m_bFilesTried (FALSE),
	m_nLastVSync (0),
	m_nPeriodUs (16667),
	m_nVSyncs (0),
	m_nFrames (0),
	m_nLate (0),
	m_nFrameUsSum (0),
	m_nFrameUsMax (0),
	m_nInputUsMax (0),
	m_nTasksOverUsMax (0),
	m_nTasksOver2ms (0),
	m_nVSyncWaitUsMax (0),
	m_nLastSave (0),
	m_nBatteryCrc (0),
	m_bExit (FALSE),
	m_bVideoReboot (FALSE),
	m_nRestartAsk (0),
	m_bRestart (FALSE),
	m_OutputPending (RMVideoAuto),
	m_bControls (FALSE),
	m_bOsd (FALSE),
	m_nOsdT0 (0),
	m_nOsdFrames0 (0),
	m_nOsdLate0 (0),
	m_nOsdPasses (0),
	m_nOsdBusySum (0),
	m_nOsdBusyMax (0),
	m_nOsdLatePos (0),
	m_nOsdLines (0),
	m_nOsdDrawUsMax (0),
	m_nOsdRenderUsMax (0),
	m_nOsdDrawUsSum (0),
	m_nOsdDraws (0),
	m_nOsdImageW (0),
	m_pOsdImageFont (0),
	m_nRedrawUsMax (0),
	m_nMenuGameUs (0),
	m_nMenuPanelUs (0),
	m_nMenuBuildUs (0),
	m_nStateChecked (-1),
	m_bStateThere (false),
	m_bOsdTVDrawn (FALSE),
	m_nControlsPage (0),
	m_bStandalone (FALSE),
	m_bBootRestart (FALSE),
	m_bBootStay (FALSE),
	m_bVideoPrompt (FALSE),
	m_bKeep (FALSE),
	m_KeepMode (""),
	m_KeepOld (""),
	m_Request (RequestNone),
	m_nRequestArg (0),
	m_nRequestResult (0),
	m_bRequestDone (FALSE),
	m_bInTool (FALSE)
{
	m_nMachineRows = 0;				// RaspMetal: the machine's rows, `setting` first
	if (pMachine->setting != 0)
	{
		m_MachineRow[m_nMachineRows++] = {pMachine->setting, pMachine->settings, pMachine->default_setting,
						  pMachine->setting_label, pMachine->setting_set};
	}
	for (int i = 0; i < pMachine->more_settings_n && m_nMachineRows < EMU_MACHINE_ROWS; i++)
	{
		m_MachineRow[m_nMachineRows++] = pMachine->more_settings[i];
	}
	for (int k = 0; k < EMU_MACHINE_ROWS; k++)
	{
		m_nRowValue[k] = k < m_nMachineRows ? m_MachineRow[k].default_value : 0;
	}
	m_nGain[0] = DefaultGain (FALSE);		// AUDIO GAIN: the machine's until settings.txt says
	m_nGain[1] = DefaultGain (TRUE);
	m_Info = {m_InfoRows, 0, false};
	m_InfoCard[0] = m_InfoDisplay[0] = '\0';
	m_nToastUntil = 0;				// F6's, F7's toast
	m_nHVSOutX = m_nHVSOutY = m_nHVSOutW = m_nHVSOutH = 0;
	m_nToastImageW = m_nToastImageH = 0;
	m_pToastImageFont = 0;
#if RASPPI >= 5
	m_pRAM[0] = m_pRAM[1] = 0;
	m_pPlane = 0;
	m_nPlanePitch = m_nPlaneW = m_nPlaneH = 0;
	m_bPresentDue = FALSE;
	m_nToolHVS = 0;
	m_bPlane32 = FALSE;
	m_pRAMBlock[0] = m_pRAMBlock[1] = 0;
	m_nRAMWords = 0;
#endif
	s_pMachine = pMachine;
	s_nPalette = pMachine->default_palette;
	m_nConfirm = -1;
	m_bResetHard = FALSE;
	m_bOwnTiming = TRUE;			// TIMING MACHINE by default
	m_nSettings = 0;
	m_nInputSettings = 0;
	s_pInput = &m_Input;
}

boolean CEmuKernel::Initialize (void)
{
	if (!m_Serial.Initialize (115200))
	{
		return FALSE;
	}
	CDevice *pTarget = m_DeviceNameService.GetDevice (m_Options.GetLogDevice (), FALSE);
	if (   !m_Logger.Initialize (pTarget != 0 ? pTarget : &m_Serial)
	    || !m_Interrupt.Initialize ()
	    || !m_Timer.Initialize ()
	    || !m_Console.Initialize ())
	{
		return FALSE;
	}
	if (!m_USBHCI.Initialize ())
	{
		m_Logger.Write (From, LogError, "USB did not start");
	}
	if (!m_Files.Initialize ())
	{
		m_Logger.Write (From, LogError, "the card did not mount");
	}
	CGlueStdioInit (m_Console);

	// RaspMetal: standalone, a machine that may be booted from the card's root (no rmapp=), with
	// no launcher on the card. Before rmvideo is first asked: its own modes are then the root's app.txt
	m_bStandalone = m_pMachine->standalone && strcmp (CRMApps::Slot (), "root") == 0;
	CRMApps::SetStandalone (m_bStandalone);
	if (m_bStandalone)
	{
		m_Logger.Write (From, LogNotice, "standalone: no launcher");
	}
	if (m_pMachine->esc_own)			// RaspMetal: Esc is the machine's (the Next's BREAK)
	{
		m_Input.SetF12Gesture ();
		m_InModel.pHeld = "F12 HELD 2 S";	// the keyboard TEST's way back
	}

	CRMFan::Start ();		// RaspMetal: the Pi 5's fan (rmboot's rmfan)
	if (BootKeys ())		// RaspMetal: another output chosen: no frame, Run restarts
	{
		m_bBootRestart = TRUE;
		return TRUE;
	}
	m_OutputPending = CRMVideo::GetSetting ();

	// the frame for this boot's output: HDMI 1280 x 720; composite the firmware's own 720 x
	// 480 (576 in PAL), which the GPU doesn't scale: the game drawn into it (EmuScaleTV, each
	// line in both rows of its pair), the picker and the menu at the launcher's 480 x 240 (288; twice
	// interlaced) in a logical surface with its safe area, put into the frame by RMPresent; the launcher's
	// 720 across, a pixel a sample, the 8 x 8 font in 72 columns
	//
	unsigned nWidth = SCREEN_W, nHeight = SCREEN_H;
	unsigned nLogicalW = 0, nLogicalH = 0;
	m_bComposite = CRMVideo::GetOutput () == RMVideoComposite;
	m_bTV = CRMVideo::IsTVFrame ();		// RaspMetal: composite, or HDMI 480p or 576p, drawn alike
	CRMVideo::SetChooserModes (RMVIDEO_CHOOSE_1080 | RMVIDEO_CHOOSE_SD);	// V as the VIDEO row
	// RaspMetal: HDMI at 1080p (the app's own mode, the VIDEO row): the frame 1920 x 1080, the
	// screens in Terminus 32 x 16 (720p's proportions), the game 4 times down
	if (!m_bComposite && CRMVideo::GetHDMILines () == 1080)
	{
		nWidth = 1920;
		nHeight = 1080;
		s_pFont = &terminusbold32x16;
	}
	m_nVideoPending = HDMICurrent ();
	// a 50 Hz display (composite PAL, HDMI 720p50): every game a frame a field, as on a European console
	m_bDisplay50 = CRMVideo::GetDisplayHz () == 50;
	m_nPeriodUs = CRMVideo::GetFrameUs ();
	if (m_bTV)		// RaspMetal: HDMI 480p and 576p too, the screens' lines rmvideo's IsTVFullLines
	{
		const unsigned nScale = CRMVideo::IsTVFullLines () ? 2 : 1;
		nWidth = 720;
		nHeight = m_bDisplay50 ? 576 : 480;
		nLogicalW = 720;
		nLogicalH = (m_bDisplay50 ? 288 : 240) * nScale;
		m_nRowsEach = nScale == 2 ? 1 : 2;
		if (m_bComposite)
		{
			m_nMarginX = 64;	// the text 72 samples from each edge, with the screens' own cell
			m_nMarginY = (16 + (m_bDisplay50 ? 24 : 0)) * nScale;
		}
		else			// RaspMetal: HDMI 480p, 576p, a flat panel's 3.5 % a side:
		{			// the text 24 samples from the sides (16 and the cell), 16 or 20 lines from the edges
			m_nMarginX = 16;
			m_nMarginY = (m_bDisplay50 ? 20 : 16) * nScale / 2;
		}
		s_pFont = nScale == 2 ? &terminusbold16x8 : &vga8x8;
	}
	m_nFullW = nWidth;
	m_nFullH = nHeight;
	SetFrameBuffer (nWidth, nHeight);
	if (m_pFrameBuffer == 0)
	{
		return FALSE;
	}
	if (m_bTV)
	{
		m_pLogical = new uint32_t[nLogicalW * nLogicalH];
		const TRMSurface Logical = {m_pLogical, (int) nLogicalW, (int) nLogicalH, (int) nLogicalW};
		RMFill (Logical, 0, 0, Logical.nWidth, Logical.nHeight, 0xFF000000U);
		m_Full[0] = m_Full[1] = Logical;
	}
	for (unsigned i = 0; i < 2; i++)
	{
		m_Surface[i] = RMSafeArea (m_Full[i], m_nMarginX, m_nMarginY);
	}
	CRMVideo::ApplyAtBoot ();			// NTSC 4.43, PAL60
	CRMVideo::CentreAtBoot ();			// the TV's centre (the card's cvbs_x, cvbs_y)
	ResetChoices ();				// VIDEO's and OUTPUT's rows: this boot's (the standard shown, after ApplyAtBoot)

	// the machine's framebuffer: 240 rows, plus its guard
	const size_t nBytes = (size_t) m_pMachine->pitch * (m_pMachine->picture_size != 0 ? m_pMachine->picture_max_h
							 : ScreenRows (m_pMachine)) + m_pMachine->guard;
	s_pFrame = (uint8_t *) calloc (1, nBytes);
	if (s_pFrame == 0)
	{
		return FALSE;
	}
	for (int i = 0; i < 256; i++)
	{
		s_Lut[i] = 0xFF000000U;
	}

	// the sound starts with the settings (LoadSettings's ApplySound: AUDIO OUTPUT)

	return TRUE;
}

// RaspMetal: a machine that shares its folder keeps its own files under its own names
std::string CEmuKernel::OwnFile (const char *pName) const
{
	return std::string (m_pMachine->dir) + "/" + 
	       (m_pMachine->outer != 0 && m_pMachine->outer->file_prefix != 0 ? m_pMachine->outer->file_prefix : "") + pName;
}

const char *CEmuKernel::StateExt (void) const
{
	return m_pMachine->outer != 0 && m_pMachine->outer->state_ext != 0 ? m_pMachine->outer->state_ext : ".st";
}

std::string CEmuKernel::Path (const TGameFile &rGame, const char *pSuffix) const
{
	return (rGame.Dir.empty () ? std::string () : rGame.Dir + "/") + rGame.Name + pSuffix;
}

void CEmuKernel::LoadSettings (void)
{
	FILE *pFile = fopen (OwnFile ("settings.txt").c_str (), "r");
	if (pFile == 0)
	{
		ApplySound ();
		return;
	}
	char Line[160];
	while (fgets (Line, sizeof Line, pFile) != 0)
	{
		char *p = strchr (Line, '\n');
		if (p != 0) *p = '\0';
		if (strncmp (Line, "picture=", 8) == 0)					// RaspMetal
		{
			m_Scale = ScaleSetting (Line + 8);
			if (strcmp (Line + 8, "crop") == 0) m_nCrop = 3;		// the old CROP 240P (a crop= line after it wins)
			// before, one row had both: TV, WHOLE, 4:3, or X3, 4:3 (an aspect= line after it wins)
			if (strcmp (Line + 8, "4:3") == 0) m_Aspect = EmuAspect43;
			if (strcmp (Line + 8, "x3") == 0) m_Aspect = EmuAspectSquare;
		}
		else if (strncmp (Line, "aspect=", 7) == 0)	// RaspMetal
		{
			for (int i = 0; i < EmuAspects; i++) if (strcmp (Line + 7, s_AspectSetting[i]) == 0) m_Aspect = (TEmuAspect) i;
		}
		else if (strncmp (Line, "crop=", 5) == 0)	// RaspMetal: VIDEO CROP
		{
			for (int i = 0; i < CROPS; i++) if (strcmp (Line + 5, s_CropSetting[i]) == 0) m_nCrop = i;
		}
		else if (strncmp (Line, "timing=", 7) == 0)	m_bOwnTiming = strcmp (Line + 7, "video") != 0;	// machine
													// (own, as MetalNext wrote it) or video; an old pal50= line: ignored
		else if (strncmp (Line, "pixels=", 7) == 0)	m_bSharp = strcmp (Line + 7, "sharp") == 0 || strcmp (Line + 7, "fit") == 0;
		else if (strncmp (Line, "buttons=", 8) == 0)	m_bInvert = strcmp (Line + 8, "normal") != 0;
		else if (strncmp (Line, "setting=", 8) == 0)	m_nRowValue[0] = atoi (Line + 8);
		else if (strncmp (Line, "setting", 7) == 0 && Line[7] >= '2' && Line[7] < '1' + EMU_MACHINE_ROWS && Line[8] == '=')
		{
			m_nRowValue[Line[7] - '1'] = atoi (Line + 9);	// setting2=, setting3=...
		}
		else if (strncmp (Line, "palette=", 8) == 0)	s_nPalette = atoi (Line + 8);
		else if (strncmp (Line, "lastpath=", 9) == 0)	m_LastPath = Line + 9;		// RaspMetal
		else if (strncmp (Line, "gain_hdmi=", 10) == 0)	m_nGain[0] = (unsigned) atoi (Line + 10);
		else if (strncmp (Line, "gain_tv=", 8) == 0)	m_nGain[1] = (unsigned) atoi (Line + 8);
		else if (strncmp (Line, "channels=", 9) == 0)	m_bMono = strcmp (Line + 9, "mono") == 0;
		else if (strncmp (Line, "audio_output=", 13) == 0)	m_bJackChosen = strcmp (Line + 13, "jack") == 0;
		else if (strncmp (Line, "last=", 5) == 0)
		{
			for (unsigned i = 0; i < m_Games.size (); i++)
			{
				if (m_Games[i].Name == Line + 5)
				{
					m_nSelected = (int) i;
				}
			}
		}
	}
	fclose (pFile);
	for (int k = 0; k < EMU_MACHINE_ROWS; k++)
	{
		if (k >= m_nMachineRows || m_nRowValue[k] < 0 || m_nRowValue[k] >= m_MachineRow[k].values)
		{
			m_nRowValue[k] = k < m_nMachineRows ? m_MachineRow[k].default_value : 0;
		}
	}
	if (s_nPalette < 0 || s_nPalette >= m_pMachine->palettes)
	{
		s_nPalette = m_pMachine->default_palette;
	}
	for (unsigned i = 0; i < 2; i++)		// AUDIO GAIN: 1, 2, 4 or 8, else the machine's
	{
		if (m_nGain[i] != 1 && m_nGain[i] != 2 && m_nGain[i] != 4 && m_nGain[i] != 8) m_nGain[i] = DefaultGain (i == 1);
	}
	ApplySound ();
}

// The machine's gain for an output (MetalNext 2x on HDMI, 4x on composite), 1 without one
unsigned CEmuKernel::DefaultGain (boolean bTV) const
{
	const unsigned n = bTV ? m_pMachine->sound_gain_tv : m_pMachine->sound_gain_hdmi;
	return n != 0 ? n : 1;
}

// The sound where AUDIO OUTPUT sends it: started at the first call (LoadSettings's), switched at once when the output changes;
// HDMI's refused (a display without sound) on a board with the jack: the jack's for the rest of
// the boot. Then SETTINGS' AUDIO GAIN for that output and AUDIO CHANNELS (a mono machine's sound stays as it is)
void CEmuKernel::ApplySound (void)
{
	const boolean bJack = SoundOnJack ();
	if (!m_bSoundTried || m_Sound.IsJack () != bJack)
	{
		// the Pi 5's CTS for HDMI's own clock: rmsound's
		const boolean bOK = m_bSoundTried ? m_Sound.Switch (bJack) : m_Sound.Start (bJack);
		m_bSoundTried = TRUE;
		if (!bOK && !bJack && CRMSound::HasJack ())
		{
			m_Logger.Write (From, LogWarning, "no HDMI sound (a display without it): the jack's");
			m_bNoHDMISound = TRUE;
			m_Sound.Switch (TRUE);
		}
	}
	m_Sound.SetGain (m_nGain[SoundOnJack () ? 1 : 0]);
	m_Sound.SetMono (m_bMono && m_pMachine->samples_stereo != 0);
}

boolean CEmuKernel::SoundOnJack (void) const
{
	return m_bComposite || (CRMSound::HasJack () && (m_bJackChosen || m_bNoHDMISound));
}

void CEmuKernel::SaveSettings (void)
{
	FILE *pFile = fopen (OwnFile ("settings.txt").c_str (), "w");
	if (pFile == 0)
	{
		return;
	}
	fprintf (pFile, "# RetroMetal emu_platform: the menu's settings\npicture=%s\ntiming=%s\nbuttons=%s\nsetting=%d\n"
		 "palette=%d\npixels=%s\n", s_ScaleSetting[m_Scale], m_bOwnTiming ? "machine" : "video",
		 m_bInvert ? "invert" : "normal", SavedRowValue (0), s_nPalette,
		 m_pMachine->small_picture ? (m_bSharp ? "fit" : "2x") : m_bSharp ? "sharp" : "native");
	fprintf (pFile, "gain_hdmi=%u\ngain_tv=%u\nchannels=%s\naudio_output=%s\n", m_nGain[0], m_nGain[1], m_bMono ? "mono" : "stereo",
		 m_bJackChosen ? "jack" : "hdmi");
	if (ScreenRows (m_pMachine) > EMU_SCREEN_H)
	{
		fprintf (pFile, "crop=%s\n", s_CropSetting[m_nCrop]);	// RaspMetal
	}
	else if (!m_pMachine->small_picture && !m_pMachine->tv_width)
	{
		fprintf (pFile, "aspect=%s\n", s_AspectSetting[m_Aspect]);	// RaspMetal
	}
	for (int k = 1; k < m_nMachineRows; k++)
	{
		fprintf (pFile, "setting%d=%d\n", k + 1, SavedRowValue (k));
	}
	if (m_nLoaded >= 0)
	{
		fprintf (pFile, "last=%s\n", m_Games[m_nLoaded].Name.c_str ());
		m_LastPath = Path (m_Games[m_nLoaded], m_Games[m_nLoaded].Ext.c_str ());
	}
	if (!m_LastPath.empty ())
	{
		fprintf (pFile, "lastpath=%s\n", m_LastPath.c_str ());	// RaspMetal: the game anywhere
	}
	fclose (pFile);
}

void CEmuKernel::Scan (void)
{
	// RaspMetal: the game running kept. One started by its path from another folder (StartPath:
	// the outer screens' GAMES, a subfolder's) is appended, and SAVE STATE scans the machine's folder again while it runs:
	// m_nLoaded then pointed past the list, the state rows' and LOAD STATE's path read from beyond it ("not present")
	TGameFile Loaded;
	const bool bLoaded = m_nLoaded >= 0 && m_nLoaded < (int) m_Games.size ();
	if (bLoaded)
	{
		Loaded = m_Games[m_nLoaded];
	}
	m_Games.clear ();
	std::vector<std::string> Files;
	DIR *pDir = opendir (m_pMachine->dir);
	if (pDir != 0)
	{
		for (struct dirent *pEntry; (pEntry = readdir (pDir)) != 0; )
		{
			Files.push_back (pEntry->d_name);
		}
		closedir (pDir);
	}
	for (const std::string &rFile : Files)
	{
		const size_t nDot = rFile.rfind ('.');
		if (nDot == std::string::npos)
		{
			continue;
		}
		std::string Ext = rFile.substr (nDot);
		std::transform (Ext.begin (), Ext.end (), Ext.begin (), ::tolower);
		bool bGame = false;
		for (int i = 0; m_pMachine->exts[i] != 0; i++)
		{
			bGame |= Ext == m_pMachine->exts[i];
		}
		if (!bGame)
		{
			continue;
		}
		TGameFile Game;
		Game.Dir = m_pMachine->dir;
		Game.Name = rFile.substr (0, nDot);
		Game.Ext = rFile.substr (nDot);
		FILE *pFile = fopen ((std::string (m_pMachine->dir) + "/" + rFile).c_str (), "rb");
		Game.nBytes = 0;
		if (pFile != 0)
		{
			fseek (pFile, 0, SEEK_END);
			Game.nBytes = (unsigned) ftell (pFile);
			fclose (pFile);
		}
		Game.bSave = false;
		Game.nStates = 0;
		Game.bTagMarked = false;
		if (m_pMachine->release != 0)		// RaspMetal: the release, from the file
		{
			char Tag[8] = "", Info[64] = "";
			bool bMarked = false;
			if (m_pMachine->release ((std::string (m_pMachine->dir) + "/" + rFile).c_str (), Tag, Info, &bMarked))
			{
				Game.Tag = Tag;
				Game.Info = Info;
				Game.bTagMarked = bMarked;
			}
		}
		for (const std::string &rOther : Files)
		{
			if (rOther.size () == Game.Name.size () + 4 && rOther.compare (0, Game.Name.size (), Game.Name) == 0)
			{
				const std::string Suffix = rOther.substr (Game.Name.size ());
				Game.bSave |= Suffix == ".sav" || Suffix == ".dsv";	// (a disk's: METALNESS)
				Game.nStates += Suffix.compare (0, 3, StateExt ()) == 0 ? 1 : 0;
			}
		}
		m_Games.push_back (Game);
	}
	std::sort (m_Games.begin (), m_Games.end (), [] (const TGameFile &a, const TGameFile &b)
		{ return strcasecmp (a.Name.c_str (), b.Name.c_str ()) < 0; });
	if (bLoaded)				// RaspMetal: found again by its path, or appended again
	{
		m_nLoaded = -1;
		for (unsigned i = 0; i < m_Games.size () && m_nLoaded < 0; i++)
		{
			if (m_Games[i].Dir == Loaded.Dir && m_Games[i].Name == Loaded.Name && m_Games[i].Ext == Loaded.Ext)
			{
				m_nLoaded = (int) i;
			}
		}
		if (m_nLoaded < 0)
		{
			m_Games.push_back (Loaded);
			m_nLoaded = (int) m_Games.size () - 1;
		}
	}
	BuildEntries ();
	m_Logger.Write (From, LogNotice, "%u games in %s/", (unsigned) m_Games.size (), m_pMachine->dir);
}

void CEmuKernel::BuildEntries (void)		// the picker's rows (pointing into m_Games)
{
	m_Entries.clear ();
	m_bTags = false;
	for (const TGameFile &rGame : m_Games)
	{
		m_Entries.push_back ({rGame.Name.c_str (), rGame.nBytes, rGame.bSave, rGame.nStates,
				      rGame.Tag.empty () ? 0 : rGame.Tag.c_str (), rGame.bTagMarked,
				      rGame.Info.empty () ? 0 : rGame.Info.c_str ()});
		m_bTags |= !rGame.Tag.empty ();
	}
}

// RaspMetal: a game anywhere on the card, by its path ("METALNEXT/celeste.nex"): found among
// the games known, or added to them, and started. Its index, or -1 (m_Message says why)
int CEmuKernel::StartPath (const std::string &rPath)
{
	const size_t nSlash = rPath.rfind ('/'), nDot = rPath.rfind ('.');
	if (nDot == std::string::npos || (nSlash != std::string::npos && nDot < nSlash))
	{
		m_Message = "Not a game for this machine: " + rPath;
		return -1;
	}
	TGameFile Game;
	Game.Dir = nSlash == std::string::npos ? std::string () : rPath.substr (0, nSlash);
	Game.Name = rPath.substr (nSlash == std::string::npos ? 0 : nSlash + 1, nDot - (nSlash == std::string::npos ? 0 : nSlash + 1));
	Game.Ext = rPath.substr (nDot);
	int nIndex = -1;
	for (unsigned i = 0; i < m_Games.size (); i++)
	{
		if (   strcasecmp (m_Games[i].Dir.c_str (), Game.Dir.c_str ()) == 0
		    && strcasecmp (m_Games[i].Name.c_str (), Game.Name.c_str ()) == 0
		    && strcasecmp (m_Games[i].Ext.c_str (), Game.Ext.c_str ()) == 0)
		{
			nIndex = (int) i;
		}
	}
	if (nIndex < 0)
	{
		FILE *pFile = fopen (rPath.c_str (), "rb");
		if (pFile == 0)
		{
			m_Message = "Cannot open " + rPath;
			return -1;
		}
		fseek (pFile, 0, SEEK_END);
		Game.nBytes = (unsigned) ftell (pFile);
		fclose (pFile);
		Game.bSave = false;
		Game.nStates = 0;
		Game.bTagMarked = false;
		m_Games.push_back (Game);
		BuildEntries ();
		nIndex = (int) m_Games.size () - 1;
	}
	m_Message.clear ();
	if (!Load ((unsigned) nIndex))
	{
		return -1;
	}
	m_nSelected = nIndex;
	m_State = StateGame;
	m_nBars = 2;
	m_Input.SetPadKeys (FALSE);
	return nIndex;
}

void CEmuKernel::SaveBattery (boolean bForce)
{
	if (m_nLoaded < 0 || m_pMachine->battery == 0)
	{
		return;
	}
	size_t nLen = 0;
	uint8_t *pRam = m_pMachine->battery (&nLen);
	if (pRam == 0 || nLen == 0)
	{
		return;
	}
	const u32 nCrc = emu_crc32 (0, pRam, nLen);
	if (nCrc == m_nBatteryCrc && !bForce)
	{
		return;
	}
	const u64 nStart = CTimer::GetClockTicks64 ();
	FILE *pFile = fopen (Path (m_Games[m_nLoaded], BatteryExt ()).c_str (), "wb");
	if (pFile != 0)
	{
		fwrite (pRam, 1, nLen, pFile);
		fclose (pFile);
		m_nBatteryCrc = nCrc;
		m_Games[m_nLoaded].bSave = true;
		m_Entries[m_nLoaded].bSave = true;
		m_Logger.Write (From, LogNotice, "battery RAM saved (%u bytes, %u ms)", (unsigned) nLen, (unsigned) ((CTimer::GetClockTicks64 () - nStart) / 1000));
	}
}

void CEmuKernel::Unload (void)
{
	if (m_nLoaded < 0)
	{
		return;
	}
	SaveBattery (FALSE);
	m_pMachine->unload ();
	free (m_pRom);
	m_pRom = 0;
	m_nLoaded = -1;
}

boolean CEmuKernel::Load (unsigned nGame)
{
	if (nGame >= m_Games.size ())
	{
		return FALSE;
	}
	Unload ();
	const TGameFile &rGame = m_Games[nGame];
	TakeGameRows (Path (rGame, rGame.Ext.c_str ()));	// RaspMetal: its own rows' values
	esp_err_t nTaken = ESP_ERR_NOT_SUPPORTED;		// RaspMetal: a game taken by its path
	if (m_pMachine->load_path != 0)
	{
		ApplyMachineRows ();
		nTaken = m_pMachine->load_path (rGame.Name.c_str (), Path (rGame, rGame.Ext.c_str ()).c_str (),
						 rGame.Ext.c_str ());
		if (nTaken != ESP_OK && nTaken != ESP_ERR_NOT_SUPPORTED)
		{
			const char *pWhy = m_pMachine->load_error != 0 ? m_pMachine->load_error () : 0;	// METALSTATION: as load's, below
			m_Message = pWhy != 0 ? std::string (pWhy) : "Not a game for this machine: " + rGame.Name;
			return FALSE;
		}
	}
	FILE *pFile = nTaken == ESP_OK ? 0 : fopen (Path (rGame, rGame.Ext.c_str ()).c_str (), "rb");
	if (nTaken == ESP_OK)
	{
		// taken: no copy in memory
	}
	else
	{
		if (pFile == 0)
		{
			m_Message = "Cannot open " + rGame.Name;
			return FALSE;
		}
		m_pRom = (uint8_t *) malloc (rGame.nBytes < 0x4000 ? 0x4000 : rGame.nBytes);
		const size_t nRead = m_pRom != 0 ? fread (m_pRom, 1, rGame.nBytes, pFile) : 0;
		fclose (pFile);
		if (nRead != rGame.nBytes)
		{
			free (m_pRom);
			m_pRom = 0;
			m_Message = "Cannot read " + rGame.Name;
			return FALSE;
		}
		ApplyMachineRows ();
		if (m_pMachine->load (rGame.Name.c_str (), m_pRom, rGame.nBytes) != ESP_OK)
		{
			free (m_pRom);
			m_pRom = 0;
			const char *pWhy = m_pMachine->load_error != 0 ? m_pMachine->load_error () : 0;	// RaspMetal
			m_Message = pWhy != 0 ? std::string (pWhy) : "Not a game for this machine: " + rGame.Name;
			return FALSE;
		}
	}
	m_nLoaded = (int) nGame;

	// its battery RAM from the card
	m_nBatteryCrc = 0;
	size_t nLen = 0;
	uint8_t *pRam = m_pMachine->battery != 0 ? m_pMachine->battery (&nLen) : 0;
	if (pRam != 0 && nLen != 0)
	{
		FILE *pSave = fopen (Path (rGame, BatteryExt ()).c_str (), "rb");
		if (pSave != 0)
		{
			fread (pRam, 1, nLen, pSave);
			fclose (pSave);
		}
		m_nBatteryCrc = emu_crc32 (0, pRam, nLen);
	}
	m_nLastSave = CTimer::GetClockTicks64 ();

	for (int i = 0; i < 256; i++)
	{
		s_Lut[i] = Colour ((uint8_t) i);
	}
	m_nFrames = m_nLate = 0;
	m_Sound.ResetStats ();
	m_nFrameUsSum = 0;
	m_nFrameUsMax = 0;
	m_nDrawUsSum = 0;
	m_nDrawUsMax = 0;
	m_nDraws = 0;
	m_Logger.Write (From, LogNotice, "loaded %s (%u bytes, %s)", rGame.Name.c_str (), rGame.nBytes,
			m_pMachine->pal () ? "50 Hz" : "60 Hz");
	SaveSettings ();
	m_nLastVSync = 0;	// RaspMetal: the load's own time is not counted as late frames

	return TRUE;
}

void CEmuKernel::CollectPads (uint8_t Pads[EMU_PADS])
{
	memset (Pads, 0, EMU_PADS);
	const uint8_t South = m_bInvert ? EMU_PAD_A : EMU_PAD_B, East = m_bInvert ? EMU_PAD_B : EMU_PAD_A;

	// the keyboard (the ESP32 version's layout): arrows or WASD, Z C N south, X V M east,
	// Enter Start, Tab and Space Select
	uint8_t k = 0;
	if (m_Input.IsDown (RMKeyUp) || m_Input.IsDown ('w'))		k |= EMU_PAD_UP;
	if (m_Input.IsDown (RMKeyDown) || m_Input.IsDown ('s'))		k |= EMU_PAD_DOWN;
	// RaspMetal: with Ctrl held the arrows are keys of their own; still the directions here
	if (m_Input.IsDown (RMKeyLeft) || m_Input.IsDown (RMKeyCtrlLeft) || m_Input.IsDown ('a'))	k |= EMU_PAD_LEFT;
	if (m_Input.IsDown (RMKeyRight) || m_Input.IsDown (RMKeyCtrlRight) || m_Input.IsDown ('d'))	k |= EMU_PAD_RIGHT;
	if (m_Input.IsDown ('z') || m_Input.IsDown ('c') || m_Input.IsDown ('n'))	k |= South;
	if (m_Input.IsDown ('x') || m_Input.IsDown ('v') || m_Input.IsDown ('m'))	k |= East;
	if (m_Input.IsDown (RMKeyEnter))				k |= EMU_PAD_START;
	if (m_Input.IsDown (RMKeyTab) || m_Input.IsDown (' '))		k |= EMU_PAD_SELECT;
	if (m_pMachine->keyboard_own)			// RaspMetal: the machine reads the keyboard itself
	{
		k = 0;
	}

	// the pads on joypads 1-4: d-pad or left stick; south and west, east and north; Start, Select
	for (unsigned i = 0; i < 4 && i < EMU_PADS; i++)
	{
		unsigned b;
		int x, y;
		if (!m_Input.GetPad (i, &b, &x, &y))
		{
			continue;
		}
		uint8_t p = 0;
		if ((b & GamePadButtonUp) || y < -64)			p |= EMU_PAD_UP;
		if ((b & GamePadButtonDown) || y > 64)			p |= EMU_PAD_DOWN;
		if ((b & GamePadButtonLeft) || x < -64)			p |= EMU_PAD_LEFT;
		if ((b & GamePadButtonRight) || x > 64)			p |= EMU_PAD_RIGHT;
		if (b & (GamePadButtonA | GamePadButtonX))		p |= South;
		if (b & (GamePadButtonB | GamePadButtonY))		p |= East;
		if (b & GamePadButtonStart)				p |= EMU_PAD_START;
		if (b & GamePadButtonSelect)				p |= EMU_PAD_SELECT;
		Pads[i] |= p;
	}

	// RaspMetal (the ESP32 version's keyboard_free): the keyboard on the first joypad without a pad
	// (four pads and the keyboard: five players), else on joypad 1
	unsigned nKeyboard = 0;
	if (m_pMachine->keyboard_free)
	{
		unsigned b;
		int x, y;
		while (nKeyboard < 4 && m_Input.GetPad (nKeyboard, &b, &x, &y))
		{
			nKeyboard++;
		}
		if (nKeyboard >= EMU_PADS)
		{
			nKeyboard = 0;
		}
	}
	Pads[nKeyboard] |= k;
}

// RaspMetal: a six-button machine's pads (EMU_PAD6_*, the Mega Drive's order), laid out for these games. The keyboard
// on joypad 1: the arrows the d-pad (W A S D are buttons here), Z X C the
// A B C, A S D the X Y Z, Enter Start, Tab Mode. The pads on joypads 1-4: the d-pad or left stick; west
// A, south B, east C (the bottom row); LB X, north Y, RB Z (the top row); Select Mode, Start Start.
void CEmuKernel::CollectPads6 (uint16_t Pads[EMU_PADS])
{
	memset (Pads, 0, sizeof (uint16_t) * EMU_PADS);

	uint16_t k = 0;
	if (m_Input.IsDown (RMKeyUp))		k |= EMU_PAD6_UP;
	if (m_Input.IsDown (RMKeyDown))		k |= EMU_PAD6_DOWN;
	if (m_Input.IsDown (RMKeyLeft) || m_Input.IsDown (RMKeyCtrlLeft))	k |= EMU_PAD6_LEFT;
	if (m_Input.IsDown (RMKeyRight) || m_Input.IsDown (RMKeyCtrlRight))	k |= EMU_PAD6_RIGHT;
	if (m_Input.IsDown ('z'))		k |= EMU_PAD6_A;
	if (m_Input.IsDown ('x'))		k |= EMU_PAD6_B;
	if (m_Input.IsDown ('c'))		k |= EMU_PAD6_C;
	if (m_Input.IsDown ('a'))		k |= EMU_PAD6_X;
	if (m_Input.IsDown ('s'))		k |= EMU_PAD6_Y;
	if (m_Input.IsDown ('d'))		k |= EMU_PAD6_Z;
	if (m_Input.IsDown (RMKeyEnter))	k |= EMU_PAD6_START;
	if (m_Input.IsDown (RMKeyTab))		k |= EMU_PAD6_MODE;
	if (m_pMachine->keyboard_own)		// RaspMetal: the machine reads the keyboard itself
	{
		k = 0;
	}
	Pads[0] |= k;

	for (unsigned i = 0; i < 4 && i < EMU_PADS; i++)
	{
		unsigned b;
		int x, y;
		if (!m_Input.GetPad (i, &b, &x, &y))
		{
			continue;
		}
		uint16_t p = 0;
		if ((b & GamePadButtonUp) || y < -64)		p |= EMU_PAD6_UP;
		if ((b & GamePadButtonDown) || y > 64)		p |= EMU_PAD6_DOWN;
		if ((b & GamePadButtonLeft) || x < -64)		p |= EMU_PAD6_LEFT;
		if ((b & GamePadButtonRight) || x > 64)		p |= EMU_PAD6_RIGHT;
		if (b & GamePadButtonX)				p |= EMU_PAD6_A;
		if (b & GamePadButtonA)				p |= EMU_PAD6_B;
		if (b & GamePadButtonB)				p |= EMU_PAD6_C;
		if (b & GamePadButtonLB)			p |= EMU_PAD6_X;
		if (b & GamePadButtonY)				p |= EMU_PAD6_Y;
		if (b & GamePadButtonRB)			p |= EMU_PAD6_Z;
		if (b & GamePadButtonSelect)			p |= EMU_PAD6_MODE;
		if (b & GamePadButtonStart)			p |= EMU_PAD6_START;
		Pads[i] |= p;
	}
}

void CEmuKernel::PushSound (unsigned nOutFrames)
{
	int n = 0;
	if (m_pMachine->samples_stereo != 0)		// RaspMetal: stereo frames
	{
		const int16_t *pFrames = m_pMachine->samples_stereo (&n);
		m_Sound.PushFrame (pFrames, n, nOutFrames, 2);
		return;
	}
	const int16_t *pIn = m_pMachine->samples (&n);
	m_Sound.PushFrame (pIn, n, nOutFrames);		// rmsound: stretched, the servo, the test tone
}

void CEmuKernel::RunFrame (void)
{
	// RaspMetal (every machine): TIMING MACHINE runs a game at its
	// own rate, VIDEO at the display's
	const boolean bPal = m_pMachine->pal ();
	const boolean bOwn = m_bOwnTiming;
	// a 50 Hz game at its own speed on a 60 Hz display: five frames in six syncs, the sixth shown twice
	if (!m_bDisplay50 && bPal && bOwn && m_nVSyncs % 6 == 5)
	{
		return;
	}
	// RaspMetal: a 60 Hz game at its own speed on a 50 Hz display: six frames in five syncs, two run in
	// the fifth (only the second shown)
	const unsigned nRuns = bOwn && m_bDisplay50 && !bPal && m_nVSyncs % 5 == 4 ? 2 : 1;
	// its samples last as long as the frame is shown: one sync, or 1.2 at 50 Hz (a 50 Hz display's field is 1/50 s
	// for every game); the game's own frame (MACHINE) or the display's (VIDEO)
	const unsigned nOut = bOwn ? (bPal ? AUDIO_HZ / 50 : AUDIO_HZ / 60) : (m_bDisplay50 ? AUDIO_HZ / 50 : AUDIO_HZ / 60);

	for (unsigned nRun = 0; nRun < nRuns; nRun++)
	{
		uint8_t Pads[EMU_PADS];
		uint16_t Pads6[EMU_PADS];		// RaspMetal: a six-button machine's
		if (m_pMachine->frame6 != 0)
		{
			CollectPads6 (Pads6);
		}
		else
		{
			CollectPads (Pads);
		}
		s_bFrameShown = nRun + 1 == nRuns;		// RaspMetal: the first of two isn't shown
		const u64 nStart = CTimer::GetClockTicks64 ();
		if (m_pMachine->frame6 != 0)
		{
			m_pMachine->frame6 (Pads6);
		}
		else
		{
			m_pMachine->frame (Pads);
		}
		const unsigned nUs = (unsigned) (CTimer::GetClockTicks64 () - nStart);
		m_nFrames++;
		m_nFrameUsSum += nUs;
		if (nUs > m_nFrameUsMax)
		{
			m_nFrameUsMax = nUs;
		}
		PushSound (nOut);
	}
	s_bFrameShown = TRUE;

	const unsigned nBack = 1 - m_nShown;
	// RaspMetal: a game that changes its width gets its bars again (X3: 768 and 960)
	const TEmuGame G = Game ();
	if (G.nWidth != m_nGameWidth || (m_pMachine->picture_size != 0 && G.nHeight != m_nGameHeight))
	{
		m_nGameWidth = G.nWidth;
		m_nGameHeight = G.nHeight;
		m_nBars = 2;
	}
	if ((m_pMachine->picture_size != 0 || AspectShown ()) && m_nFrameScale == 1)
	{
		ResizePicture (G, nBack);
	}
	const u64 nDrawStart = CTimer::GetClockTicks64 ();
	if (m_nFrameScale == 1)			// RaspMetal: the Pi 3's and 4's INTEGER: the frame as it is, the HVS scales it
	{
		EmuCopyGame (m_Frame[nBack], G, m_HVSKernel == CRMVideo::PlaneChosen ? 2 : 1);
		m_nPicW = AspectShown () ? (int) m_nHVSOutW : G.nWidth;
	}
	else
	{
		m_nPicW = EmuDrawGame (m_Frame[nBack], G, GameScale (), m_nBars > 0);	// RaspMetal: its width
	}
	const unsigned nDrawUs = (unsigned) (CTimer::GetClockTicks64 () - nDrawStart);	// RaspMetal
	m_nDrawUsSum += nDrawUs;
	m_nDraws++;
	s_nDrawUsLately = nDrawUs > s_nDrawUsLately ? nDrawUs : s_nDrawUsLately - (s_nDrawUsLately - nDrawUs) / 16;
	if (nDrawUs > m_nDrawUsMax)
	{
		m_nDrawUsMax = nDrawUs;
	}
	if (m_nBars > 0)
	{
		m_nBars--;
	}
	if (m_bOsd)				// RaspMetal
	{
		const u64 nOsd0 = CTimer::GetClockTicks64 ();
		DrawOsd (nBack);
		const unsigned nOsdUs = (unsigned) (CTimer::GetClockTicks64 () - nOsd0);
		m_nOsdDrawUsMax = nOsdUs > m_nOsdDrawUsMax ? nOsdUs : m_nOsdDrawUsMax;
		m_nOsdDrawUsSum += nOsdUs;
		m_nOsdDraws++;
	}
	if (m_nToastUntil != 0)			// RaspMetal
	{
		DrawToast (nBack);
	}
	ShowFrame (nBack);

	if (CTimer::GetClockTicks64 () - m_nLastSave > SAVE_EVERY_US)
	{
		m_nLastSave = CTimer::GetClockTicks64 ();
		SaveBattery (FALSE);
	}
}

// RaspMetal: the games' own rows. <dir>/games.txt: "<row> <value> <card path>" a line, the row
// counted from 1 (as settings.txt's setting=, setting2=), only values other than the row's default
std::string CEmuKernel::GameNow (void) const
{
	return m_nLoaded >= 0 ? Path (m_Games[m_nLoaded], m_Games[m_nLoaded].Ext.c_str ()) : m_LastPath;
}

void CEmuKernel::TakeGameRows (const std::string &rPath)
{
	for (int k = 0; k < m_nMachineRows; k++)
	{
		if (!(m_MachineRow[k].flags & EMU_ROW_PER_GAME)) continue;
		m_nRowValue[k] = m_MachineRow[k].default_value;
		for (const TGameRow &r : m_GameRows)
		{
			if (r.nRow == k && r.Path == rPath && r.nValue >= 0 && r.nValue < m_MachineRow[k].values) m_nRowValue[k] = r.nValue;
		}
	}
}

void CEmuKernel::RememberRow (int k)
{
	const std::string Game = GameNow ();
	if (!(m_MachineRow[k].flags & EMU_ROW_PER_GAME) || Game.empty ()) return;
	for (size_t i = 0; i < m_GameRows.size (); )
	{
		if (m_GameRows[i].nRow == k && m_GameRows[i].Path == Game) m_GameRows.erase (m_GameRows.begin () + (long) i);
		else i++;
	}
	if (m_nRowValue[k] != m_MachineRow[k].default_value) m_GameRows.push_back ({Game, k, m_nRowValue[k]});
	SaveGameRows ();
}

void CEmuKernel::LoadGameRows (void)
{
	m_GameRows.clear ();
	FILE *pFile = fopen (OwnFile ("games.txt").c_str (), "r");
	if (pFile == 0) return;
	char Line[400];
	while (fgets (Line, sizeof Line, pFile) != 0 && m_GameRows.size () < 4000)
	{
		Line[strcspn (Line, "\r\n")] = '\0';
		int nRow = 0, nValue = 0, nAt = 0;
		if (Line[0] == '#' || sscanf (Line, "%d %d %n", &nRow, &nValue, &nAt) != 2 || nAt == 0 || Line[nAt] == '\0') continue;
		if (nRow >= 1 && nRow <= EMU_MACHINE_ROWS) m_GameRows.push_back ({Line + nAt, nRow - 1, nValue});
	}
	fclose (pFile);
}

void CEmuKernel::SaveGameRows (void)
{
	FILE *pFile = fopen (OwnFile ("games.txt").c_str (), "w");
	if (pFile == 0) return;
	fprintf (pFile, "# RetroMetal emu_platform: the games' own rows: row value path\n");
	for (const TGameRow &r : m_GameRows) fprintf (pFile, "%d %d %s\n", r.nRow + 1, r.nValue, r.Path.c_str ());
	fclose (pFile);
}

int CEmuKernel::SavedRowValue (int k) const
{
	if (k >= m_nMachineRows) return 0;
	return (m_MachineRow[k].flags & EMU_ROW_PER_GAME) ? m_MachineRow[k].default_value : m_nRowValue[k];
}

// RaspMetal: every machine row's value to the machine (at boot, before each game)
void CEmuKernel::ApplyMachineRows (void)
{
	for (int k = 0; k < m_nMachineRows; k++)
	{
		if (m_MachineRow[k].set != 0) m_MachineRow[k].set (m_nRowValue[k]);
	}
}

void CEmuKernel::BuildMenu (void)
{
	m_nRows = 0;
	char Buffer[64];
	const int *pOrder = m_pMachine->ui != 0 ? s_UIMenuOrder : s_MenuOrder;
	const int nOrder = m_pMachine->ui != 0 ? sizeof s_UIMenuOrder / sizeof s_UIMenuOrder[0]
					       : sizeof s_MenuOrder / sizeof s_MenuOrder[0];
	const int nCaps = m_pMachine->menu_caps != 0 ? m_pMachine->menu_caps () : EMU_CAP_STATES;
	for (int k = 0; k < nOrder; k++)
	{
		const int item = pOrder[k];
		const char *pLabel = 0;
		m_Values[item].clear ();
		bool bValue = true;
		switch (item)
		{
		case MenuContinue:	pLabel = "CONTINUE";	bValue = false;	break;
		case MenuSave:
		case MenuLoad:
		{
			if (!(nCaps & EMU_CAP_STATES)) continue;	// RaspMetal: none now (NextZXOS)
			pLabel = item == MenuSave ? "SAVE STATE" : "LOAD STATE";
			// RaspMetal: the slot's file looked for on the card once per slot, not at every redraw (two opens
			// were 9 ms of each menu redraw on the 3B+); again when the menu opens or a state is saved
			if (m_nStateChecked != m_nSlot)
			{
				m_bStateThere = false;
				if (m_nLoaded >= 0)
				{
					FILE *pState = fopen (Path (m_Games[m_nLoaded],
							std::string (StateExt ()).append (1, StateChar (m_nSlot)).c_str ()).c_str (), "rb");
					m_bStateThere = pState != 0;
					if (pState != 0)
					{
						fclose (pState);
					}
				}
				m_nStateChecked = m_nSlot;
			}
			const bool bThere = m_bStateThere;
			snprintf (Buffer, sizeof Buffer, "%c%s", StateChar (m_nSlot), bThere ? ", SAVED" : "");
			m_Values[item] = Buffer;
			break;
		}
		case MenuCrop:				// RaspMetal: F6
			if (!CropShown ()) continue;
			pLabel = "VIDEO CROP";	m_Values[item] = s_CropLabel[m_nCrop];	break;
		case MenuPicture:
			if (m_bTV) continue;		// the TV's picture is the console's own
			if (m_pMachine->tv_width) continue;	// RaspMetal: one picture
			pLabel = "VIDEO SCALING";	m_Values[item] = ScaleLabel (m_Scale);	break;	// once PICTURE,
										// once SCALING
		case MenuAspect:			// RaspMetal: the shape apart from the scaling
			if (!AspectShown ()) continue;
			pLabel = "ASPECT RATIO";	m_Values[item] = s_AspectLabel[m_Aspect];	break;
		case MenuPixels:
			// composite's game width: the console's own (2.5 samples a pixel) or whole samples (2)
			if (!m_bTV) continue;
			if (m_pMachine->small_picture)	// RaspMetal: two TV lines a row, or every row
			{
				pLabel = "VIDEO SCALING";	m_Values[item] = m_bSharp ? "FIT" : "2X";	break;
			}
			if (!PixelsDiffer ()) continue;	// the same picture either way (MetalNext's)
			pLabel = "PIXELS";	m_Values[item] = m_bSharp ? "SHARP" : "NATIVE";	break;
		case MenuTiming:			// RaspMetal (0049's addendum): TIMING, on every display
			pLabel = "TIMING";	m_Values[item] = s_TimingLabel[m_bOwnTiming ? 1 : 0];	break;
		case MenuVideo:		// the mode chosen (in the row on both outputs), Enter switches
			pLabel = "VIDEO MODE";	m_Values[item] = VideoValue ();	break;	// once VIDEO
		case MenuOsd:				// RaspMetal: the pads' way to the OSD (F11)
			pLabel = "OSD";		m_Values[item] = m_bOsd ? "ON" : "OFF";	break;
		case MenuControls:			// RaspMetal: the machine's own page
			if (m_pMachine->ui == 0 || m_pMachine->ui->controls == 0) continue;
			pLabel = "CONTROLS";	bValue = false;	break;
		case MenuOutput:			// RaspMetal
			pLabel = "VIDEO OUTPUT";	m_Values[item] = OutputLabel (m_OutputPending);	break;	// once OUTPUT
		case MenuButtons:
			if (m_pMachine->frame6 != 0 || m_pMachine->picture_size != 0) continue;	// RaspMetal: six buttons, laid out; METALSTATION's own pads
			pLabel = "BUTTONS";	m_Values[item] = m_bInvert ? "INVERT" : "NORMAL";	break;
		case MenuDisc:			// METALSTATION
		{
			int nNow = 0;
			const int n = m_pMachine->discs != 0 && m_nLoaded >= 0 ? m_pMachine->discs (&nNow) : 0;
			if (n < 2) continue;
			m_nDisc = m_nDisc < 0 || m_nDisc >= n ? nNow : m_nDisc;
			snprintf (Buffer, sizeof Buffer, "%d of %d", m_nDisc + 1, n);
			pLabel = m_pMachine->disc_title != 0 ? m_pMachine->disc_title : "DISC";
			m_Values[item] = m_pMachine->disc_label != 0 ? m_pMachine->disc_label (m_nDisc) : Buffer;	break;
		}
		case MenuPalette:
			if (m_pMachine->palettes < 2) continue;
			pLabel = "PALETTE";	m_Values[item] = m_pMachine->palette_label (s_nPalette);	break;
		case MenuSetting:			// the machine's rows
		case MenuSetting2:
		case MenuSetting3:
		case MenuSetting4:
		{
			const int k = MenuMachineRow (item);
			if (k >= m_nMachineRows) continue;
			pLabel = m_MachineRow[k].label;	m_Values[item] = m_MachineRow[k].value_label (m_nRowValue[k]);	break;
		}
		case MenuGames:		pLabel = m_pMachine->ui != 0 ? "EXIT TO MENU" : "GAMES";	bValue = false;	break;
		case MenuReset:
			pLabel = "RESET";
			bValue = (nCaps & EMU_CAP_RESET_KINDS) != 0;	// RaspMetal: SOFT or HARD
			m_Values[item] = m_bResetHard ? "HARD" : "SOFT";
			break;
		case MenuNmi:
			if (!(nCaps & EMU_CAP_NMI)) continue;
			pLabel = "NMI";		bValue = false;	break;
		case MenuDrive:
			if (!(nCaps & EMU_CAP_DRIVE)) continue;
			pLabel = "DRIVE";	bValue = false;	break;
		case MenuExit:
			if (m_bStandalone) continue;		// RaspMetal: no launcher to go back to
			pLabel = "EXIT TO LAUNCHER";	bValue = false;	break;
		}
		m_RowItem[m_nRows] = item;
		m_Rows[m_nRows].pLabel = pLabel;
		m_Rows[m_nRows].pValue = bValue ? m_Values[item].c_str () : 0;
		m_nRows++;
	}
	if (m_nMenuSel >= m_nRows)
	{
		m_nMenuSel = 0;
	}
}

void CEmuKernel::MenuChange (int nDelta)
{
	switch (m_RowItem[m_nMenuSel])
	{
	case MenuSave:
	case MenuLoad:		m_nSlot = (m_nSlot - 1 + nDelta + 35) % 35 + 1;			break;
	case MenuPicture:	StepScale (nDelta);							return;
	case MenuCrop:		StepCrop (nDelta);							return;
	case MenuAspect:	StepAspect (nDelta);							return;
	case MenuTiming:	m_bOwnTiming = !m_bOwnTiming;						break;
	case MenuButtons:	m_bInvert = !m_bInvert;							break;
	case MenuReset:		m_bResetHard = !m_bResetHard;	m_bDirty = TRUE;			return;
	case MenuOutput:	StepOutput (nDelta);							return;
	case MenuOsd:		SetOsd (!m_bOsd);							return;
	case MenuPixels:	m_bSharp = !m_bSharp;	m_nBars = 2;					break;
	case MenuVideo:		StepVideo (nDelta);	return;		// Enter switches
	case MenuDisc:			// Enter inserts it
	{
		int nNow = 0;
		const int n = m_pMachine->discs (&nNow);
		m_nDisc = ((m_nDisc + nDelta) % n + n) % n;
		m_bDirty = TRUE;
		return;
	}
	case MenuPalette:
		s_nPalette = (s_nPalette + nDelta + m_pMachine->palettes) % m_pMachine->palettes;
		for (int i = 0; i < 256; i++) s_Lut[i] = Colour ((uint8_t) i);
		break;
	case MenuSetting:			// the machine's rows
	case MenuSetting2:
	case MenuSetting3:
	case MenuSetting4:
	{
		const int k = MenuMachineRow (m_RowItem[m_nMenuSel]);
		const emu_setting_t &rRow = m_MachineRow[k];
		m_nRowValue[k] = ((m_nRowValue[k] + nDelta) % rRow.values + rRow.values) % rRow.values;
		RememberRow (k);
		const char *pNote = rRow.set != 0 ? rRow.set (m_nRowValue[k]) : 0;
		m_Note = pNote != 0 ? pNote : "";
		break;
	}
	default:
		return;
	}
	SaveSettings ();
}

boolean CEmuKernel::MenuDo (void)
{
	switch (m_RowItem[m_nMenuSel])
	{
	case MenuOutput:
		DoOutput ();
		break;
	case MenuOsd:
		SetOsd (!m_bOsd);
		break;
	case MenuControls:			// RaspMetal: the machine's page over the menu, its first page
		m_bControls = TRUE;
		m_nControlsPage = 0;
		m_bDirty = TRUE;
		break;
	case MenuVideo:
		DoVideo ();
		break;
	case MenuContinue:
		m_State = StateGame;
		m_nBars = 2;
		break;
	case MenuDisc:
	{
		int nNow = 0;
		m_pMachine->discs (&nNow);
		if (m_nDisc == nNow) break;
		if (m_pMachine->insert_disc (m_nDisc))
		{
			m_Note.clear ();
			m_State = StateGame;
			m_nBars = 2;
			m_nLastVSync = 0;	// its time is not late frames
		}
		else
		{
			m_Note = "The disc can't be read";
		}
		m_nDisc = -1;
		break;
	}
	case MenuSave:
	{
		m_nStateChecked = -1;		// RaspMetal: the file now there

		const std::string File = Path (m_Games[m_nLoaded], std::string (StateExt ()).append (1, StateChar (m_nSlot)).c_str ());
		const int nResult = m_pMachine->state_save (File.c_str ());
		const boolean bOK = nResult == 0;
		// RaspMetal: ESP_ERR_NOT_SUPPORTED, no states for this game (MetalNext's full mode)
		m_Note = bOK ? "Saved: " + File : nResult == ESP_ERR_NOT_SUPPORTED ? std::string ("No states for this game")
									       : "Could not save " + File;
		Scan ();
		break;
	}
	case MenuLoad:
	{
		const std::string File = Path (m_Games[m_nLoaded], std::string (StateExt ()).append (1, StateChar (m_nSlot)).c_str ());
		const int nResult = m_pMachine->state_load (File.c_str ());
		const boolean bOK = nResult == 0;
		if (bOK)
		{
			for (int i = 0; i < 256; i++) s_Lut[i] = Colour ((uint8_t) i);
			m_State = StateGame;
			m_nBars = 2;
			m_nLastVSync = 0;	// RaspMetal: the state's load is not late frames
		}
		m_Note = bOK ? "" : nResult == ESP_ERR_NOT_SUPPORTED ? std::string ("No states for this game") : "No state " + File;
		break;
	}
	case MenuGames:
		if (m_pMachine->ui != 0)	// RaspMetal: EXIT TO MENU, asked once more; the game stopped
		{
			if (m_nConfirm != MenuGames)
			{
				m_nConfirm = MenuGames;
				m_Note = "ENTER again: stop " + m_Games[m_nLoaded].Name;
				break;
			}
			m_nConfirm = -1;
			m_Note.clear ();
			Unload ();
			m_Message.clear ();
		}
		m_State = StatePicker;
		break;
	case MenuReset:
	{
		if (m_nConfirm != MenuReset)	// RaspMetal: asked once more, a game being lost
		{
			const int nKinds = m_pMachine->menu_caps != 0 ? m_pMachine->menu_caps () : 0;
			m_nConfirm = MenuReset;
			m_Note = (nKinds & EMU_CAP_RESET_KINDS) != 0 ? (m_bResetHard ? "ENTER again: hard reset" : "ENTER again: soft reset")
								    : "ENTER again: reset the game";
			break;
		}
		m_nConfirm = -1;
		m_Note.clear ();
		const int nCaps = m_pMachine->menu_caps != 0 ? m_pMachine->menu_caps () : 0;
		if ((nCaps & EMU_CAP_RESET_KINDS) && m_pMachine->button != 0)	// RaspMetal
		{
			m_pMachine->button (m_bResetHard ? EMU_BUTTON_HARD_RESET : EMU_BUTTON_SOFT_RESET);
		}
		else
		{
			m_pMachine->reset ();
		}
		m_State = StateGame;
		m_nBars = 2;
		break;
	}
	case MenuNmi:
	case MenuDrive:			// RaspMetal (114): pressed as the game resumes
		if (m_pMachine->button != 0)
		{
			m_pMachine->button (m_RowItem[m_nMenuSel] == MenuNmi ? EMU_BUTTON_NMI : EMU_BUTTON_DRIVE);
		}
		m_State = StateGame;
		m_nBars = 2;
		break;
	case MenuExit:
		if (m_nLoaded >= 0 && m_nConfirm != MenuExit)	// RaspMetal: asked once more while a game runs
		{
			m_nConfirm = MenuExit;
			m_Note = "ENTER again: exit to the launcher";
			break;
		}
		m_nConfirm = -1;
		return TRUE;
	default:
		MenuChange (1);
		break;
	}

	return FALSE;
}

// The game's scale: the menu's PICTURE on HDMI, PIXELS on composite
TEmuScale CEmuKernel::GameScale (void) const
{
	if (m_pMachine->picture_size != 0)	// RaspMetal
	{
		return !m_bTV ? EmuScaleFull43 : CRMVideo::IsInterlaced () ? EmuScaleTVFullI : EmuScaleTVFull;
	}
	if (!m_bTV && m_Scale == EmuScaleHW2 && m_nFrameScale == 0
	    && (m_State != StateGame || (AspectShown () && m_bHVSFailed)))
	{
		return EmuScaleFiltered;	// RaspMetal: HW 2X / 3X behind the menu, at the display's size
	}
	if (m_bTV && m_pMachine->small_picture)	// RaspMetal
	{
		return m_bSharp ? EmuScaleFit : EmuScaleTV2;
	}
	if (m_bTV && ScreenRows (m_pMachine) > EMU_SCREEN_H)
	{
		return EmuScaleTVSharp;		// RaspMetal: the Next's 360 pixels 2 samples each, the TV's 720
	}
	return m_bTV ? (m_bSharp ? EmuScaleTVSharp : EmuScaleTV)
			    : m_pMachine->tv_width ? EmuScale43 : m_Scale;	// RaspMetal
}

// RaspMetal: the machine's frame as drawn: its width this frame (screen_width; 256 if it has
// none), up to EMU_RGB_W (352) for a 32-bit frame and 352 for bytes; RaspMetal: in half pixels (half_pixels: the
// Next's 640), up to twice that
TEmuGame CEmuKernel::Game (void) const
{
	if (m_pMachine->picture_size != 0)	// RaspMetal
	{
		int w = 0, h = 0;
		m_pMachine->picture_size (&w, &h);
		w = w < 1 ? 320 : w > m_pMachine->picture_max_w ? m_pMachine->picture_max_w : w;
		h = h < 1 ? 240 : h > m_pMachine->picture_max_h ? m_pMachine->picture_max_h : h;
		return {emu_framebuffer (), m_pMachine->pitch, w, h, s_Lut, true, 0, 0, false};
	}
	const int nMax = m_pMachine->half_pixels ? 2 * EMU_HALF_W : m_pMachine->rgb32 ? EMU_RGB_W : 352;	// the Next's 720
	int nWidth = m_pMachine->screen_width != 0 ? m_pMachine->screen_width () : 0;
	if (nWidth <= 0)
	{
		nWidth = EMU_SCREEN_W;
	}
	if (nWidth > nMax)
	{
		nWidth = nMax;
	}
	TEmuGame G = {emu_framebuffer (), m_pMachine->pitch, nWidth, ScreenRows (m_pMachine), s_Lut, m_pMachine->rgb32, 0, 0,
		      m_pMachine->half_pixels};
	if (m_pMachine->pixel_shape != 0)		// RaspMetal: the pixel's shape at this width
	{
		m_pMachine->pixel_shape (nWidth, &G.nShapeNum, &G.nShapeDen);
	}
	const int nCrop = s_CropRows[m_nCrop];
	if (CropShown () && nCrop != 0 && nCrop < G.nHeight)	// RaspMetal: VIDEO CROP, the middle rows
	{
		G.pPixels += (intptr_t) ((G.nHeight - nCrop) / 2) * G.nPitch;
		G.nHeight = nCrop;
	}
	if (AspectShown ())				// RaspMetal
	{
		EmuSetAspect (&G, m_Aspect);
	}

	return G;
}

// RaspMetal: the PIXELS row only where it changes something: this game's NATIVE and SHARP widths
// (EmuTVWidth: the Master System's 256 pixels 640 and 512 samples; MetalNext's 320 pixels 640 both)
boolean CEmuKernel::PixelsDiffer (void) const
{
	if (m_pMachine->picture_size != 0 || ScreenRows (m_pMachine) > EMU_SCREEN_H)	// one picture
	{
		return FALSE;		// the Next's 360 pixels 720 samples, SHARP's (GameScale)
	}
	const TEmuGame G = Game ();
	return EmuTVWidth (G, EmuScaleTV) != EmuTVWidth (G, EmuScaleTVSharp);
}

// RaspMetal: VIDEO CROP and VIDEO SCALING, independent, changed at once (the rows, F6, F7)
boolean CEmuKernel::CropShown (void) const
{
	return !m_bTV && ScreenRows (m_pMachine) > EMU_SCREEN_H && !m_pMachine->small_picture;
}

// RaspMetal: a machine of 240 rows with a choice of picture (the NES, the PC Engine, the Master
// System), on HDMI 720p and 1080p
boolean CEmuKernel::AspectShown (void) const
{
	return    !m_bTV && ScreenRows (m_pMachine) <= EMU_SCREEN_H && !m_pMachine->small_picture && !m_pMachine->tv_width
	       && m_pMachine->picture_size == 0;
}

void CEmuKernel::StepAspect (int nDelta)
{
	m_Aspect = (TEmuAspect) ((m_Aspect + (nDelta < 0 ? -1 : 1) + EmuAspects) % EmuAspects);
	m_nBars = 2;
	m_bDirty = TRUE;
	SaveSettings ();
}

void CEmuKernel::StepCrop (int nDelta)
{
	m_nCrop = (m_nCrop + (nDelta < 0 ? -1 : 1) + CROPS) % CROPS;
	m_nBars = 2;
	m_bDirty = TRUE;
	SaveSettings ();
}

void CEmuKernel::StepScale (int nDelta)
{
	m_Scale = NextScale (nDelta < 0 ? -1 : 1);
	m_nBars = 2;
	m_bDirty = TRUE;
	SaveSettings ();
}

// The frame at the display's size, for the screens (HW 2X's and the HVS's frames are the game's)
void CEmuKernel::FullFrame (void)
{
#if RASPPI <= 4
	if (m_nFrameScale == 1)
	{
		CRMVideo::ClearHVSScale ();
	}
#endif
	m_nHVSOutW = 0;			// the Pi 5's frame at the display's size
	SetFrameBuffer (m_nFullW, m_nFullH);
	m_nFrameScale = 0;
}

unsigned CEmuKernel::HDMICurrent (void) const
{
	const unsigned nLines = CRMVideo::GetHDMILines (), nHz = CRMVideo::GetDisplayHz ();
	for (unsigned i = 0; i < HDMI_MODES; i++)
	{
		if (s_HDMIModes[i].nLines == nLines && s_HDMIModes[i].nHz == nHz)
		{
			return i;
		}
	}

	return 0;
}

// RaspMetal: settings.txt's picture= as a scale this machine offers (the old TV and 4:3 are AREA, WHOLE and
// X3 INTEGER)
TEmuScale CEmuKernel::ScaleSetting (const char *pName) const
{
	if (m_pMachine->small_picture)				// RaspMetal
	{
		return strcmp (pName, "filtered") == 0 ? EmuScaleFiltered : EmuScaleInteger;
	}
	if (strcmp (pName, "crop") == 0)	return EmuScaleInteger;	// with CROP 240P (LoadSettings)
	if (strcmp (pName, "integer") == 0)	return EmuScaleInteger;
	if (strcmp (pName, "filtered") == 0)	return EmuScaleFiltered;
	if (strcmp (pName, "hw2") == 0 || strcmp (pName, "hw3") == 0)	return EmuScaleHW2;	// kept with AREA the default
	if (   ScreenRows (m_pMachine) <= EMU_SCREEN_H
	    && (strcmp (pName, "whole") == 0 || strcmp (pName, "x3") == 0))	return EmuScaleInteger;
	return TALL_DEFAULT;			// none or unknown (the Pi 5's old INTEGER-only names too)
}

// RaspMetal: the PICTURE row's value nDelta (+1, -1) from the current one, in its machine's list
TEmuScale CEmuKernel::NextScale (int nDelta) const
{
	const boolean bSmall = m_pMachine->small_picture;	// RaspMetal
	const TEmuScale *pList = bSmall ? s_SmallScales : s_TallScales;
	const int n = bSmall ? SMALL_SCALES : TALL_SCALES;
	int i = 0;
	while (i < n && pList[i] != m_Scale)
	{
		i++;
	}
	if (i == n)
	{
		i = 0;
	}

	return pList[((i + nDelta) % n + n) % n];
}

const char *CEmuKernel::ScaleLabel (TEmuScale Scale) const
{
	return s_GameScaleLabel[Scale];
}

// V the next mode (composite's standards, or HDMI's 50 and 60 Hz), I the scan, Enter within 10 s keeps
// it (rmvideo's chooser): in the picker and the menu, never during a game (the keyboard may be
// its joypad there). Not on a machine with its own screens (SETTINGS and the menu have VIDEO,
// so MetalNext has no V): there rmvideo only answers its question after a switch
boolean CEmuKernel::VideoKey (unsigned nKey)
{
	boolean bReboot = FALSE;
	const boolean bTaken = CRMVideo::Key (nKey, m_State != StateGame && m_pMachine->ui == 0, &bReboot);
	if (bReboot)
	{
		m_bVideoReboot = TRUE;
	}
	if (bTaken)
	{
		m_bDirty = TRUE;
	}

	return bTaken;
}

void CEmuKernel::HandleKey (unsigned nKey)
{
	if (VideoKey (nKey))
	{
		return;
	}
	// RaspMetal: F6 VIDEO CROP, F7 VIDEO SCALING, at once, in the game and the menu
	// (fkeys_own: in the menu only, the game's F6 and F7 being the machine's)
	if ((nKey == RMKeyF1 + 5 || nKey == RMKeyF1 + 6) && (m_State == StateMenu || (m_State == StateGame && !m_pMachine->fkeys_own))
	    && (CropShown () || (AspectShown () && nKey == RMKeyF1 + 6)))	// F7 alone
	{
		if (nKey == RMKeyF1 + 5)
		{
			StepCrop (1);
		}
		else
		{
			StepScale (1);
		}
		if (m_State == StateGame)		// the toast (the keys only; the menu's rows show the values)
		{
			m_ToastTitle = nKey == RMKeyF1 + 5 ? "CROP" : "SCALING";
			m_ToastValue = nKey == RMKeyF1 + 5 ? s_CropLabel[m_nCrop] : ScaleLabel (m_Scale);
			m_nToastUntil = CTimer::GetClockTicks64 () + 1000000;
			m_pToastImageFont = 0;
		}
		return;
	}
	switch (m_State)
	{
	case StateGame:
		if (nKey == RMKeyF1 + 10 && (!m_pMachine->fkeys_own || m_pMachine->f11_osd))	// RaspMetal: F11, the OSD (fkeys_own: the machine's)
		{
			SetOsd (!m_bOsd);
			return;
		}
		if ((nKey == RMKeyEscape && !m_pMachine->esc_own) || nKey == RMKeyF12)	// esc_own: Esc is the game's
		{
			SaveBattery (FALSE);
			m_State = StateMenu;
			m_nMenuSel = 0;
			m_bControls = FALSE;		// RaspMetal: the rows first, never a CONTROLS page left open
			ResetChoices ();		// the rows as set
			m_nDisc = -1;
			m_nStateChecked = -1;		// the state files looked for again (the link may have saved one)
			m_Note.clear ();
			m_Input.SetPadKeys (TRUE);
			m_bDirty = TRUE;
		}
		return;

	case StateMenu:
		if (m_bControls)		// RaspMetal: CONTROLS' pages; F12, Esc or Enter back to the menu
		{
			const int nPages = m_pMachine->outer != 0 ? m_pMachine->outer->ncontrols : m_pMachine->ui->nControlsPages;
			const int n = nPages > 0 ? nPages : 1;		// RaspMetal: every machine's own screens' pages
			switch (nKey)
			{
			case RMKeyLeft:		// RaspMetal: Left and Right, and the sections' keys
			case RMKeyPageUp:
			case RMKeyBackTab:
			case RMKeyCtrlLeft:	m_nControlsPage = (m_nControlsPage + n - 1) % n;	break;
			case RMKeyRight:
			case RMKeyPageDown:
			case RMKeyTab:
			case RMKeyCtrlRight:	m_nControlsPage = (m_nControlsPage + 1) % n;		break;
			case RMKeyEscape:
			case RMKeyF12:
			case RMKeyEnter:	m_bControls = FALSE;					break;
			default:		return;
			}
			m_bDirty = TRUE;
			return;
		}
		if (m_nConfirm >= 0 && (nKey != RMKeyEnter || m_RowItem[m_nMenuSel] != m_nConfirm))
		{
			m_nConfirm = -1;		// RaspMetal: anything else leaves the question
			m_Note.clear ();
			m_bDirty = TRUE;
		}
		switch (nKey)		// leaving a row or the menu: a mode chosen and not applied goes back
		{
		case RMKeyUp:		m_nMenuSel = (m_nMenuSel + m_nRows - 1) % m_nRows;	ResetChoices ();	break;
		case RMKeyDown:		m_nMenuSel = (m_nMenuSel + 1) % m_nRows;		ResetChoices ();	break;
		case RMKeyLeft:
		case RMKeyPageUp:	MenuChange (-1);					break;
		case RMKeyRight:
		case RMKeyPageDown:	MenuChange (1);						break;
		case RMKeyEnter:	m_bExit = MenuDo ();					break;
		case RMKeyEscape:
		case RMKeyF12:		m_State = StateGame;	m_nBars = 2;	ResetChoices ();	break;
		default:		return;
		}
		if (m_State == StateGame)
		{
			m_Input.SetPadKeys (FALSE);
		}
		m_bDirty = TRUE;
		return;

	case StatePicker:
	if (m_pMachine->ui != 0)		// RaspMetal: the machine's outer screen
	{
		m_InSaid.clear ();		// INPUT's line, until the next key
		m_NetSaid.clear ();		// NETWORK's
		TEmuUIAct Act;
		const int nAction = m_pMachine->ui->key (nKey, UIFrame (m_nShown), Act);
		if (   m_nRestartAsk != 0		// RESTART asked: anything but Enter on it again says no
		    && !(   nAction == EmuUISetting && Act.nRow >= 0 && Act.nRow < m_nSettings
			 && m_SettingKind[Act.nRow] == SetRestart && Act.nDelta == 0))
		{
			CancelRestart ();
		}
		if (   m_nExitAsk != 0		// EXIT asked: the same
		    && !(   nAction == EmuUISetting && Act.nRow >= 0 && Act.nRow < m_nSettings
			 && m_SettingKind[Act.nRow] == SetExit && Act.nDelta == 0))
		{
			CancelExit ();
		}
		if (nAction == EmuUIStart)
		{
			StartPath (Act.Start);
		}
		else if (nAction == EmuUISetting)
		{
			ChangeSetting (Act.nRow, Act.nDelta);
		}
		else if (nAction == EmuUIRun)
		{
			RunTool ();
		}
		else if (nAction == EmuUILeave)		// the selection left a row
		{
			ResetChoices ();
		}
		else if (nAction == EmuUILauncher && !m_bStandalone)	// Esc at the top, asked once more
		{
			m_Logger.Write (From, LogNotice, "exit to the launcher (Esc)");
			m_bExit = TRUE;
		}
		else if (nAction == EmuUIInput)		// INPUT's action (a pad moved, the layout, ASSIGN, a TEST)
		{
			const char *pSay = m_InHost.Apply (Act.Input, &m_InModel, &m_InState);
			if (pSay != 0) m_InSaid = pSay;
		}
#ifdef EMU_RMNET
		else if (nAction == EmuUINet)		// NETWORK's key, the launcher's code (rmnetui_pi)
		{
			m_NetHost.Key (Act.nNetKey);
			TakeNetHost ();
		}
#endif
		else if (   nAction == EmuUINone && m_InState.bShown && m_InState.View != RMInputMain
			 && m_InState.View != RMInputAssign)
		{
			return;			// a TEST's key: the TEST redraws itself, spaced (m_InHost.Frame)
		}
		m_bDirty = TRUE;
		return;
	}
	{
		const int nRows = EmuPickerRows (m_Surface[0], (*s_pFont));
		const int nGames = (int) m_Games.size ();
		switch (nKey)
		{
		case RMKeyUp:		m_nSelected--;		break;
		case RMKeyDown:		m_nSelected++;		break;
		case RMKeyPageUp:	m_nSelected -= nRows;	break;
		case RMKeyPageDown:	m_nSelected += nRows;	break;
		case RMKeyHome:		m_nSelected = 0;	break;
		case RMKeyEnd:		m_nSelected = nGames - 1;	break;
		case RMKeyEnter:
			m_Message.clear ();
			if (nGames > 0 && Load ((unsigned) m_nSelected))
			{
				m_State = StateGame;
				m_nBars = 2;
				m_Input.SetPadKeys (FALSE);
			}
			break;
		case RMKeyEscape:
			if (m_nLoaded >= 0)
			{
				m_State = StateGame;
				m_nBars = 2;
				m_Input.SetPadKeys (FALSE);
			}
			break;
		default:
			return;
		}
		if (m_nSelected >= nGames) m_nSelected = nGames - 1;
		if (m_nSelected < 0) m_nSelected = 0;
		m_bDirty = TRUE;
		return;
	}
	}
}

// RaspMetal: the settings a machine's own screens show: INPUT's own first (
//only BUTTONS, after rminputui's devices), then SETTINGS' (the output, the video, the picture, the timing, the palette,
// the machine's own, the link, the restart)
void CEmuKernel::BuildSettings (void)
{
	m_nSettings = 0;
	m_nInputSettings = 0;
	auto Add = [this] (int nKind, const char *pLabel, const std::string &rValue, const std::string &rNote, bool bChange,
			   bool bFollow, bool bGap, const std::string &rAsk = std::string ())
	{
		const int i = m_nSettings++;
		m_SettingKind[i] = nKind;
		m_SettingValue[i] = rValue;
		m_SettingNote[i] = rNote;
		m_SettingAsk[i] = rAsk;
		m_Settings[i] = {pLabel, m_SettingValue[i].c_str (), m_SettingNote[i].empty () ? 0 : m_SettingNote[i].c_str (),
				 bChange, bFollow, bGap, m_SettingAsk[i].empty () ? 0 : m_SettingAsk[i].c_str ()};
	};
	// The order: the video's rows, the link. the first group is INPUT's;
	// only the machine's own (BUTTONS), shown after rminputui's devices (the keyboards, the players)
	// RaspMetal (the drafts): the machine's own rows, as its menu's (none of them MetalNext's)
	if (m_pMachine->frame6 == 0 && m_pMachine->picture_size == 0)
	{
		Add (SetButtons, "BUTTONS", m_bInvert ? "INVERT" : "NORMAL", "swaps buttons 1 and 2", true, false, false);
	}
	// The machine's rows marked for INPUT (METALDORE's JOYSTICK SWAP), a per-game row's note its game
	std::string Game = GameNow ();
	Game = Game.substr (Game.rfind ('/') == std::string::npos ? 0 : Game.rfind ('/') + 1);
	Game = Game.substr (0, Game.rfind ('.'));
	for (int k = 0; k < m_nMachineRows; k++)
	{
		if (!(m_MachineRow[k].flags & EMU_ROW_INPUT)) continue;
		Add (k == 0 ? SetMachine : SetMachine2 + k - 1, m_MachineRow[k].label, m_MachineRow[k].value_label (m_nRowValue[k]),
		     !(m_MachineRow[k].flags & EMU_ROW_PER_GAME) ? "" : Game.empty () ? "each game its own" : "for " + Game,
		     true, false, false);
	}
	m_nInputSettings = m_nSettings;		// INPUT's rows end here
	Add (SetOutput, "VIDEO OUTPUT", OutputLabel (m_OutputPending), OutputNote (false), true, false, false, OutputAsk ());	// (once VIDEO OUTPUT, VIDEO MODE, VIDEO SCALING)
	//
	// VIDEO: the mode chosen in the row, the one shown in its note, the question in the
	// status line while it differs
	Add (SetVideo, "VIDEO MODE", VideoValue (), VideoChosen () ? "now " + VideoNow () : std::string (), true, false, false,
	     VideoAsk ());
	for (int i = 0; i < 2 && CRMVideo::HasCRTOffset (); i++)	// composite's picture moved at once, for every app
	{
		const int n = CRMVideo::GetCRTOffset (i == 1);
		const char *pWhere = i == 1 ? (n < 0 ? " up" : " down") : n < 0 ? " left" : " right";
		Add (i == 1 ? SetCRTV : SetCRTH, i == 1 ? "CRT V OFFSET" : "CRT H OFFSET", (n > 0 ? "+" : "") + std::to_string (n),
		     n != 0 ? std::to_string (n < 0 ? -n : n) + pWhere : std::string (), true, false, false);
	}
	if (m_bTV)		// the TV's frame's picture, on composite or HDMI 480p, 576p; only where NATIVE and SHARP differ
	{			// (not MetalNext's 320 pixels, 640 samples either way)
		if (PixelsDiffer ()) Add (SetPicture, "PIXELS", m_bSharp ? "SHARP" : "NATIVE", "scanline scaling", true, false, false);
	}
	else
	{
		if (CropShown ())		// the rows shown, F6; no note
		{
			Add (SetCrop, "VIDEO CROP", s_CropLabel[m_nCrop], "", true, false, false);
		}
		if (!m_pMachine->tv_width)	// one picture (the Mega Drive's): no row, as in the menu
		Add (SetPicture, "VIDEO SCALING", ScaleLabel (m_Scale), "image scaling mode", true, false, false);
		if (AspectShown ())
		{
			Add (SetAspect, "ASPECT RATIO", s_AspectLabel[m_Aspect],
			       m_Aspect == EmuAspectTV ? "the console's shape" : m_Aspect == EmuAspect43 ? "stretched to 4:3" : "square pixels",
			     true, false, false);
		}
	}
	// the machine's rate or the display's
	// the trade-off (they differ only where the display's rate isn't the program's)
	Add (SetTiming, "TIMING", s_TimingLabel[m_bOwnTiming ? 1 : 0],
	     m_bOwnTiming ? "true speed and sound, may judder" : "smooth motion, may run fast or slow", true, false, false);
	// HDMI's sound or the jack's, on HDMI with a board that has the jack (composite's is the
	// jack's); a display without sound gives the jack's whatever the row says
	const boolean bAudioOut = !m_bComposite && CRMSound::HasJack ();
	if (bAudioOut)
	{
		Add (SetAudioOut, "AUDIO OUTPUT", m_bJackChosen ? "JACK" : "HDMI",
		     m_bNoHDMISound && !m_bJackChosen ? "no HDMI sound: jack now" : "", true, false, true);
	}
	// the sound's output's gain, the machine's the default; above it, the warning in the
	// row and the status line; the channels for a stereo machine only
	{
		const boolean bJack = SoundOnJack ();
		const unsigned nGain = m_nGain[bJack ? 1 : 0], nDefault = DefaultGain (bJack);
		char Value[8];
		snprintf (Value, sizeof Value, "%uX", nGain);
		Add (SetGain, "AUDIO GAIN", Value, nGain == nDefault ? "default" : nGain > nDefault ? "warning: audio may clip" : "",
		     true, false, !bAudioOut, nGain > nDefault ? "warning: audio may clip" : "");
	}
	if (m_pMachine->samples_stereo != 0)
	{
		Add (SetChannels, "AUDIO CHANNELS", m_bMono ? "MONO" : "STEREO", m_bMono ? "both sides mixed" : "", true, false, false);
	}
	if (m_pMachine->palettes > 1)
	{
		Add (SetPalette, "PALETTE", m_pMachine->palette_label (s_nPalette), "", true, false, true);
	}
	for (int k = 0; k < m_nMachineRows; k++)	// the machine's rows (INPUT's above)
	{
		if (m_MachineRow[k].flags & EMU_ROW_INPUT) continue;
		Add (k == 0 ? SetMachine : SetMachine2 + k - 1, m_MachineRow[k].label, m_MachineRow[k].value_label (m_nRowValue[k]), "",
		     true, false, k == 0 && m_pMachine->palettes < 2);
	}
	Add (SetLink, "LINK", m_pLink != 0 ? (m_bStandalone ? "on: devlink.txt" : "on") : "off",
	     m_bStandalone ? "development only" : "", false, false, true);
	// RaspMetal: the Pi restarted from here instead of a power cycle (C, H or A then)
	Add (SetRestart, "RESTART", m_nRestartAsk != 0 ? "Enter again to restart" : "the Pi",
	     m_nRestartAsk != 0 ? "" : "Enter (twice)", false, false, true);
	if (!m_bStandalone)		// launched only, asked as RESTART is
	{
		Add (SetExit, "EXIT", m_nExitAsk != 0 ? "Enter again to exit" : "to the launcher", m_nExitAsk != 0 ? "" : "Enter (twice)",
		     false, false, false);
	}
}

void CEmuKernel::ChangeSetting (int nRow, int nDelta)
{
	if (nRow < 0 || nRow >= m_nSettings)
	{
		return;
	}
	const int nKind = m_SettingKind[nRow];
	switch (nKind)
	{
	case SetVideo:				// chosen in the row, Enter switches
		if (nDelta != 0) StepVideo (nDelta);
		else DoVideo ();
		return;
	case SetCRTH:				// saved by rmvideo, the card's
	case SetCRTV:
		if (nDelta != 0) CRMVideo::StepCRTOffset (nKind == SetCRTV, nDelta < 0 ? -1 : 1);
		return;
	case SetPicture:
		if (m_bTV) m_bSharp = !m_bSharp;
		else m_Scale = NextScale (nDelta < 0 ? -1 : 1);
		break;
	case SetAspect:
		m_Aspect = (TEmuAspect) ((m_Aspect + (nDelta < 0 ? -1 : 1) + EmuAspects) % EmuAspects);
		break;
	case SetCrop:
		m_nCrop = (m_nCrop + (nDelta < 0 ? -1 : 1) + CROPS) % CROPS;
		break;
	case SetTiming:
		m_bOwnTiming = !m_bOwnTiming;
		break;
	case SetButtons:			// RaspMetal: the menu's BUTTONS, PALETTE and machine's setting
		m_bInvert = !m_bInvert;
		break;
	case SetPalette:
		s_nPalette = (s_nPalette + (nDelta < 0 ? -1 : 1) + m_pMachine->palettes) % m_pMachine->palettes;
		for (int i = 0; i < 256; i++) s_Lut[i] = Colour ((uint8_t) i);
		break;
	case SetMachine:			// the machine's rows
	case SetMachine2:
	case SetMachine3:
	case SetMachine4:
	{
		const int k = nKind == SetMachine ? 0 : nKind - SetMachine2 + 1;
		const emu_setting_t &rRow = m_MachineRow[k];
		m_nRowValue[k] = (m_nRowValue[k] + (nDelta < 0 ? -1 : 1) + rRow.values) % rRow.values;
		RememberRow (k);
		const char *pNote = rRow.set != 0 ? rRow.set (m_nRowValue[k]) : 0;
		m_Message = pNote != 0 ? pNote : "";
		break;
	}
	case SetOutput:
		if (nDelta != 0) StepOutput (nDelta);
		else DoOutput ();
		return;
	case SetGain:				// 1, 2, 4, 8 round, the sound's output's
	{
		unsigned &rGain = m_nGain[SoundOnJack () ? 1 : 0];
		const unsigned nStep = nDelta < 0 ? 3 : 1;	// left: three steps round
		for (unsigned i = 0; i < nStep; i++) rGain = rGain >= 8 ? 1 : rGain * 2;
		ApplySound ();
		break;
	}
	case SetChannels:
		m_bMono = !m_bMono;
		ApplySound ();
		break;
	case SetAudioOut:			// switched at once, no restart
		m_bJackChosen = !m_bJackChosen;
		ApplySound ();
		break;
	case SetExit:				// as RESTART: Enter, then Enter again within 5 s
		if (nDelta != 0 || m_bStandalone)
		{
			return;
		}
		if (m_nExitAsk != 0)
		{
			m_Logger.Write (From, LogNotice, "exit to the launcher (SETTINGS)");
			m_bExit = TRUE;
		}
		else
		{
			m_nExitAsk = CTimer::GetClockTicks64 () + RESTART_ASK_US;
			m_Message = EXIT_QUESTION;
		}
		return;
	case SetRestart:			// Enter, then Enter again within 5 s (any other key cancels: HandleKey)
		if (nDelta != 0)
		{
			return;
		}
		if (m_nRestartAsk != 0)
		{
			m_bRestart = TRUE;
		}
		else
		{
			m_nRestartAsk = CTimer::GetClockTicks64 () + RESTART_ASK_US;
			m_Message = RESTART_QUESTION;
		}
		return;
	default:
		return;
	}
	SaveSettings ();
}

// RaspMetal: what a machine's own screens draw into: the whole surface (HDMI's frame,
// composite's logical one), this output, the line to show
TEmuUIFrame CEmuKernel::UIFrame (unsigned nBuffer)
{
	static CString s_Video, s_Board;
	CString Video;
	CRMVideo::Describe (&Video);
	s_Video = m_bComposite ? (const char *) Video + (strncmp (Video, "composite ", 10) == 0 ? 10 : 0)
			       : s_HDMIModes[HDMICurrent ()].pName;
	s_Board = CMachineInfo::Get ()->GetMachineName ();
	s_Board.Replace ("Raspberry ", "");
	TEmuUIFrame F;
	F.Full = m_Full[nBuffer];
	F.bComposite = m_bTV;		// the TV's frame, composite or HDMI 480p, 576p
	F.b50 = m_bTV && m_bDisplay50;
	F.bOverscan = m_bComposite;	// a CRT's margins, else (HDMI 480p, 576p) a flat panel's
	F.bLaunched = !m_bStandalone;
	F.pVideo = s_Video;
	F.pMessage = !m_Message.empty () ? m_Message.c_str () : !m_InSaid.empty () ? m_InSaid.c_str ()
		   : !m_NetSaid.empty () ? m_NetSaid.c_str () : 0;
	F.pKeep = m_bKeep ? &m_Keep : 0;	// rmvideo's question after a switch
	F.pBuild = RM_BUILD;
	F.pBoard = s_Board;
	BuildSettings ();
	F.pSettings = m_Settings;
	F.nSettings = m_nSettings;
	F.nInput = m_nInputSettings;
	m_InHost.Fill (&m_InModel, m_InState);	// INPUT's devices; the screens add the machine's rows
	F.pInput = &m_InModel;
	F.pInputState = &m_InState;
	F.nCardChanges = m_nCardChanges;
	F.pInfo = &m_Info;			// ABOUT's technical page
#ifdef EMU_RMNET
	m_NetHost.Fill ();			// NETWORK's model
	F.pNet = &m_NetModel;
	F.nCardChanges += g_Files.nChanges;
#endif
	return F;
}

void CEmuKernel::Redraw (void)
{
	m_bOsdTVDrawn = FALSE;			// RaspMetal: the screens draw over the OSD's box in the logical surface
	const unsigned nBack = 1 - m_nShown;
	const TRMSurface &S = m_Surface[nBack];
	if (m_State == StatePicker && m_pMachine->ui != 0)	// RaspMetal: the outer screen
	{
		m_pMachine->ui->draw (UIFrame (nBack));
		if (m_bTV)
		{
			RMPresent (m_Full[nBack], m_Frame[nBack], m_nRowsEach);
		}
	}
	else if (m_State == StatePicker)
	{
		TEmuPickerModel M;
		M.pTitle = m_pMachine->title;
		M.pDir = m_pMachine->dir;
		M.pEntries = m_Entries.empty () ? 0 : &m_Entries[0];
		M.nEntries = (int) m_Entries.size ();
		M.nSelected = m_nSelected;
		M.nTop = m_nTop;
		M.pPlaying = m_nLoaded >= 0 ? m_Games[m_nLoaded].Name.c_str () : 0;
		static CString s_Board, s_Build;
		s_Board = CMachineInfo::Get ()->GetMachineName ();
		s_Board.Replace ("Raspberry ", "");
		s_Build.Format ("%s %s", m_pMachine->id, RM_BUILD);
		M.pBoard = s_Board;
		M.pBuild = s_Build;
		M.pMessage = m_Message.empty () ? 0 : m_Message.c_str ();
		M.bTags = m_bTags;	// RaspMetal: the release tags
		EmuDrawPicker (S, (*s_pFont), M);
		m_nTop = M.nTop;
		RMExtendMargins (m_Full[nBack], m_nMarginX, m_nMarginY);	// the bands to the edges
		if (m_bTV)
		{
			RMPresent (m_Full[nBack], m_Frame[nBack], m_nRowsEach);
		}
	}
	else if (m_State == StateMenu)
	{
		const u64 nGame0 = CTimer::GetClockTicks64 ();
		// a machine's own menu over the game dimmed as it is drawn (its look; never read back from the frame), not on the TV frame
		EmuDrawGame (m_Frame[nBack], Game (), GameScale (), true, m_pMachine->ui != 0 && !m_bTV);
		m_nMenuGameUs = (unsigned) (CTimer::GetClockTicks64 () - nGame0);
		const u64 nPanel0 = CTimer::GetClockTicks64 ();		// to the panel's end (BuildMenu, the panel, its present)
		BuildMenu ();
		m_nMenuBuildUs = (unsigned) (CTimer::GetClockTicks64 () - nPanel0);
		TEmuMenuModel M;
		M.pGame = m_nLoaded >= 0 ? m_Games[m_nLoaded].Name.c_str () : "";
		M.pRows = m_Rows;
		M.nRows = m_nRows;
		M.nSelected = m_nMenuSel;
		M.pNote = m_Note.empty () ? 0 : m_Note.c_str ();
		std::string RowNote;			// RaspMetal: VIDEO's and OUTPUT's question while they are selected (
		if (m_Note.empty () && m_nMenuSel < m_nRows)	//), else OUTPUT's note
		{
			const int nItem = m_RowItem[m_nMenuSel];
			RowNote = nItem == MenuVideo ? VideoAsk () : nItem == MenuOutput ? OutputAsk () : nItem == MenuDisc ? DiscAsk () : std::string ();
			if (RowNote.empty () && nItem == MenuOutput) RowNote = OutputNote (true);
			if (!RowNote.empty ()) M.pNote = RowNote.c_str ();
		}
		int Rect[8] = {0, 0, 0, 0, 0, 0, 0, 0};
		if (m_pMachine->ui != 0 && m_bControls && m_pMachine->ui->controls != 0)	// RaspMetal: CONTROLS, the whole surface
		{
			m_pMachine->ui->controls (UIFrame (nBack), m_nControlsPage);
			if (m_bTV)
			{
				RMPresent (m_Full[nBack], m_Frame[nBack], m_nRowsEach);
			}
			ShowFrame (nBack);
			return;
		}
		if (m_pMachine->ui != 0)	// RaspMetal: in the machine's look, into the whole surface
		{
			m_pMachine->ui->menu (UIFrame (nBack), M, Rect);
			m_nMenuPanelUs = (unsigned) (CTimer::GetClockTicks64 () - nPanel0);
			if (m_bTV)
			{
				RMPresent (m_Full[nBack], m_Frame[nBack], m_nRowsEach, Rect[0], Rect[1], Rect[2], Rect[3]);
				if (Rect[6] > 0)		// rmvideo's dialog over it
				{
					RMPresent (m_Full[nBack], m_Frame[nBack], m_nRowsEach, Rect[4], Rect[5], Rect[6], Rect[7]);
				}
			}
			ShowFrame (nBack);
			return;
		}
		EmuDrawMenu (S, (*s_pFont), M, Rect);
		if (m_bTV)
		{
			// only the panel: the game around it stays as drawn into the frame
			RMPresent (m_Full[nBack], m_Frame[nBack], m_nRowsEach, Rect[0] + m_nMarginX, Rect[1] + m_nMarginY,
				   Rect[2], Rect[3]);
		}
	}
	ShowFrame (nBack);
}

void CEmuKernel::ShowFrame (unsigned nFrame)
{
#if RASPPI >= 5
	m_nShown = nFrame;
	if (m_bPlane32)		// from the HVS's next frame, as the virtual offset elsewhere
	{
		CRMVideo::FlipPlane32 (nFrame, m_Frame[nFrame].pPixels, (unsigned) (m_Frame[nFrame].nPitch * m_Frame[nFrame].nHeight * 4));
		m_bPresentDue = FALSE;
	}
	else
	{
		m_bPresentDue = TRUE;
	}
#else
#if RASPPI <= 4
	if (m_nFrameScale == 1)		// the HVS's frame flipped by our plane's pointer, not the firmware's pan
	{
		CRMVideo::FlipHVSScale (nFrame);
		m_nShown = nFrame;
		return;
	}
#endif
	m_pFrameBuffer->SetVirtualOffset (0, nFrame * m_nScreenH);
	m_nShown = nFrame;
#endif
}

// the frame shown copied into the Pi 5's plane, right after a wait (rmvideo's Present565 runs ahead of the HVS)
void CEmuKernel::Present (void)
{
#if RASPPI >= 5
	if (m_bPlane32)		// what was drawn into the shown frame (a tool, a notice) written back from the cache
	{
		ShowFrame (m_nShown);
		return;
	}
	if (m_pPlane == 0)
	{
		return;
	}
	const TRMSurface &F = m_Frame[m_nShown];
	const unsigned nW = (unsigned) F.nWidth < m_nPlaneW ? (unsigned) F.nWidth : m_nPlaneW;
	const unsigned nH = (unsigned) F.nHeight < m_nPlaneH ? (unsigned) F.nHeight : m_nPlaneH;
	CRMVideo::Present565 (F.pPixels, (unsigned) F.nPitch, nW, nH, m_pPlane, m_nPlanePitch);
	m_bPresentDue = FALSE;
#endif
}

// The frame (both halves, flipped with the virtual offset) at a size: the display's, or (RaspMetal) the
// game's own for HW 2X, which the GPU scales to the display. m_Frame, m_Full and the screens' safe
// areas follow it (composite's logical surface is set apart, after the first)
void CEmuKernel::SetFrameBuffer (unsigned nWidth, unsigned nHeight)
{
#if RASPPI >= 5
	// the firmware's plane once, whatever is asked: the display's mode in RGB565; the frames in memory,
	// copied in by Present, the frame at the plane's top left (the display's size: the whole of it)
	if (m_pFrameBuffer == 0)
	{
		if (!CRMVideo::GetDisplaySize (&m_nPlaneW, &m_nPlaneH))
		{
			m_nPlaneW = nWidth;
			m_nPlaneH = nHeight;
		}
		m_pFrameBuffer = new CBcmFrameBuffer (m_nPlaneW, m_nPlaneH, 16, m_nPlaneW, m_nPlaneH);
		if (m_pFrameBuffer == 0 || !m_pFrameBuffer->Initialize ())
		{
			m_Logger.Write (From, LogPanic, "the firmware's plane %ux%ux16 failed", m_nPlaneW, m_nPlaneH);
			m_pFrameBuffer = 0;
			return;
		}
		m_pPlane = (uint16_t *) (uintptr) m_pFrameBuffer->GetBuffer ();
		m_nPlanePitch = m_pFrameBuffer->GetPitch () / 2;
		for (unsigned y = 0; y < m_nPlaneH; y++)
		{
			memset (m_pPlane + y * m_nPlanePitch, 0, m_nPlaneW * 2);
		}
		m_Logger.Write (From, LogNotice, "the firmware's plane: %ux%u RGB565, pitch %u pixels", m_nPlaneW, m_nPlaneH,
				m_nPlanePitch);
	}
	m_nScreenH = nHeight;
	const unsigned nWords = (nWidth > m_nFullW ? nWidth : m_nFullW) * (nHeight > m_nFullH ? nHeight : m_nFullH) + 64;
	for (unsigned i = 0; i < 2; i++)
	{
		if (m_pRAMBlock[i] == 0 || m_nRAMWords < nWords)	// the display's size at least: HW 2X's frame reuses them
		{
			delete [] m_pRAMBlock[i];
			m_pRAMBlock[i] = new uint32_t[nWords];		// 256-byte aligned within: the HVS reads it
		}
		m_pRAM[i] = (uint32_t *) (((uintptr) m_pRAMBlock[i] + 255) & ~(uintptr) 255);
		m_Frame[i] = {m_pRAM[i], (int) nWidth, (int) nHeight, (int) nWidth};
		RMFill (m_Frame[i], 0, 0, m_Frame[i].nWidth, m_Frame[i].nHeight, 0xFF000000U);
		m_Full[i] = m_Frame[i];
		m_Surface[i] = RMSafeArea (m_Full[i], m_nMarginX, m_nMarginY);
	}
	m_nRAMWords = m_nRAMWords > nWords ? m_nRAMWords : nWords;
	// the frames shown by two HVS lists of our own, flipped, in 32 bits; the copy into the firmware's plane if refused.
	// A frame smaller than the display (HW 2X's) is scaled to it by the HVS (rmvideo's SetPlane32)
	const boolean bWas = m_bPlane32;
	const boolean bScaled = nWidth < m_nFullW || nHeight < m_nFullH;
	// INTEGER's frame (the game's at 1x) scaled by a whole multiple to its place, nearest, exactly; FILTERED's
	// to its place area-weighted; else HW 2X's, to the whole display by the filter chosen
	const boolean bPlaced = bScaled && m_nHVSOutW != 0;
	const CRMVideo::TPlaneKernel Kernel =   !bPlaced ? CRMVideo::PlaneChosen
					      : m_HVSKernel;
	const unsigned nOutW = bPlaced ? m_nHVSOutW : bScaled ? m_nFullW : 0, nOutH = bPlaced ? m_nHVSOutH : bScaled ? m_nFullH : 0;
	const unsigned nOutX = bPlaced ? m_nHVSOutX : 0, nOutY = bPlaced ? m_nHVSOutY : 0;
	m_bPlane32 =    CRMVideo::SetPlane32 (0, m_pRAM[0], nWidth * 4, nWidth, nHeight, nOutW, nOutH, nOutX, nOutY, Kernel)
		     && CRMVideo::SetPlane32 (1, m_pRAM[1], nWidth * 4, nWidth, nHeight, nOutW, nOutH, nOutX, nOutY, Kernel);
	if (!m_bPlane32)
	{
		CRMVideo::RestorePlane ();
	}
	if (m_bPlane32 != bWas || !m_bPlane32)
	{
		m_Logger.Write (From, LogNotice, "the frames %ux%u: %s%s", nWidth, nHeight,
				m_bPlane32 ? "our HVS lists, flipped (32 bits)" : "copied into the firmware's plane (RGB565)",
				bScaled && m_bPlane32 ? ", scaled by the HVS" : "");
	}
	m_nShown = 0;
	m_bPresentDue = TRUE;
	ShowFrame (0);
	return;
#endif
	delete m_pFrameBuffer;
	m_nScreenH = nHeight;
	m_pFrameBuffer = new CBcmFrameBuffer (nWidth, nHeight, 32, nWidth, 2 * nHeight);
	if (   m_pFrameBuffer == 0
	    || !m_pFrameBuffer->Initialize ()
	    || m_pFrameBuffer->GetWidth () != nWidth
	    || m_pFrameBuffer->GetHeight () != nHeight)
	{
		m_Logger.Write (From, LogPanic, "framebuffer %ux%ux32 failed", nWidth, nHeight);
		m_pFrameBuffer = 0;
		return;
	}
	const unsigned nPitch = m_pFrameBuffer->GetPitch () / 4;
	uint32_t *pBase = (uint32_t *) (uintptr) m_pFrameBuffer->GetBuffer ();
	for (unsigned i = 0; i < 2; i++)
	{
		m_Frame[i] = {pBase + (uintptr) i * nHeight * nPitch, (int) nWidth, (int) nHeight, (int) nPitch};
		RMFill (m_Frame[i], 0, 0, m_Frame[i].nWidth, m_Frame[i].nHeight, 0xFF000000U);
		if (!m_bTV)
		{
			m_Full[i] = m_Frame[i];
			m_Surface[i] = RMSafeArea (m_Full[i], m_nMarginX, m_nMarginY);
		}
	}
	m_pFrameBuffer->SetVirtualOffset (0, 0);
	m_nShown = 0;
}

// RaspMetal: while a game runs with HW 2X, the frame is the game's rows twice at 16:9
// (910 x 512 for 256 rows), the GPU scaling it to the display with the app's scaling_kernel; the picker and the
// menu at the display's size, the game behind the menu FILTERED (HW 3X gained nothing)
void CEmuKernel::UpdateFrameBuffer (void)
{
	if (m_bTV || m_pFrameBuffer == 0)
	{
		return;
	}
	const TEmuScale Scale = GameScale ();
	const boolean bGame = m_State == StateGame && m_nLoaded >= 0;
	const TEmuGame G = Game ();		// VIDEO CROP's rows
	int k = bGame && Scale == EmuScaleHW2 ? 2 : 0;
	// RaspMetal: INTEGER: the game's frame as it is, the HVS scaling it by a whole multiple (a tall machine's
	// 32-bit frame: MetalNext's, as tested; the Pi 3 and 4 by the firmware's lists, the Pi 5 by our own); the CPU's INTEGER
	// where it fails
	if (bGame && Scale == EmuScaleInteger && CropShown () && m_pMachine->rgb32 && !m_bHVSFailed && G.nHeight > 0
	    && m_nFullH / (unsigned) G.nHeight >= 1)
	{
		k = 1;
	}
	// AREA (FILTERED) the same way, the HVS weighting by area as the CPU's
	boolean bArea = FALSE;
	if (bGame && Scale == EmuScaleFiltered && CropShown () && m_pMachine->rgb32 && !m_bHVSFailed && G.nHeight > 0)
	{
		k = 1;
		bArea = TRUE;
	}
	const boolean bPicture = bGame && m_pMachine->picture_size != 0 && !m_bHVSFailed;	// at its largest, once
	if (bPicture)
	{
		if (m_nFrameScale == 1)
		{
			return;
		}
		k = 1;
		bArea = TRUE;
	}
	// a machine with ASPECT RATIO: every scale's frame placed by EmuPlace and scaled by the HVS, at its largest once
	// (a PC Engine game changes its width as it runs: ResizePicture)
	const boolean bPlaced = bGame && AspectShown () && !m_bHVSFailed;
	const int nPlacedAs = (int) Scale * EmuAspects + m_Aspect;
	if (bPlaced)
	{
		if (m_nFrameScale == 1 && m_nPlacedAs == nPlacedAs)
		{
			return;
		}
		k = 1;
		m_nPlacedAs = nPlacedAs;
	}
	const CRMVideo::TPlaneKernel HVSKernel =   bPlaced && Scale == EmuScaleHW2 ? CRMVideo::PlaneChosen
						 : bArea || (bPlaced && Scale == EmuScaleFiltered) ? CRMVideo::PlaneArea
						 : CRMVideo::PlaneExact;
	if (!bPlaced && k == m_nFrameScale && (k == 0 || (G.nHeight == m_nFrameRows && HVSKernel == m_HVSKernel)))
	{
		return;
	}
#if RASPPI <= 4
	if (m_nFrameScale == 1)
	{
		CRMVideo::ClearHVSScale ();
	}
#endif
	unsigned nWidth = m_nFullW, nHeight = m_nFullH;
	unsigned nX = 0, nY = 0, nOutW = 0, nOutH = 0;
	if (k == 2)
	{
		nHeight = (unsigned) (G.nHeight * k);
		nWidth = ((nHeight * m_nFullW + m_nFullH / 2) / m_nFullH + 1) & ~1U;
	}
	else if (k == 1)
	{
		nWidth = (unsigned) G.nWidth;
		nHeight = (unsigned) G.nHeight;
		// the largest whole multiple that fits, centred: the picture's width counts whole pixels (half_pixels' halves)
		const unsigned nPicW = (unsigned) (m_pMachine->half_pixels ? G.nWidth / 2 : G.nWidth);
		unsigned n = m_nFullH / nHeight;
		while (n > 1 && nPicW * n > m_nFullW)
		{
			n--;
		}
		nOutW = nPicW * n;
		nOutH = nHeight * n;
		nX = (m_nFullW - nOutW) / 2;
		nY = (m_nFullH - nOutH) / 2;
		if (bArea)			// FILTERED's place, as DrawFiltered's: the display's height, square pixels, the left on 4
		{
			nOutW = (2 * nPicW * m_nFullH + nHeight) / (2 * nHeight);
			nOutW = nOutW > m_nFullW ? m_nFullW : nOutW;
			nOutH = m_nFullH;
			nX = ((m_nFullW - nOutW) / 2) & ~3U;
			nY = 0;
		}
	}
	if (bPicture)
	{
		nWidth = (unsigned) m_pMachine->picture_max_w;
		nHeight = (unsigned) m_pMachine->picture_max_h;
		nOutH = m_nFullH;
		nOutW = m_nFullH * 4 / 3;
		nX = ((m_nFullW - nOutW) / 2) & ~3U;
		nY = 0;
		m_nPictureW = m_nPictureH = m_nPictureOf[0] = m_nPictureOf[1] = 0;	// ResizePicture's at the first frame
	}
	if (bPlaced)
	{
		TEmuGame Largest = G;
		Largest.nWidth = m_pMachine->screen_width != 0 ? 352 : EMU_SCREEN_W;	// Game's most
		const TEmuPlace P = EmuPlace (Largest, Scale, (int) m_nFullW, (int) m_nFullH);
		const unsigned nTimes = Scale == EmuScaleHW2 ? 2 : 1;
		nWidth = (unsigned) Largest.nWidth * nTimes;
		nHeight = (unsigned) G.nHeight * nTimes;
		nX = (unsigned) P.nX;
		nY = (unsigned) P.nY;
		nOutW = (unsigned) P.nWidth;
		nOutH = (unsigned) P.nHeight;
		m_nPictureW = m_nPictureH = m_nPictureOf[0] = m_nPictureOf[1] = 0;
	}
	m_HVSKernel = HVSKernel;
	m_nHVSOutX = nX;			// the Pi 5's SetFrameBuffer scales to them (0: HW 2X's, or none)
	m_nHVSOutY = nY;
	m_nHVSOutW = nOutW;
	m_nHVSOutH = nOutH;
	SetFrameBuffer (nWidth, nHeight);
	if (m_pFrameBuffer == 0)
	{
		return;
	}
	m_nFrameScale = k;
	m_nFrameRows = G.nHeight;
#if RASPPI <= 4
	if (k == 1)
	{
		CRMVideo::SetHVSScale (nWidth, nHeight, nX, nY, nOutW, nOutH, m_Frame[0].pPixels,
				       (unsigned) m_Frame[0].nPitch * 4 * nHeight, HVSKernel);
		m_nHVSFrames = 0;
	}
#else
	if (k == 1 && !m_bPlane32)		// our lists refused: INTEGER (AREA) by the CPU, at the display's size
	{
		m_Logger.Write (From, LogWarning, "the HVS's lists refused: %s by the CPU", s_GameScaleLabel[Scale]);
		m_bHVSFailed = TRUE;
		FullFrame ();
		m_nBars = 2;
		m_bDirty = TRUE;
		return;
	}
#endif
	m_Logger.Write (From, LogNotice, "frame %ux%u (%s)", nWidth, nHeight,
			  k == 2 ? "the GPU scales it" : k == 0 ? "screens" : HVSKernel == CRMVideo::PlaneArea ? "the HVS scales it, by area"
			: HVSKernel == CRMVideo::PlaneChosen ? "the HVS scales it, smooth" : "the HVS scales it, whole multiples");
	if (k == 0 && m_nLoaded >= 0)
	{
		for (unsigned i = 0; i < 2; i++)
		{
			EmuDrawGame (m_Frame[i], G, m_pMachine->picture_size != 0 ? EmuScaleFull43 : AspectShown () ? GameScale () : EmuScaleFiltered, true);
		}
	}
	m_nBars = 2;
	m_bDirty = TRUE;
	m_nLastVSync = 0;		// the switch's own time is not late frames
}

// RaspMetal: the picture's size changes with the frame about to be shown: the HVS's words for it go out with the
// flip; the frame's surfaces take its size (the OSD and the toast are placed by it)
// (and its place, for the machines with ASPECT RATIO; HW 2X's frame holds each pixel twice both ways)
void CEmuKernel::ResizePicture (const TEmuGame &rGame, unsigned nBack)
{
	struct { int nWidth, nHeight; } G = {rGame.nWidth, rGame.nHeight};
	if (AspectShown ())
	{
		const TEmuPlace P = EmuPlace (rGame, GameScale (), (int) m_nFullW, (int) m_nFullH);
		m_nHVSOutX = (unsigned) P.nX;
		m_nHVSOutY = (unsigned) P.nY;
		m_nHVSOutW = (unsigned) P.nWidth;
		m_nHVSOutH = (unsigned) P.nHeight;
		if (m_HVSKernel == CRMVideo::PlaneChosen)
		{
			G.nWidth *= 2;
			G.nHeight *= 2;
		}
	}
#if RASPPI >= 5
	const int nSize = G.nWidth << 16 | G.nHeight;
	if (m_nPictureOf[nBack] != nSize && m_bPlane32)		// each page has a list of its own, this one not shown now
	{
		CRMVideo::SetPlane32 (nBack, m_Frame[nBack].pPixels, (unsigned) m_Frame[nBack].nPitch * 4, (unsigned) G.nWidth,
				      (unsigned) G.nHeight, m_nHVSOutW, m_nHVSOutH, m_nHVSOutX, m_nHVSOutY, m_HVSKernel);
		m_nPictureOf[nBack] = nSize;
	}
#endif
	if (G.nWidth == m_nPictureW && G.nHeight == m_nPictureH)
	{
		return;
	}
	m_nPictureW = G.nWidth;
	m_nPictureH = G.nHeight;
	m_pOsdImageFont = m_pToastImageFont = 0;	// drawn again for this size
	for (unsigned i = 0; i < 2; i++)
	{
		m_Frame[i].nWidth = G.nWidth;
		m_Frame[i].nHeight = G.nHeight;
	}
#if RASPPI <= 4
	CRMVideo::ResizeHVSScale ((unsigned) G.nWidth, (unsigned) G.nHeight, m_nHVSOutX, m_nHVSOutY, m_nHVSOutW, m_nHVSOutH);
#endif
}

void CEmuKernel::WaitFrame (void)
{
	// The frame's spare time to the tasks, until 3 ms before the refresh is due. RaspMetal: a
	// frame with no spare time still gives them a turn, so the network stays up (with Nuked OPN2 the Pi
	// left it). A tight frame, still on time, a single Yield (the link starts no command: its
	// deadline is past), and once in TIGHT_GIVE_EVERY of them in a row MIN_TASKS_US and a deadline a
	// command can start before (the link's chance, one late frame at most); a frame already past its
	// refresh, late anyway, MIN_TASKS_US every time. (Giving every tight frame MIN_TASKS_US made most of
	// Virtua Racing's late at 1080p.)
	const u64 nNow0 = CTimer::GetClockTicks64 ();
	const u64 nDue = m_nLastVSync + m_nPeriodUs;
	u64 nUntil = nDue - 3000;
	u64 nDeadline = nUntil;
	boolean bOneTurn = FALSE;
	// RaspMetal: a frame whose spare time can't hold a link command (RMLINK_SLICE_US) counts as tight
	// too: on time, it let the link start nothing and reset the count, so a steady 14.5-17 ms of work at 50 Hz
	// shut the link out for good (FILTERED at 720p). Every m_nGiveEvery of them (10 with rmdev=1,
	// development: the link always answers; else TIGHT_GIVE_EVERY) the link gets its turn, a late frame at most
	if (nNow0 + 3000 + RMLINK_SLICE_US > nDue)
	{
		if (nNow0 >= nDue || ++m_nTight >= m_nGiveEvery)
		{
			m_nTight = 0;
			if (nUntil < nNow0 + MIN_TASKS_US)
			{
				nUntil = nNow0 + MIN_TASKS_US;
			}
			nDeadline = nUntil + RMLINK_SLICE_US;
		}
		else if (nNow0 + 3000 >= nDue)
		{
			bOneTurn = TRUE;
		}
	}
	else
	{
		m_nTight = 0;
	}
	if (m_pLink != 0)
	{
		m_pLink->SetDeadline (nDeadline);
	}
	if (bOneTurn)
	{
		m_Scheduler.Yield ();
	}
	while (CTimer::GetClockTicks64 () < nUntil)
	{
		m_Scheduler.Yield ();
#if RASPPI <= 4
		if (m_nFrameScale == 1)
		{
			CRMVideo::FixHVSScale ();	// the firmware writes its list some time after the sync
		}
#endif
	}
	const u64 nTasksEnd = CTimer::GetClockTicks64 ();
	if (nTasksEnd > nUntil)
	{
		const unsigned nOver = (unsigned) (nTasksEnd - nUntil);
		if (nOver > m_nTasksOverUsMax) m_nTasksOverUsMax = nOver;
		if (nOver > 2000) m_nTasksOver2ms++;
	}
	CRMVideo::WaitForVerticalSync (m_pFrameBuffer);	// RaspMetal: the HVS's on a Pi 4
	const u64 nNow = CTimer::GetClockTicks64 ();	// the refresh's time, before the Pi 5's copy
#if RASPPI <= 4
	if (m_nFrameScale == 1)				// in the blanking, before the first line
	{
		CRMVideo::FixHVSScale ();
		if (!CRMVideo::HVSScaleSeen () && ++m_nHVSFrames > 50 && !m_bHVSFailed)
		{
			m_Logger.Write (From, LogWarning, "the HVS's plane not found: %s by the CPU", s_GameScaleLabel[GameScale ()]);
			m_bHVSFailed = TRUE;		// UpdateFrameBuffer goes back to the display's size
		}
	}
#endif
#if RASPPI >= 5
	if (m_bPresentDue)
	{
		Present ();
	}
#endif
	if ((unsigned) (nNow - nTasksEnd) > m_nVSyncWaitUsMax) m_nVSyncWaitUsMax = (unsigned) (nNow - nTasksEnd);
	if (m_nLastVSync != 0 && nNow - m_nLastVSync > m_nPeriodUs + m_nPeriodUs / 2)
	{
		m_nLate += (unsigned) ((nNow - m_nLastVSync + m_nPeriodUs / 2) / m_nPeriodUs - 1);
	}
	m_nLastVSync = nNow;
	m_nVSyncs++;
}

// The display on a Pi 4's HDMI1: the notice, in the machine's own look (nxui's in big
// letters), where HDMI0 is on this board; any key or pad button restarts this app (the notice is no longer seen once the
// cable is moved; the firmware finds the display at boot). The link works meanwhile (its own commands, reboot)
int CEmuKernel::WrongHDMIPort (void)
{
	m_Logger.Write (From, LogWarning, "the display is on HDMI1: the notice, no emulator");
	const TMachineModel Model = CMachineInfo::Get ()->GetMachineModel ();
	const char *pWhere =   Model == MachineModel400 ? "HDMI0 is the port next to the card."
			     : Model == MachineModel4B ? "HDMI0 is the port next to the power socket."
			     : "HDMI0 is the other port.";
	const emu_progress_t P = {"CONNECT TO HDMI0", "", pWhere, "Any key to restart.", "", -1};
	// drawn into both pages, and again every second: a display that resets (a capture card did) sends a hot-plug, after which
	// the firmware may show the first page whatever the offset was (not confirmed: seen once, the notice gone, black)
	Progress (&P);
	Progress (&P);
	u64 nRedraw = CTimer::GetClockTicks64 () + 1000000;
	for (boolean bPressed = FALSE; !bPressed; )
	{
		if (CTimer::GetClockTicks64 () >= nRedraw)
		{
			Progress (&P);
			nRedraw = CTimer::GetClockTicks64 () + 1000000;
		}
		m_Input.Update ();
		bPressed = m_Input.GetKey () != RMKeyNone;
		for (unsigned p = 0; p < 4 && !bPressed; p++)
		{
			unsigned b;
			int x, y;
			bPressed = m_Input.GetPad (p, &b, &x, &y) && b != 0;
		}
		m_Scheduler.MsSleep (20);	// the link and USB meanwhile
	}
	m_Logger.Write (From, LogNotice, "restart (the display was on HDMI1)");

	return RestartHere ();
}

// RaspMetal: OUTPUT, AUTO, HDMI or COMPOSITE (not on a Pi 400), in a machine's SETTINGS and
// the emulators' menu. Left and right choose, Enter applies it: the setting and video.txt (rmvideo), and a restart when
// this boot's output isn't the one it gives; no question after it, C, H and A at boot are the way back
std::string CEmuKernel::OutputNote (bool bCapital)
{
	std::string Note;
	const TRMVideoOutput Set = CRMVideo::GetSetting ();
	if (m_OutputPending != Set)		// another chosen (the question in the lower line): what is set
	{
		Note = std::string ("now ") + OutputLabel (Set)
		     + (Set != RMVideoAuto ? "" : CRMVideo::GetOutput () == RMVideoComposite ? ": composite" : ": HDMI");
	}
	else if (m_OutputPending == RMVideoAuto)
	{
		Note = CRMVideo::GetOutput () == RMVideoComposite ? "composite now" : "HDMI now";
	}
	else
	{
		Note = m_OutputPending == RMVideoComposite ? "always composite" : "always HDMI";
	}
	if (bCapital)
	{
		Note[0] = (char) (Note[0] - 'a' + 'A');
	}
	return Note;
}

// In short: "ENTER: switch and restart", or "ENTER: switch"; "" while nothing else is chosen
std::string CEmuKernel::OutputAsk (void)
{
	if (m_OutputPending == CRMVideo::GetSetting ())
	{
		return "";
	}
	return CRMVideo::OutputGiven (m_OutputPending) != CRMVideo::GetOutput () ? "ENTER: switch and restart" : "ENTER: switch";
}

void CEmuKernel::ResetChoices (void)
{
	const unsigned nVideo = HDMICurrent ();
	const TRMVideoStandard Standard = CRMVideo::GetShownStandard ();
	const boolean bInterlaced = CRMVideo::IsShownInterlaced ();
	const TRMVideoOutput Output = CRMVideo::GetSetting ();
	if (   nVideo != m_nVideoPending || Standard != m_StandardPending || bInterlaced != m_bInterlacedPending
	    || Output != m_OutputPending)
	{
		m_bDirty = TRUE;
	}
	m_nVideoPending = nVideo;
	m_StandardPending = Standard;
	m_bInterlacedPending = bInterlaced;
	m_OutputPending = Output;
}

boolean CEmuKernel::VideoChosen (void)
{
	if (m_bComposite)
	{
		return    m_StandardPending != CRMVideo::GetShownStandard ()
		       || m_bInterlacedPending != CRMVideo::IsShownInterlaced ();
	}
	return m_nVideoPending != HDMICurrent ();
}

std::string CEmuKernel::VideoNow (void)
{
	if (m_bComposite)
	{
		CString Mode;
		CRMVideo::DescribeStandard (CRMVideo::GetShownStandard (), CRMVideo::IsShownInterlaced (), &Mode);
		return (const char *) Mode;
	}
	return s_HDMIModes[HDMICurrent ()].pName;
}

std::string CEmuKernel::VideoValue (void)
{
	if (m_bComposite)
	{
		CString Mode;
		CRMVideo::DescribeStandard (m_StandardPending, m_bInterlacedPending, &Mode);
		return (const char *) Mode;
	}
	return s_HDMIModes[m_nVideoPending].pName;
}

// a restart, but for composite's 60 Hz family shown at once
std::string CEmuKernel::VideoAsk (void)
{
	if (!VideoChosen ())
	{
		return "";
	}
	return   m_bComposite && CRMVideo::SwitchesAtOnce (m_StandardPending, m_bInterlacedPending) ? "ENTER: switch"
	       : "ENTER: switch and restart";
}

// Left and right: HDMI's modes this kernel offers; composite's four standards, progressive (
//interlaced only through the link's `video`)
void CEmuKernel::StepVideo (int nDelta)
{
	if (m_bComposite)
	{
		const TRMVideoStandard Was = m_StandardPending;
		m_StandardPending = CRMVideo::StepStandard (m_StandardPending, nDelta < 0 ? -1 : 1);
		// METALSTATION: its games draw 480 rows, so the four interlaced after the four progressive
		if (m_pMachine->picture_size == 0)
		{
			m_bInterlacedPending = FALSE;
		}
		else if ((nDelta < 0 ? Was : m_StandardPending) == RMVideoPAL)		// round V's order, PAL its first
		{
			m_bInterlacedPending = !m_bInterlacedPending;
		}
	}
	else
	{
		m_nVideoPending = NextHDMIMode (m_nVideoPending, nDelta);
	}
	m_bDirty = TRUE;
}

// Enter: HDMI the app's own mode, a composite standard (the app's own), then rmvideo's question (a
// reboot first but within composite's 60 Hz family)
void CEmuKernel::DoVideo (void)
{
	if (!VideoChosen ())
	{
		return;
	}
	boolean bReboot = FALSE;
	if (m_bComposite)
	{
		CRMVideo::Choose (m_StandardPending, m_bInterlacedPending, &bReboot);
	}
	else
	{
		CRMVideo::ChooseAppHDMI (s_HDMIModes[m_nVideoPending].nLines, s_HDMIModes[m_nVideoPending].nHz, &bReboot);
	}
	if (bReboot)
	{
		m_bVideoReboot = TRUE;
	}
	m_bDirty = TRUE;
}

void CEmuKernel::StepOutput (int nDelta)
{
	static const TRMVideoOutput Order[] = {RMVideoAuto, RMVideoHDMI, RMVideoComposite};
	const int n = CRMVideo::HasComposite () ? 3 : 2;
	int i = 0;
	while (i < n && Order[i] != m_OutputPending) i++;
	i = i >= n ? 0 : (i + (nDelta < 0 ? n - 1 : 1)) % n;
	m_OutputPending = Order[i];
	m_bDirty = TRUE;
}

void CEmuKernel::DoOutput (void)
{
	if (m_OutputPending == CRMVideo::GetSetting ())
	{
		return;
	}
	boolean bRestart = FALSE;
	if (!CRMVideo::ChooseOutput (m_OutputPending, &bRestart, "OUTPUT"))
	{
		m_OutputPending = CRMVideo::GetSetting ();
	}
	if (bRestart)
	{
		m_bVideoReboot = TRUE;		// the video's restart: the battery RAM and settings saved, back into this app
	}
	m_bDirty = TRUE;
}

// RaspMetal (every machine, one level, top right, off at every boot; one column, opaque, once a second):
// MACHINE and VIDEO the game's rate and the display's, SPEED the game's frames against
// its rate, BUSY the loop's time a refresh (the game, its drawing, the input) against the refresh, BUSY MAX the most in the
// second, LATE/10S the refreshes missed in the last ten seconds, SOUND the loudest sent (after the gain), the machine's line,
// PI FREQ and PI TEMP (the firmware's, once a second)
void CEmuKernel::SetOsd (boolean bOn)
{
	if (bOn && !m_bOsd)
	{
		for (unsigned i = 0; i < 10; i++) m_nOsdLate[i] = 0;
		OsdSecond (TRUE);
	}
	if (!bOn && m_bOsd)
	{
		m_nBars = 2;				// the box may lie on the borders, which aren't drawn every frame
	}
	m_bOsd = bOn;
	m_bDirty = TRUE;
}

void CEmuKernel::OsdSecond (boolean bStart)
{
	const u64 nNow = CTimer::GetClockTicks64 ();
	const unsigned nMachineHz = m_nLoaded >= 0 ? (m_pMachine->pal () ? 50 : 60) : 0;
	static const char *const Labels[] = {"MACHINE", "VIDEO", "SPEED", "BUSY", "BUSY MAX", "LATE/10S", "SOUND"};
	int n = 0;
	for (; n < 7; n++)
	{
		strcpy (m_OsdValue[n], "--");
		m_OsdLines[n] = {Labels[n], m_OsdValue[n]};
	}
	snprintf (m_OsdValue[0], sizeof m_OsdValue[0], nMachineHz != 0 ? "%uHz" : "--", nMachineHz);
	snprintf (m_OsdValue[1], sizeof m_OsdValue[1], "%uHz", m_bDisplay50 ? 50u : 60u);
	const int nPeak = m_Sound.TakeOsdPeak ();
	if (!bStart && nNow > m_nOsdT0)
	{
		const u64 nUs = nNow - m_nOsdT0;
		if (nMachineHz != 0)
		{
			snprintf (m_OsdValue[2], sizeof m_OsdValue[2], "%u%%",
				  (unsigned) (((u64) (m_nFrames - m_nOsdFrames0) * 100000000ULL / nUs + nMachineHz / 2) / nMachineHz));
		}
		if (m_nOsdPasses != 0)
		{
			snprintf (m_OsdValue[3], sizeof m_OsdValue[3], "%u%%",
				  (unsigned) ((m_nOsdBusySum / m_nOsdPasses * 100 + m_nPeriodUs / 2) / m_nPeriodUs));
			snprintf (m_OsdValue[4], sizeof m_OsdValue[4], "%u%%", (m_nOsdBusyMax * 100 + m_nPeriodUs / 2) / m_nPeriodUs);
		}
		m_nOsdLate[m_nOsdLatePos++ % 10] = m_nLate >= m_nOsdLate0 ? m_nLate - m_nOsdLate0 : 0;	// a game loaded: from 0 again
		unsigned nLate = 0;
		for (unsigned i = 0; i < 10; i++) nLate += m_nOsdLate[i];
		snprintf (m_OsdValue[5], sizeof m_OsdValue[5], "%u", nLate);
		if (nPeak > 0)
		{
			snprintf (m_OsdValue[6], sizeof m_OsdValue[6], "%ddB", (int) floor (20.0 * log10 (nPeak / 32768.0) + 0.5));
		}
	}
	if (m_pMachine->osd_line != 0 && m_pMachine->osd_line (m_OsdLabel, sizeof m_OsdLabel, m_OsdValue[n], sizeof m_OsdValue[n]))
	{
		m_OsdLines[n] = {m_OsdLabel, m_OsdValue[n]};
		n++;
	}
	const unsigned nHz = m_CPU.GetClockRate ();
	snprintf (m_OsdValue[n], sizeof m_OsdValue[n], "%u.%uGHz", nHz / 1000000000, nHz / 100000000 % 10);
	m_OsdLines[n] = {"PI FREQ", m_OsdValue[n]};
	n++;
	snprintf (m_OsdValue[n], sizeof m_OsdValue[n], "%u\xB0" "C", m_CPU.GetTemperature ());
	m_OsdLines[n] = {"PI TEMP", m_OsdValue[n]};
	n++;
	m_nOsdLines = n;
	m_pOsdImageFont = 0;			// HDMI's box drawn again with these, and the TV frame's
	m_bOsdTVDrawn = FALSE;
	m_nOsdT0 = CTimer::GetClockTicks64 ();
	m_nOsdFrames0 = m_nFrames;
	m_nOsdLate0 = m_nLate;
	m_nOsdPasses = 0;
	m_nOsdBusySum = 0;
	m_nOsdBusyMax = 0;
}

// The box at the top right: on the TV frame (composite, HDMI 480p, 576p) in the logical surface's safe area, put into the
// page doubled as the screens are; on HDMI straight into the page, in a font for its size (HW 2X's frame of the game's size
// is scaled up by the GPU: 16 x 8 there)
// RaspMetal: a box drawn in cached memory made larger, each pixel nAcross by nDown times: for the HVS's frames whose
// pixels are finer than the game's (the Next's 720 across; HW 2X's), so the box's pixels come out square
static void Enlarge (std::vector<uint32_t> &rImage, int &rWidth, int nHeight, int nAcross, int nDown, int *pRect)
{
	if (nAcross == 1 && nDown == 1)
	{
		return;
	}
	const int nWide = rWidth * nAcross;
	std::vector<uint32_t> Large ((size_t) nWide * nHeight * nDown);
	for (int y = 0; y < nHeight * nDown; y++)
	{
		for (int x = 0; x < nWide; x++)
		{
			Large[(size_t) y * nWide + x] = rImage[(size_t) (y / nDown) * rWidth + x / nAcross];
		}
	}
	rImage.swap (Large);
	rWidth = nWide;
	pRect[0] *= nAcross;
	pRect[2] *= nAcross;
	pRect[1] *= nDown;
	pRect[3] *= nDown;
}

// The OSD's and the toast's look on HDMI for the frame drawn into: the display's own size (or HW 2X's of the tall machines), a
// Terminus for it; a frame of the game's size (the machines and METALSTATION), 5 x 7 flush in the
// corner, twice as large where the frame is twice as fine; MetalNext's half pixels, 8 x 8 twice across
struct TOsdLook { const TRMFont *pFont; int nAcross, nDown; bool bFlush; };
static TOsdLook OsdLook (const TRMSurface &F, bool bPlaced, bool bHalfPixels)
{
	if (bPlaced)
	{
		return {&fixed5x7, F.nWidth >= 500 ? 2 : 1, F.nHeight >= 400 ? 2 : 1, true};
	}
	if (bHalfPixels)
	{
		return {&vga8x8, 2, 1, false};
	}
	return {F.nHeight >= 1080 ? &terminusbold32x16 : F.nHeight >= 700 ? &terminusbold20x10 : &terminusbold16x8, 1, 1, false};
}

// RaspMetal: F6's, F7's toast for 1 s at the frame's bottom right, the OSD's look and font
// for the frame's size (HW 2X's and the HVS's frames, the game's size, scaled up as the OSD is); its place drawn again after
void CEmuKernel::Toast (const char *pTitle, const char *pValue)
{
	m_ToastTitle = pTitle;
	m_ToastValue = pValue;
	m_nToastUntil = CTimer::GetClockTicks64 () + 2000000;
	m_pToastImageFont = 0;
}

void CEmuKernel::DrawToast (unsigned nBuffer)
{
	if (CTimer::GetClockTicks64 () >= m_nToastUntil || m_bTV)
	{
		m_nToastUntil = 0;
		m_nBars = 2;			// the bars drawn again over its place in both pages (the picture is, every frame)
		return;
	}
	const TRMSurface &F = m_Frame[nBuffer];
	const boolean bHVS = m_nFrameScale == 1;
	const TOsdLook Look = OsdLook (F, bHVS && (m_pMachine->picture_size != 0 || AspectShown ()), bHVS && m_pMachine->half_pixels);
	const TRMFont &Font = *Look.pFont;
	if (m_pToastImageFont != &Font)
	{
		int nW = 24 * Font.nWidth;
		const int nH = 5 * Font.nHeight;	// the box with its margins
		m_ToastImage.assign ((size_t) nW * nH, 0);
		const TRMSurface O = {m_ToastImage.data (), nW, nH, nW};
		EmuDrawToast (O, Font, m_ToastTitle.c_str (), m_ToastValue.c_str (), m_ToastRect, Look.bFlush);
		Enlarge (m_ToastImage, nW, nH, Look.nAcross, Look.nDown, m_ToastRect);
		m_nToastImageW = nW;
		m_nToastImageH = nH * Look.nDown;
		m_pToastImageFont = &Font;
	}
	const int fx = F.nWidth - m_nToastImageW + m_ToastRect[0], fy = F.nHeight - m_nToastImageH + m_ToastRect[1];
	if (fx < 0 || fy < 0)
	{
		return;
	}
	EmuPutBox (F, fx, fy, m_ToastImage.data () + (size_t) m_ToastRect[1] * m_nToastImageW + m_ToastRect[0], m_nToastImageW,
		   m_ToastRect[2], m_ToastRect[3]);
}

void CEmuKernel::DrawOsd (unsigned nBuffer)
{
	const TEmuOsdModel M = {m_OsdLines, m_nOsdLines};
	if (m_bTV)
	{
		// drawn into the logical surface (cached memory) when its figures change or a screen drew over it, then each frame
		// its rows into the page, each logical row in nRowsEach rows, 16 bytes a store (RMPresent's pixel a store and
		// division cost 0.7 ms a frame on the 4B); the logical surface and the TV frame are both 720 wide
		const TRMSurface &F = m_Full[nBuffer], &P = m_Frame[nBuffer];
		if (!m_bOsdTVDrawn)
		{
			int Rect[4];
			const TRMSurface &S = m_Surface[nBuffer];
			EmuDrawOsd (S, *s_pFont, M, Rect);
			const int ox = (int) ((S.pPixels - F.pPixels) % F.nPitch), oy = (int) ((S.pPixels - F.pPixels) / F.nPitch);
			m_OsdTVRect[0] = ox + Rect[0], m_OsdTVRect[1] = oy + Rect[1], m_OsdTVRect[2] = Rect[2], m_OsdTVRect[3] = Rect[3];
			m_bOsdTVDrawn = TRUE;
		}
		if (F.nWidth != P.nWidth)
		{
			RMPresent (F, P, m_nRowsEach, m_OsdTVRect[0], m_OsdTVRect[1], m_OsdTVRect[2], m_OsdTVRect[3]);
			return;
		}
		for (int r = 0; r < m_OsdTVRect[3]; r++)
		{
			const int ly = m_OsdTVRect[1] + r;
			for (int k = 0; k < m_nRowsEach && ly * m_nRowsEach + k < P.nHeight; k++)
			{
				EmuPutBox (P, m_OsdTVRect[0], ly * m_nRowsEach + k, F.pPixels + (size_t) ly * F.nPitch + m_OsdTVRect[0], F.nPitch,
					   m_OsdTVRect[2], 1);
			}
		}
		return;
	}
	// HDMI: the box drawn into cached memory when its figures or its font change (each glyph pixel written straight into the
	// page, Device memory, cost 1.4 ms a frame on the 4B), then its rows copied into the page at the same top-right place
	const TRMSurface &F = m_Frame[nBuffer];
	const boolean bHVS = m_nFrameScale == 1;
	const TOsdLook Look = OsdLook (F, bHVS && (m_pMachine->picture_size != 0 || AspectShown ()), bHVS && m_pMachine->half_pixels);
	const TRMFont &Font = *Look.pFont;
	if (m_pOsdImageFont != &Font)
	{
		int nW = 32 * Font.nWidth;
		const int nH = (m_nOsdLines + 3) * (Font.nHeight + Font.nHeight / 4) + 2 * Font.nHeight;
		m_OsdImage.assign ((size_t) nW * nH, 0);
		const TRMSurface O = {m_OsdImage.data (), nW, nH, nW};
		const u64 nR0 = CTimer::GetClockTicks64 ();
		EmuDrawOsd (O, Font, M, m_OsdRect, Look.bFlush);
		Enlarge (m_OsdImage, nW, nH, Look.nAcross, Look.nDown, m_OsdRect);
		m_nOsdImageW = nW;
		const unsigned nRUs = (unsigned) (CTimer::GetClockTicks64 () - nR0);
		m_nOsdRenderUsMax = nRUs > m_nOsdRenderUsMax ? nRUs : m_nOsdRenderUsMax;
		m_pOsdImageFont = &Font;
	}
	const int fx = F.nWidth - m_nOsdImageW + m_OsdRect[0], fy = m_OsdRect[1];
	if (fx < 0 || fy + m_OsdRect[3] > F.nHeight)
	{
		return;
	}
	EmuPutBox (F, fx, fy, &m_OsdImage[(size_t) m_OsdRect[1] * m_nOsdImageW + m_OsdRect[0]], m_nOsdImageW, m_OsdRect[2], m_OsdRect[3]);
}

void CEmuKernel::CancelExit (void)
{
	m_nExitAsk = 0;
	if (m_Message == EXIT_QUESTION)
	{
		m_Message.clear ();
	}
	m_bDirty = TRUE;
}

void CEmuKernel::CancelRestart (void)
{
	m_nRestartAsk = 0;
	if (m_Message == RESTART_QUESTION)
	{
		m_Message.clear ();
	}
	m_bDirty = TRUE;
}

// A restart back into this app before anything is loaded (launched: app.txt names it again, as the video's restart)
int CEmuKernel::RestartHere (void)
{
	if (strcmp (CRMApps::Slot (), "root") != 0)
	{
		CString Error;
		m_Apps.SetNext (CRMApps::Slot (), &Error);
	}
	CRMClock::LeaveTime ();

	return 1;
}

// RaspMetal: keys at boot and the Pi 4's auto rule, in Initialize before any framebuffer: a Pi 4 with no display
// (no HDMI answering, no enable_tvout) gets none from the firmware, and SetFrameBuffer's failure halts the kernel; so
// the way out (C, auto's composite) comes first. USB is up; rminput's Update finds the keyboards
boolean CEmuKernel::BootKeys (void)
{
	// RaspMetal: keys at boot (the first Update finds the keyboards). C or H: composite or HDMI
	// forced, A auto again, at once, the way back without seeing the screen; held or pressed, until 1.5 s after the first
	// keyboard is found (2 s without one), the keyboard's first report and the key's time logged (a held C wasn't
	// seen in 300 ms). F12, Esc or a pad's Home, the machine's own screens instead of the last image
	boolean bVideoKey = FALSE;
	TRMVideoOutput VideoKey = RMVideoAuto;
	const u64 nKeysStart = CTimer::GetClockTicks64 ();
	u64 nKeyboardAt = 0, nReportAt = 0, nVideoKeyAt = 0;
	unsigned nFirstUsage = 0;
	u64 nFirstUsageAt = 0;
	for (;;)
	{
		const u64 nNow = CTimer::GetClockTicks64 ();
		if (bVideoKey || nNow > (nKeyboardAt != 0 ? nKeyboardAt + 1500000 : nKeysStart + 2000000))
		{
			break;
		}
		m_Input.Update ();
		if (nKeyboardAt == 0 && m_Input.GetKeyboards () > 0)
		{
			nKeyboardAt = nNow;
		}
		for (unsigned k = 0; k < RMINPUT_MAX_KEYBOARDS && nReportAt == 0; k++)
		{
			TRMKeyboardState State;
			if (m_Input.GetKeyboardState (k, &State) && State.nReports > 0)
			{
				nReportAt = nNow;
			}
		}
		u8 Held[32], Pressed[32];
		m_Input.GetKeyUsages (Held, Pressed);
		for (unsigned u = 0x04; u < 0xE0 && nFirstUsage == 0; u++)
		{
			if ((Held[u / 8] | Pressed[u / 8]) & (1 << (u % 8)))
			{
				nFirstUsage = u;
				nFirstUsageAt = nNow;
			}
		}
		static const struct { unsigned nUsage; TRMVideoOutput Output; } VideoKeys[] =	// HID keyboard usages
			{{0x06, RMVideoComposite}, {0x0B, RMVideoHDMI}, {0x04, RMVideoAuto}};		// C, H, A
		for (const auto &K : VideoKeys)
		{
			if (!bVideoKey && ((Held[K.nUsage / 8] | Pressed[K.nUsage / 8]) & (1 << (K.nUsage % 8))))
			{
				bVideoKey = TRUE;
				VideoKey = K.Output;
				nVideoKeyAt = nNow;
			}
		}
		const unsigned UsageF12 = 0x45, UsageEsc = 0x29;	// held or pressed, as C and H
		m_bBootStay =    m_bBootStay
			|| (Held[UsageF12 / 8] | Pressed[UsageF12 / 8]) & (1 << (UsageF12 % 8))
			|| (Held[UsageEsc / 8] | Pressed[UsageEsc / 8]) & (1 << (UsageEsc % 8));
		for (unsigned p = 0; p < 4 && !m_bBootStay; p++)
		{
			unsigned b;
			int x, y;
			m_bBootStay = m_Input.GetPad (p, &b, &x, &y) && (b & GamePadButtonGuide);
		}
		m_Scheduler.MsSleep (10);	// the link and USB meanwhile
	}
	#define KEYS_MS(t)	((t) != 0 ? (int) (((t) - nKeysStart) / 1000) : -1)
	m_Logger.Write (From, LogNotice, "boot keys (ms from %u, -1 none): keyboard %d, first report %d, first key 0x%02x at %d, %s at %d",
			(unsigned) (nKeysStart / 1000), KEYS_MS (nKeyboardAt), KEYS_MS (nReportAt), nFirstUsage, KEYS_MS (nFirstUsageAt),
			bVideoKey ? CRMVideo::OutputName (VideoKey) : "no video key", KEYS_MS (nVideoKeyAt));
	#undef KEYS_MS
	if (bVideoKey)
	{
		while (m_Input.GetKey () != RMKeyNone)		// the tap typed nothing into the app
		{
		}
		if (CRMVideo::BootKey (VideoKey))
		{
			m_Logger.Write (From, LogNotice, "restart (a video key at boot)");
			return TRUE;
		}
	}
	// the Pi 4 family on auto: composite when no HDMI display answers, HDMI when one does, by a restart
	if (!bVideoKey && CRMVideo::AutoSwitch ())
	{
		m_Logger.Write (From, LogNotice, "restart (auto: the other output)");
		return TRUE;
	}

	return FALSE;
}

void CEmuKernel::Exit (void)
{
	Unload ();
	SaveSettings ();
	CString Error;
	if (!m_Apps.SetNext (0, &Error))
	{
		m_Logger.Write (From, LogError, "exit: %s", (const char *) Error);
	}
}

int CEmuKernel::Run (void)
{
	if (m_bBootRestart)		// RaspMetal: BootKeys chose another output, before the frame
	{
		return RestartHere ();
	}
	m_Logger.Write (From, LogNotice, "boot app=%s build=%s cpu=%u MHz", m_pMachine->id, RM_BUILD,
			m_CPU.GetClockRate () / 1000000);
	// RaspMetal: the machine's folder made when missing: a new card has only APPS/<id>/ from the catalog,
	// and the settings, the remembered screens and a credit section's file (METALZX's SPECTRUM/ESPECTRUM.zx) go there
	if (m_pMachine->dir != 0 && m_pMachine->dir[0] != '\0')
	{
		mkdir (m_pMachine->dir, 0777);		// refused when there
	}
	Scan ();
	LoadSettings ();
	LoadGameRows ();
	TakeGameRows (m_LastPath);			// the outer screen's per-game rows: the last game's
	ApplyMachineRows ();
	StartLink ();

	// RaspMetal: a Pi 4's display on HDMI1 gets neither config.txt's mode nor sound:
	// no emulator, a notice asking for HDMI0 until a key or button restarts
	if (CRMVideo::GetHDMIPort () == 1)
	{
		return WrongHDMIPort ();
	}

	if (m_pMachine->outer != 0)		// RaspMetal: every machine's own screens, its description
	{
		EmuOuterSet (m_pMachine->outer, m_pMachine->release);
	}
	// RaspMetal: a machine's own screens decide what the boot starts with (the last image booted
	// at once, unless F12, Esc or a pad's Home was held or pressed)
	if (m_pMachine->ui != 0)
	{
		boolean bStay = m_bBootStay;
		if (bStay)
		{
			m_Logger.Write (From, LogNotice, "a key held at boot: the outer screen");
		}
		CString Prompt;
		if (!bStay && CRMVideo::GetPrompt (&Prompt))	// a video mode chosen before this boot: asked in the outer
		{						// screen (a game's picture shows no question, and it went back)
			bStay = TRUE;
			m_Logger.Write (From, LogNotice, "rmvideo asks at boot: the outer screen");
		}
		char Start[256];
		if (m_pMachine->ui->open (m_LastPath.c_str (), bStay, Start, sizeof Start) == EmuUIStart)
		{
			StartPath (Start);
		}
		m_bDirty = TRUE;
	}

	ShowFrame (0);
	CRMVideo::WaitForVerticalSync (m_pFrameBuffer);	// RaspMetal: the HVS's on a Pi 4
	m_nLastVSync = CTimer::GetClockTicks64 ();
	Present ();					// RaspMetal: the Pi 5's

	if (CKernelOptions::Get ()->GetAppOptionDecimal ("rmdev", 0) == 1)	// RaspMetal: WatchdogTick
	{
		CString Error;
		if (m_Files.IsMounted () && strcmp (CRMApps::Slot (), "root") != 0)
		{
			m_Apps.SetNext (0, &Error);	// the next boot is the launcher's, whatever happens here
		}
		s_nHeartbeat = CTimer::GetClockTicks64 ();
		s_pWatchdog = &m_Watchdog;
		m_Watchdog.Start (CBcmWatchdog::MaxTimeoutSeconds);
		m_Timer.RegisterPeriodicHandler (WatchdogTick);
		m_Logger.Write (From, LogNotice, "development: app.txt emptied, the watchdog on");
	}

	boolean bInGame = FALSE;			// the last pass ran the game (KeysIntoGame when it resumes)
	while (!m_bExit)
	{
		s_nHeartbeat = CTimer::GetClockTicks64 ();
		if (s_nHang != 0)			// the link's `hang`: a freeze on purpose, for the watchdog's test
		{
			if (s_nHang == 2)
			{
				__asm__ volatile ("msr daifset, #3");
			}
			for (;;)
			{
				__asm__ volatile ("yield");
			}
		}
		const u64 nInput0 = CTimer::GetClockTicks64 ();		// RaspMetal: also the pass's start, for the OSD's BUSY
		m_Input.Update ();
		const unsigned nInputUs = (unsigned) (CTimer::GetClockTicks64 () - nInput0);
		if (nInputUs > m_nInputUsMax) m_nInputUsMax = nInputUs;
		m_CPU.Update ();
		const boolean bInput = m_State == StatePicker && m_pMachine->ui != 0 && m_InState.bShown;
		if (m_Input.ExitRequested ())
		{
			if (bInput && m_InState.View != RMInputMain)	// INPUT's ASSIGN or TEST: back to its rows
			{
				m_InHost.Close (&m_InState);
				m_bDirty = TRUE;
			}
			else if (!m_bStandalone)		// standalone: nowhere to go
			{
				break;
			}
		}
		if (bInput)		// ASSIGN's answers, a pad's X or Y marking its player, the TESTs live
		{
			if (!m_bInShown) m_Input.ClearPressed ();	// what was pressed before marks no row
			const char *pSay = 0;
			if (m_InHost.Frame (&m_InModel, &m_InState, &pSay)) m_bDirty = TRUE;
			if (pSay != 0) m_InSaid = pSay;
		}
		m_bInShown = bInput;
		for (unsigned nKey; !m_bExit && (nKey = m_Input.GetKey ()) != RMKeyNone; )
		{
			HandleKey (nKey);
		}
#ifdef EMU_RMNET
		NetPass ();				// NETWORK's scan, clock, typing, file server, the clock started
#endif
		InfoPass ();				// ABOUT's technical page, once a second while shown
		if (m_Request != RequestNone && !m_bRequestDone)
		{
			DoRequest ();
			m_bRequestDone = TRUE;
		}
#ifdef EMU_RMNET
		if (g_Files.bPlay)			// RaspMetal: PLAY ON THE PI, as the link's `load <path>`
		{
			const int nResult = StartPath (g_Files.PlayPath);
			strncpy (g_Files.PlayMessage, m_Message.c_str (), sizeof g_Files.PlayMessage - 1);
			g_Files.PlayMessage[sizeof g_Files.PlayMessage - 1] = '\0';
			g_Files.bPlay = FALSE;
			g_Files.nPlayResult = nResult >= 0 ? 1 : -1;
		}
#endif
		// the video's question: in the menu's note or the picker's footer, counting down
		if (!m_bVideoReboot)
		{
			boolean bReboot = FALSE;
			CRMVideo::Poll (&bReboot);
			m_bVideoReboot = bReboot;
		}
		CString Prompt, KeepMode, KeepOld;
		unsigned nKeepSeconds = 0, nKeepTotal = 0;
		if (m_pMachine->ui != 0)	// a machine's own screens: a dialog, the seconds counted down
		{
			if (CRMVideo::GetTrial (&KeepMode, &KeepOld, &nKeepSeconds, &nKeepTotal))
			{
				if (!m_bKeep || (int) nKeepSeconds != m_Keep.nSeconds || m_KeepMode != (const char *) KeepMode)
				{
					m_KeepMode = (const char *) KeepMode;
					m_KeepOld = (const char *) KeepOld;
					m_Keep = {m_KeepMode.c_str (), m_KeepOld.c_str (), (int) nKeepSeconds, (int) nKeepTotal};
					m_bKeep = TRUE;
					m_bDirty = TRUE;
				}
			}
			else if (m_bKeep)
			{
				m_bKeep = FALSE;
				ResetChoices ();	// kept or gone back: the rows show what is set
				m_bDirty = TRUE;
			}
		}
		else if (CRMVideo::GetPrompt (&Prompt))
		{
			std::string &rLine = m_State == StateMenu ? m_Note : m_Message;
			if (rLine != (const char *) Prompt)
			{
				rLine = (const char *) Prompt;
				m_bDirty = TRUE;
			}
			m_bVideoPrompt = TRUE;
		}
		else if (m_bVideoPrompt)
		{
			m_bVideoPrompt = FALSE;
			m_Note.clear ();
			m_Message.clear ();
			m_bDirty = TRUE;
		}
		if (m_nRestartAsk != 0 && CTimer::GetClockTicks64 () > m_nRestartAsk)	// RESTART's question, 5 s
		{
			CancelRestart ();
		}
		if (m_nExitAsk != 0 && CTimer::GetClockTicks64 () > m_nExitAsk)		// EXIT's
		{
			CancelExit ();
		}
		if (m_bVideoReboot || m_bRestart || m_bNetRestart)
		{
			// back into this app with the battery RAM and settings saved; app.txt written again, so it
			// carries the app's own video lines just chosen (it kept those of the launch)
			m_Logger.Write (From, LogNotice, m_bNetRestart ? "restart (NETWORK)" : m_bRestart ? "restart (SETTINGS' RESTART)"
										       : "restart (video)");
			Unload ();
			SaveSettings ();
			if (strcmp (CRMApps::Slot (), "root") != 0)
			{
				CString Error;
				m_Apps.SetNext (CRMApps::Slot (), &Error);
			}
			CRMClock::LeaveTime ();
			return 1;
		}

		UpdateFrameBuffer ();			// RaspMetal
		if (m_State == StateGame && !bInGame && m_pMachine->keyboard_own)
		{
			KeysIntoGame ();
		}
		bInGame = m_State == StateGame;
		if (m_State == StateGame && m_nLoaded >= 0)
		{
			RunFrame ();
			char Why[64] = "";
			if (m_pMachine->ended != 0 && m_pMachine->ended (Why, sizeof Why))	// RaspMetal: the game ended
			{									// by itself: stopped as EXIT TO MENU
				const std::string Name = m_Games[m_nLoaded].Name;			// does, the reason on the outer screen
				m_Logger.Write (From, LogNotice, "%s %s", Name.c_str (), Why);
				Unload ();
				m_Message = Name + " " + Why;
				m_State = StatePicker;
				m_bDirty = TRUE;
			}
		}
		else if (m_bDirty)
		{
			m_bDirty = FALSE;
			const u64 nRedraw0 = CTimer::GetClockTicks64 ();
			Redraw ();
			const unsigned nRedrawUs = (unsigned) (CTimer::GetClockTicks64 () - nRedraw0);
			m_nRedrawUsMax = nRedrawUs > m_nRedrawUsMax ? nRedrawUs : m_nRedrawUsMax;
		}
		if (m_bOsd)				// RaspMetal: the pass's busy time, the figures each second
		{
			const unsigned nBusy = (unsigned) (CTimer::GetClockTicks64 () - nInput0);
			m_nOsdBusySum += nBusy;
			m_nOsdBusyMax = nBusy > m_nOsdBusyMax ? nBusy : m_nOsdBusyMax;
			m_nOsdPasses++;
			if (CTimer::GetClockTicks64 () - m_nOsdT0 >= 1000000)
			{
				OsdSecond (FALSE);
			}
		}
		WaitFrame ();
	}

	Exit ();

	return 1;		// reboot, into the launcher
}

// ABOUT's technical page: its rows; the card's size and space (FatFs may count the free
// clusters: slow) and the display's name (its EDID) only when bSlow, as the page opens
void CEmuKernel::FillInfo (boolean bSlow)
{
	static char s_Spare[InfoText];
	int n = 0;
	auto Head = [this, &n] (const char *p) { if (n < InfoRows) m_InfoRows[n++] = {p, 0, 0}; };
	auto Row = [this, &n] (const char *pLabel) -> char *
	{
		if (n >= InfoRows) return s_Spare;
		m_InfoRows[n] = {0, pLabel, m_InfoText[n]};
		return m_InfoText[n++];
	};
	const CMachineInfo *pInfo = CMachineInfo::Get ();
	CBcmPropertyTags Tags;

	Head ("PROGRAM");
	const char *pVersion = m_pMachine->version != 0 ? m_pMachine->version
			       : m_pMachine->outer != 0 ? m_pMachine->outer->version : 0;
	if (pVersion != 0) snprintf (Row ("VERSION"), InfoText, "%s (%s)", pVersion, RM_BUILD);
	else snprintf (Row ("VERSION"), InfoText, "build %s", RM_BUILD);
	char Gcc[16];
	snprintf (Gcc, sizeof Gcc, "%s", __VERSION__);
	if (char *p = strchr (Gcc, ' ')) *p = '\0';
	snprintf (Row ("CIRCLE"), InfoText, "%s, GCC %s", CIRCLE_VERSION_STRING, Gcc);

	Head ("BOARD");
	snprintf (Row ("MODEL"), InfoText, "%s", pInfo->GetMachineName ());
	const unsigned nRev = pInfo->GetModelRevision ();
	snprintf (Row ("REVISION"), InfoText, "1.%u (%06x)", nRev != 0 ? nRev - 1 : 0, pInfo->GetRevisionRaw ());
	const unsigned nRAM = pInfo->GetRAMSize ();
	if (nRAM >= 1024 && nRAM % 1024 == 0) snprintf (Row ("CHIP"), InfoText, "%s, %u GB", pInfo->GetSoCName (), nRAM / 1024);
	else snprintf (Row ("CHIP"), InfoText, "%s, %u MB", pInfo->GetSoCName (), nRAM);
	TPropertyTagSimple Fw;
	if (Tags.GetTag (PROPTAG_GET_FIRMWARE_REVISION, &Fw, sizeof Fw))	// its build time, Unix seconds: the date
	{
		const int z = (int) (Fw.nValue / 86400) + 719468, era = z / 146097, doe = z - era * 146097;	// days to y-m-d
		const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
		const int mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
		snprintf (Row ("FIRMWARE"), InfoText, "%04d-%02d-%02d", yoe + era * 400 + (m <= 2), m, d);
	}

	Head ("CPU");
	const TSoCType SoC = pInfo->GetSoCType ();
	snprintf (Row ("CORES"), InfoText, "4 x Cortex-%s", SoC == SoCTypeBCM2712 ? "A76" : SoC == SoCTypeBCM2711 ? "A72" : "A53");
	snprintf (Row ("CLOCK"), InfoText, "%u MHz (max %u)", m_CPU.GetClockRate () / 1000000, m_CPU.GetMaxClockRate () / 1000000);
	TPropertyTagSimple Thr;
	Thr.nValue = 0;
	const unsigned nThr = Tags.GetTag (PROPTAG_GET_THROTTLED, &Thr, sizeof Thr, 4) ? Thr.nValue : 0;
	snprintf (Row ("TEMPERATURE"), InfoText, "%u\xB0" "C, %s", m_CPU.GetTemperature (),
		  (nThr & 1) ? "under-voltage" : (nThr & 4) ? "throttled" : (nThr & 10) ? "capped" : "not throttled");

	Head ("MEMORY");
	snprintf (Row ("FREE"), InfoText, "%u MB", (unsigned) (CMemorySystem::Get ()->GetHeapFreeSpace (HEAP_ANY) >> 20));
	const unsigned nUp = CTimer::Get ()->GetUptime ();
	snprintf (Row ("UPTIME"), InfoText, "%u:%02u:%02u", nUp / 3600, nUp / 60 % 60, nUp % 60);

	Head ("STORAGE");
	if (bSlow || m_InfoCard[0] == '\0')
	{
		DWORD nFree = 0;
		FATFS *pFS = 0;
		if (f_getfree ("SD:", &nFree, &pFS) == FR_OK && pFS != 0)
		{
			const u64 nTotal = (u64) (pFS->n_fatent - 2) * pFS->csize * 512, nFreeB = (u64) nFree * pFS->csize * 512;
			const unsigned t = (unsigned) (nTotal * 10 >> 30), f = (unsigned) (nFreeB * 10 >> 30);	// GB, one decimal
			snprintf (m_InfoCard, sizeof m_InfoCard, "%u.%u GB, %u.%u GB free", t / 10, t % 10, f / 10, f % 10);
		}
		else
		{
			snprintf (m_InfoCard, sizeof m_InfoCard, "-");
		}
	}
	snprintf (Row ("SD CARD"), InfoText, "%s", m_InfoCard);

	Head ("VIDEO AND SOUND");
	CString Video;
	CRMVideo::Describe (&Video);
	const unsigned nPeriod = CRMVideo::GetFrameUs (), cHz = nPeriod != 0 ? (100000000U + nPeriod / 2) / nPeriod : 0;
	snprintf (Row ("VIDEO"), InfoText, "%s, %u.%02u Hz", (const char *) Video, cHz / 100, cHz % 100);
	if (bSlow || m_InfoDisplay[0] == '\0')
	{
		CString Name;
		snprintf (m_InfoDisplay, sizeof m_InfoDisplay, "%s", CRMVideo::GetDisplayName (&Name) ? (const char *) Name
					: m_bComposite ? "a TV (composite)" : "-");
	}
	snprintf (Row ("DISPLAY"), InfoText, "%s", m_InfoDisplay);
	snprintf (Row ("SOUND"), InfoText, "%s, %uX, %s", !m_Sound.IsStarted () ? "none" : m_Sound.IsJack () ? "jack" : "HDMI",
		  m_nGain[SoundOnJack () ? 1 : 0],
		  m_pMachine->samples_stereo == 0 ? "mono" : m_bMono ? "mono (mixed)" : "stereo");

#ifdef EMU_RMNET
	Head ("NETWORK");
	snprintf (Row ("ETHERNET"), InfoText, "%s", m_NetModel.pEthernet != 0 ? m_NetModel.pEthernet : "-");
	snprintf (Row ("ADDRESS"), InfoText, "%s", m_NetModel.pAddress != 0 ? m_NetModel.pAddress : "-");
	CString Mac = "-";
	CNetSubSystem *pNet = m_Net.GetNet ();
	if (pNet != 0 && pNet->GetNetDeviceLayer () != 0 && pNet->GetNetDeviceLayer ()->GetMACAddress () != 0)
	{
		pNet->GetNetDeviceLayer ()->GetMACAddress ()->Format (&Mac);
	}
	snprintf (Row ("MAC"), InfoText, "%s", (const char *) Mac);
	if (m_NetModel.bWiFiGroup) snprintf (Row ("WI-FI"), InfoText, "%s", m_NetModel.pWifi != 0 ? m_NetModel.pWifi : "-");
	snprintf (Row ("FILE SERVER"), InfoText, "%s", g_Files.bOpen ? "on" : "off");
#endif

	Head ("USB");
	const int nFirst = n;
	for (int i = 0; i < m_InModel.nKeyboards; i++)
	{
		snprintf (Row ("KEYBOARD"), InfoText, "%s", m_InModel.pKeyboards[i].pName != 0 ? m_InModel.pKeyboards[i].pName : "-");
	}
	for (int i = 0; i < 4; i++)
	{
		if (m_InModel.Players[i].pName != 0) snprintf (Row ("PAD"), InfoText, "%s", m_InModel.Players[i].pName);
	}
	for (int i = 0; i < m_InModel.nMice; i++)
	{
		snprintf (Row ("MOUSE"), InfoText, "%s", m_InModel.pMice[i].pName != 0 ? m_InModel.pMice[i].pName : "-");
	}
	if (n == nFirst) snprintf (Row ("DEVICES"), InfoText, "none");
	m_Info.nRows = n;
}

void CEmuKernel::InfoPass (void)
{
	if (!m_Info.bShown || m_State != StatePicker || m_pMachine->ui == 0)
	{
		m_bInfoWas = FALSE;
		return;
	}
	const unsigned nSecond = CTimer::Get ()->GetUptime ();
	if (!m_bInfoWas || nSecond != m_nInfoSecond)
	{
		FillInfo (!m_bInfoWas);			// opening: the card's space and the display's name too
		m_bInfoWas = TRUE;
		m_nInfoSecond = nSecond;
		m_bDirty = TRUE;
	}
}

#ifdef EMU_CATALOG_FILES
unsigned EmuCatalogFiles (const char *pId, const char *pHeading, std::string &rSaid);	// emu_catfiles.cpp
#endif

#ifdef EMU_RMNET
// RaspMetal: NETWORK in the outer screen, each pass: the host's poll (JOIN's scan), the clock redrawn each
// second while it shows, typed characters for its field, the file server's jobs; the clock started without a link
// (standalone); a network change's restart once its message has been read
void CEmuKernel::NetPass (void)
{
	m_NetHost.Poll ();
	const boolean bNet = m_State == StatePicker && m_pMachine->ui != 0 && m_NetModel.bShown;
	if (bNet)
	{
		const unsigned nSecond = CTimer::Get ()->GetUptime ();
		if (nSecond != m_nNetSecond)
		{
			m_nNetSecond = nSecond;
			m_bDirty = TRUE;
		}
		for (char ch; (ch = m_Input.GetChar ()) != 0; )
		{
			if (m_NetHost.IsTyping ())
			{
				m_NetHost.Char (ch);
			}
		}
	}
	static unsigned s_nFilesSeen = 0;
	if (g_Files.nChanges != s_nFilesSeen)
	{
		s_nFilesSeen = g_Files.nChanges;
		m_bDirty = TRUE;		// the jobs on NETWORK, the lists read again
	}
	TakeNetHost ();
#ifdef EMU_CATALOG_FILES
	// the machine's files the card lacks (METALSTATION's BIOS), from the catalog: once a boot, in the outer
	// screen (never over a game), as soon as the network is up; no question asked
	if (!m_bFilesTried && m_State == StatePicker && m_pMachine->files_wanted != 0 && m_Net.IsRunning ())
	{
		m_bFilesTried = TRUE;
		const char *pHeading = m_pMachine->files_wanted ();
		if (pHeading != 0)
		{
			std::string Said;
			const unsigned nGot = EmuCatalogFiles (m_pMachine->id, pHeading, Said);
			if (!Said.empty ())
			{
				m_Message = nGot > 0 && m_pMachine->files_done != 0 ? m_pMachine->files_done : Said;
			}
			if (nGot > 0)
			{
				g_Files.nChanges++;	// the outer screen reads the card again (a `missing` notice goes)
			}
			m_Input.ClearPressed ();
			m_bDirty = TRUE;
		}
	}
#endif
	if (m_pLink == 0 && CRMClock::Get () == 0 && m_Net.IsRunning ())
	{
		new CRMClock (m_Net.GetNet ());	// the time without the link (standalone)
	}
	if (m_NetHost.RestartRequested () && !m_bNetRestart)
	{
		if (m_nNetRestart == 0)
		{
			m_nNetRestart = 60;		// a second to read the message
		}
		else if (--m_nNetRestart == 0)
		{
			m_bNetRestart = TRUE;
		}
	}
}

void CEmuKernel::TakeNetHost (void)
{
	if (m_NetHost.TakeDirty ())
	{
		m_bDirty = TRUE;
	}
	const char *pMessage;
	if (m_NetHost.TakeMessage (&pMessage))
	{
		m_NetSaid = pMessage != 0 ? pMessage : "";
		m_bDirty = TRUE;
	}
}
#endif

void CEmuKernel::StartLink (void)
{
#ifdef EMU_RMNET
	// RaspMetal (superseding): the network always (the cable or Wi-Fi: the clock, NETWORK's
	// file server on demand); standalone, the link only for development, when the card's root has devlink.txt (its
	// contents don't matter): a release card has none, and the link (files, keys, reboots, no password) stays off
	m_NetHost.LoadKnown ();			// NETWORK's networks saved (wpa_supplicant.conf), as the launcher at boot
	if (!m_Net.Initialize ())		// rmnet, after the card is mounted (the chip's firmware)
	{
		return;
	}
	CNetSubSystem *pNet = m_Net.GetNet ();
	if (m_bStandalone)
	{
		FILINFO Info;
		if (f_stat ("SD:/devlink.txt", &Info) != FR_OK)
		{
			m_Logger.Write (From, LogNotice, "standalone: the network, no link (no devlink.txt)");
			return;
		}
		m_Logger.Write (From, LogNotice, "standalone: devlink.txt, the link too");
	}
#else
	// RaspMetal: standalone, the network and the link only for development, when the
	// card's root has devlink.txt (its contents don't matter); a release card has none: no DHCP, no link
	if (m_bStandalone)
	{
		FILINFO Info;
		if (f_stat ("SD:/devlink.txt", &Info) != FR_OK)
		{
			m_Logger.Write (From, LogNotice, "standalone: no devlink.txt, no network");
			return;
		}
		m_Logger.Write (From, LogNotice, "standalone: devlink.txt, the network and the link");
	}
	if (!m_Net.Initialize (FALSE))
	{
		return;
	}
	CNetSubSystem *pNet = &m_Net;
#endif
	m_pLink = new CRMLink (pNet, m_pMachine->id, RM_BUILD);
	m_pLink->Register ("games", CmdGames, this, "games [skip]: the games in the machine's folder");
	CRMVideo::Register (m_pLink);
	m_pLink->Register ("load", CmdLoad, this, "load <n> or <path>: start game n (from games), or the one at a card path (spaces as one)");
	m_pLink->Register ("emu", CmdEmu, this, "the state, the game, frames, late, sound");
	if (s_pWatchdog != 0 || CKernelOptions::Get ()->GetAppOptionDecimal ("rmdev", 0) == 1)
	{
		m_pLink->Register ("guard", CmdGuard, this, "guard <s>: restart into the launcher unless said again within s seconds; 0: off");
		m_pLink->Register ("hang", CmdHang, this, "hang [irq]: stop the loop (irq: interrupts off too), for the watchdog's test");
	}
	m_pLink->Register ("state", CmdState, this, "state save|load <1-9, A-Z>");
	m_pLink->Register ("menu", CmdMenu, this, "open or close the menu");
	m_pLink->Register ("tone", CmdTone, this, "tone <ms>: a 440 Hz square wave in place of the game's sound");
	m_pLink->Register ("gain", CmdGain, this, "gain [1-8]: the sound's gain (and limiter), this boot only; none: as it is");
	m_Input.Register (m_pLink);
	if (m_Files.IsMounted ())
	{
		m_Files.Register (m_pLink);
		m_Apps.Register (m_pLink);
	}
	m_pLink->Event ("boot", "app=%s ver=%s games=%u", m_pMachine->id, RM_BUILD, (unsigned) m_Games.size ());
}

boolean CEmuKernel::CmdGuard (int argc, char **argv, CString *pReply, void *pParam)
{
	if (argc >= 2)
	{
		s_nGuardAt = CTimer::GetClockTicks64 ();
		s_nGuardUs = (u64) atoi (argv[1]) * 1000000;
	}
	pReply->Format ("guard=%u watchdog=%d", (unsigned) (s_nGuardUs / 1000000), s_pWatchdog != 0 ? 1 : 0);
	return TRUE;
}

boolean CEmuKernel::CmdHang (int argc, char **argv, CString *pReply, void *pParam)
{
	s_nHang = argc >= 2 ? 2 : 1;
	*pReply = "hanging at the next pass";
	return TRUE;
}

boolean CEmuKernel::CmdGames (int argc, char **argv, CString *pReply, void *pParam)
{
	CEmuKernel *pThis = (CEmuKernel *) pParam;
	const unsigned nSkip = argc >= 2 ? (unsigned) atoi (argv[1]) : 0;
	pReply->Format ("n=%u", (unsigned) pThis->m_Games.size ());
	for (unsigned i = nSkip; i < pThis->m_Games.size () && pReply->GetLength () < 700; i++)
	{
		CString Entry;
		std::string Name = pThis->m_Games[i].Name;
		std::replace (Name.begin (), Name.end (), ' ', '_');
		std::replace (Name.begin (), Name.end (), '@', '_');
		Entry.Format (" %u:%s", i, Name.c_str ());
		pReply->Append (Entry);
	}

	return TRUE;
}

boolean CEmuKernel::CmdLoad (int argc, char **argv, CString *pReply, void *pParam)
{
	CEmuKernel *pThis = (CEmuKernel *) pParam;
	if (argc < 2)
	{
		*pReply = "usage: load <n> | load <path>";
		return FALSE;
	}
	const bool bPath = strchr (argv[1], '/') != 0 || strchr (argv[1], '.') != 0;	// RaspMetal: a card path
	const unsigned n = bPath ? 0 : (unsigned) atoi (argv[1]);
	if (bPath)
	{
		pThis->m_RequestPath = argv[1];
		for (int i = 2; i < argc; i++)		// RaspMetal: a path with spaces, its words joined by one
		{
			pThis->m_RequestPath += ' ';
			pThis->m_RequestPath += argv[i];
		}
	}
	if (!pThis->Request (bPath ? RequestLoadPath : RequestLoad, (int) n))
	{
		*pReply = "busy";
		return FALSE;
	}
	if (pThis->m_nRequestResult != 0)
	{
		std::string Message = pThis->m_Message;
		std::replace (Message.begin (), Message.end (), '@', '_');
		pReply->Format ("cannot_load %s", Message.c_str ());
		return FALSE;
	}
	pReply->Format ("loaded=%u pal=%d", bPath ? (unsigned) pThis->m_nLoaded : n, pThis->m_pMachine->pal () ? 1 : 0);

	return TRUE;
}

boolean CEmuKernel::CmdEmu (int argc, char **argv, CString *pReply, void *pParam)
{
	CEmuKernel *pThis = (CEmuKernel *) pParam;
	static const char *const States[] = {"picker", "game", "menu"};
	const unsigned nQueued = pThis->m_Sound.GetQueued ();
	pReply->Format ("state=%s game=%d pal=%d picture=%s timing=%s frames=%u late=%u frame_avg_us=%u frame_max_us=%u"
			" sound=%d queued=%u stretch=%d..%d underruns=%u peak=%d cpu_mhz=%u", States[pThis->m_State], pThis->m_nLoaded,
			pThis->m_nLoaded >= 0 && pThis->m_pMachine->pal () ? 1 : 0,
			pThis->ScaleLabel (pThis->GameScale ()),		// RaspMetal: the scale drawn
			pThis->m_bOwnTiming ? "machine" : "video", pThis->m_nFrames, pThis->m_nLate,
			pThis->m_nFrames != 0 ? (unsigned) (pThis->m_nFrameUsSum / pThis->m_nFrames) : 0,
			pThis->m_nFrameUsMax, pThis->m_Sound.IsStarted () ? 1 : 0, nQueued, pThis->m_Sound.GetStretchMin (),
			pThis->m_Sound.GetStretchMax (), pThis->m_Sound.GetUnderruns (), pThis->m_Sound.GetPeak (),
			pThis->m_CPU.GetClockRate () / 1000000);
	CString Draw;		// RaspMetal: the picture's drawing (EmuDrawGame), average and most
	Draw.Format (" draw_avg_us=%u draw_max_us=%u pic_w=%d crop=%s aspect=%s frame_scale=%d hvs_failed=%d",
		     pThis->m_nDraws != 0 ? (unsigned) (pThis->m_nDrawUsSum / pThis->m_nDraws) : 0,
		     pThis->m_nDrawUsMax, pThis->m_nPicW,	// RaspMetal: pic_w, the picture's width
		     s_CropLabel[pThis->m_nCrop], pThis->AspectShown () ? s_AspectLabel[pThis->m_Aspect] : "-", pThis->m_nFrameScale, pThis->m_bHVSFailed ? 1 : 0);
	pReply->Append (Draw);
	CString Gain;		// RaspMetal: the sound's gain and the loudest sent after it and the limiter
	CString Redraws;	// RaspMetal: the screens' and the menu's drawing, the longest since the last emu, and the last menu's parts
	Redraws.Format (" redraw_us=%u menu_game_us=%u menu_panel_us=%u menu_build_us=%u", pThis->m_nRedrawUsMax,
			pThis->m_nMenuGameUs, pThis->m_nMenuPanelUs, pThis->m_nMenuBuildUs);
	pThis->m_nRedrawUsMax = 0;
	pReply->Append (Redraws);
	Gain.Format (" jack=%d gain=%u out_peak=%d osd=%d osd_us=%u osd_avg_us=%u osd_render_us=%u", pThis->m_Sound.IsJack () ? 1 : 0, pThis->m_Sound.GetGain (),
		     pThis->m_Sound.GetOutPeak (), pThis->m_bOsd ? 1 : 0, pThis->m_nOsdDrawUsMax,
		     pThis->m_nOsdDraws != 0 ? (unsigned) (pThis->m_nOsdDrawUsSum / pThis->m_nOsdDraws) : 0, pThis->m_nOsdRenderUsMax);
	pThis->m_nOsdDrawUsMax = pThis->m_nOsdRenderUsMax = 0;
	pThis->m_nOsdDrawUsSum = 0;
	pThis->m_nOsdDraws = 0;
	pReply->Append (Gain);
	CString Timing;		// RaspMetal: the refreshes, to compare with frames (six in five...)
	Timing.Format (" vsyncs=%u input_max_us=%u tasks_over_max_us=%u tasks_over_2ms=%u vsync_wait_max_us=%u",
		       pThis->m_nVSyncs, pThis->m_nInputUsMax, pThis->m_nTasksOverUsMax, pThis->m_nTasksOver2ms,
		       pThis->m_nVSyncWaitUsMax);	// the passes' parts, the most since the last emu
	pReply->Append (Timing);
	if (pThis->m_nLoaded >= 0 && pThis->m_pMachine->stat != 0)
	{
		char Stat[256];		// the machine's own figures (FM: fm_detect, fm_writes, fm_peak...)
		pThis->m_pMachine->stat (Stat, sizeof Stat);
		pReply->Append (" ");
		pReply->Append (Stat);
	}
	pThis->m_nFrameUsMax = 0;
	pThis->m_nDrawUsMax = 0;
	pThis->m_nInputUsMax = pThis->m_nTasksOverUsMax = pThis->m_nTasksOver2ms = pThis->m_nVSyncWaitUsMax = 0;
	pThis->m_Sound.ResetPeaks ();			// the underruns count since the load

	return TRUE;
}

boolean CEmuKernel::CmdState (int argc, char **argv, CString *pReply, void *pParam)
{
	CEmuKernel *pThis = (CEmuKernel *) pParam;
	if (argc < 3 || pThis->m_nLoaded < 0 || (strcmp (argv[1], "save") != 0 && strcmp (argv[1], "load") != 0))
	{
		*pReply = "usage: state save|load <1-9, A-Z> (with a game loaded)";
		return FALSE;
	}
	const char c = argv[2][0];
	const int nSlot = c >= '1' && c <= '9' ? c - '0' : c >= 'A' && c <= 'Z' ? c - 'A' + 10
			: c >= 'a' && c <= 'z' ? c - 'a' + 10 : 0;
	if (nSlot == 0)
	{
		*pReply = "bad_slot";
		return FALSE;
	}
	if (!pThis->Request (argv[1][0] == 's' ? RequestStateSave : RequestStateLoad, nSlot))
	{
		*pReply = "busy";
		return FALSE;
	}
	const int nResult = pThis->m_nRequestResult;
	pReply->Format ("%s=%c result=%d", argv[1], pThis->StateChar (nSlot), nResult);

	return nResult == 0;
}

boolean CEmuKernel::CmdMenu (int argc, char **argv, CString *pReply, void *pParam)
{
	CEmuKernel *pThis = (CEmuKernel *) pParam;
	if (!pThis->Request (RequestMenu, 0))
	{
		*pReply = "busy";
		return FALSE;
	}
	pReply->Format ("state=%s", pThis->m_State == StateMenu ? "menu" : pThis->m_State == StateGame ? "game" : "picker");

	return TRUE;
}

boolean CEmuKernel::Request (TRequest Request, int nArg)
{
	if (m_Request != RequestNone || m_bInTool)
	{
		return FALSE;		// one at a time (the link has one task); none while a full-screen tool runs
	}
	m_nRequestArg = nArg;
	m_bRequestDone = FALSE;
	m_Request = Request;
	while (!m_bRequestDone)
	{
		if (m_bInTool)		// RaspMetal: FILES opened meanwhile: the main loop won't come; the link
		{			// waited for good (step 4a's test: `menu` while File Commander ran)
			m_Request = RequestNone;
			return FALSE;
		}
		m_Scheduler.Yield ();
	}
	m_Request = RequestNone;

	return TRUE;
}

void CEmuKernel::DoRequest (void)
{
	m_nRequestResult = 0;
	switch (m_Request)
	{
	case RequestLoad:
		if (!Load ((unsigned) m_nRequestArg))
		{
			m_nRequestResult = -1;
			break;
		}
		m_nSelected = m_nRequestArg;
		m_State = StateGame;
		m_nBars = 2;
		m_Input.SetPadKeys (FALSE);
		break;

	case RequestLoadPath:		// RaspMetal: `load <path>`
		m_nRequestResult = StartPath (m_RequestPath) >= 0 ? 0 : -1;
		break;

	case RequestStateSave:
	case RequestStateLoad:
	{
		if (m_nLoaded < 0)
		{
			m_nRequestResult = -1;
			break;
		}
		const std::string File = Path (m_Games[m_nLoaded],
					       std::string (StateExt ()).append (1, StateChar (m_nRequestArg)).c_str ());
		if (m_Request == RequestStateSave)
		{
			m_nRequestResult = m_pMachine->state_save (File.c_str ());
			break;
		}
		m_nRequestResult = m_pMachine->state_load (File.c_str ());
		if (m_nRequestResult == 0)
		{
			for (int i = 0; i < 256; i++) s_Lut[i] = Colour ((uint8_t) i);
			m_bDirty = TRUE;
			m_nLastVSync = 0;	// RaspMetal: the state's load is not late frames
		}
		break;
	}

	case RequestMenu:
		HandleKey (RMKeyF12);
		break;

	default:
		break;
	}
}

boolean CEmuKernel::CmdTone (int argc, char **argv, CString *pReply, void *pParam)
{
	CEmuKernel *pThis = (CEmuKernel *) pParam;
	const unsigned nMs = argc >= 2 ? (unsigned) atoi (argv[1]) : 2000;
	pThis->m_Sound.SetTone (nMs);
	pReply->Format ("tone_ms=%u (while a game runs)", nMs);

	return TRUE;
}

// RaspMetal: the gain tried by ear or measured (4x on HDMI, whose samples a capture card records exactly), until the next boot
boolean CEmuKernel::CmdGain (int argc, char **argv, CString *pReply, void *pParam)
{
	CEmuKernel *pThis = (CEmuKernel *) pParam;
	if (argc >= 2)
	{
		pThis->m_Sound.SetGain ((unsigned) atoi (argv[1]));
	}
	pReply->Format ("gain=%u", pThis->m_Sound.GetGain ());

	return TRUE;
}

/* ---------------------------------------------------------------- the entry point */

static CEmuKernel *s_pKernelNow;	// RaspMetal: for emu_progress

static void ToolPumpFn (void)	{ s_pKernelNow->ToolPump (); }
static void ToolExitFn (void)	{ s_pKernelNow->ToolExit (); }
static void ToolRebootFn (void)	{ s_pKernelNow->ToolReboot (); }

// RaspMetal (FILES): the machine's full-screen tool (MetalNext's File Commander) on the display's
// frame, the one shown, while the loop waits: the tool reads the input and draws itself until it is left, then the
// outer screen is drawn again. Its time is not late frames
void CEmuKernel::RunTool (void)
{
	if (m_pMachine->ui->run == 0 || m_pFrameBuffer == 0)
	{
		return;
	}
	if (m_nFrameScale != 0)				// (the outer screen is always at the display's size)
	{
		FullFrame ();
		if (m_pFrameBuffer == 0)
		{
			return;
		}
	}
	const TRMSurface &F = m_Frame[m_nShown];
	RMFill (F, 0, 0, F.nWidth, F.nHeight, 0xFF000000U);
	ShowFrame (m_nShown);			// RaspMetal: on the Pi 5 the pump copies it in
	TEmuUIHost H;
	H.Frame = F;
	H.pInput = &m_Input;
	H.pLink = m_pLink;
	H.bCard = m_Files.IsMounted ();
	H.pPump = ToolPumpFn;
	H.pExit = m_bStandalone ? 0 : ToolExitFn;	// standalone: nowhere to go
	H.pReboot = ToolRebootFn;
	m_Logger.Write (From, LogNotice, "tool: open");
	if (m_pLink != 0)
	{
		m_pLink->SetDeadline (0);		// no frames meanwhile: the link's turns are the tool's waits (WaitFrame
	}						// sets the next frame's again)
	m_Input.SetPadKeys (FALSE);
#ifdef EMU_RMNET
	m_NetHost.FilesOff ();		// RaspMetal: the file server and File Commander never write the card at once
#endif
	m_bInTool = TRUE;		// RaspMetal: the link's requests answer "busy" meanwhile, not wait for good
	m_pMachine->ui->run (H);
	m_bInTool = FALSE;
	m_nCardChanges++;		// RaspMetal: the lists read again
	m_Input.SetPadKeys (TRUE);			// the outer screen's again: what is held now makes no key
	m_Logger.Write (From, LogNotice, "tool: closed");
	m_bDirty = TRUE;
	m_nLastVSync = 0;
}

// The tool's housekeeping, every few ms: the CPU's clock; on the Pi 5 the frame it draws copied in once a refresh
// (it may tear once where it changes: the copy starts wherever the HVS is)
void CEmuKernel::ToolPump (void)
{
	s_nHeartbeat = CTimer::GetClockTicks64 ();
	m_CPU.Update ();
#if RASPPI >= 5
	const int nLine = CRMVideo::GetHVSLine ();
	const unsigned nCount = (unsigned) CRMVideo::GetHVSFrame ();
	if (nCount != m_nToolHVS && nLine >= 0)
	{
		m_nToolHVS = nCount;
		Present ();
	}
#endif
}

// The exit gesture in the tool: as the loop's (nothing is running), then the launcher
void CEmuKernel::ToolExit (void)
{
	m_Logger.Write (From, LogNotice, "exit to the launcher (from the tool)");
	Exit ();
	reboot ();
}

// A video mode chosen in the tool (or rmvideo's question ending in it): as the loop's restart
void CEmuKernel::ToolReboot (void)
{
	m_Logger.Write (From, LogNotice, "restart (video, from the tool)");
	Unload ();
	SaveSettings ();
	if (strcmp (CRMApps::Slot (), "root") != 0)
	{
		CString Error;
		m_Apps.SetNext (CRMApps::Slot (), &Error);
	}
	CRMClock::LeaveTime ();
	reboot ();
}

extern "C" void emu_toast (const char *title, const char *value)
{
	if (s_pKernelNow != 0)
	{
		s_pKernelNow->Toast (title, value);
	}
}

extern "C" void emu_progress (const emu_progress_t *progress)
{
	if (s_pKernelNow != 0 && progress != 0)
	{
		s_pKernelNow->Progress (progress);
	}
}

// RaspMetal: Esc (a pad's B) during a long piece of work (MetalNext's card images); the input
// read every 50 ms at most (USB's plug and play with it), the other keys dropped
extern "C" bool emu_progress_cancel (void)
{
	return s_pKernelNow != 0 && s_pKernelNow->ProgressCancel ();
}

bool CEmuKernel::ProgressCancel (void)
{
	static u64 s_nPolled;
	const u64 nNow = CTimer::GetClockTicks64 ();
	if (nNow - s_nPolled < 50000)
	{
		return false;
	}
	s_nPolled = nNow;
	m_Input.Update ();
	bool bCancel = false;
	for (unsigned nKey; (nKey = m_Input.GetKey ()) != RMKeyNone; )
	{
		bCancel |= nKey == RMKeyEscape;
	}
	return bCancel;
}

// RaspMetal: a long piece of work inside a load: its screen (EmuDrawProgress) drawn and shown at once, at
// the display's size (a game's HW 2X frame put back to it first: the game's own comes back once it runs)
void CEmuKernel::Progress (const emu_progress_t *pProgress)
{
	if (m_pFrameBuffer == 0)
	{
		return;
	}
	if (m_nFrameScale != 0)
	{
		FullFrame ();
		if (m_pFrameBuffer == 0)
		{
			return;
		}
	}
	const unsigned nBack = 1 - m_nShown;
	static CString s_Right, s_Build;
	CString Board = CMachineInfo::Get ()->GetMachineName ();
	Board.Replace ("Raspberry ", "");
	s_Right.Format ("%s/  %s", m_pMachine->dir, (const char *) Board);
	s_Build.Format ("%s %s", m_pMachine->id, RM_BUILD);
	TEmuProgressModel M;
	M.pTitle = m_pMachine->title;
	M.pRight = s_Right;
	M.pHeading = pProgress->heading;
	M.pLine = pProgress->line;
	M.nPercent = pProgress->percent;
	M.pStep = pProgress->step;
	M.pDetail = pProgress->detail;
	M.pFooter = pProgress->footer;
	M.pBuild = s_Build;
	if (m_pMachine->ui != 0 && m_pMachine->ui->progress != 0)	// RaspMetal
	{
		m_pMachine->ui->progress (UIFrame (nBack), *pProgress);
	}
	else
	{
		EmuDrawProgress (m_Surface[nBack], (*s_pFont), M);
		RMExtendMargins (m_Full[nBack], m_nMarginX, m_nMarginY);
	}
	if (m_bTV)
	{
		RMPresent (m_Full[nBack], m_Frame[nBack], m_nRowsEach);
	}
	ShowFrame (nBack);
#if RASPPI >= 5
	if (!m_bPlane32)		// no frame loop follows: copied in at once (a flip shows by itself)
	{
		CRMVideo::WaitForVerticalSync (m_pFrameBuffer);
		Present ();
	}
#endif
	m_bDirty = TRUE;		// the picker or the game drawn again afterwards
	m_nBars = 2;
	m_nLastVSync = 0;		// the work's time is not late frames
}

extern "C" int emu_platform_run (const emu_machine_t *machine)
{
	static CEmuKernel *s_pKernel = new CEmuKernel (machine);
	s_pKernelNow = s_pKernel;
	if (!s_pKernel->Initialize ())
	{
		return 0;
	}

	return s_pKernel->Run ();
}
