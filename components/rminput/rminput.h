// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rminput: USB keyboards and pads as one stream of keys, for menus and UIs, and the exit
// gesture every app shares: Esc held 2 s (F12 where Esc is the app's: SetF12Gesture, was 1 s), or Select +
// Start held 1 s on a pad.
//
// Circle calls the devices' handlers from interrupts; they only store the latest report. Update (),
// called once per frame from the app's loop (task level), runs USB plug and play (the 8BitDo dongle
// re-enumerates when a pad connects), finds new devices, and turns the reports into keys, with
// repeats (400 ms, then every 100 ms) for the arrows and pages, as the ESP32 version's launcher.
//
// A pad drives menus as on that launcher: d-pad or left stick up and down are Up and Down, left and
// right PgUp and PgDn; south (A) and Start Enter; east (B) Esc; R1 Tab, L1 back tab (the previous); west (X) 'o', north
// (Y) 'r'; Select alone (let go with no other button pressed) 'v', the video standard, so
// Select + Start, the exit gesture, never makes it. Its Home is F12 always (the emulators' menu, as on
// the ESP32-P4 version). Games read the pads themselves (GetPad) and turn the menu keys off while they run
// (SetPadKeys). On a keyboard, Ctrl+Left and Ctrl+Right are keys of their own (RMKeyCtrlLeft, RMKeyCtrlRight: the
// sections) and Shift+Tab is back tab.
//
// Players: the pads are players 1-4. A pad keeps its player by its USB port, saved in the
// card's settings (rmsettings: player1 ... player4 = "hub.port"); pads without a saved place fill the free
// players in the order they were found. GetPad and GetPadInfo take a player. The launcher's ASSIGN moves
// pads between players (TakePressed, SwapPlayers) and saves every player's port (SavePlayers).
//
// Dongles without a pad: an 8BitDo dongle with no pad linked to it is a USB device that is no pad (the
// Ultimate 2C's reports 2dc8:301c until its pad links, then comes back as a pad). rminput claims these
// itself through Circle's user device factory (patches/circle 0003, from Circle's develop) and lists
// them (GetDongleInfo), so the launcher can say which dongle waits for its pad.
//
// Typed text (for passwords and names): GetChar gives the characters typed on the keyboards,
// read as a US keyboard, with Shift and Caps Lock; the keys come through GetKey as well.
//
// Pad maps (rmpadmap): every pad's reports go through its map before anything reads them: a pad Circle knows
// through the identity (or its built-in map), one it doesn't through the default (buttons 1-4 A B X Y, ..., the hat the
// d-pad); a map the user made (REMAP, rminputui) is the card's PADS/vvvv-pppp.txt, read when the pad is found.
//
// Link commands (Register): key <name>..., hold <name> <ms>, pad <player> <button> <ms>, type <text>,
// input, padmap <player>, padraw <player>, padunknown <player> [0|1], rumble <player> [ms]. A `key` only queues a key for GetKey, never held: an app that reads IsDown (emu_platform's
// games) never sees it; `hold` holds it.
#ifndef RM_RMINPUT_H
#define RM_RMINPUT_H

#include <circle/device.h>
#include <circle/string.h>
#include <circle/types.h>
#include <circle/usb/usbgamepad.h>
#include <circle/usb/usbhcidevice.h>

#include "rmlink.h"

#include "rmkeys.h"		// the keys' codes, in a header without Circle (MetalNext's screens)

#define RMINPUT_MAX_KEYBOARDS	4
#define RMINPUT_MAX_PADS	4
#define RMINPUT_QUEUE		32
#define RMINPUT_HOLDS		4
#define RMINPUT_PLAYERS		RMINPUT_MAX_PADS
#define RMINPUT_MAX_DONGLES	4
#define RMINPUT_MAX_MICE	2
#define RMINPUT_PRESSES		16	// a keyboard's presses kept for GetKeyPresses

#include "rmpadmap.h"

struct TRMDeviceInfo
{
	u16		nVendor;
	u16		nProduct;
	char		Port[12];	// "1.3": the hub's address and its port
	const char	*pName;		// "8BitDo Ultimate 2C", or "USB pad"
	const char	*pKind;		// "2.4 GHz dongle", or ""
};

// A mouse's movement since it was found, for INPUT's mouse TEST: the pointer by differences
struct TRMMouseState
{
	int		nX, nY;		// the movement added up
	int		nWheel;
	unsigned	nButtons;	// held now (Circle's MOUSE_BUTTON_LEFT 1, RIGHT 2, MIDDLE 4)
	unsigned	nReports;	// since it was found
};

// A keyboard's last report as sent, for the launcher's keyboard TEST
struct TRMKeyboardState
{
	u8		Keys[6];	// its key codes (HID usages; 0 none)
	u8		Modifiers;	// its modifier bits (0xE0 + n: bit n)
	unsigned	nReports;	// reports since the keyboard was found
	boolean		bRollOver;	// the last report said too many keys (ErrorRollOver in every slot)
	unsigned	nRollOvers;	// such reports since the keyboard was found
};

struct TRMPadState
{
	unsigned	nButtons;	// Circle's TGamePadButton bits
	int		nLX, nLY, nRX, nRY;	// -128 ... 127
	int		nLT, nRT;	// 0 ... 255
	unsigned	nReports;	// in the last second
};

class CRMInput
{
public:
	CRMInput (CUSBHCIDevice *pUSBHCI);	// constructed in plug-and-play mode

	void Update (void);			// task level, once per frame

	unsigned GetKey (void);			// the next key (TRMKey or ASCII), RMKeyNone if none
	char GetChar (void);			// the next character typed, 0 if none
	boolean ExitRequested (void);		// the exit gesture happened; cleared when read

	unsigned GetKeyboards (void) const;
	unsigned GetPads (void) const;
	unsigned GetPadButtons (unsigned nPlayer) const;	// Circle's TGamePadButton bits
	// A player's pad: its buttons and left stick (-128..127); FALSE if the player has no pad
	boolean GetPad (unsigned nPlayer, unsigned *pButtons, int *pStickX, int *pStickY) const;

	// For the launcher's CONTROLLERS: a player's pad, a keyboard (FALSE if none there)
	boolean GetPadInfo (unsigned nPlayer, TRMDeviceInfo *pInfo, TRMPadState *pState) const;
	boolean GetKeyboardInfo (unsigned nKeyboard, TRMDeviceInfo *pInfo) const;
	boolean GetKeyboardState (unsigned nKeyboard, TRMKeyboardState *pState) const;
	// A dongle with no pad linked to it (FALSE if none there)
	boolean GetDongleInfo (unsigned nDongle, TRMDeviceInfo *pInfo) const;
	// ASSIGN: the player whose pad pressed nButton since the last call (or ClearPressed), else -1
	int TakePressed (unsigned nButton);
	void ClearPressed (void);
	// A pad's map: REMAP reads what the pad sends as it is and the map in force (whether Circle knows the pad,
	// whether the map is the card's). SavePadMap applies a map to every pad of that model and writes it to the card;
	// ForgetPadMap removes the card's file and puts back the pad's built-in map, the identity or the default. FALSE if the
	// player has no pad (SavePadMap: or the file wasn't written)
	boolean GetPadRaw (unsigned nPlayer, TRMPadRaw *pRaw) const;
	// A rumble: the pad's strong motor for nMs, stopped by Update; again while it runs makes it last longer.
	// FALSE: no pad, or one that doesn't rumble. An app that calls it lists patches/circle/0007's objects, or each call
	// waits for the USB transfer. Not the PS3's pads (a control transfer, always waited for)
	// bWeak (METALSTATION): the weak motor instead (a DualShock has both); the one asked for last runs
	boolean Rumble (unsigned nPlayer, unsigned nMs, boolean bWeak = FALSE);
	boolean GetPadMap (unsigned nPlayer, TRMPadMap *pMap, boolean *pKnown, boolean *pCustom) const;
	boolean SavePadMap (unsigned nPlayer, const TRMPadMap &rMap);
	boolean ForgetPadMap (unsigned nPlayer);

	// Swaps two players' pads and puts every player's port into the settings (the caller saves them)
	void SwapPlayers (unsigned nPlayer1, unsigned nPlayer2);
	// Puts every player's port into the settings as they are now (the caller saves them): the end of
	// ASSIGN, which moved no pad when they were already in the order pressed
	void SavePlayers (void);

	// USB mice (File Commander's, R9; any app's that wants one): the movement and the wheel's
	// steps since the last call (all mice together), and the buttons held now (Circle's
	// MOUSE_BUTTON_LEFT 1, RIGHT 2, MIDDLE 4); FALSE if there is no mouse
	boolean GetMouse (int *pDX, int *pDY, int *pWheel, unsigned *pButtons);
	unsigned GetMice (void) const;
	// One mouse, for INPUT's MICE: what it is (a keyboard's description when it is the same USB device, as a
	// Unifying receiver's two sides; else its maker's and product's names, no port), its movement since found
	boolean GetMouseInfo (unsigned nMouse, TRMDeviceInfo *pInfo) const;
	boolean GetMouseState (unsigned nMouse, TRMMouseState *pState) const;

	// Held now, from the keyboards and the link's holds (not the pads): for a game's keyboard joypad
	boolean IsDown (unsigned nKey) const;

	// Every key as HID usages (keyboard page; the modifiers as 0xE0-0xE7), for an emulator that takes
	// the whole keyboard (ESPectrum: Shift is CAPS SHIFT, the F keys its menus): bit u of Held is set
	// while usage u is down on any keyboard; of Pressed, if it went down since the last call, so a
	// tap shorter than the caller's poll isn't lost (cleared by the call). A usage goes down when a
	// report has it and the one before didn't: while keys overlap, each report lists the keys still
	// held, which are no new press
	void GetKeyUsages (u8 Held[32], u8 Pressed[32]);
	// The keys that went down since the last call, in the order they did, for a caller that types
	// (File Commander): each usage | the modifiers of its own report << 8, so two keys within one poll
	// keep their order and a Shift let go just after its letter still counts. Returns how many (up to
	// nMax; up to RMINPUT_PRESSES a keyboard are kept between calls)
	unsigned GetKeyPresses (u16 *pPresses, unsigned nMax);

	// Whether Esc held 1 s is the exit gesture too (default TRUE); off where Esc belongs to the app
	// (ESPectrum's BREAK), leaving Select + Start on a pad
	void SetEscapeGesture (boolean bOn)	{ m_bEscapeGesture = bOn; m_bGestureF12 = FALSE; }
	// RaspMetal (MetalNext's): F12 held 1 s is the keyboard's exit gesture instead of Esc (Esc is
	// the app's: the Next's BREAK); Select + Start on a pad as ever
	void SetF12Gesture (void)		{ m_bEscapeGesture = TRUE; m_bGestureF12 = TRUE; }

	// Whether the pads also make menu keys (default TRUE); a pad's Home always makes F12. Turned on,
	// what is held then makes no key until it is let go: Start held through the exit gesture that
	// left a test is no Enter on the page under it
	void SetPadKeys (boolean bOn)		{ m_bPadKeysOn = bOn && !m_bPadKeys; m_bPadKeys = bOn; }

	void Register (CRMLink *pLink);

	static unsigned KeyFromName (const char *pName);	// "up", "pgdn", "enter", "f1", "a"...
	static void KeyName (unsigned nKey, CString *pName);

private:
	struct TKeyboard
	{
		CDevice		*pDevice;
		volatile u8	Keys[6];	// the last report's key codes (HID usages)
		volatile u8	Modifiers;	// its modifier bits (Shift: 0x02, 0x20)
		volatile u8	Pressed[32];	// usages that went down since GetKeyUsages (modifiers 0xE0-0xE7)
		volatile u16	Presses[RMINPUT_PRESSES];	// since GetKeyPresses, in order: usage | modifiers << 8
		volatile unsigned nPresses;
		volatile unsigned nReports;	// reports since it was found (`input`)
		volatile boolean bRollOver;	// the last report was ErrorRollOver (too many keys)
		volatile unsigned nRollOvers;
		u8		Typed[6];	// the codes already typed (for GetChar)
	};
	struct TMouse
	{
		CDevice		*pDevice;
		volatile int	nDX, nDY, nWheel;	// since GetMouse
		volatile unsigned nButtons;
		volatile int	nTotalX, nTotalY, nTotalWheel;	// since found (GetMouseState)
		volatile unsigned nReports;
		TRMDeviceInfo	Info;
		char		Name[48];	// Info's name when it is no keyboard's
	};
	struct TPad
	{
		CDevice		*pDevice;
		volatile u32	nButtons;
		volatile int	nStickX;	// the left stick, -128..127
		volatile int	nStickY;
		volatile int	nAxes[6];	// LX LY RX RY (-128..127), LT RT (0..255)
		volatile unsigned nReportCount;
		unsigned	nReportsLast, nReports;	// a second's reports
		u32		nPrevious;	// buttons at the last Update
		u32		nPressedSince;	// pressed since TakePressed
		boolean		bSelectAlone;	// Select held with no other button: V when let go
		TRMDeviceInfo	Info;
		// the pad's first seconds: what is down then is no press until let go (StartGraceUs)
		u64		nFoundAt;
		volatile u32	nStartIgnore;	// buttons down in its first seconds, not yet released
		volatile boolean bStickIgnored;	// the stick off centre then, not yet centred
		// its map, applied in PadHandler (changed under EnterCritical), and what it sent as it is
		TRMPadMap	Map;
		boolean		bKnown;		// Circle knows it (GamePadPropertyIsKnown), or the link said not (padunknown)
		boolean		bCustom;	// Map is the card's file
		boolean		bLoad;		// the card's file not read yet (the card not mounted when it was found)
		u64		nLoadAt;	// the next try
		TRMPadRaw	Raw;
		u64		nRumbleUntil;	// 0: its motors off
		boolean		bRumbleWeak;	// the motor running: the weak one
	};
	struct TPadHold				// a pad's buttons held from the link
	{
		int		nSlot;
		u32		nButtons;
		u64		nUntil;
	};
	struct THold				// a key held from the link until a time
	{
		unsigned	nKey;
		u64		nUntil;
	};

	void FindDevices (void);
	void PlacePlayers (void);
	u32 SlotButtons (unsigned nSlot, u64 nNow) const;
	static void Describe (CDevice *pDevice, boolean bPad, TRMDeviceInfo *pInfo);
	void Push (unsigned nKey);
	void Pressed (u8 *pBitmap, u8 *pKeyboardBitmap) const;

	static void KeyboardHandler (unsigned char ucModifiers, const unsigned char RawKeys[6], void *pArg);
	static void MouseHandler (unsigned nButtons, int nDX, int nDY, int nWheel, void *pArg);
	void DescribeMouse (unsigned nMouse);
	static void PadHandler (unsigned nDeviceIndex, const TGamePadState *pState);
	void BaseMap (unsigned nSlot, TRMPadMap *pMap) const;	// built-in, the identity or the default
	void LoadPadMap (unsigned nSlot);			// the card's file, once the card answers
	void SetMapAll (const TPad &rLike, const TRMPadMap &rMap, boolean bCustom);	// every pad of that model
	static void RemovedHandler (CDevice *pDevice, void *pContext);

	static boolean CmdKey (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdHold (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdPad (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdType (int argc, char **argv, CString *pReply, void *pParam);
	void PushChar (char ch);
	static boolean CmdInput (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdPadMap (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdPadRaw (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdRumble (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdPadUnknown (int argc, char **argv, CString *pReply, void *pParam);

private:
	CUSBHCIDevice	*m_pUSBHCI;
	TKeyboard	m_Keyboards[RMINPUT_MAX_KEYBOARDS];
	TMouse		m_Mice[RMINPUT_MAX_MICE];
	TPad		m_Pads[RMINPUT_MAX_PADS];
	THold		m_Holds[RMINPUT_HOLDS];
	TPadHold	m_PadHolds[RMINPUT_HOLDS];
	int		m_nPlayerSlot[RMINPUT_PLAYERS];	// the pad (index into m_Pads) of each player, or -1
	TRMDeviceInfo	m_KeyboardInfo[RMINPUT_MAX_KEYBOARDS];
	u64		m_nNextSecond;

	u8		m_Previous[RMKeyLimit / 8 + 1];	// keys pressed at the last Update
	u8		m_KeyboardDown[RMKeyLimit / 8 + 1];	// of those, from the keyboards and the link
	boolean		m_bPadKeys;
	boolean		m_bPadKeysOn;		// just turned on: what is held now is no press
	boolean		m_bEscapeGesture;
	boolean		m_bGestureF12;		// the keyboard's gesture key is F12, not Esc
	u64		m_PressedAt[RMKeyLimit];	// for the repeats: when each key went down
	u64		m_NextRepeat[RMKeyLimit];

	unsigned	m_Queue[RMINPUT_QUEUE];
	char		m_Chars[128];			// typed characters, a ring
	unsigned	m_nCharHead, m_nCharCount;
	boolean		m_bCapsLock;
	unsigned	m_nQueueHead, m_nQueueCount;

	u64		m_nEscapeSince;		// 0: the gesture key (Esc or F12) up
	u64		m_nSelectStartSince;	// 0: not both held
	boolean		m_bExitFired;		// once per hold
	boolean		m_bExit;

	static CRMInput	*s_pThis;
};

#endif
