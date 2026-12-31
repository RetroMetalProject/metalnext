// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rminput: USB keyboards and pads as one stream of keys, and the exit gesture. See rminput.h.
#include "rminput.h"

#include <circle/devicenameservice.h>
#include <circle/input/mouse.h>
#include <circle/logger.h>
#include <circle/synchronize.h>
#include <circle/timer.h>
#include <circle/usb/usbgamepad.h>
#include <circle/usb/usbgamepadxbox360.h>
#include <circle/usb/usbdevice.h>
#include <circle/usb/usbdevicefactory.h>
#include <circle/usb/usbfunction.h>
#include <circle/usb/usbkeyboard.h>
#include <circle/util.h>
#include "rmsettings.h"
#include "rmfatfs.h"

// rmpadmap's bits are Circle's
#define RM_SAME(a, b)	((unsigned) (a) == (unsigned) (b))
static_assert (RM_SAME (RMPadBitGuide, GamePadButtonGuide)
	       && RM_SAME (RMPadBitLT, GamePadButtonLT)
	       && RM_SAME (RMPadBitRT, GamePadButtonRT)
	       && RM_SAME (RMPadBitLB, GamePadButtonLB)
	       && RM_SAME (RMPadBitRB, GamePadButtonRB)
	       && RM_SAME (RMPadBitY, GamePadButtonY)
	       && RM_SAME (RMPadBitB, GamePadButtonB)
	       && RM_SAME (RMPadBitA, GamePadButtonA)
	       && RM_SAME (RMPadBitX, GamePadButtonX)
	       && RM_SAME (RMPadBitSelect, GamePadButtonSelect)
	       && RM_SAME (RMPadBitL3, GamePadButtonL3)
	       && RM_SAME (RMPadBitR3, GamePadButtonR3)
	       && RM_SAME (RMPadBitStart, GamePadButtonStart)
	       && RM_SAME (RMPadBitUp, GamePadButtonUp)
	       && RM_SAME (RMPadBitRight, GamePadButtonRight)
	       && RM_SAME (RMPadBitDown, GamePadButtonDown)
	       && RM_SAME (RMPadBitLeft, GamePadButtonLeft),
	       "rmpadmap's bits are Circle's");
static_assert (RMPAD_MAX_AXES == MAX_AXIS && RMPAD_MAX_HATS == MAX_HATS, "rmpadmap's raw state is Circle's");

static const char From[] = "rminput";

static const u64 StartGraceUs = 2000000;	// a pad's first 2 s: what is down then is no press until let go
static const int StickCentre = 32;		// of 128: the stick counts as centred within this

static const unsigned RepeatDelayUs = 400000;
static const unsigned RepeatEveryUs = 100000;
static const unsigned GestureKeyUs = 2000000;	// Esc (or F12) held (2 s, was 1)
static const unsigned GesturePadUs = 1000000;	// Select + Start held

CRMInput *CRMInput::s_pThis = 0;

// HID usage (keyboard page) -> key
static unsigned KeyFromUsage (u8 ucUsage)
{
	if (ucUsage >= 0x04 && ucUsage <= 0x1D) return 'a' + (ucUsage - 0x04);
	if (ucUsage >= 0x1E && ucUsage <= 0x26) return '1' + (ucUsage - 0x1E);
	if (ucUsage >= 0x3A && ucUsage <= 0x45) return RMKeyF1 + (ucUsage - 0x3A);
	switch (ucUsage)
	{
	case 0x27:	return '0';
	case 0x28:	return RMKeyEnter;
	case 0x29:	return RMKeyEscape;
	case 0x2A:	return RMKeyBackspace;
	case 0x2B:	return RMKeyTab;
	case 0x2C:	return ' ';
	case 0x49:	return RMKeyInsert;
	case 0x4A:	return RMKeyHome;
	case 0x4B:	return RMKeyPageUp;
	case 0x4C:	return RMKeyDelete;
	case 0x4D:	return RMKeyEnd;
	case 0x4E:	return RMKeyPageDown;
	case 0x4F:	return RMKeyRight;
	case 0x50:	return RMKeyLeft;
	case 0x51:	return RMKeyDown;
	case 0x52:	return RMKeyUp;
	case 0x58:	return RMKeyEnter;	// keypad Enter
	default:	return RMKeyNone;
	}
}

static const struct { const char *pName; unsigned nKey; } s_Names[] =
{
	{"up", RMKeyUp}, {"down", RMKeyDown}, {"left", RMKeyLeft}, {"right", RMKeyRight},
	{"pgup", RMKeyPageUp}, {"pgdn", RMKeyPageDown}, {"home", RMKeyHome}, {"end", RMKeyEnd},
	{"enter", RMKeyEnter}, {"esc", RMKeyEscape}, {"tab", RMKeyTab}, {"backtab", RMKeyBackTab}, {"bksp", RMKeyBackspace},
	{"del", RMKeyDelete}, {"ins", RMKeyInsert}, {"space", ' '}, {"ctrlleft", RMKeyCtrlLeft}, {"ctrlright", RMKeyCtrlRight},
};

unsigned CRMInput::KeyFromName (const char *pName)
{
	for (unsigned i = 0; i < sizeof s_Names / sizeof s_Names[0]; i++)
	{
		if (strcmp (s_Names[i].pName, pName) == 0)
		{
			return s_Names[i].nKey;
		}
	}
	if (pName[0] == 'f' && pName[1] >= '1' && pName[1] <= '9')
	{
		unsigned n = pName[1] - '0';
		if (pName[2] >= '0' && pName[2] <= '2' && pName[3] == '\0' && n == 1)
		{
			n = 10 + (pName[2] - '0');
		}
		else if (pName[2] != '\0')
		{
			return RMKeyNone;
		}
		return n >= 1 && n <= 12 ? RMKeyF1 + n - 1 : RMKeyNone;
	}
	if (pName[0] > ' ' && pName[0] < 0x7F && pName[1] == '\0')
	{
		const char ch = pName[0];
		return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch;
	}

	return RMKeyNone;
}

void CRMInput::KeyName (unsigned nKey, CString *pName)
{
	for (unsigned i = 0; i < sizeof s_Names / sizeof s_Names[0]; i++)
	{
		if (s_Names[i].nKey == nKey)
		{
			*pName = s_Names[i].pName;
			return;
		}
	}
	if (nKey >= RMKeyF1 && nKey <= RMKeyF12)
	{
		pName->Format ("f%u", nKey - RMKeyF1 + 1);
	}
	else if (nKey > ' ' && nKey < 0x7F)
	{
		pName->Format ("%c", (char) nKey);
	}
	else
	{
		pName->Format ("0x%X", nKey);
	}
}

static inline void SetBit (u8 *pBitmap, unsigned n)	{ pBitmap[n / 8] |= 1 << (n % 8); }
static inline boolean GetBit (const u8 *pBitmap, unsigned n)	{ return (pBitmap[n / 8] >> (n % 8)) & 1; }

// A dongle with no pad linked: claimed as Circle claims it (a function that does nothing), and listed
// while it is there. Made and deleted by USB enumeration: at boot, then in Update's plug and play
class CRMIdleDongle : public CUSBFunction
{
public:
	CRMIdleDongle (CUSBFunction *pParent)
	:	CUSBFunction (pParent)
	{
		for (auto &p : s_pList)
		{
			if (p == 0)
			{
				p = this;
				break;
			}
		}
	}

	~CRMIdleDongle (void)
	{
		for (auto &p : s_pList)
		{
			if (p == this)
			{
				p = 0;
			}
		}
	}

	static CRMIdleDongle *s_pList[RMINPUT_MAX_DONGLES];
};

CRMIdleDongle *CRMIdleDongle::s_pList[RMINPUT_MAX_DONGLES];

// Circle's user device factory (patches/circle 0003): asked first for every device and interface
static CUSBFunction *UserFactory (CUSBFunction *pParent, CString *pName)
{
	static const char *const Idle[] =
	{
		"ven2dc8-301c",			// the 8BitDo Ultimate 2C's dongle, no pad (patches/circle 0001)
		"ven2dc8-3016", "ven2dc8-3107", "ven2dc8-3109",	// Circle's 8BitDo idle receivers
	};
	for (const char *p : Idle)
	{
		if (pName->Compare (p) == 0)
		{
			return new CRMIdleDongle (pParent);
		}
	}

	// A wired Xbox 360 pad from any maker (the Thrustmaster GPX, 044f:b326...): Circle takes only Microsoft's
	// IDs, and a vendor-class interface gets no name to match ("unknown"), so the pad is taken here by its
	// first interface, XInput's ff/5d/01, the reports Circle's Xbox 360 driver reads (Linux's xpad does the
	// same by maker). Asked with the device's name, so once per device. 8BitDo's XInput pads have their own
	// driver in Circle (the Ultimate 2C's dongle, patches/circle 0001): left to it.
	if (   strncmp (*pName, "ven", 3) == 0
	    && pParent->GetInterfaceClass () == 0xFF
	    && pParent->GetInterfaceSubClass () == 0x5D
	    && pParent->GetInterfaceProtocol () == 0x01)
	{
		CUSBDevice *pUSB = pParent->GetDevice ();
		const TUSBDeviceDescriptor *pDescriptor = pUSB != 0 ? pUSB->GetDeviceDescriptor () : 0;
		if (pDescriptor != 0 && pDescriptor->idVendor != 0x2DC8)
		{
			return new CUSBGamePadXbox360Device (pParent);
		}
	}

	return 0;
}

CRMInput::CRMInput (CUSBHCIDevice *pUSBHCI)
:	m_pUSBHCI (pUSBHCI),
	m_bPadKeys (TRUE),
	m_bPadKeysOn (FALSE),
	m_bEscapeGesture (TRUE),
	m_bGestureF12 (FALSE),
	m_nCharHead (0),
	m_nCharCount (0),
	m_bCapsLock (FALSE),
	m_nQueueHead (0),
	m_nQueueCount (0),
	m_nEscapeSince (0),
	m_nSelectStartSince (0),
	m_bExitFired (FALSE),
	m_bExit (FALSE)
{
	memset (m_KeyboardDown, 0, sizeof m_KeyboardDown);
	s_pThis = this;
	memset (m_Keyboards, 0, sizeof m_Keyboards);
	memset (m_Mice, 0, sizeof m_Mice);
	memset (m_Pads, 0, sizeof m_Pads);
	memset (m_Holds, 0, sizeof m_Holds);
	memset (m_PadHolds, 0, sizeof m_PadHolds);
	memset (m_KeyboardInfo, 0, sizeof m_KeyboardInfo);
	for (unsigned i = 0; i < RMINPUT_PLAYERS; i++)
	{
		m_nPlayerSlot[i] = -1;
	}
	m_nNextSecond = 0;
	memset (m_Previous, 0, sizeof m_Previous);
	memset (m_PressedAt, 0, sizeof m_PressedAt);
	memset (m_NextRepeat, 0, sizeof m_NextRepeat);

	CUSBDeviceFactory::SetUserFactory (UserFactory);	// before the app starts USB
}

// A press is a usage this report has and the last one didn't. The report lists every key held, so
// while keys overlap (a pressed, s pressed, a let go) each new report repeats the keys still held:
// taking those as presses doubled letters typed fast. The new ones in the report's order (a
// keyboard adds a key after those already held), with this report's modifiers
void CRMInput::KeyboardHandler (unsigned char ucModifiers, const unsigned char RawKeys[6], void *pArg)
{
	TKeyboard *pKeyboard = (TKeyboard *) pArg;
	pKeyboard->nReports++;
	pKeyboard->Pressed[0xE0 / 8] |= ucModifiers & ~pKeyboard->Modifiers;	// 0xE0-0xE7: bit n of the modifiers
	pKeyboard->Modifiers = ucModifiers;
	if (RawKeys[0] == 0x01)
	{
		pKeyboard->bRollOver = TRUE;	// too many keys (every slot ErrorRollOver): the keys held stay
		pKeyboard->nRollOvers++;	// as they were
		return;
	}
	pKeyboard->bRollOver = FALSE;
	for (unsigned i = 0; i < 6; i++)
	{
		const u8 ucUsage = RawKeys[i];
		if (ucUsage < 0x04)	// 0 none, 1-3 errors
		{
			continue;
		}
		boolean bNew = TRUE;
		for (unsigned j = 0; bNew && j < 6; j++)
		{
			bNew = pKeyboard->Keys[j] != ucUsage;
		}
		if (bNew)
		{
			pKeyboard->Pressed[ucUsage / 8] |= 1 << (ucUsage % 8);
			if (pKeyboard->nPresses < RMINPUT_PRESSES)
			{
				pKeyboard->Presses[pKeyboard->nPresses++] = (u16) (ucUsage | ucModifiers << 8);
			}
		}
	}
	for (unsigned i = 0; i < 6; i++)
	{
		pKeyboard->Keys[i] = RawKeys[i];
	}
}

unsigned CRMInput::GetKeyPresses (u16 *pPresses, unsigned nMax)
{
	unsigned n = 0;
	EnterCritical ();
	for (unsigned i = 0; i < RMINPUT_MAX_KEYBOARDS; i++)
	{
		TKeyboard &K = m_Keyboards[i];
		for (unsigned k = 0; K.pDevice != 0 && k < K.nPresses && n < nMax; k++)
		{
			pPresses[n++] = K.Presses[k];
		}
		K.nPresses = 0;
	}
	LeaveCritical ();

	return n;
}

// A key's HID usage (keyboard page), for the link's holds in GetKeyUsages; 0 for none
static unsigned KeyUsage (unsigned nKey)
{
	if (nKey >= 'a' && nKey <= 'z')	return 0x04 + nKey - 'a';
	if (nKey >= '1' && nKey <= '9')	return 0x1E + nKey - '1';
	switch (nKey)
	{
	case '0':		return 0x27;
	case ' ':		return 0x2C;
	case ',':		return 0x36;
	case '.':		return 0x37;
	case '-':		return 0x2D;	// the symbol keys by their US places (the link's `hold`: MetalNext's
	case '=':		return 0x2E;	// EDIT, INV VIDEO, GRAPH, EXTEND)
	case '[':		return 0x2F;
	case ']':		return 0x30;
	case '\\':		return 0x31;
	case '#':		return 0x32;	// the ISO key left of Enter
	case ';':		return 0x33;
	case '\'':		return 0x34;
	case '`':		return 0x35;
	case '/':		return 0x38;
	case RMKeyEnter:	return 0x28;
	case RMKeyEscape:	return 0x29;
	case RMKeyBackspace:	return 0x2A;
	case RMKeyTab:		return 0x2B;
	case RMKeyRight:	return 0x4F;
	case RMKeyLeft:		return 0x50;
	case RMKeyCtrlRight:	return 0x4F;	// the link's hold: the arrow (its Ctrl is the key code's alone)
	case RMKeyCtrlLeft:	return 0x50;
	case RMKeyDown:		return 0x51;
	case RMKeyUp:		return 0x52;
	case RMKeyInsert:	return 0x49;	// the link's hold (METALZX's browsers): Ins Home PgUp Del End PgDn
	case RMKeyHome:		return 0x4A;
	case RMKeyPageUp:	return 0x4B;
	case RMKeyDelete:	return 0x4C;
	case RMKeyEnd:		return 0x4D;
	case RMKeyPageDown:	return 0x4E;
	default:		return nKey >= RMKeyF1 && nKey <= RMKeyF12 ? 0x3A + nKey - RMKeyF1 : 0;
	}
}

void CRMInput::GetKeyUsages (u8 Held[32], u8 Pressed[32])
{
	memset (Held, 0, 32);
	memset (Pressed, 0, 32);
	EnterCritical ();
	for (unsigned i = 0; i < RMINPUT_MAX_KEYBOARDS; i++)
	{
		TKeyboard &K = m_Keyboards[i];
		if (K.pDevice == 0)
		{
			continue;
		}
		for (unsigned k = 0; k < 6; k++)
		{
			if (K.Keys[k] >= 0x04)
			{
				Held[K.Keys[k] / 8] |= 1 << (K.Keys[k] % 8);
			}
		}
		Held[0xE0 / 8] |= K.Modifiers;
		for (unsigned b = 0; b < 32; b++)
		{
			Pressed[b] |= K.Pressed[b];
			K.Pressed[b] = 0;
		}
	}
	LeaveCritical ();

	// the link's holds (`hold`), as keys of their own (whole-keyboard machines see them too)
	const u64 nNow = CTimer::GetClockTicks64 ();
	for (unsigned i = 0; i < RMINPUT_HOLDS; i++)
	{
		const unsigned u = KeyUsage (m_Holds[i].nKey);
		if (u != 0 && nNow < m_Holds[i].nUntil)
		{
			Held[u / 8] |= 1 << (u % 8);
		}
	}
}

// A HID usage as a US keyboard types it, or 0
static char CharFromUsage (u8 ucUsage, boolean bShift, boolean bCaps)
{
	if (ucUsage >= 0x04 && ucUsage <= 0x1D)
	{
		return (char) ((bShift != bCaps ? 'A' : 'a') + (ucUsage - 0x04));
	}
	static const char Digits[] = "1234567890", Shifted[] = "!@#$%^&*()";
	if (ucUsage >= 0x1E && ucUsage <= 0x27)
	{
		return bShift ? Shifted[ucUsage - 0x1E] : Digits[ucUsage - 0x1E];
	}
	static const struct { u8 ucUsage; char Plain, Shift; } Symbols[] =
	{
		{0x2C, ' ', ' '}, {0x2D, '-', '_'}, {0x2E, '=', '+'}, {0x2F, '[', '{'}, {0x30, ']', '}'},
		{0x31, '\\', '|'}, {0x33, ';', ':'}, {0x34, '\'', '"'}, {0x35, '`', '~'}, {0x36, ',', '<'},
		{0x37, '.', '>'}, {0x38, '/', '?'},
	};
	for (const auto &S : Symbols)
	{
		if (S.ucUsage == ucUsage)
		{
			return bShift ? S.Shift : S.Plain;
		}
	}

	return 0;
}

void CRMInput::PushChar (char ch)
{
	if (m_nCharCount < sizeof m_Chars)
	{
		m_Chars[(m_nCharHead + m_nCharCount++) % sizeof m_Chars] = ch;
	}
}

char CRMInput::GetChar (void)
{
	if (m_nCharCount == 0)
	{
		return 0;
	}
	const char ch = m_Chars[m_nCharHead];
	m_nCharHead = (m_nCharHead + 1) % sizeof m_Chars;
	m_nCharCount--;

	return ch;
}

void CRMInput::PadHandler (unsigned nDeviceIndex, const TGamePadState *pState)
{
	if (s_pThis == 0 || nDeviceIndex >= RMINPUT_MAX_PADS || pState == 0)
	{
		return;
	}
	TPad *pPad = &s_pThis->m_Pads[nDeviceIndex];

	// what it sent, as it is (REMAP reads it), then through its map: Circle's bits and the sticks
	TRMPadRaw &R = pPad->Raw;
	R.nButtons = pState->buttons;
	R.nHats = pState->nhats < RMPAD_MAX_HATS ? pState->nhats : RMPAD_MAX_HATS;
	for (int i = 0; i < R.nHats; i++) R.Hats[i] = pState->hats[i];
	R.nAxes = pState->naxes < RMPAD_MAX_AXES ? pState->naxes : RMPAD_MAX_AXES;
	for (int i = 0; i < R.nAxes; i++)
	{
		R.Axes[i].nValue = pState->axes[i].value;
		R.Axes[i].nMin = pState->axes[i].minimum;
		R.Axes[i].nMax = pState->axes[i].maximum;
	}
	TRMPadOut Out;
	RMPadMapApply (pPad->Map, R, &Out);

	// A pad's first seconds (StartGraceUs): an 8BitDo pressed while it links to its dongle may send that
	// press and then nothing more until it is switched off and on,
	// leaving the press held for good.
	// So what is down in those seconds is masked until it is reported up: a pad that goes quiet leaves
	// nothing held, one that works only needs its buttons let go once
	const boolean bStarting = CTimer::GetClockTicks64 () - pPad->nFoundAt < StartGraceUs;
	if (bStarting)
	{
		pPad->nStartIgnore |= Out.nButtons;
	}
	pPad->nStartIgnore &= Out.nButtons;
	pPad->nButtons = Out.nButtons & ~pPad->nStartIgnore;

	// the left stick, if the pad has one, centred on -128..127
	const int nAxis[2] = {Out.nLX, Out.nLY};
	const boolean bCentred = nAxis[0] > -StickCentre && nAxis[0] < StickCentre && nAxis[1] > -StickCentre
				 && nAxis[1] < StickCentre;
	if (bStarting && !bCentred)
	{
		pPad->bStickIgnored = TRUE;
	}
	if (bCentred)
	{
		pPad->bStickIgnored = FALSE;
	}
	pPad->nStickX = pPad->bStickIgnored ? 0 : nAxis[0];
	pPad->nStickY = pPad->bStickIgnored ? 0 : nAxis[1];

	// for the TEST: both sticks (-128..127) and the triggers (0..255): a pad Circle knows, its triggers on their own
	// buttons, their analog axes (4 and 5); else their buttons, full or nothing
	pPad->nAxes[0] = Out.nLX;
	pPad->nAxes[1] = Out.nLY;
	pPad->nAxes[2] = Out.nRX;
	pPad->nAxes[3] = Out.nRY;
	for (int t = 0; t < 2; t++)
	{
		const int c = t == 0 ? RMInCtlLT : RMInCtlRT, a = 4 + t;
		const TRMPadSource &S = pPad->Map.Src[c];
		const boolean bOwn = pPad->bKnown && S.nKind == RMSrcButton && (1u << S.nIndex) == RMPadControlBits[c];
		if (bOwn && a < R.nAxes && R.Axes[a].nMax > R.Axes[a].nMin)
		{
			pPad->nAxes[a] = (R.Axes[a].nValue - R.Axes[a].nMin) * 255 / (R.Axes[a].nMax - R.Axes[a].nMin);
		}
		else
		{
			pPad->nAxes[a] = (Out.nButtons & RMPadControlBits[c]) != 0 ? 255 : 0;
		}
	}
	pPad->nReportCount++;
}

// The names we know (others: "USB pad", "USB keyboard" and the IDs)
void CRMInput::Describe (CDevice *pDevice, boolean bPad, TRMDeviceInfo *pInfo)
{
	static const struct
	{
		u16		nVendor, nProduct;
		const char	*pName, *pKind;
	}
	Known[] =
	{
		{0x2DC8, 0x310A, "8BitDo Ultimate 2C", "2.4 GHz dongle"},
		{0x2DC8, 0x301C, "8BitDo dongle", "2.4 GHz, no pad yet"},
		{0x2DC8, 0x3016, "8BitDo dongle", "2.4 GHz, no pad yet"},
		{0x2DC8, 0x3107, "8BitDo dongle", "2.4 GHz, no pad yet"},
		{0x2DC8, 0x3109, "8BitDo dongle", "2.4 GHz, no pad yet"},
		{0x046D, 0xC52B, "Logitech Unifying", "receiver (K400...)"},
		{0x046D, 0xC534, "Logitech receiver", "nano receiver"},
		{0x045E, 0x028E, "Xbox 360 pad", "wired"},
		{0x044F, 0xB326, "Thrustmaster GPX", "wired, Xbox 360 type"},
		{0x045E, 0x02D1, "Xbox One pad", "wired"},		// Circle's Xbox One IDs
		{0x045E, 0x02DD, "Xbox One pad", "wired"},
		{0x045E, 0x02E3, "Xbox One Elite", "wired"},
		{0x045E, 0x02EA, "Xbox One S pad", "wired"},
		{0x045E, 0x0B12, "Xbox Series pad", "wired"},
		{0x054C, 0x0268, "DualShock 3", "wired"},
		{0x054C, 0x05C4, "DualShock 4", "wired"},
		{0x054C, 0x09CC, "DualShock 4", "wired"},
		{0x057E, 0x2009, "Switch Pro", "wired"},
	};

	memset (pInfo, 0, sizeof *pInfo);
	pInfo->pName = bPad ? "USB pad" : "USB keyboard";
	pInfo->pKind = "";
	CUSBDevice *pUSB = ((CUSBFunction *) pDevice)->GetDevice ();
	if (pUSB == 0)
	{
		return;
	}
	const TUSBDeviceDescriptor *pDescriptor = pUSB->GetDeviceDescriptor ();
	if (pDescriptor != 0)
	{
		pInfo->nVendor = pDescriptor->idVendor;
		pInfo->nProduct = pDescriptor->idProduct;
	}
	CString Port;
	Port.Format ("%u.%u", (unsigned) pUSB->GetHubAddress (), (unsigned) pUSB->GetHubPortNumber ());
	strncpy (pInfo->Port, Port, sizeof pInfo->Port - 1);

	for (const auto &K : Known)
	{
		if (K.nVendor == pInfo->nVendor && K.nProduct == pInfo->nProduct)
		{
			pInfo->pName = K.pName;
			pInfo->pKind = K.pKind;
			if (!bPad && K.nVendor == 0x2DC8)
			{
				pInfo->pName = "8BitDo dongle";		// its boot-keyboard interface
				pInfo->pKind = "its keyboard side";
			}
		}
	}
}

void CRMInput::RemovedHandler (CDevice *pDevice, void *pContext)
{
	CRMInput *pThis = (CRMInput *) pContext;
	for (unsigned i = 0; i < RMINPUT_MAX_KEYBOARDS; i++)
	{
		if (pThis->m_Keyboards[i].pDevice == pDevice)
		{
			memset (&pThis->m_Keyboards[i], 0, sizeof pThis->m_Keyboards[i]);
			CLogger::Get ()->Write (From, LogNotice, "keyboard %u removed", i + 1);
		}
	}
	for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++)
	{
		if (pThis->m_Pads[i].pDevice == pDevice)
		{
			memset (&pThis->m_Pads[i], 0, sizeof pThis->m_Pads[i]);
			CLogger::Get ()->Write (From, LogNotice, "pad %u removed", i + 1);
		}
	}
	for (unsigned i = 0; i < RMINPUT_MAX_MICE; i++)
	{
		if (pThis->m_Mice[i].pDevice == pDevice)
		{
			memset (&pThis->m_Mice[i], 0, sizeof pThis->m_Mice[i]);
			CLogger::Get ()->Write (From, LogNotice, "mouse %u removed", i + 1);
		}
	}
}

// From the mouse's interrupt: its movement added up until GetMouse
void CRMInput::MouseHandler (unsigned nButtons, int nDX, int nDY, int nWheel, void *pArg)
{
	TMouse *pMouse = (TMouse *) pArg;
	pMouse->nDX += nDX;
	pMouse->nDY += nDY;
	pMouse->nWheel += nWheel;
	pMouse->nButtons = nButtons;
	pMouse->nTotalX += nDX;
	pMouse->nTotalY += nDY;
	pMouse->nTotalWheel += nWheel;
	pMouse->nReports++;
}

void CRMInput::FindDevices (void)
{
	CDeviceNameService *pNames = CDeviceNameService::Get ();
	for (unsigned i = 0; i < RMINPUT_MAX_KEYBOARDS; i++)
	{
		CUSBKeyboardDevice *pKeyboard = (CUSBKeyboardDevice *) pNames->GetDevice ("ukbd", i + 1, FALSE);
		if (pKeyboard == 0 || m_Keyboards[i].pDevice == pKeyboard)
		{
			continue;
		}
		m_Keyboards[i].pDevice = pKeyboard;
		m_Keyboards[i].nReports = 0;
		Describe (pKeyboard, FALSE, &m_KeyboardInfo[i]);
		pKeyboard->RegisterKeyStatusHandlerRaw (KeyboardHandler, FALSE, &m_Keyboards[i]);
		pKeyboard->RegisterRemovedHandler (RemovedHandler, this);
		CLogger::Get ()->Write (From, LogNotice, "keyboard %u found", i + 1);
		for (unsigned m = 0; m < RMINPUT_MAX_MICE; m++)	// a mouse found first may be this keyboard's other side
		{
			if (m_Mice[m].pDevice != 0) DescribeMouse (m);
		}
	}
	for (unsigned i = 0; i < RMINPUT_MAX_MICE; i++)
	{
		CMouseDevice *pMouse = (CMouseDevice *) pNames->GetDevice ("mouse", i + 1, FALSE);
		if (pMouse == 0 || m_Mice[i].pDevice == pMouse)
		{
			continue;
		}
		memset (&m_Mice[i], 0, sizeof m_Mice[i]);
		m_Mice[i].pDevice = pMouse;
		DescribeMouse (i);
		pMouse->RegisterStatusHandler (MouseHandler, &m_Mice[i]);
		pMouse->RegisterRemovedHandler (RemovedHandler, this);
		CLogger::Get ()->Write (From, LogNotice, "mouse %u found%s", i + 1, pMouse->HasWheel () ? ", with a wheel" : "");
	}
	for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++)
	{
		CUSBGamePadDevice *pPad = (CUSBGamePadDevice *) pNames->GetDevice ("upad", i + 1, FALSE);
		if (pPad == 0 || m_Pads[i].pDevice == pPad)
		{
			continue;
		}
		m_Pads[i].pDevice = pPad;
		m_Pads[i].nFoundAt = CTimer::GetClockTicks64 ();
		m_Pads[i].nStartIgnore = 0;
		m_Pads[i].bStickIgnored = FALSE;
		Describe (pPad, TRUE, &m_Pads[i].Info);
		m_Pads[i].bKnown = (pPad->GetProperties () & GamePadPropertyIsKnown) != 0;	// its map
		m_Pads[i].bCustom = FALSE;
		BaseMap (i, &m_Pads[i].Map);
		m_Pads[i].bLoad = TRUE;			// the card's file, if any, read by Update
		m_Pads[i].nLoadAt = 0;
		const TGamePadState *pState = pPad->GetInitialState ();
		if (pState != 0)
		{
			PadHandler (i, pState);
		}
		pPad->RegisterStatusHandler (PadHandler);
		pPad->RegisterRemovedHandler (RemovedHandler, this);
		CLogger::Get ()->Write (From, LogNotice, "pad %u found: %04x:%04x on port %s%s", i + 1,
					(unsigned) m_Pads[i].Info.nVendor, (unsigned) m_Pads[i].Info.nProduct,
					m_Pads[i].Info.Port, m_Pads[i].bKnown ? "" : ", not known to Circle: the default map");
	}
	PlacePlayers ();
}

// Each player's pad: first the pads on the players' saved ports, then the others in order
void CRMInput::PlacePlayers (void)
{
	boolean bUsed[RMINPUT_MAX_PADS] = {FALSE};
	const CRMSettings *pSettings = CRMSettings::Get ();
	for (unsigned p = 0; p < RMINPUT_PLAYERS; p++)
	{
		m_nPlayerSlot[p] = -1;
		char Key[] = "player1";
		Key[6] = (char) ('1' + p);
		const char *pPort = pSettings->GetString (Key);
		for (unsigned i = 0; pPort[0] != '\0' && i < RMINPUT_MAX_PADS; i++)
		{
			if (m_Pads[i].pDevice != 0 && !bUsed[i] && strcmp (m_Pads[i].Info.Port, pPort) == 0)
			{
				m_nPlayerSlot[p] = (int) i;
				bUsed[i] = TRUE;
				break;
			}
		}
	}
	for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++)
	{
		for (unsigned p = 0; m_Pads[i].pDevice != 0 && !bUsed[i] && p < RMINPUT_PLAYERS; p++)
		{
			if (m_nPlayerSlot[p] < 0)
			{
				m_nPlayerSlot[p] = (int) i;
				bUsed[i] = TRUE;
			}
		}
	}
}

u32 CRMInput::SlotButtons (unsigned nSlot, u64 nNow) const
{
	u32 nButtons = m_Pads[nSlot].nButtons;
	for (unsigned i = 0; i < RMINPUT_HOLDS; i++)
	{
		if (m_PadHolds[i].nSlot == (int) nSlot && nNow < m_PadHolds[i].nUntil)
		{
			nButtons |= m_PadHolds[i].nButtons;
		}
	}

	return nButtons;
}

// The keys held now, from the keyboards, the pads and the link's holds; pKeyboardBitmap: the
// keyboards' and the link's only
void CRMInput::Pressed (u8 *pBitmap, u8 *pKeyboardBitmap) const
{
	memset (pBitmap, 0, RMKeyLimit / 8 + 1);
	memset (pKeyboardBitmap, 0, RMKeyLimit / 8 + 1);

	EnterCritical ();
	for (unsigned i = 0; i < RMINPUT_MAX_KEYBOARDS; i++)
	{
		if (m_Keyboards[i].pDevice == 0)
		{
			continue;
		}
		const u8 ucModifiers = m_Keyboards[i].Modifiers;
		for (unsigned k = 0; k < 6; k++)
		{
			unsigned nKey = KeyFromUsage (m_Keyboards[i].Keys[k]);
			if (ucModifiers & 0x11)			// Ctrl: Left and Right change the section
			{
				nKey = nKey == RMKeyLeft ? RMKeyCtrlLeft : nKey == RMKeyRight ? RMKeyCtrlRight : nKey;
			}
			if ((ucModifiers & 0x22) && nKey == RMKeyTab)	// Shift+Tab: the previous
			{
				nKey = RMKeyBackTab;
			}
			if (nKey != RMKeyNone)
			{
				SetBit (pBitmap, nKey);
				SetBit (pKeyboardBitmap, nKey);
			}
		}
	}
	for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++)
	{
		if (m_Pads[i].pDevice == 0)
		{
			continue;
		}
		const u32 b = SlotButtons (i, CTimer::GetClockTicks64 ());
		const int x = m_Pads[i].nStickX, y = m_Pads[i].nStickY;
		if (b & GamePadButtonGuide)			SetBit (pBitmap, RMKeyF12);
		if (!m_bPadKeys)
		{
			continue;
		}
		if ((b & GamePadButtonUp) || y < -64)		SetBit (pBitmap, RMKeyUp);
		if ((b & GamePadButtonDown) || y > 64)		SetBit (pBitmap, RMKeyDown);
		if ((b & GamePadButtonLeft) || x < -64)		SetBit (pBitmap, RMKeyPageUp);
		if ((b & GamePadButtonRight) || x > 64)		SetBit (pBitmap, RMKeyPageDown);
		if (b & (GamePadButtonA | GamePadButtonStart))	SetBit (pBitmap, RMKeyEnter);
		if (b & GamePadButtonB)				SetBit (pBitmap, RMKeyEscape);
		if (b & GamePadButtonLB)			SetBit (pBitmap, RMKeyBackTab);	// the previous
		if (b & GamePadButtonRB)			SetBit (pBitmap, RMKeyTab);
		if (b & GamePadButtonX)				SetBit (pBitmap, 'o');
		if (b & GamePadButtonY)				SetBit (pBitmap, 'r');
	}
	LeaveCritical ();

	const u64 nNow = CTimer::GetClockTicks64 ();
	for (unsigned i = 0; i < RMINPUT_HOLDS; i++)
	{
		if (m_Holds[i].nKey != RMKeyNone && nNow < m_Holds[i].nUntil)
		{
			SetBit (pBitmap, m_Holds[i].nKey);
			SetBit (pKeyboardBitmap, m_Holds[i].nKey);
		}
	}
}

void CRMInput::Push (unsigned nKey)
{
	if (m_nQueueCount < RMINPUT_QUEUE)
	{
		m_Queue[(m_nQueueHead + m_nQueueCount++) % RMINPUT_QUEUE] = nKey;
	}
}

void CRMInput::Update (void)
{
	if (m_pUSBHCI->UpdatePlugAndPlay ())
	{
		FindDevices ();
	}

	const u64 nNow = CTimer::GetClockTicks64 ();
	for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++)	// a pad's map from the card, once the card answers
	{
		if (m_Pads[i].pDevice != 0 && m_Pads[i].bLoad && nNow >= m_Pads[i].nLoadAt)
		{
			LoadPadMap (i);
		}
		if (m_Pads[i].pDevice != 0 && m_Pads[i].nRumbleUntil != 0 && nNow >= m_Pads[i].nRumbleUntil)
		{
			m_Pads[i].nRumbleUntil = 0;
			((CUSBGamePadDevice *) m_Pads[i].pDevice)->SetRumbleMode (GamePadRumbleModeOff);
		}
	}
	u8 Now[RMKeyLimit / 8 + 1];
	Pressed (Now, m_KeyboardDown);
	if (m_bPadKeysOn)
	{
		m_bPadKeysOn = FALSE;
		for (unsigned i = 0; i < sizeof Now; i++)
		{
			m_Previous[i] |= Now[i];	// held already: a press only after it is let go
		}
	}

	for (unsigned nKey = 1; nKey < RMKeyLimit; nKey++)
	{
		const boolean bDown = GetBit (Now, nKey), bWas = GetBit (m_Previous, nKey);
		if (bDown && !bWas)
		{
			Push (nKey);
			m_PressedAt[nKey] = nNow;
			m_NextRepeat[nKey] = nNow + RepeatDelayUs;
		}
		else if (bDown && nKey >= RMKeyUp && nKey <= RMKeyPageDown && nNow >= m_NextRepeat[nKey])
		{
			Push (nKey);
			m_NextRepeat[nKey] = nNow + RepeatEveryUs;
		}
	}
	memcpy (m_Previous, Now, sizeof m_Previous);

	// typed characters: each key code new in a keyboard's report, with its Shift
	for (unsigned i = 0; i < RMINPUT_MAX_KEYBOARDS; i++)
	{
		TKeyboard &K = m_Keyboards[i];
		if (K.pDevice == 0)
		{
			continue;
		}
		u8 Keys[6];
		EnterCritical ();
		for (unsigned k = 0; k < 6; k++) Keys[k] = K.Keys[k];
		const boolean bShift = (K.Modifiers & 0x22) != 0;
		LeaveCritical ();
		for (unsigned k = 0; k < 6; k++)
		{
			boolean bNew = Keys[k] != 0;
			for (unsigned j = 0; bNew && j < 6; j++)
			{
				bNew = K.Typed[j] != Keys[k];
			}
			if (!bNew)
			{
				continue;
			}
			if (Keys[k] == 0x39)
			{
				m_bCapsLock = !m_bCapsLock;
			}
			const char ch = CharFromUsage (Keys[k], bShift, m_bCapsLock);
			if (ch != 0)
			{
				PushChar (ch);
			}
		}
		for (unsigned k = 0; k < 6; k++) K.Typed[k] = Keys[k];
	}

	// the pads' new presses (for ASSIGN), and once a second their reports and the players' places
	for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++)
	{
		if (m_Pads[i].pDevice == 0)
		{
			continue;
		}
		const u32 b = SlotButtons (i, nNow);
		m_Pads[i].nPressedSince |= b & ~m_Pads[i].nPrevious;

		// Select alone, pressed and let go with no other button: V, the video standard, as
		// the CVBS launcher's Select. Never from Select + Start (the exit gesture), nor while the pads'
		// menu keys are off (CONTROLLERS' TEST and ASSIGN, a game)
		if (b & GamePadButtonSelect)
		{
			if (!(m_Pads[i].nPrevious & GamePadButtonSelect))
			{
				m_Pads[i].bSelectAlone = TRUE;
			}
			if (b & ~GamePadButtonSelect)
			{
				m_Pads[i].bSelectAlone = FALSE;
			}
		}
		else if (m_Pads[i].nPrevious & GamePadButtonSelect)
		{
			if (m_Pads[i].bSelectAlone && m_bPadKeys)
			{
				Push ('v');
			}
			m_Pads[i].bSelectAlone = FALSE;
		}
		m_Pads[i].nPrevious = b;
	}
	if (nNow >= m_nNextSecond)
	{
		m_nNextSecond = nNow + 1000000;
		for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++)
		{
			const unsigned nCount = m_Pads[i].nReportCount;
			m_Pads[i].nReports = nCount - m_Pads[i].nReportsLast;
			m_Pads[i].nReportsLast = nCount;
		}
		PlacePlayers ();		// after a pad went away
	}

	// the exit gesture: Esc (or F12, SetF12Gesture) from a keyboard or the link (not a pad's B or Home), or
	// Select + Start on a pad
	const u8 nGestureUsage = m_bGestureF12 ? 0x45 : 0x29;
	const unsigned nGestureKey = m_bGestureF12 ? RMKeyF12 : RMKeyEscape;
	boolean bEscape = FALSE;
	EnterCritical ();
	for (unsigned i = 0; i < RMINPUT_MAX_KEYBOARDS; i++)
	{
		for (unsigned k = 0; m_bEscapeGesture && m_Keyboards[i].pDevice != 0 && k < 6; k++)
		{
			bEscape |= m_Keyboards[i].Keys[k] == nGestureUsage;
		}
	}
	boolean bSelectStart = FALSE;
	for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++)
	{
		const u32 b = SlotButtons (i, nNow);
		bSelectStart |= m_Pads[i].pDevice != 0 && (b & GamePadButtonSelect) && (b & GamePadButtonStart);
	}
	LeaveCritical ();
	for (unsigned i = 0; i < RMINPUT_HOLDS; i++)
	{
		bEscape |= m_Holds[i].nKey == nGestureKey && nNow < m_Holds[i].nUntil;	// as before: even when off
	}

	m_nEscapeSince = bEscape ? (m_nEscapeSince != 0 ? m_nEscapeSince : nNow) : 0;
	m_nSelectStartSince = bSelectStart ? (m_nSelectStartSince != 0 ? m_nSelectStartSince : nNow) : 0;
	const boolean bHeld =    (m_nEscapeSince != 0 && nNow - m_nEscapeSince >= GestureKeyUs)
			      || (m_nSelectStartSince != 0 && nNow - m_nSelectStartSince >= GesturePadUs);
	if (bHeld && !m_bExitFired)
	{
		m_bExitFired = TRUE;
		m_bExit = TRUE;
		CLogger::Get ()->Write (From, LogNotice, "exit gesture");
	}
	if (!bEscape && !bSelectStart)
	{
		m_bExitFired = FALSE;
	}
}

unsigned CRMInput::GetKey (void)
{
	if (m_nQueueCount == 0)
	{
		return RMKeyNone;
	}
	const unsigned nKey = m_Queue[m_nQueueHead];
	m_nQueueHead = (m_nQueueHead + 1) % RMINPUT_QUEUE;
	m_nQueueCount--;

	return nKey;
}

boolean CRMInput::ExitRequested (void)
{
	const boolean bExit = m_bExit;
	m_bExit = FALSE;

	return bExit;
}

unsigned CRMInput::GetKeyboards (void) const
{
	unsigned n = 0;
	for (unsigned i = 0; i < RMINPUT_MAX_KEYBOARDS; i++) n += m_Keyboards[i].pDevice != 0;
	return n;
}

boolean CRMInput::GetMouse (int *pDX, int *pDY, int *pWheel, unsigned *pButtons)
{
	*pDX = *pDY = *pWheel = 0;
	*pButtons = 0;
	boolean bAny = FALSE;
	for (unsigned i = 0; i < RMINPUT_MAX_MICE; i++)
	{
		TMouse &M = m_Mice[i];
		if (M.pDevice == 0)
		{
			continue;
		}
		bAny = TRUE;
		EnterCritical ();			// the handler adds from the interrupt
		*pDX += M.nDX;
		*pDY += M.nDY;
		*pWheel += M.nWheel;
		M.nDX = M.nDY = M.nWheel = 0;
		*pButtons |= M.nButtons;
		LeaveCritical ();
	}
	return bAny;
}

unsigned CRMInput::GetMice (void) const
{
	unsigned n = 0;
	for (unsigned i = 0; i < RMINPUT_MAX_MICE; i++) n += m_Mice[i].pDevice != 0;
	return n;
}

unsigned CRMInput::GetPads (void) const
{
	unsigned n = 0;
	for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++) n += m_Pads[i].pDevice != 0;
	return n;
}

boolean CRMInput::IsDown (unsigned nKey) const
{
	return nKey < RMKeyLimit && GetBit (m_KeyboardDown, nKey);
}

boolean CRMInput::Rumble (unsigned nPlayer, unsigned nMs, boolean bWeak)
{
	const int nSlot = nPlayer < RMINPUT_PLAYERS ? m_nPlayerSlot[nPlayer] : -1;
	if (nSlot < 0 || m_Pads[nSlot].pDevice == 0)
	{
		return FALSE;
	}
	TPad &P = m_Pads[nSlot];
	CUSBGamePadDevice *pPad = (CUSBGamePadDevice *) P.pDevice;
	if (!(pPad->GetProperties () & GamePadPropertyHasRumble) || (P.Info.nVendor == 0x054C && P.Info.nProduct == 0x0268))
	{
		return FALSE;
	}
	if (   (P.nRumbleUntil == 0 || P.bRumbleWeak != bWeak)
	    && !pPad->SetRumbleMode (bWeak ? GamePadRumbleModeLow : GamePadRumbleModeHigh))
	{
		return FALSE;
	}
	P.bRumbleWeak = bWeak;
	P.nRumbleUntil = CTimer::GetClockTicks64 () + nMs * 1000ULL;
	return TRUE;
}

boolean CRMInput::GetPad (unsigned nPlayer, unsigned *pButtons, int *pStickX, int *pStickY) const
{
	const int nSlot = nPlayer < RMINPUT_PLAYERS ? m_nPlayerSlot[nPlayer] : -1;
	if (nSlot < 0 || m_Pads[nSlot].pDevice == 0)
	{
		return FALSE;
	}
	EnterCritical ();
	*pButtons = SlotButtons (nSlot, CTimer::GetClockTicks64 ());
	*pStickX = m_Pads[nSlot].nStickX;
	*pStickY = m_Pads[nSlot].nStickY;
	LeaveCritical ();

	return TRUE;
}

unsigned CRMInput::GetPadButtons (unsigned nPlayer) const
{
	unsigned nButtons;
	int x, y;

	return GetPad (nPlayer, &nButtons, &x, &y) ? nButtons : 0;
}

boolean CRMInput::GetPadInfo (unsigned nPlayer, TRMDeviceInfo *pInfo, TRMPadState *pState) const
{
	const int nSlot = nPlayer < RMINPUT_PLAYERS ? m_nPlayerSlot[nPlayer] : -1;
	if (nSlot < 0 || m_Pads[nSlot].pDevice == 0)
	{
		return FALSE;
	}
	const TPad &P = m_Pads[nSlot];
	if (pInfo != 0)
	{
		*pInfo = P.Info;
	}
	if (pState != 0)
	{
		EnterCritical ();
		pState->nButtons = SlotButtons (nSlot, CTimer::GetClockTicks64 ());
		pState->nLX = P.nAxes[0];
		pState->nLY = P.nAxes[1];
		pState->nRX = P.nAxes[2];
		pState->nRY = P.nAxes[3];
		pState->nLT = P.nAxes[4];
		pState->nRT = P.nAxes[5];
		LeaveCritical ();
		pState->nReports = P.nReports;
	}

	return TRUE;
}

boolean CRMInput::GetKeyboardInfo (unsigned nKeyboard, TRMDeviceInfo *pInfo) const
{
	if (nKeyboard >= RMINPUT_MAX_KEYBOARDS || m_Keyboards[nKeyboard].pDevice == 0)
	{
		return FALSE;
	}
	*pInfo = m_KeyboardInfo[nKeyboard];

	return TRUE;
}

boolean CRMInput::GetKeyboardState (unsigned nKeyboard, TRMKeyboardState *pState) const
{
	if (nKeyboard >= RMINPUT_MAX_KEYBOARDS || m_Keyboards[nKeyboard].pDevice == 0)
	{
		return FALSE;
	}
	const TKeyboard &K = m_Keyboards[nKeyboard];
	EnterCritical ();
	for (unsigned i = 0; i < 6; i++)
	{
		pState->Keys[i] = K.Keys[i];
	}
	pState->Modifiers = K.Modifiers;
	pState->nReports = K.nReports;
	pState->bRollOver = K.bRollOver;
	pState->nRollOvers = K.nRollOvers;
	LeaveCritical ();

	return TRUE;
}

// A mouse: Circle's mouse device carries its USB function's strings (vendor, product, serial) but not its
// IDs or port; the same strings on a keyboard (a Unifying receiver's other side) give that keyboard's description
void CRMInput::DescribeMouse (unsigned nMouse)
{
	TMouse &M = m_Mice[nMouse];
	const char *pVendor = M.pDevice->GetProperty (CDevice::PropertyVendor);
	const char *pProduct = M.pDevice->GetProperty (CDevice::PropertyProduct);
	const char *pSerial = M.pDevice->GetProperty (CDevice::PropertySerialNumber);
	memset (&M.Info, 0, sizeof M.Info);
	for (unsigned k = 0; k < RMINPUT_MAX_KEYBOARDS; k++)
	{
		CDevice *pKeyboard = m_Keyboards[k].pDevice;
		if (   pKeyboard != 0 && *pProduct != '\0'
		    && strcmp (pKeyboard->GetProperty (CDevice::PropertyVendor), pVendor) == 0
		    && strcmp (pKeyboard->GetProperty (CDevice::PropertyProduct), pProduct) == 0
		    && strcmp (pKeyboard->GetProperty (CDevice::PropertySerialNumber), pSerial) == 0)
		{
			M.Info = m_KeyboardInfo[k];
			return;
		}
	}
	CString Name;				// rminput is in plain Circle kernels too: no snprintf
	Name.Format ("%s%s%s", pVendor, *pVendor != '\0' && *pProduct != '\0' ? " " : "", pProduct);
	strncpy (M.Name, Name, sizeof M.Name - 1);
	M.Name[sizeof M.Name - 1] = '\0';
	M.Info.pName = M.Name[0] != '\0' ? M.Name : "USB mouse";
	M.Info.pKind = "";
}

boolean CRMInput::GetMouseInfo (unsigned nMouse, TRMDeviceInfo *pInfo) const
{
	if (nMouse >= RMINPUT_MAX_MICE || m_Mice[nMouse].pDevice == 0)
	{
		return FALSE;
	}
	*pInfo = m_Mice[nMouse].Info;
	return TRUE;
}

boolean CRMInput::GetMouseState (unsigned nMouse, TRMMouseState *pState) const
{
	if (nMouse >= RMINPUT_MAX_MICE || m_Mice[nMouse].pDevice == 0)
	{
		return FALSE;
	}
	const TMouse &M = m_Mice[nMouse];
	EnterCritical ();
	pState->nX = M.nTotalX;
	pState->nY = M.nTotalY;
	pState->nWheel = M.nTotalWheel;
	pState->nButtons = M.nButtons;
	pState->nReports = M.nReports;
	LeaveCritical ();
	return TRUE;
}

boolean CRMInput::GetDongleInfo (unsigned nDongle, TRMDeviceInfo *pInfo) const
{
	unsigned n = 0;
	for (CRMIdleDongle *p : CRMIdleDongle::s_pList)
	{
		if (p != 0 && n++ == nDongle)
		{
			Describe (p, TRUE, pInfo);
			return TRUE;
		}
	}

	return FALSE;
}

int CRMInput::TakePressed (unsigned nButton)
{
	for (unsigned p = 0; p < RMINPUT_PLAYERS; p++)
	{
		const int nSlot = m_nPlayerSlot[p];
		if (nSlot >= 0 && (m_Pads[nSlot].nPressedSince & nButton))
		{
			m_Pads[nSlot].nPressedSince &= ~nButton;
			return (int) p;
		}
	}

	return -1;
}

void CRMInput::ClearPressed (void)
{
	for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++)
	{
		m_Pads[i].nPressedSince = 0;
	}
}

void CRMInput::SwapPlayers (unsigned nPlayer1, unsigned nPlayer2)
{
	if (nPlayer1 >= RMINPUT_PLAYERS || nPlayer2 >= RMINPUT_PLAYERS)
	{
		return;
	}
	const int nSlot = m_nPlayerSlot[nPlayer1];
	m_nPlayerSlot[nPlayer1] = m_nPlayerSlot[nPlayer2];
	m_nPlayerSlot[nPlayer2] = nSlot;

	SavePlayers ();
}

void CRMInput::SavePlayers (void)
{
	CRMSettings *pSettings = CRMSettings::Get ();
	for (unsigned p = 0; p < RMINPUT_PLAYERS; p++)
	{
		char Key[] = "player1";
		Key[6] = (char) ('1' + p);
		const int i = m_nPlayerSlot[p];
		pSettings->SetString (Key, i >= 0 && m_Pads[i].pDevice != 0 ? m_Pads[i].Info.Port : "");
	}
}

void CRMInput::Register (CRMLink *pLink)
{
	pLink->Register ("key", CmdKey, this, "key <name>...: press keys (up, pgdn, enter, esc, f1, a...)");
	pLink->Register ("hold", CmdHold, this, "hold <name> <ms>: hold a key (hold esc 2500: the exit gesture)");
	pLink->Register ("pad", CmdPad, this, "pad <player> <a|b|x|y|lb|rb|select|start|home|up|down|left|right> <ms>: "
			 "hold a pad's button");
	pLink->Register ("type", CmdType, this, "type <text>: characters as typed on a keyboard (passwords, names)");
	pLink->Register ("input", CmdInput, this, "keyboards and pads found, the players, their buttons");
	pLink->Register ("padmap", CmdPadMap, this, "padmap <player>: the pad's map: known, custom, each control's source");
	pLink->Register ("padraw", CmdPadRaw, this, "padraw <player>: what the pad sends as it is: buttons, hats, axes");
	pLink->Register ("rumble", CmdRumble, this, "rumble <player> [ms]: the pad's strong motor (70 ms, up to 2000)");
	pLink->Register ("padunknown", CmdPadUnknown, this, "padunknown <player> [0|1]: take the pad as one Circle doesn't "
			 "know (1), or as it is (0), until it goes: the default map's path with any pad");
}

boolean CRMInput::CmdKey (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMInput *pThis = (CRMInput *) pParam;
	if (argc < 2)
	{
		*pReply = "usage: key <name>...";
		return FALSE;
	}
	for (int i = 1; i < argc; i++)
	{
		if (KeyFromName (argv[i]) == RMKeyNone)
		{
			pReply->Format ("unknown_key %s", argv[i]);
			return FALSE;
		}
	}
	for (int i = 1; i < argc; i++)
	{
		pThis->Push (KeyFromName (argv[i]));
	}
	pReply->Format ("keys=%d", argc - 1);

	return TRUE;
}

boolean CRMInput::CmdHold (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMInput *pThis = (CRMInput *) pParam;
	const unsigned nKey = argc >= 3 ? KeyFromName (argv[1]) : RMKeyNone;
	unsigned nMs = 0;
	for (const char *p = argc >= 3 ? argv[2] : ""; *p >= '0' && *p <= '9' && nMs < 60000; p++)
	{
		nMs = nMs * 10 + (*p - '0');
	}
	if (nKey == RMKeyNone || nMs == 0 || nMs > 60000)
	{
		*pReply = "usage: hold <name> <ms>, up to 60000";
		return FALSE;
	}
	for (unsigned i = 0; i < RMINPUT_HOLDS; i++)
	{
		if (pThis->m_Holds[i].nKey == RMKeyNone || CTimer::GetClockTicks64 () >= pThis->m_Holds[i].nUntil)
		{
			pThis->m_Holds[i].nKey = nKey;
			pThis->m_Holds[i].nUntil = CTimer::GetClockTicks64 () + nMs * 1000ULL;
			pReply->Format ("held_ms=%u", nMs);
			return TRUE;
		}
	}
	*pReply = "too_many_holds";

	return FALSE;
}

boolean CRMInput::CmdPad (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMInput *pThis = (CRMInput *) pParam;
	static const struct { const char *pName; u32 nButton; } Buttons[] =
	{
		{"a", GamePadButtonA}, {"b", GamePadButtonB}, {"x", GamePadButtonX}, {"y", GamePadButtonY},
		{"lb", GamePadButtonLB}, {"rb", GamePadButtonRB}, {"select", GamePadButtonSelect},
		{"start", GamePadButtonStart}, {"home", GamePadButtonGuide}, {"up", GamePadButtonUp},
		{"down", GamePadButtonDown}, {"left", GamePadButtonLeft}, {"right", GamePadButtonRight},
		{"l3", GamePadButtonL3}, {"r3", GamePadButtonR3},
	};
	const unsigned nPlayer = argc >= 4 ? (unsigned) atoi (argv[1]) - 1 : RMINPUT_PLAYERS;
	u32 nButton = 0;
	for (const auto &B : Buttons)
	{
		if (argc >= 4 && strcmp (argv[2], B.pName) == 0)
		{
			nButton = B.nButton;
		}
	}
	const unsigned nMs = argc >= 4 ? (unsigned) atoi (argv[3]) : 0;
	if (nPlayer >= RMINPUT_PLAYERS || nButton == 0 || nMs == 0 || nMs > 60000)
	{
		*pReply = "usage: pad <player 1-4> <button> <ms>";
		return FALSE;
	}
	const int nSlot = pThis->m_nPlayerSlot[nPlayer];
	if (nSlot < 0)
	{
		pReply->Format ("no_pad_for_player %u", nPlayer + 1);
		return FALSE;
	}
	const u64 nNow = CTimer::GetClockTicks64 ();
	for (unsigned i = 0; i < RMINPUT_HOLDS; i++)
	{
		if (nNow >= pThis->m_PadHolds[i].nUntil)
		{
			pThis->m_PadHolds[i].nSlot = nSlot;
			pThis->m_PadHolds[i].nButtons = nButton;
			pThis->m_PadHolds[i].nUntil = nNow + nMs * 1000ULL;
			pReply->Format ("player=%u held_ms=%u", nPlayer + 1, nMs);
			return TRUE;
		}
	}
	*pReply = "too_many_holds";

	return FALSE;
}

boolean CRMInput::CmdType (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMInput *pThis = (CRMInput *) pParam;
	unsigned n = 0;
	for (int i = 1; i < argc; i++)
	{
		if (i > 1)
		{
			pThis->PushChar (' ');		// the link splits at spaces: one between the words
			n++;
		}
		for (const char *p = argv[i]; *p != '\0'; p++, n++)
		{
			pThis->PushChar (*p);
		}
	}
	pReply->Format ("typed=%u", n);

	return TRUE;
}

boolean CRMInput::CmdInput (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMInput *pThis = (CRMInput *) pParam;
	pReply->Format ("keyboards=%u pads=%u", pThis->GetKeyboards (), pThis->GetPads ());
	for (unsigned p = 0; p < RMINPUT_PLAYERS; p++)
	{
		TRMDeviceInfo Info;
		TRMPadState State;
		if (pThis->GetPadInfo (p, &Info, &State))
		{
			CString Pad;
			Pad.Format (" player%u=%04x:%04x,port%s,%X,%d,%d,%dr/s", p + 1, (unsigned) Info.nVendor,
				    (unsigned) Info.nProduct, Info.Port, State.nButtons, State.nLX, State.nLY, State.nReports);
			pReply->Append (Pad);
		}
	}
	for (unsigned i = 0; i < RMINPUT_MAX_KEYBOARDS; i++)
	{
		TRMDeviceInfo Info;
		if (pThis->GetKeyboardInfo (i, &Info))
		{
			// its modifiers, the keys down now (HID usages) and its reports since it was found: whether a
			// device's keyboard part (an 8BitDo dongle has one beside its pad) sends anything
			const TKeyboard &K = pThis->m_Keyboards[i];
			CString Keyboard;
			Keyboard.Format (" keyboard%u=%04x:%04x,port%s,mods=%02X,keys=", i + 1, (unsigned) Info.nVendor,
					 (unsigned) Info.nProduct, Info.Port, (unsigned) K.Modifiers);
			unsigned nDown = 0;
			for (unsigned k = 0; k < 6; k++)
			{
				if (K.Keys[k] != 0)
				{
					CString Key;
					Key.Format ("%s%02X", nDown++ > 0 ? "." : "", (unsigned) K.Keys[k]);
					Keyboard.Append (Key);
				}
			}
			CString Reports;
			Reports.Format ("%s,reports=%u", nDown == 0 ? "-" : "", K.nReports);
			Keyboard.Append (Reports);
			pReply->Append (Keyboard);
		}
	}
	for (unsigned i = 0; i < RMINPUT_MAX_DONGLES; i++)
	{
		TRMDeviceInfo Info;
		if (pThis->GetDongleInfo (i, &Info))
		{
			CString Dongle;
			Dongle.Format (" nopad%u=%04x:%04x,port%s", i + 1, (unsigned) Info.nVendor, (unsigned) Info.nProduct,
				       Info.Port);
			pReply->Append (Dongle);
		}
	}

	return TRUE;
}

// ---- pad maps

void CRMInput::BaseMap (unsigned nSlot, TRMPadMap *pMap) const
{
	const TPad &P = m_Pads[nSlot];
	if (!P.bKnown && RMPadMapBuiltIn (P.Info.nVendor, P.Info.nProduct, pMap))
	{
		return;
	}
	if (P.bKnown)
	{
		RMPadMapIdentity (pMap);
	}
	else
	{
		RMPadMapDefault (pMap);
	}
}

void CRMInput::LoadPadMap (unsigned nSlot)
{
	TPad &P = m_Pads[nSlot];
	char Name[40];
	RMPadFileName (P.Info.nVendor, P.Info.nProduct, Name, sizeof Name);
	FIL File;
	const FRESULT Result = f_open (&File, Name, FA_READ);
	if (Result == FR_NO_FILE || Result == FR_NO_PATH)
	{
		P.bLoad = FALSE;
		return;
	}
	if (Result != FR_OK)			// the card not mounted yet: again in a second
	{
		P.nLoadAt = CTimer::GetClockTicks64 () + 1000000;
		return;
	}
	static char Text[1024];
	UINT nRead = 0;
	f_read (&File, Text, sizeof Text - 1, &nRead);
	f_close (&File);
	Text[nRead] = '\0';
	P.bLoad = FALSE;
	TRMPadMap Map;
	BaseMap (nSlot, &Map);
	if (!RMPadMapParse (Text, &Map))
	{
		CLogger::Get ()->Write (From, LogWarning, "%s: no control in it", Name);
		return;
	}
	EnterCritical ();
	P.Map = Map;
	P.bCustom = TRUE;
	LeaveCritical ();
	CLogger::Get ()->Write (From, LogNotice, "pad %u: its map from %s", nSlot + 1, Name);
}

void CRMInput::SetMapAll (const TPad &rLike, const TRMPadMap &rMap, boolean bCustom)
{
	const u16 nVendor = rLike.Info.nVendor, nProduct = rLike.Info.nProduct;
	for (unsigned i = 0; i < RMINPUT_MAX_PADS; i++)
	{
		TPad &P = m_Pads[i];
		if (P.pDevice != 0 && P.Info.nVendor == nVendor && P.Info.nProduct == nProduct)
		{
			EnterCritical ();
			P.Map = rMap;
			P.bCustom = bCustom;
			P.bLoad = FALSE;
			LeaveCritical ();
		}
	}
}

boolean CRMInput::GetPadRaw (unsigned nPlayer, TRMPadRaw *pRaw) const
{
	const int nSlot = nPlayer < RMINPUT_PLAYERS ? m_nPlayerSlot[nPlayer] : -1;
	if (nSlot < 0 || m_Pads[nSlot].pDevice == 0)
	{
		return FALSE;
	}
	EnterCritical ();
	*pRaw = m_Pads[nSlot].Raw;
	LeaveCritical ();
	return TRUE;
}

boolean CRMInput::GetPadMap (unsigned nPlayer, TRMPadMap *pMap, boolean *pKnown, boolean *pCustom) const
{
	const int nSlot = nPlayer < RMINPUT_PLAYERS ? m_nPlayerSlot[nPlayer] : -1;
	if (nSlot < 0 || m_Pads[nSlot].pDevice == 0)
	{
		return FALSE;
	}
	const TPad &P = m_Pads[nSlot];
	if (pMap != 0)
	{
		EnterCritical ();
		*pMap = P.Map;
		LeaveCritical ();
	}
	if (pKnown != 0) *pKnown = P.bKnown;
	if (pCustom != 0) *pCustom = P.bCustom;
	return TRUE;
}

boolean CRMInput::SavePadMap (unsigned nPlayer, const TRMPadMap &rMap)
{
	const int nSlot = nPlayer < RMINPUT_PLAYERS ? m_nPlayerSlot[nPlayer] : -1;
	if (nSlot < 0 || m_Pads[nSlot].pDevice == 0)
	{
		return FALSE;
	}
	const TPad &P = m_Pads[nSlot];
	SetMapAll (P, rMap, TRUE);		// in force whatever the card does
	f_mkdir ("SD:/PADS");			// FR_EXIST when it is there
	char Name[40];
	RMPadFileName (P.Info.nVendor, P.Info.nProduct, Name, sizeof Name);
	static char Text[1024];
	const size_t n = RMPadMapText (rMap, P.Info.nVendor, P.Info.nProduct, P.Info.pName, Text, sizeof Text);
	FIL File;
	if (f_open (&File, Name, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
	{
		CLogger::Get ()->Write (From, LogWarning, "%s: not written", Name);
		return FALSE;
	}
	UINT nWritten = 0;
	boolean bOK = f_write (&File, Text, (UINT) n, &nWritten) == FR_OK && nWritten == n;
	bOK = f_close (&File) == FR_OK && bOK;
	CLogger::Get ()->Write (From, bOK ? LogNotice : LogWarning, "%s: %s", Name, bOK ? "saved" : "not written");
	return bOK;
}

boolean CRMInput::ForgetPadMap (unsigned nPlayer)
{
	const int nSlot = nPlayer < RMINPUT_PLAYERS ? m_nPlayerSlot[nPlayer] : -1;
	if (nSlot < 0 || m_Pads[nSlot].pDevice == 0)
	{
		return FALSE;
	}
	const TPad &P = m_Pads[nSlot];
	TRMPadMap Map;
	BaseMap ((unsigned) nSlot, &Map);
	SetMapAll (P, Map, FALSE);
	char Name[40];
	RMPadFileName (P.Info.nVendor, P.Info.nProduct, Name, sizeof Name);
	const FRESULT Result = f_unlink (Name);
	CLogger::Get ()->Write (From, LogNotice, "%s: forgotten (%d)", Name, (int) Result);
	return Result == FR_OK || Result == FR_NO_FILE || Result == FR_NO_PATH;
}

static int PlayerArg (int argc, char **argv)
{
	return argc >= 2 ? atoi (argv[1]) - 1 : -1;
}

boolean CRMInput::CmdPadMap (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMInput *pThis = (CRMInput *) pParam;
	const int nPlayer = PlayerArg (argc, argv);
	TRMPadMap Map;
	boolean bKnown, bCustom;
	if (nPlayer < 0 || !pThis->GetPadMap ((unsigned) nPlayer, &Map, &bKnown, &bCustom))
	{
		*pReply = "usage: padmap <player 1-4> (a player with a pad)";
		return FALSE;
	}
	static const char *const Names[RMInControls] = {"up", "down", "left", "right", "a", "b", "x", "y", "lb", "rb", "lt",
							"rt", "select", "start", "home", "l3", "r3", "lx", "ly", "rx", "ry"};
	pReply->Format ("known=%d custom=%d", bKnown ? 1 : 0, bCustom ? 1 : 0);
	for (int c = 0; c < RMInControls; c++)
	{
		char Src[32];
		RMPadSourceText (Map.Src[c], FALSE, Src, sizeof Src);
		CString Item;
		Item.Format (" %s=%s", Names[c], Src);
		pReply->Append (Item);
	}
	return TRUE;
}

boolean CRMInput::CmdRumble (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMInput *pThis = (CRMInput *) pParam;
	const int nPlayer = PlayerArg (argc, argv);
	const int nMs = argc > 2 ? atoi (argv[2]) : 70;
	if (nPlayer < 0 || nMs < 1 || nMs > 2000)
	{
		*pReply = "usage: rumble <player 1-4> [ms]";
		return FALSE;
	}
	const u64 nStart = CTimer::GetClockTicks64 ();
	const boolean bOK = pThis->Rumble ((unsigned) nPlayer, (unsigned) nMs);
	pReply->Format ("%s, the call %u us", bOK ? "rumbling" : "no pad, or it doesn't rumble",
			(unsigned) (CTimer::GetClockTicks64 () - nStart));
	return bOK;
}

boolean CRMInput::CmdPadRaw (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMInput *pThis = (CRMInput *) pParam;
	const int nPlayer = PlayerArg (argc, argv);
	TRMPadRaw R;
	if (nPlayer < 0 || !pThis->GetPadRaw ((unsigned) nPlayer, &R))
	{
		*pReply = "usage: padraw <player 1-4> (a player with a pad)";
		return FALSE;
	}
	pReply->Format ("buttons=%X hats=", R.nButtons);
	for (int h = 0; h < R.nHats; h++)
	{
		CString Item;
		Item.Format ("%s%d", h > 0 ? "," : "", R.Hats[h]);
		pReply->Append (Item);
	}
	pReply->Append (" axes=");
	for (int a = 0; a < R.nAxes; a++)
	{
		CString Item;
		Item.Format ("%s%d(%d..%d)", a > 0 ? "," : "", R.Axes[a].nValue, R.Axes[a].nMin, R.Axes[a].nMax);
		pReply->Append (Item);
	}
	return TRUE;
}

boolean CRMInput::CmdPadUnknown (int argc, char **argv, CString *pReply, void *pParam)
{
	CRMInput *pThis = (CRMInput *) pParam;
	const int nPlayer = PlayerArg (argc, argv);
	const int nSlot = nPlayer >= 0 && nPlayer < (int) RMINPUT_PLAYERS ? pThis->m_nPlayerSlot[nPlayer] : -1;
	if (nSlot < 0 || pThis->m_Pads[nSlot].pDevice == 0)
	{
		*pReply = "usage: padunknown <player 1-4> [0|1] (a player with a pad)";
		return FALSE;
	}
	TPad &P = pThis->m_Pads[nSlot];
	const boolean bUnknown = argc < 3 || atoi (argv[2]) != 0;
	CUSBGamePadDevice *pPad = (CUSBGamePadDevice *) P.pDevice;
	P.bKnown = !bUnknown && (pPad->GetProperties () & GamePadPropertyIsKnown) != 0;
	TRMPadMap Map;
	pThis->BaseMap ((unsigned) nSlot, &Map);
	EnterCritical ();
	P.Map = Map;
	P.bCustom = FALSE;
	LeaveCritical ();
	P.bLoad = TRUE;				// a file of its own on the card still counts
	P.nLoadAt = 0;
	pReply->Format ("known=%d", P.bKnown ? 1 : 0);
	return TRUE;
}
